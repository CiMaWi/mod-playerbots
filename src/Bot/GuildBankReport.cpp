/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GuildBankReport.h"

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "AuctionLineTypes.h"
#include "BankMailState.h"
#include "BankRules.h"
#include "BankRulesInput.h"
#include "Chat.h"
#include "Guild.h"
#include "GuildBankRules.h"
#include "GuildBankStore.h"
#include "GuildMgr.h"
#include "ItemDemand.h"
#include "ItemDemandRules.h"
#include "ItemUsageValue.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "RandomItemMgr.h"
#include "SellAction.h"
#include "SkillPathLive.h"
#include "SkillPathRules.h"
#include "ThreadCheck.h"

namespace
{
using namespace GuildBankRules;

struct Member
{
    Player* bot = nullptr;
    PlayerbotAI* botAI = nullptr;
    std::map<uint32, uint32> wanted{};  // units the need rules ask for now, by entry
    std::function<uint32(ItemTemplate const*)> bagWorth{};
};

// The places an item would fill, as bits of the inventory type; weapons share the hand they take
uint32 PlacesOf(ItemTemplate const* proto)
{
    auto const bit = [](uint32 type) { return 1u << type; };
    switch (proto->InventoryType)
    {
        case INVTYPE_NON_EQUIP:
        case INVTYPE_AMMO:
            return 0;
        case INVTYPE_ROBE:
            return bit(INVTYPE_CHEST);
        case INVTYPE_WEAPON:
        case INVTYPE_WEAPONMAINHAND:
            return bit(INVTYPE_WEAPON);
        case INVTYPE_SHIELD:
        case INVTYPE_WEAPONOFFHAND:
        case INVTYPE_HOLDABLE:
            return bit(INVTYPE_WEAPONOFFHAND);
        case INVTYPE_2HWEAPON:
            return bit(INVTYPE_WEAPON) | bit(INVTYPE_WEAPONOFFHAND);
        case INVTYPE_THROWN:
        case INVTYPE_RANGEDRIGHT:
        case INVTYPE_RELIC:
            return bit(INVTYPE_RANGED);
        default:
            return bit(proto->InventoryType);
    }
}

// The buy list's units (its skill path lines only for a material used now, WGU.7), and demand's food, water and poison
std::map<uint32, uint32> WantedOf(PlayerbotAI* botAI)
{
    std::map<uint32, uint32> wanted;
    SkillPath::Path const* const path = Planner::KeptPath(botAI);
    for (AuctionRules::BuyLine const& line : Planner::BuyListOf(botAI))
    {
        if (line.owner == AuctionRules::LineOwner::Path && path)
            if (SkillPath::Material const* material = SkillPath::MaterialOf(*path, line.item);
                material && material->dueSkill)
                continue;
        wanted[line.item] += line.units;
    }
    if (ItemUse::DemandAnswers(botAI))
    {
        ItemUse::DemandAnswer const& demand = ItemUse::DemandOf(botAI);
        for (Planner::UpkeepStock const kind :
             {Planner::UpkeepStock::Food, Planner::UpkeepStock::Water, Planner::UpkeepStock::Poison})
        {
            UpkeepNeeds::StockWant const want = ItemUse::StockWantOf(demand, kind);
            for (std::size_t i = 0; i < want.items.size() && i < want.itemUnits.size(); ++i)
                wanted[want.items[i]] += want.itemUnits[i];
        }
    }
    return wanted;
}

uint32 UnitsWanted(Member const& member, ItemTemplate const* proto)
{
    if (proto->Class == ITEM_CLASS_CONTAINER)
        return member.bagWorth(proto) ? 1 : 0;
    auto const found = member.wanted.find(proto->ItemId);
    uint32 const units = found == member.wanted.end() ? 0 : found->second;
    Planner::StockDecision const stock = Planner::StockFor(member.bot, member.botAI, proto);
    return std::max(units, stock.decided && stock.buy ? stock.lack : 0u);
}

bool ClassFits(Player* mate, ItemTemplate const* proto)
{
    if (proto->Class != ITEM_CLASS_WEAPON && proto->Class != ITEM_CLASS_ARMOR)
        return true;
    if (!(proto->AllowableClass & mate->getClassMask()) || !(proto->AllowableRace & mate->getRaceMask()))
        return false;
    return proto->Class == ITEM_CLASS_WEAPON ? sRandomItemMgr.CanEquipWeapon(proto, mate->getClass())
                                             : sRandomItemMgr.CanEquipArmor(proto, mate->getClass(), mate->GetLevel());
}

bool Refused(Item const* item, ItemTemplate const* proto)
{
    return !item->CanBeTraded() || item->IsSoulBound() || proto->Duration || proto->Class == ITEM_CLASS_QUEST ||
           proto->Bonding == BIND_QUEST_ITEM || proto->IsConjuredConsumable();
}

// The bag stacks marked for sale, an item with every stack of it
std::vector<OwnedItem> ItemsOf(Member const& member, std::vector<Member> const& guild)
{
    PlayerbotAI* botAI = member.botAI;
    BankMail::CarriedKeeps const& carried = botAI->bankMail.bank.carried;
    auto const listed = [&carried](Item const* item)
    { return BankMail::ListsStack(carried, item->GetGUID().GetCounter()); };
    BankMail::RefreshCarriedKeeps(botAI, true);  // the economy's answers without the marks (JudgeBags)
    std::vector<std::pair<Item*, uint32>> const sale = SellAction(botAI).ReadVendorUnits(listed);

    std::map<uint32, OwnedItem> items;
    std::set<uint32> sold;
    for (auto const& [item, vendor] : sale)
    {
        ItemTemplate const* proto = item->GetTemplate();
        OwnedItem& owned = items[proto->ItemId];
        uint32 const auction = listed(item) ? item->GetCount() : 0;
        owned.item.stacks.push_back({item->GetCount(), auction, vendor, Refused(item, proto)});
        if (auction || vendor)
            sold.insert(proto->ItemId);
    }
    BankMail::RefreshCarriedKeeps(botAI);

    std::vector<OwnedItem> result;
    for (uint32 const entry : sold)
    {
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(entry);
        OwnedItem& owned = items[entry];
        owned.entry = entry;
        owned.item.kind = KindOf(proto->Class, proto->SubClass);
        owned.item.requiredLevel = proto->RequiredLevel;
        owned.item.marked = GuildBankStore::Marked(member.bot->GetGUID().GetCounter(), entry);
        owned.item.wanted = UnitsWanted(member, proto) > 0;
        for (Member const& mate : guild)
            if (!ClassFits(mate.bot, proto))
                owned.unfit.push_back(mate.bot->GetGUID().GetCounter());
        result.push_back(owned);
    }
    return result;
}

Want WantOf(Member const& member, ItemTemplate const* proto)
{
    Want want;
    want.entry = proto->ItemId;
    want.kind = KindOf(proto->Class, proto->SubClass);
    want.requiredLevel = proto->RequiredLevel;
    want.places = PlacesOf(proto);
    want.worth = proto->SellPrice;
    if (want.kind == Kind::Gear)
    {
        ItemUsage const usage =
            member.botAI->GetAiObjectContext()->GetValue<ItemUsage>("item upgrade", std::to_string(want.entry))->Get();
        want.upgrade = BankMail::WornByUsage(static_cast<uint8_t>(usage)) &&
                       want.requiredLevel <= member.bot->GetLevel() && ClassFits(member.bot, proto);
        return want;
    }
    want.wanted = UnitsWanted(member, proto);
    if (want.kind == Kind::Bag && want.wanted)
        want.worth = member.bagWorth(proto);
    return want;
}
}  // namespace

