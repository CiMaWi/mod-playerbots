/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "EnchantPieces.h"

#include <algorithm>
#include <limits>

#include "AiFactory.h"
#include "AiObjectContext.h"
#include "AuctionIndex.h"
#include "AuctionPricing.h"
#include "AuctionReference.h"
#include "AuctionVisit.h"
#include "BankMailState.h"
#include "DBCStores.h"
#include "GameTime.h"
#include "GearLines.h"
#include "GemReader.h"
#include "GoalInterface.h"
#include "Item.h"
#include "ObjectMgr.h"
#include "PlannerBotState.h"
#include "PlannerIndexes.h"
#include "PlannerRecipes.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "RuneRules.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StatsWeightCalculator.h"
#include "WorldTravelConfig.h"

static_assert(EnchantRules::PERMANENT_SLOT == PERM_ENCHANTMENT_SLOT &&
                  EnchantRules::PRISMATIC_SLOT == PRISMATIC_ENCHANTMENT_SLOT,
              "EnchantRules.h names the core's enchantment slots");

namespace
{
// A spell's enchant on a worn piece: the permanent enchant, or the socket it adds (WI22e); id 0 for none
struct EnchantEffect
{
    uint32 id = 0;
    uint8 slot = EnchantRules::PERMANENT_SLOT;
};

EnchantEffect EnchantEffectOf(SpellInfo const* info)
{
    if (!info)
        return {};
    for (SpellEffectInfo const& effect : info->Effects)
    {
        if (effect.MiscValue <= 0)
            continue;
        if (effect.Effect == SPELL_EFFECT_ENCHANT_ITEM)
            return {static_cast<uint32>(effect.MiscValue), EnchantRules::PERMANENT_SLOT};
        if (effect.Effect == SPELL_EFFECT_ENCHANT_ITEM_PRISMATIC)
            return {static_cast<uint32>(effect.MiscValue), EnchantRules::PRISMATIC_SLOT};
    }
    return {};
}

// pick(tank, weapon, usable, wears) over the death knight's weapon in the slot (RuneRules); 0 without one
template <typename Pick>
uint32 RuneFor(Player* bot, uint8 slot, Pick const& pick)
{
    if (!bot || bot->getClass() != CLASS_DEATH_KNIGHT ||
        (slot != EQUIPMENT_SLOT_MAINHAND && slot != EQUIPMENT_SLOT_OFFHAND))
        return 0;
    Item const* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
    ItemTemplate const* proto = item ? item->GetTemplate() : nullptr;
    if (!proto || proto->Class != ITEM_CLASS_WEAPON)
        return 0;
    // The core's own test (Spell::CheckItems): the weapon's level against the spell's
    uint32 const level = proto->RequiredLevel ? proto->RequiredLevel : proto->ItemLevel;
    auto const usable = [&](uint32 spell)
    {
        SpellInfo const* info = bot->HasSpell(spell) ? sSpellMgr->GetSpellInfo(spell) : nullptr;
        return info && item->IsFitToSpellRequirements(info) &&
               (level >= info->BaseLevel || info->HasAttribute(SPELL_ATTR2_ALLOW_LOW_LEVEL_BUFF));
    };
    uint32 const present = item->GetEnchantmentId(PERM_ENCHANTMENT_SLOT);
    auto const wears = [present](uint32 spell)
    { return present && present == EnchantEffectOf(sSpellMgr->GetSpellInfo(spell)).id; };
    RuneRules::Weapon const weapon{proto->InventoryType == INVTYPE_2HWEAPON, slot == EQUIPMENT_SLOT_OFFHAND};
    return pick(AiFactory::GetPlayerSpecTab(bot) == DEATH_KNIGHT_TAB_BLOOD, weapon, usable, wears);
}
}  // namespace

uint32 EnchantPieces::RuneOf(Player* bot, uint8 slot)
{
    return RuneFor(bot, slot, [](bool tank, RuneRules::Weapon const& weapon, auto const& usable, auto const&)
                   { return RuneRules::Best(tank, weapon, usable); });
}

std::vector<EnchantPieces::DueRune> EnchantPieces::DueRunes(Player* bot)
{
    std::vector<DueRune> due;
    for (uint8 const slot : {EQUIPMENT_SLOT_MAINHAND, EQUIPMENT_SLOT_OFFHAND})
        if (uint32 const spell =
                RuneFor(bot, slot, [](bool tank, RuneRules::Weapon const& weapon, auto const& usable, auto const& wears)
                        { return RuneRules::Missing(tank, weapon, usable, wears); }))
            due.push_back({slot, spell});
    return due;
}

