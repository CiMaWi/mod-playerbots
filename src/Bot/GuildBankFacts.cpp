/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GuildBankFacts.h"

#include <algorithm>
#include <map>
#include <memory>
#include <set>
#include <string>

#include "AuctionLineTypes.h"
#include "BankMailService.h"
#include "BankMailState.h"
#include "BankRules.h"
#include "BankRulesInput.h"
#include "CharacterCache.h"
#include "Guild.h"
#include "GuildBankStore.h"
#include "GuildOrderAsk.h"
#include "GuildOrderBoard.h"
#include "ItemAnswerRules.h"
#include "ItemDemand.h"
#include "ItemDemandRules.h"
#include "ItemUsageValue.h"
#include "ObjectMgr.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "RandomItemMgr.h"
#include "SellAction.h"
#include "SkillPathLive.h"
#include "SkillPathRules.h"

namespace GuildBankFacts
{
using namespace GuildBankRules;

namespace
{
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

// The buy list's units (its skill path lines only for a material used now, WGU.7), demand's food, water and poison, and
// what the bot still lacks of the materials it has to mail for its guild orders
std::map<uint32, uint32> WantedOf(PlayerbotAI* botAI)
{
    std::map<uint32, uint32> wanted;
    SkillPath::Path const* const path = Planner::KeptPath(botAI);
    for (AuctionRules::BuyLine const& line : Planner::BuyListOf(botAI))
    {
        if (line.owner == AuctionRules::LineOwner::Order)
            continue;  // below: the bank gives them for a wish at any price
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

    Player* bot = botAI->GetBot();
    std::shared_ptr<GuildOrderRules::BotOrders const> const orders = Guilds::OrdersOf(bot->GetGUID().GetCounter());
    std::set<uint32> materials;
    for (GuildOrderRules::Order const& order : orders->asked)
        for (GuildOrderRules::Material const& material : order.materials)
            materials.insert(material.entry);
    for (uint32 const entry : materials)
    {
        uint32 const held = bot->GetItemCount(entry, true) + BankMail::UnitsOf(botAI->bankMail.mail.units, entry);
        if (uint32 const lacking = GuildOrderRules::OwnOf(GuildOrderRules::AskedUnits(*orders, entry), held))
            wanted[entry] += lacking;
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

bool ClassFits(Mate const& mate, ItemTemplate const* proto)
{
    if (proto->Class != ITEM_CLASS_WEAPON && proto->Class != ITEM_CLASS_ARMOR)
        return true;
    if (!(proto->AllowableClass & (1u << (mate.cls - 1))) || !(proto->AllowableRace & mate.raceMask))
        return false;
    return proto->Class == ITEM_CLASS_WEAPON ? sRandomItemMgr.CanEquipWeapon(proto, mate.cls)
                                             : sRandomItemMgr.CanEquipArmor(proto, mate.cls, mate.level);
}

bool Refused(Item const* item, ItemTemplate const* proto)
{
    return !item->CanBeTraded() || item->IsSoulBound() || proto->Duration || proto->Class == ITEM_CLASS_QUEST ||
           proto->Bonding == BIND_QUEST_ITEM || proto->IsConjuredConsumable();
}

}  // namespace

std::vector<OwnedItem> ItemsOf(Member const& member, std::vector<Mate> const& guild)
{
    PlayerbotAI* botAI = member.botAI;
    BankMail::CarriedKeeps const& carried = botAI->bankMail.bank.carried;
    auto const listed = [&carried](Item const* item)
    { return BankMail::ListsStack(carried, item->GetGUID().GetCounter()); };
    // The economy's answers without the marks (JudgeBags)
    BankMail::RefreshCarriedKeeps(botAI, ItemAnswer::MaskOf(ItemAnswer::Claim::GuildBank));
    std::vector<std::pair<Item*, uint32>> const sale = SellAction(botAI).ReadVendorUnits(listed);

    std::map<uint32, OwnedItem> items;
    std::set<uint32> sold;
    for (auto const& [item, vendor] : sale)
    {
        ItemTemplate const* proto = item->GetTemplate();
        OwnedItem& owned = items[proto->ItemId];
        uint32 const auction = listed(item) ? item->GetCount() : 0;
        owned.item.stacks.push_back(
            {item->GetCount(), auction, vendor, Refused(item, proto), item->GetGUID().GetCounter()});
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
        for (Mate const& mate : guild)
            if (!ClassFits(mate, proto))
                owned.unfit.push_back(mate.guid);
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
                       want.requiredLevel <= member.bot->GetLevel() && ClassFits(MateOf(member.bot), proto);
        return want;
    }
    want.wanted = UnitsWanted(member, proto);
    if (want.kind == Kind::Bag && want.wanted)
        want.worth = member.bagWorth(proto);
    return want;
}

Member MemberOf(PlayerbotAI* botAI)
{
    return Member{botAI->GetBot(), botAI, WantedOf(botAI), Planner::BagWorthOf(botAI)};
}

Mate MateOf(Player* player)
{
    return Mate{player->GetGUID().GetCounter(), player->GetLevel(), player->getClass(), player->getRaceMask()};
}

std::vector<Mate> MatesOf(Guild const& guild)
{
    std::vector<Mate> mates;
    mates.reserve(guild.GetUnorderedMembers().size());
    for (auto const& [guid, member] : guild.GetUnorderedMembers())
    {
        CharacterCacheEntry const* known = sCharacterCache->GetCharacterCacheByGuid(member.GetGUID());
        if (known && known->Race && member.GetClass())
            mates.push_back({guid, member.GetLevel(), member.GetClass(), 1u << (known->Race - 1)});
    }
    return mates;
}

Rank RankOf(Player const* bot)
{
    return static_cast<Rank>(std::min<uint32>(bot->GetRank(), static_cast<uint32>(Rank::Initiate)));
}
}  // namespace GuildBankFacts