bool HandleGuildBankCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("HandleGuildBankCommand");
    std::string const name = args ? args : "";
    Guild* guild = name.empty() ? nullptr : sGuildMgr->GetGuildByName(name);
    if (!guild)
    {
        handler->SendErrorMessage("Usage: playerbots guild bank <guild name>");
        return false;
    }

    // Read only, on the world thread between the map updates, as `bank status`. A bot with a person for a master and
    // one that keeps no possessions take no part
    std::vector<Member> members;
    for (auto const& [guid, player] : ObjectAccessor::GetPlayers())
    {
        PlayerbotAI* botAI = player && player->IsInWorld() && player->GetGuildId() == guild->GetId()
                                 ? GET_PLAYERBOT_AI(player)
                                 : nullptr;
        if (botAI && botAI->KeepsPossessions() && !botAI->HasGameClientMaster())
            members.push_back({player, botAI});
    }
    std::sort(members.begin(), members.end(),
              [](Member const& a, Member const& b) { return a.bot->GetGUID() < b.bot->GetGUID(); });
    for (Member& member : members)
    {
        member.wanted = WantedOf(member.botAI);
        member.bagWorth = Planner::BagWorthOf(member.botAI);
    }

    std::vector<Owner> owners;
    std::set<uint32> offered;  // entries some member could put in
    for (Member const& member : members)
    {
        Owner owner;
        owner.guid = member.bot->GetGUID().GetCounter();
        owner.level = member.bot->GetLevel();
        owner.rank = static_cast<GuildRules::Rank>(
            std::min<uint32>(member.bot->GetRank(), static_cast<uint32>(GuildRules::Rank::Initiate)));
        owner.name = member.bot->GetName();
        owner.items = ItemsOf(member, members);
        for (OwnedItem const& owned : owner.items)
            for (BagStack const& stack : owned.item.stacks)
                if (stack.vendor && !stack.refused && owned.item.kind != Kind::Other)
                    offered.insert(owned.entry);
        owners.push_back(std::move(owner));
    }
    for (std::size_t i = 0; i < owners.size(); ++i)
        for (uint32 const entry : offered)
        {
            Want const want = WantOf(members[i], sObjectMgr->GetItemTemplate(entry));
            if (want.wanted || want.upgrade)
                owners[i].wants.push_back(want);
        }

    handler->PSendSysMessage("GUILDBANK {}: {} members, {} entries on offer", guild->GetName(), owners.size(),
                             offered.size());
    std::set<uint32> named;
    for (Owner const& owner : owners)
    {
        handler->PSendSysMessage("{}", RecordMember(owner));
        for (OwnedItem const& owned : owner.items)
        {
            handler->PSendSysMessage("{}", RecordItem(owner.guid, owned));
            named.insert(owned.entry);
        }
        for (Want const& want : owner.wants)
            handler->PSendSysMessage("{}", RecordWant(owner.guid, want));
    }
    for (uint32 const entry : named)
        handler->PSendSysMessage("GBNAME {} {}", entry, sObjectMgr->GetItemTemplate(entry)->Name1);
    for (Move const& move : PlanGuild(owners))
        handler->PSendSysMessage("GUILDBANK {}", DescribeMove(move));
    return true;
}