uint32 EnchantPieces::PermanentEnchantOf(uint32 spell) { return EnchantEffectOf(sSpellMgr->GetSpellInfo(spell)).id; }

uint8 EnchantPieces::EnchantSlotOf(uint32 spell) { return EnchantEffectOf(sSpellMgr->GetSpellInfo(spell)).slot; }

EnchantRules::Enchant EnchantPieces::EnchantOf(SpellInfo const* info, uint32 enchantId)
{
    if (!info)
        return {};
    return {enchantId, info->BaseLevel, info->HasAttribute(SPELL_ATTR2_ALLOW_LOW_LEVEL_BUFF),
            EnchantEffectOf(info).slot};
}

uint32 EnchantPieces::ScrollSpellOf(ItemTemplate const* proto)
{
    if (!proto)
        return 0;
    uint32 const spell = static_cast<uint32>(std::max(proto->Spells[0].SpellId, 0));
    if (!spell || !PermanentEnchantOf(spell))
        return 0;
    // WI22b: any item class (scrolls, scopes, arcanums, inscriptions); not the mount items, whose target is no worn
    // weapon or armor piece
    SpellInfo const* info = sSpellMgr->GetSpellInfo(spell);
    if (!info || (info->EquippedItemClass != ITEM_CLASS_WEAPON && info->EquippedItemClass != ITEM_CLASS_ARMOR))
        return 0;
    return spell;
}

bool EnchantPieces::IsUpgrade(ItemTemplate const* proto)
{
    return proto && ((proto->Class == ITEM_CLASS_GEM && proto->GemProperties) || ScrollSpellOf(proto));
}

bool EnchantPieces::IsUpgrade(uint32 entry) { return IsUpgrade(sObjectMgr->GetItemTemplate(entry)); }

EnchantPieces::Worn EnchantPieces::Read(Player* bot, SpellInfo const* info, uint32 enchantId,
                                        StatsWeightCalculator* calculator, std::vector<GemRules::Gem> const* gems)
{
    Worn worn;
    if (!bot || !info || !enchantId)
        return worn;
    uint8 const enchantSlot = EnchantOf(info, enchantId).slot;
    std::unique_ptr<StatsWeightCalculator> compare;  // the cast's: made at the first compared piece
    for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
    {
        Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
        if (!item || !item->IsFitToSpellRequirements(info))
            continue;
        if (enchantSlot == EnchantRules::PERMANENT_SLOT && RuneOf(bot, slot))
            continue;  // KD4b: a death knight's weapon carries its rune
        ItemTemplate const* proto = item->GetTemplate();
        ScrollWorth::Piece piece;
        piece.piece.slot = slot;
        piece.piece.fits = true;
        piece.piece.level = proto->RequiredLevel ? proto->RequiredLevel : proto->ItemLevel;
        piece.piece.present = item->GetEnchantmentId(EnchantmentSlot(enchantSlot));
        piece.itemLevel = proto->ItemLevel;
        if (enchantSlot == EnchantRules::PRISMATIC_SLOT)
        {
            // an added socket: no present one is compared (EnchantRules::Takes refuses it), its worth is a gem's
            if (calculator && gems && !piece.piece.present)
                piece.piece.score = GemReader::SocketGainOf(bot, item, *gems, *calculator);
            worn.pieces.push_back(piece);
            worn.items.push_back(item);
            continue;
        }
        bool const compared = piece.piece.present && piece.piece.present != enchantId;
        StatsWeightCalculator* scorer = calculator;
        if (!scorer && compared)
        {
            if (!compare)
            {
                compare = std::make_unique<StatsWeightCalculator>(bot);
                compare->SetUpForEquipCompare();
            }
            scorer = compare.get();
        }
        if (scorer)
        {
            bool const ranged = proto->IsRangedWeapon();
            if (piece.piece.present)
                piece.piece.presentScore = scorer->CalculateEnchant(piece.piece.present, proto->Delay, ranged);
            piece.piece.score = scorer->CalculateEnchant(enchantId, proto->Delay, ranged);
        }
        worn.pieces.push_back(piece);
        worn.items.push_back(item);
    }
    return worn;
}

namespace
{
// The purse above the kept plan's reserve, for the perks: they are read for every plan, and MarketKeptNow computes the
// needs. Only a bot's first plan pays for that: without it the plan would drop a perk whose reagents the bot holds
uint64 SpendableByPlan(PlayerbotAI* botAI)
{
    Planner::GoalApply::BotGoals const* goals = botAI->planner.goals.get();
    uint64 const kept = goals && goals->plan ? goals->plan->ranked.need.reserve : BankMail::MarketKeptNow(botAI);
    return AuctionRules::Spendable(botAI->GetBot()->GetMoney(), kept, 0);
}
}  // namespace

