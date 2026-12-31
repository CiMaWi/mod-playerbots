/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ItemAnswerLive.h"

#include <algorithm>
#include <optional>
#include <set>
#include <unordered_set>

#include "AuctionIndex.h"
#include "AuctionReference.h"
#include "AuctionVisit.h"
#include "Bag.h"
#include "BankMailState.h"
#include "BankRulesInput.h"
#include "GearWorthInput.h"
#include "GemReader.h"
#include "GlyphReader.h"
#include "GuildBankStore.h"
#include "GuildOrderBoard.h"
#include "ItemDemand.h"
#include "ItemUsageValue.h"
#include "ItemUseIndex.h"
#include "ItemUseKinds.h"
#include "ObjectMgr.h"
#include "ObjectiveTokens.h"
#include "PlannerRecipes.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "QuestItemUse.h"
#include "RoomCandidates.h"
#include "SaleInputRules.h"
#include "SkillPathLive.h"
#include "TestConstraints.h"
#include "WarlockShards.h"

namespace ItemAnswer
{
namespace
{
// The potions a player can trade and a vendor pays for. The use index is complete before the first bot is online
std::vector<PotionPrice> const& OrdinaryPotions()
{
    static std::vector<PotionPrice> const potions = []
    {
        std::vector<PotionPrice> found;
        for (ItemUse::Record const& record : ItemUseIndex::Get().All())
        {
            if (record.source != ItemUse::Source::ItemSpell || !record.potion || !record.consumed || record.conjured ||
                record.itemClass != ITEM_CLASS_CONSUMABLE || record.itemSubClass != ITEM_SUBCLASS_POTION ||
                !record.sellCopper)
                continue;
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(record.itemEntry);
            if (!proto || proto->Bonding != NO_BIND)
                continue;
            ItemUse::Classified const does = ItemUse::Classify(record);
            if (does.kind != ItemUse::Kind::Unclassified)
                found.push_back({record.itemEntry, static_cast<std::uint16_t>(does.kind), does.sub, does.rank,
                                 record.sellCopper, record.replaceCopper});
        }
        return found;
    }();
    return potions;
}

// A vendor sells it for gold. A price to buy alone does not say so: many a looted mount has one, and no vendor has the
// mount
bool VendorSells(ItemTemplate const* proto)
{
    static std::unordered_set<std::uint32_t> const sold = ItemUseIndex::VendorSoldItems();
    return proto->BuyPrice > 0 && sold.contains(proto->ItemId);
}

// CN.57: the ordinary potion of the strength of one that has no price; null for any other item
PotionPrice const* OrdinaryPotionFor(ItemTemplate const* proto)
{
    if (proto->Class != ITEM_CLASS_CONSUMABLE || proto->SubClass != ITEM_SUBCLASS_POTION || proto->SellPrice ||
        proto->BuyPrice > 0)
        return nullptr;
    for (ItemUse::Record const& record : ItemUseIndex::Get().OfItem(proto->ItemId))
    {
        if (!record.potion || !record.consumed)
            continue;
        ItemUse::Classified const does = ItemUse::Classify(record);
        if (does.kind != ItemUse::Kind::Unclassified)
            return OrdinaryPotion(OrdinaryPotions(), static_cast<std::uint16_t>(does.kind), does.sub, does.rank);
    }
    return nullptr;
}
}  // namespace

struct LiveReader::State
{
    PlayerbotAI* botAI;
    Player* bot;
    uint32 onlyEntry;             // 0: all
    SkillPath::Path const* path;  // null without a kept path
    // Read at the first question that needs them: most questions about one item need none (ReadMarket, KeepBot)
    bool marketRead = false;
    std::shared_ptr<AuctionRules::Table const> reference;
    std::shared_ptr<AuctionIndex::Snapshot const> index;
    AuctionRules::Fees fees;
    std::optional<BankMail::KeepBotIn> keepBot;
    std::optional<BankMail::KeepReader> keepReader;  // built at the first gear for a later level
    std::map<ItemKey, std::vector<Item*>> stacks;    // the bags' first, then the bank's
    std::map<ItemKey, std::uint32_t> inBags;
    std::map<uint32, Planner::StockDecision> stock;  // one bag walk per ask

