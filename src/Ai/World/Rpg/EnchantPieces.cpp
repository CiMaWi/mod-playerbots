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
#include "GemReader.h"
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
                                        StatsWeightCalculator* calculator)
{
    Worn worn;
    if (!bot || !info || !enchantId)
        return worn;
    std::unique_ptr<StatsWeightCalculator> compare;  // the cast's: made at the first compared piece
    for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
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
            worthBot.summedScore += std::max(calculator->CalculatePiece(item), 0.0f);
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

EnchantPieces::ScrollReader::Target EnchantPieces::ScrollReader::TargetOf(uint32 spell) const
{
    Target target;
    uint32 const enchantId = PermanentEnchantOf(spell);
    SpellInfo const* info = enchantId ? sSpellMgr->GetSpellInfo(spell) : nullptr;
    if (!info)
        return target;
    Worn const worn = Read(bot, info, enchantId, calculator.get());
    ScrollWorth::Target const best = ScrollWorth::Best(worn.pieces, EnchantOf(info, enchantId), worthBot);
    if (best.piece == ScrollWorth::NO_PIECE)
        return target;
    target.piece = worn.items[best.piece];
    target.slot = worn.pieces[best.piece].piece.slot;
    target.worth = best.worth;
    return target;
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
                    reader.emplace(botAI);
                target = reader->UpgradeOf(proto);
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
        ScrollReader::Target const target = reader.TargetOf(ScrollSpellOf(scroll->GetTemplate()));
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