EnchantPieces::ScrollReader::ScrollReader(PlayerbotAI* botAI, std::optional<uint64> spendable)
    : ai(botAI), bot(botAI->GetBot()), calculator(std::make_unique<StatsWeightCalculator>(botAI->GetBot()))
{
    // gear's inputs as GearWorth::InputReader reads them (GearWorthInput.cpp): the positive scores of what is worn
    calculator->SetUpForEquipCompare();
    for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
        if (Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
            worthBot.summedScore += std::max(calculator->CalculatePiece(item), 0.0f);
    WorldTravelConfig const& config = sPlayerbotAIConfig.WorldTravel;
    WorldTravel::SlotRates const rates = WorldTravel::CurrentRates(
        botAI->GetAiObjectContext()->GetValue<WorldTravel::SlotMeasure>("slot measure")->RefGet(),
        config.SlotBands[WorldTravel::LevelBand(bot->GetLevel())]);
    worthBot.level = bot->GetLevel();
    worthBot.earnCopperPerMinute = rates.EarnCopperPerMinute;
    worthBot.hoursPerLevel = GearWorth::HoursPerLevel(bot->GetLevel());
    weight = Planner::CopperWeightOf(botAI);
    worthBot.spendable = spendable ? *spendable : SpendableByPlan(botAI);
    worthBot.priceShare = AuctionRules::PriceShare(weight);
}

EnchantPieces::ScrollReader::~ScrollReader() = default;

EnchantPieces::ScrollReader::Target EnchantPieces::ScrollReader::TargetOf(uint32 spell, uint64 beside) const
{
    Target target;
    uint32 const enchantId = PermanentEnchantOf(spell);
    SpellInfo const* info = enchantId ? sSpellMgr->GetSpellInfo(spell) : nullptr;
    if (!info)
        return target;
    EnchantRules::Enchant const enchant = EnchantOf(info, enchantId);
    bool const socket = enchant.slot == EnchantRules::PRISMATIC_SLOT;
    Worn const worn = Read(bot, info, enchantId, calculator.get(), socket ? &SocketGems() : nullptr);
    ScrollWorth::Bot wearer = worthBot;
    wearer.spendable += beside;
    ScrollWorth::Target const best = ScrollWorth::Best(worn.pieces, enchant, wearer);
    if (best.piece == ScrollWorth::NO_PIECE)
        return target;
    target.piece = worn.items[best.piece];
    target.slot = worn.pieces[best.piece].piece.slot;
    target.worth = best.worth;
    target.bound = best.bound;
    return target;
}

// PLAN 3.18.4: an added socket is worth the gain of the best gem the bot holds or would buy for it. Would buy: a gem
// listed at the auction house whose cheapest buyout the bot can pay now, one of each entry. A bot with neither leaves
// the buckle in its bags (worth nothing) and so loses no buckle to a socket it cannot fill
std::vector<GemRules::Gem> const& EnchantPieces::ScrollReader::SocketGems() const
{
    if (socketGems)
        return *socketGems;
    std::vector<Item*> bagGems;
    for (Item* item : ai->GetInventoryItems())
        if (item && item->GetTemplate()->Class == ITEM_CLASS_GEM)
            bagGems.push_back(item);
    std::vector<GemRules::Gem> gems = GemReader::HeldOf(bot, bagGems, *calculator).candidates;
    if (std::shared_ptr<AuctionIndex::Snapshot const> const index = AuctionIndex::Current())
    {
        uint64 const money = bot->GetMoney();
        for (auto const& [entry, listed] : index->items)
        {
            uint32 const price = listed.offers.cheapestUnitBuyout;
            if (!price || price > money ||
                std::any_of(gems.begin(), gems.end(), [entry](GemRules::Gem const& gem) { return gem.entry == entry; }))
                continue;
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(entry);
            if (!proto || proto->Class != ITEM_CLASS_GEM)
                continue;
            GemRules::Gem const gem = GemReader::CandidateOf(bot, proto, *calculator);
            if (gem.entry)
                gems.push_back(gem);
        }
    }
    socketGems = std::move(gems);
    return *socketGems;
}

EnchantPieces::ScrollReader::Target EnchantPieces::ScrollReader::UpgradeOf(ItemTemplate const* proto) const
{
    if (uint32 const spell = ScrollSpellOf(proto))
        return TargetOf(spell);
    Target target;
    if (!IsUpgrade(proto))
        return target;
    if (!gemWorn)
        gemWorn = std::make_unique<GemReader::Worn>(GemReader::WornOf(bot, *calculator));
    GemReader::Socketing const best = GemReader::GainOf(bot, *gemWorn, proto, *calculator);
    if (!best.piece)
        return target;
    // gear's worth reads the piece's gain only: the piece now as 0, with the gem as the gem rule's gain on it
    GearWorth::WorthInput in;
    in.itemScore = best.gain;
    in.summedScore = worthBot.summedScore + best.gain;
    in.level = worthBot.level;
    in.itemLevel = best.piece->GetTemplate()->ItemLevel;
    in.earnCopperPerMinute = worthBot.earnCopperPerMinute;
    in.hoursPerLevel = worthBot.hoursPerLevel;
    target.piece = best.piece;
    target.slot = best.slot;
    target.worth = GearWorth::Worth(in);
    return target;
}

std::optional<AuctionRules::BuyLine> EnchantPieces::ScrollLineAt(PlayerbotAI* botAI,
                                                                 AuctionIndex::Snapshot const& snapshot, uint8 houseId,
                                                                 std::vector<uint32> const& only, uint64 spendable)
{
    if (!botAI->KeepsPossessions())
        return std::nullopt;
    Player* bot = botAI->GetBot();
    uint64 const ownGuid = bot->GetGUID().GetRawValue();
    int64 const now = static_cast<int64>(GameTime::GetGameTime().count());
    std::optional<ScrollReader> reader;  // set up at the first upgrade lot of this house
    std::vector<GearWorth::Offer> offers;
    for (auto const& [item, entry] : snapshot.items)
    {
        if (!only.empty() && std::find(only.begin(), only.end(), item) == only.end())
            continue;
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
        if (!IsUpgrade(proto))
            continue;

        std::optional<ScrollReader::Target> target;  // asked at the entry's first lot of this house
        for (AuctionIndex::OfferLine const& lot : entry.offers.cheapest)
        {
            if (lot.houseId != houseId || lot.endTime < now || lot.bidder == ownGuid)
                continue;
            if (!target)
            {
                if (bot->HasItemCount(item) || bot->CanUseItem(proto) != EQUIP_ERR_OK)
                    break;
                if (!reader)
                    reader.emplace(botAI, spendable);
                target = reader->UpgradeOf(proto);
            }
            if (!target->worth)
                break;
            uint32 const price =
                static_cast<uint32>(std::min<uint64>(AuctionRules::RankPrice(lot), std::numeric_limits<uint32>::max()));
            offers.push_back(
                ScrollWorth::OfferOf(item, target->slot, target->worth, price, reader->Weight(), target->bound));
        }
    }
    if (offers.empty())
        return std::nullopt;

    std::size_t const chosen = ScrollWorth::Choose(offers, spendable);
    return GearWorth::GearLine(offers[chosen].item, offers[chosen].worth, offers[chosen].bound, reader->Weight());
}

namespace
{
// The scrolls and gems a player can make (CraftedUses::Upgrades), read once per recipe index, reference table and map
// thread; empty until both are built
std::vector<CraftedUses::Upgrade> const& UpgradesNow()
{
    thread_local std::weak_ptr<Recipes::RecipeIndex const> source;
    thread_local std::weak_ptr<AuctionRules::Table const> priced;
    thread_local std::vector<CraftedUses::Upgrade> upgrades;
    std::shared_ptr<Recipes::RecipeIndex const> const recipes =
        Planner::RecipeIndexReady() ? Planner::CurrentRecipeIndex() : nullptr;
    std::shared_ptr<AuctionRules::Table const> const reference = AuctionReference::Current();
    if (!recipes || !reference)
        upgrades.clear();
    else if (source.lock() != recipes || priced.lock() != reference)
        upgrades = CraftedUses::Upgrades(*recipes, reference.get());
    source = recipes;
    priced = reference;
    return upgrades;
}
}  // namespace

std::optional<CraftedAsks::Ask> EnchantPieces::AskAt(PlayerbotAI* botAI, AuctionIndex::Snapshot const& snapshot,
                                                     uint8 houseId, std::vector<uint32> const& only, uint64 spendable)
{
    if (!botAI->KeepsPossessions())
        return std::nullopt;
    Player* bot = botAI->GetBot();
    uint64 const ownGuid = bot->GetGUID().GetRawValue();
    std::optional<ScrollReader> reader;  // set up at the first one the bot could use
    std::optional<bool> socketed;        // a worn piece has a socket: without one no gem is weighed
    auto const read = [&](CraftedUses::Upgrade const& upgrade)
    {
        CraftedAsks::Read out;
        if (!only.empty() && std::find(only.begin(), only.end(), upgrade.item) == only.end())
            return out;
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(upgrade.item);
        if (!IsUpgrade(proto))
            return out;
        if (proto->Class == ITEM_CLASS_GEM)
        {
            if (!socketed)
            {
                socketed = false;
                for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
                    if (Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
                        socketed = *socketed || item->HasSocket();
            }
            GemPropertiesEntry const* properties =
                *socketed ? sGemPropertiesStore.LookupEntry(proto->GemProperties) : nullptr;
            if (!properties ||
                !GemReader::FitsWorn(bot, GemReader::GemOfEnchant(properties->spellitemenchantement, nullptr)))
                return out;
        }
        if (bot->CanUseItem(proto) != EQUIP_ERR_OK || bot->HasItemCount(upgrade.item, 1, true) ||
            BankMail::UnitsOf(botAI->bankMail.mail.units, upgrade.item))
            return out;
        if (!reader)
            reader.emplace(botAI, spendable);
        ScrollReader::Target const target = reader->UpgradeOf(proto);
        if (target.worth)
            out = {target.worth, target.slot, GearWorth::CheapestLotHere(snapshot, upgrade.item, houseId, ownGuid),
                   target.bound};
        return out;
    };
    return CraftedAsks::UpgradeAsk(UpgradesNow(), {bot->GetLevel(), spendable, Planner::CopperWeightOf(botAI)}, false,
                                   read);
}

std::vector<EnchantPieces::ScrollUse> EnchantPieces::ScrollUsesOf(PlayerbotAI* botAI, std::vector<Item*> const& scrolls)
{
    std::vector<ScrollUse> uses;
    if (scrolls.empty())
        return uses;
    // The gold a purchase is weighed with now, as the visit that bought the scroll read it: a bot without a plan yet
    // has a purse too
    ScrollReader const reader(botAI,
                              AuctionRules::Spendable(botAI->GetBot()->GetMoney(), BankMail::MarketKeptNow(botAI), 0));
    std::shared_ptr<AuctionIndex::Snapshot const> const index = AuctionIndex::Current();
    std::size_t best = std::numeric_limits<std::size_t>::max();  // none yet
    for (Item* scroll : scrolls)
    {
        uint32 const entry = scroll->GetEntry();
        if (std::any_of(uses.begin(), uses.end(),
                        [entry](ScrollUse const& use) { return use.scroll->GetEntry() == entry; }))
            continue;
        ScrollUse use;
        use.scroll = scroll;
        AuctionIndex::ItemEntry const* market = index ? index->Find(entry) : nullptr;
        uint32 const typical = market ? market->typical.unitPrice : 0;
        ScrollReader::Target const target = reader.TargetOf(ScrollSpellOf(scroll->GetTemplate()), typical);
        use.slot = target.slot;
        use.worth = target.worth;
        if (!target.piece)
            use.verdict = ScrollVerdict::NoPiece;
        else if (!ScrollWorth::Applies(target.worth, typical, reader.Weight()))
            use.verdict = ScrollVerdict::Stock;
        else
        {
            use.verdict = ScrollVerdict::Later;
            if (best == std::numeric_limits<std::size_t>::max() || use.worth > uses[best].worth)
                best = uses.size();
        }
        uses.push_back(use);
    }
    if (best < uses.size())
        uses[best].verdict = ScrollVerdict::Use;
    return uses;
}

// WPC34: the worn piece of the bot's own an enchant recipe goes on (EnchantRules::PieceFor); null when none takes
// it. The present enchant and the new one are scored by gear's score for the bot (the equip compare's setup, R2)
// only where a fitting piece holds another enchant; a piece without one needs no score (EnchantPieces::Read)
Item* EnchantPieces::EnchantTarget(Player* bot, uint32 spell)
{
    uint32 const enchantId = PermanentEnchantOf(spell);
    SpellInfo const* info = enchantId ? sSpellMgr->GetSpellInfo(spell) : nullptr;
    if (!info)
        return nullptr;
    EnchantPieces::Worn const worn = EnchantPieces::Read(bot, info, enchantId, nullptr);
    std::vector<EnchantRules::Piece> pieces;
    pieces.reserve(worn.pieces.size());
    for (ScrollWorth::Piece const& piece : worn.pieces)
        pieces.push_back(piece.piece);
    std::optional<std::size_t> const chosen = EnchantRules::PieceFor(pieces, EnchantPieces::EnchantOf(info, enchantId));
    return chosen ? worn.items[*chosen] : nullptr;
}