    void ReadMarket()
    {
        if (marketRead)
            return;
        marketRead = true;
        reference = botAI->KeepsPossessions() ? AuctionReference::Current() : nullptr;
        index = reference ? AuctionIndex::Current() : nullptr;
        fees = AuctionReference::HouseFees(bot->GetTeamId() == TEAM_ALLIANCE ? AuctionRules::HOUSE_ALLIANCE
                                                                             : AuctionRules::HOUSE_HORDE);
    }

    BankMail::KeepBotIn const& KeepBot()
    {
        if (!keepBot)
            keepBot = BankMail::BuildKeepBot(bot);
        return *keepBot;
    }

    void Add(Item* item, bool inBank)
    {
        if (!item || (onlyEntry && item->GetEntry() != onlyEntry))
            return;
        ItemKey const key{item->GetEntry(), item->GetItemRandomPropertyId()};
        stacks[key].push_back(item);
        if (!inBank)
            inBags[key] += item->GetCount();
    }

    void AddSlots(uint8 from, uint8 to, bool inBank)
    {
        for (uint8 slot = from; slot < to; ++slot)
            Add(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot), inBank);
    }

    void AddBags(uint8 from, uint8 to, bool inBank)
    {
        for (uint8 bagSlot = from; bagSlot < to; ++bagSlot)
            if (Bag* bag = bot->GetBagByPos(bagSlot))
                for (uint32 slot = 0; slot < bag->GetBagSize(); ++slot)
                    Add(bag->GetItemByPos(static_cast<uint8>(slot)), inBank);
    }

    // What getting one again costs: the path's price of its material, else a vendor's
    std::uint32_t AgainEach(ItemTemplate const* proto) const
    {
        if (SkillPath::Material const* material = path ? SkillPath::MaterialOf(*path, proto->ItemId) : nullptr)
            if (material->copperEach)
                return material->copperEach;
        return static_cast<std::uint32_t>(std::max<int32>(proto->BuyPrice, 0)) / std::max<uint32>(proto->BuyCount, 1);
    }

