/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "EnchantPieces.h"

#include <algorithm>
#include <limits>

#include "AiObjectContext.h"
#include "AuctionIndex.h"
#include "AuctionPricing.h"
#include "GameTime.h"
#include "Item.h"
#include "ObjectMgr.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StatsWeightCalculator.h"
#include "WorldTravelConfig.h"

uint32 EnchantPieces::PermanentEnchantOf(uint32 spell)
{
    SpellInfo const* info = sSpellMgr->GetSpellInfo(spell);
    if (!info)
        return 0;
    for (SpellEffectInfo const& effect : info->Effects)
        if (effect.Effect == SPELL_EFFECT_ENCHANT_ITEM && effect.MiscValue > 0)
            return static_cast<uint32>(effect.MiscValue);
    return 0;
}

EnchantRules::Enchant EnchantPieces::EnchantOf(SpellInfo const* info, uint32 enchantId)
{
    if (!info)
        return {};
    return {enchantId, info->BaseLevel, info->HasAttribute(SPELL_ATTR2_ALLOW_LOW_LEVEL_BUFF)};
}

uint32 EnchantPieces::ScrollSpellOf(ItemTemplate const* proto)
{
    if (!proto || proto->Class != ITEM_CLASS_CONSUMABLE || proto->SubClass != ITEM_SUBCLASS_ITEM_ENHANCEMENT)
        return 0;
    uint32 const spell = static_cast<uint32>(std::max(proto->Spells[0].SpellId, 0));
    return spell && PermanentEnchantOf(spell) ? spell : 0;
}

bool EnchantPieces::IsScroll(uint32 entry) { return ScrollSpellOf(sObjectMgr->GetItemTemplate(entry)) != 0; }

EnchantPieces::Worn EnchantPieces::Read(Player* bot, SpellInfo const* info, uint32 enchantId,
                                        StatsWeightCalculator* calculator, bool head)
{
    Worn worn;
    if (!bot || !info || !enchantId)
        return worn;
    std::unique_ptr<StatsWeightCalculator> compare;  // the cast's: made at the first compared piece
    for (uint8 slot = head ? EQUIPMENT_SLOT_START : EQUIPMENT_SLOT_START + 1; slot < EQUIPMENT_SLOT_END; ++slot)
    {
        Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
        if (!item || !item->IsFitToSpellRequirements(info))
            continue;
        ItemTemplate const* proto = item->GetTemplate();
        ScrollWorth::Piece piece;
        piece.piece.slot = slot;
        piece.piece.fits = true;
        piece.piece.level = proto->RequiredLevel ? proto->RequiredLevel : proto->ItemLevel;
        piece.piece.present = item->GetEnchantmentId(PERM_ENCHANTMENT_SLOT);
        piece.itemLevel = proto->ItemLevel;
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

EnchantPieces::ScrollReader::ScrollReader(PlayerbotAI* botAI)
    : bot(botAI->GetBot()), calculator(std::make_unique<StatsWeightCalculator>(botAI->GetBot()))
{
    // gear's inputs as GearWorth::InputReader reads them (GearWorthInput.cpp): the positive scores of what is worn
    calculator->SetUpForEquipCompare();
    for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
        if (Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
            worthBot.summedScore += std::max(
                calculator->CalculateItem(item->GetEntry(), item->GetInt32Value(ITEM_FIELD_RANDOM_PROPERTIES_ID)),
                0.0f);
    WorldTravelConfig const& config = sPlayerbotAIConfig.WorldTravel;
    WorldTravel::SlotRates const rates = WorldTravel::CurrentRates(
        botAI->GetAiObjectContext()->GetValue<WorldTravel::SlotMeasure>("slot measure")->RefGet(),
        config.SlotBands[WorldTravel::LevelBand(bot->GetLevel())]);
    worthBot.level = bot->GetLevel();
    worthBot.earnCopperPerMinute = rates.EarnCopperPerMinute;
    worthBot.hoursPerLevel = GearWorth::HoursPerLevel(bot->GetLevel());
    weight = Planner::CopperWeightOf(botAI);
}

EnchantPieces::ScrollReader::~ScrollReader() = default;

EnchantPieces::ScrollReader::Target EnchantPieces::ScrollReader::TargetOf(uint32 spell, bool head) const
{
    Target target;
    uint32 const enchantId = PermanentEnchantOf(spell);
    SpellInfo const* info = enchantId ? sSpellMgr->GetSpellInfo(spell) : nullptr;
    if (!info)
        return target;
    Worn const worn = Read(bot, info, enchantId, calculator.get(), head);
    ScrollWorth::Target const best = ScrollWorth::Best(worn.pieces, EnchantOf(info, enchantId), worthBot);
    if (best.piece == ScrollWorth::NO_PIECE)
        return target;
    target.piece = worn.items[best.piece];
    target.slot = worn.pieces[best.piece].piece.slot;
    target.worth = best.worth;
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
    std::optional<ScrollReader> reader;  // set up at the first scroll lot of this house
    std::vector<GearWorth::Offer> offers;
    for (auto const& [item, entry] : snapshot.items)
    {
        if (!only.empty() && std::find(only.begin(), only.end(), item) == only.end())
            continue;
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
        uint32 const spell = ScrollSpellOf(proto);
        if (!spell)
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
                    reader.emplace(botAI);
                target = reader->TargetOf(spell);
            }
            if (!target->worth)
                break;
            uint32 const price =
                static_cast<uint32>(std::min<uint64>(AuctionRules::RankPrice(lot), std::numeric_limits<uint32>::max()));
            offers.push_back(ScrollWorth::OfferOf(item, target->slot, target->worth, price, reader->Weight()));
        }
    }
    if (offers.empty())
        return std::nullopt;

    std::size_t const chosen = ScrollWorth::Choose(offers, spendable);
    return GearWorth::GearLine(offers[chosen].item, offers[chosen].worth, 0, reader->Weight());
}

std::vector<EnchantPieces::ScrollUse> EnchantPieces::ScrollUsesOf(PlayerbotAI* botAI, std::vector<Item*> const& scrolls)
{
    std::vector<ScrollUse> uses;
    if (scrolls.empty())
        return uses;
    ScrollReader const reader(botAI);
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
        // slot 0 of a buff use is the bot itself: no head piece (no scroll of the classic game enchants a head)
        ScrollReader::Target const target = reader.TargetOf(ScrollSpellOf(scroll->GetTemplate()), false);
        use.slot = target.slot;
        use.worth = target.worth;
        AuctionIndex::ItemEntry const* market = index ? index->Find(entry) : nullptr;
        uint32 const typical = market ? market->typical.unitPrice : 0;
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