    static std::uint32_t QuestUnits(PlayerbotAI* botAI, uint32 entry)
    {
        std::uint32_t units = 0;
        for (auto const& [quest, unused] : botAI->GetCurrentQuestsRequiringItemId(entry))
            for (uint8 i = 0; quest && i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
                if (quest->RequiredItemId[i] == entry)
                    units += quest->RequiredItemCount[i];
        return units;
    }

    // Units held for a guild order, and those from the guild bank. Both know entries only
    static void ReadGuild(Player const* bot, ItemTemplate const* proto, std::uint32_t again,
                          std::vector<Claimed>& claims)
    {
        uint32 const guid = bot->GetGUID().GetCounter();
        claims.push_back({Claim::Order, Guilds::HeldForOrders(guid, proto->ItemId), again});
        claims.push_back({Claim::GuildBank, GuildBankStore::Marked(guid, proto->ItemId), again});
    }

    // The profession's and the trip's claims; without a path, two stacks of what it would use (CN.22). A tool is no
    // stock: one is kept (CN.54)
    void ReadCrafts(ItemTemplate const* proto, std::uint32_t quest, bool tool, std::vector<Claimed>& claims) const
    {
        uint32 const entry = proto->ItemId;
        SkillPath::Material const* material = path ? SkillPath::MaterialOf(*path, entry) : nullptr;
        std::uint32_t const again = AgainEach(proto);
        std::uint32_t const used = material ? material->used : 0;
        if (used > quest)
            claims.push_back({Claim::Path, used - quest, again, 0, material->dueSkill});
        claims.push_back({Claim::SaleCraft, Planner::SaleCraftUnits(path, entry), again});
        claims.push_back({Claim::SaleInput, SaleInputs::HeldUnits(botAI->bankMail.saleRun, entry), again});
        std::uint32_t const townRun = BankMail::TownRunUnits(botAI->bankMail.townRun, entry);
        if (townRun > used)
            claims.push_back({Claim::TownRun, townRun - used, again});

        bool const byCount = proto->Class == ITEM_CLASS_TRADE_GOODS || proto->Class == ITEM_CLASS_MISC ||
                             proto->Class == ITEM_CLASS_REAGENT;
        if (byCount && !tool && ItemUsageValue(botAI).KeepsByCount(proto, path))
            claims.push_back({path ? Claim::Reagent : Claim::NoPlanStacks,
                              ItemUsageValue::KEPT_STACKS * std::max<uint32>(proto->GetMaxStackSize(), 1), again});
    }

    // Food, water, potions and their like by demand; ammunition, reagents and pet food by the stock rule
    void ReadStock(ItemTemplate const* proto, std::vector<Claimed>& claims)
    {
        uint32 const entry = proto->ItemId;
        bool const conjured = WorldTravel::RoomFactsOf(bot, *proto).Conjured;
        if (entry == WarlockShards::ITEM)
        {
            claims.push_back({Claim::Reagent, WarlockShards::KEEP, MADE_AGAIN_WORTH});
            return;
        }

        if (proto->Class == ITEM_CLASS_CONSUMABLE && ItemUse::DemandAnswers(botAI))
        {
            Claimed provision{Claim::Provision};
            Claimed potion{Claim::Potion};
            for (ItemUse::DemandKeep const& keep : ItemUse::DemandOf(botAI, entry).keeps)
            {
                if (keep.entry != entry)
                    continue;
                bool const food = keep.slot == ItemUse::DemandSlot::Food || keep.slot == ItemUse::DemandSlot::Drink;
                Claimed& claim = food ? provision : potion;
                claim.units = std::max(claim.units, keep.keepUnits);
                claim.worthEach = std::max(claim.worthEach, keep.worthCopperEach);
            }
            // A potion without a price costs what an ordinary one does (CN.57)
            if (PotionPrice const* ordinary = OrdinaryPotionFor(proto))
                potion.worthEach = std::max(potion.worthEach, ordinary->buyEach);
            for (Claimed claim : {provision, potion})
            {
                if (!claim.worthEach && conjured)
                    claim.worthEach = MADE_AGAIN_WORTH;
                claims.push_back(claim);
            }
        }

        if (proto->Class != ITEM_CLASS_PROJECTILE && proto->Class != ITEM_CLASS_REAGENT &&
            proto->Class != ITEM_CLASS_CONSUMABLE && proto->Class != ITEM_CLASS_MISC &&
            proto->Class != ITEM_CLASS_TRADE_GOODS)
            return;
        auto [decision, first] = stock.try_emplace(entry);
        if (first)
            decision->second = Planner::StockFor(bot, botAI, proto);
        if (!decision->second.decided)
            return;
        Claim const why = proto->Class == ITEM_CLASS_PROJECTILE   ? Claim::Ammo
                          : proto->Class == ITEM_CLASS_CONSUMABLE ? Claim::PetFood
                                                                  : Claim::Reagent;
        claims.push_back({why, decision->second.keep, conjured ? MADE_AGAIN_WORTH : AgainEach(proto)});
    }

    // A quest starter the bot can take, as the item usage answers it by its own rules: its word for "kept" asks this
    // reader
    bool StartsQuest(ItemKey const& key) const
    {
        std::string qualifier = std::to_string(key.first);
        if (key.second)
            qualifier += "," + std::to_string(key.second);
        return ItemUsageValue::WithoutAnswer(botAI, qualifier) == ITEM_USAGE_QUEST;
    }

    // CN.37: a stone or gem the bot can use and no rule names is worth the cast that makes it again. Conjured food
    // and water are demand's alone
    void ReadMade(ItemTemplate const* proto, std::vector<Claimed>& claims) const
    {
        WorldTravel::RoomFacts const facts = WorldTravel::RoomFactsOf(bot, *proto);
        bool const food = proto->Class == ITEM_CLASS_CONSUMABLE && proto->SubClass == ITEM_SUBCLASS_FOOD;
        if (facts.Conjured && facts.Usable && !food &&
            std::none_of(claims.begin(), claims.end(), [](Claimed const& claim) { return claim.units != 0; }))
            claims.push_back({Claim::Potion, 1, MADE_AGAIN_WORTH});
    }

    // Gear about to be worn or for a later level, recipes, gems, glyphs, weapons to learn and tokens
    void ReadOwn(ItemTemplate const* proto, ItemKey const& key, std::uint32_t total, std::vector<Item*> const& held,
                 std::vector<Claimed>& claims)
    {
        uint32 const entry = proto->ItemId;
        std::uint32_t const again = AgainEach(proto);
        bool const gear = proto->InventoryType != INVTYPE_NON_EQUIP &&
                          (proto->Class == ITEM_CLASS_WEAPON || proto->Class == ITEM_CLASS_ARMOR);
        auto const gearWorth = [&]() -> std::uint32_t
        {
            std::optional<GearWorth::LiveInput> const in = GearWorth::ReadInput(botAI, proto, key.second);
            return in ? GearWorth::Worth(in->worth) : 0;
        };
        if (proto->InventoryType != INVTYPE_NON_EQUIP && proto->RequiredLevel <= bot->GetLevel())
        {
            std::string qualifier = std::to_string(entry);
            if (key.second)
                qualifier += "," + std::to_string(key.second);
            ItemUsage const usage = botAI->GetAiObjectContext()->GetValue<ItemUsage>("item upgrade", qualifier)->Get();
            // A piece that is no upgrade but fills an empty slot is about to be worn too (CN.55)
            if (usage == ITEM_USAGE_EQUIP || usage == ITEM_USAGE_REPLACE || usage == ITEM_USAGE_BROKEN_EQUIP ||
                usage == ITEM_USAGE_BAD_EQUIP)
            {
                // Two equal rings are both kept where each hand would take one. Of a better bag every copy stays, as
                // the item usage keeps it
                std::uint32_t units = 1;
                if (total > 1)
                    units = gear ? ItemUpgradeValue(botAI).WearableCopies(proto, key.second) : total;
                claims.push_back({Claim::Gear, units, gearWorth()});
            }
        }
        else if (gear)
        {
            bool later = false;
            std::uint32_t worth = 0;
            if (!held.empty())
            {
                if (!keepReader)
                    keepReader.emplace(botAI);
                BankMail::KeepItemIn const keep = keepReader->Read(held.front());
                later = BankMail::GearForLaterLevel(keep, KeepBot()).keeps;
                if (later)
                {
                    worth = gearWorth();
                    worth = worth ? worth : keep.useWorth;
                }
            }
            else if (BankMail::WearableLater(bot, proto) && proto->RequiredLevel - bot->GetLevel() <= KeepBot().horizon)
            {
                worth = gearWorth();
                later = worth != 0;
            }
            if (later)
                claims.push_back({Claim::GearLater, 1, worth, static_cast<std::uint8_t>(proto->RequiredLevel)});
        }

        if (proto->Class == ITEM_CLASS_RECIPE && proto->RequiredSkill)
        {
            BankMail::KeepItemIn recipe;
            recipe.requiredLevel = static_cast<std::uint8_t>(std::min<uint32>(proto->RequiredLevel, 255));
            recipe.recipeSkill = static_cast<std::uint16_t>(proto->RequiredSkill);
            recipe.recipeRank = static_cast<std::uint16_t>(std::min<uint32>(proto->RequiredSkillRank, 65535));
            // A recipe's taught spell is its second spell (the first is the learning cast)
            recipe.recipeKnown = Planner::RecipeItemKnown(bot, proto->ItemId, proto->Spells[1].SpellId);
            bool const pathLearns =
                path && std::any_of(path->needs.begin(), path->needs.end(),
                                    [entry](SkillPath::Purchase const& need) { return need.item == entry; });
            BankMail::KeepAnswer const answer = BankMail::RecipeForLater(recipe, KeepBot());
            if (pathLearns || answer.keeps)
                claims.push_back({Claim::RecipeLater, 1, again, 0, answer.dueSkill});
        }
        // A recipe without a skill (a class book) the bot may learn and does not know: one copy too (EF.1)
        else if (proto->Class == ITEM_CLASS_RECIPE && ItemUsageValue(botAI).KeepsByCount(proto, path))
            claims.push_back({Claim::RecipeLater, 1, again});

        bool const usesItems = TestConstraints::UsesItemsOnItsOwn(botAI->testConstraints);
        if (proto->Class == ITEM_CLASS_GEM && usesItems && GemReader::WouldSocket(bot, proto))
            claims.push_back({Claim::Socket, 1, again});
        if (proto->Class == ITEM_CLASS_GLYPH && usesItems && GlyphReader::Keeps(bot, entry))
            claims.push_back({Claim::Glyph, 1, again});
        if (Planner::WeaponToLearn(bot, proto))
            claims.push_back({Claim::WeaponToLearn, 1, again});
        if (proto->IsCurrencyToken() || ObjectiveTokens::Saves(botAI, entry))
            claims.push_back({Claim::Token, total, again});
    }

    // The plain vendor price, the bot's own belief of a listing, a disenchant; each for one unit
    std::array<Offer, 3> OffersOf(ItemTemplate const* proto, std::uint32_t total, std::vector<Item*> const& held)
    {
        ReadMarket();
        std::array<Offer, 3> offers;
        Item* const first = held.empty() ? nullptr : held.front();
        std::uint32_t const vendor =
            first ? BankMail::AuctionVendorPayout(first, first->GetCount()) / std::max<uint32>(first->GetCount(), 1)
                  : proto->SellPrice;
        if (vendor)
            offers[0] = {Outlet::Vendor, vendor};

        bool const bound =
            first ? first->IsSoulBound() : proto->Bonding == BIND_WHEN_PICKED_UP || proto->Bonding == BIND_QUEST_ITEM;
        // The listing is a lot's worth: at most one stack
        std::uint32_t const lot = std::min(total, std::max<uint32>(proto->GetMaxStackSize(), 1));
        if (reference && !bound && lot && BankMail::AuctionMayHold(proto, *reference) &&
            !(first && AuctionMemory::UnsoldToVendor(botAI, first)))
            if (std::uint32_t const worth =
                    BankMail::AwayWorth(botAI, proto, lot, vendor * lot, 0, fees, reference.get(), index.get()))
                offers[1] = {Outlet::Listing, worth / lot};

        if (proto->DisenchantID && bot->HasSkill(SKILL_ENCHANTING) &&
            bot->GetSkillValue(SKILL_ENCHANTING) >= proto->RequiredDisenchantSkill)
            if (std::uint32_t const worth = ItemUsageValue::DisenchantOutletOf(botAI, proto).worthEach)
                offers[2] = {Outlet::Disenchant, worth};
        return offers;
    }
};

LiveReader::LiveReader(PlayerbotAI* botAI, uint32 onlyEntry) : state(std::make_unique<State>())
{
    Player* bot = botAI->GetBot();
    State& s = *state;
    s.botAI = botAI;
    s.bot = bot;
    s.onlyEntry = onlyEntry;
    s.path = botAI->KeepsPossessions() ? Planner::KeptPath(botAI) : nullptr;

    s.AddSlots(INVENTORY_SLOT_ITEM_START, INVENTORY_SLOT_ITEM_END, false);
    s.AddSlots(KEYRING_SLOT_START, KEYRING_SLOT_END, false);
    s.AddBags(INVENTORY_SLOT_BAG_START, INVENTORY_SLOT_BAG_END, false);
    s.AddSlots(BANK_SLOT_ITEM_START, BANK_SLOT_ITEM_END, true);
    s.AddBags(BANK_SLOT_BAG_START, BANK_SLOT_BAG_END, true);
}

LiveReader::~LiveReader() = default;

std::vector<ItemKey> LiveReader::Keys() const
{
    std::vector<ItemKey> keys;
    keys.reserve(state->stacks.size());
    for (auto const& [key, unused] : state->stacks)
        keys.push_back(key);
    return keys;
}

Reading LiveReader::ReadClaims(ItemKey const& key, std::uint32_t extra)
{
    Reading reading;
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(key.first);
    if (!proto)
        return reading;

    State& s = *state;
    if (auto const found = s.stacks.find(key); found != s.stacks.end())
        reading.stacks = found->second;
    std::uint32_t units = 0;
    for (Item const* item : reading.stacks)
        units += item->GetCount();
    if (auto const found = s.inBags.find(key); found != s.inBags.end())
        reading.held.bags = found->second;
    reading.held.bank = units - reading.held.bags;
    // The mail knows entries only
    if (!key.second)
        reading.held.mail = BankMail::UnitsOf(s.botAI->bankMail.mail.units, key.first);
    reading.extra = extra;
    std::uint32_t const total = units + reading.held.mail + extra;

    WorldTravel::RoomFacts const facts = WorldTravel::RoomFactsOf(s.bot, *proto);
    std::uint32_t const quest = State::QuestUnits(s.botAI, key.first);
    reading.claims.push_back({Claim::Quest, quest});
    State::ReadGuild(s.bot, proto, s.AgainEach(proto), reading.claims);
    s.ReadCrafts(proto, quest, facts.Tool, reading.claims);
    s.ReadStock(proto, reading.claims);
    s.ReadOwn(proto, key, total, reading.stacks, reading.claims);
    s.ReadMade(proto, reading.claims);
    if (facts.Tool && !s.bot->HasItemOrGemWithIdEquipped(key.first, 1))
        reading.claims.push_back({Claim::Tool, 1, s.AgainEach(proto)});
    std::erase_if(reading.claims, [](Claimed const& claim) { return !claim.units; });
    return reading;
}

std::vector<Claimed> LiveReader::OwedOf(PlayerbotAI* botAI, uint32 entry)
{
    std::vector<Claimed> claims;
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(entry);
    if (!proto)
        return claims;
    claims.push_back({Claim::Quest, State::QuestUnits(botAI, entry)});
    State::ReadGuild(botAI->GetBot(), proto, 0, claims);
    std::erase_if(claims, [](Claimed const& claim) { return !claim.units; });
    return claims;
}

Reading LiveReader::Read(ItemKey const& key, std::uint32_t extra)
{
    Reading reading = ReadClaims(key, extra);
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(key.first);
    if (!proto)
        return reading;

    State& s = *state;
    WorldTravel::RoomFacts const facts = WorldTravel::RoomFactsOf(s.bot, *proto);
    bool const quest = std::any_of(reading.claims.begin(), reading.claims.end(),
                                   [](Claimed const& claim) { return claim.why == Claim::Quest; });
    Held const& held = reading.held;
    reading.offers = s.OffersOf(proto, held.bags + held.bank + held.mail + extra, reading.stacks);

    PotionPrice const* ordinary = OrdinaryPotionFor(proto);
    reading.room = RoomRulesOf({
        .hearthstone = facts.Hearthstone,
        .key = facts.Key,
        .charter = facts.Charter,
        .bag = facts.Bag,
        .ownedQuestItem = facts.OwnedQuestItem,
        .startsQuest = !quest && s.StartsQuest(key),
        .questWants = quest,
        .questItem = facts.QuestItem,
        .bookOrQuest = proto->Class == ITEM_CLASS_RECIPE || proto->Class == ITEM_CLASS_QUEST,
        .priced = proto->SellPrice != 0,
        .vendorSells = VendorSells(proto),
        .bound = proto->Bonding != NO_BIND,
        .shard = key.first == WarlockShards::ITEM,
        .conjured = facts.Conjured,
        .usable = facts.Usable,
        .food = proto->Class == ITEM_CLASS_CONSUMABLE && proto->SubClass == ITEM_SUBCLASS_FOOD,
        .potionEach = ordinary ? ordinary->sellEach : 0,
    });
    return reading;
}

Word LiveWordOf(PlayerbotAI* botAI, uint32 entry, int32 property)
{
    LiveReader reader(botAI, entry);
    Word word = Word::Open;
    for (ItemKey const& key : reader.Keys())
    {
        if (property && key.second != property)
            continue;
        Reading const reading = reader.ReadClaims(key);
        if (!reading.held.bags)
            continue;
        word = WordOf(reading.AsInput());
        if (word == Word::Open)
            return word;
    }
    return word;
}
}  // namespace ItemAnswer
