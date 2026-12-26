/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GlyphReader.h"

#include <algorithm>
#include <limits>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>

#include "AiObjectContext.h"
#include "AuctionReference.h"
#include "BankMailService.h"
#include "CraftedUses.h"
#include "DBCStores.h"
#include "ItemWorthRules.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "PlannerRecipes.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotFactory.h"
#include "PlayerbotOperation.h"
#include "PlayerbotWorldThreadProcessor.h"
#include "RandomPlayerbotMgr.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "TestConstraints.h"
#include "ThreadCheck.h"
#include "WorldPacket.h"
#include "WorldTravelConfig.h"

namespace GlyphReader
{
namespace
{
using GlyphRules::SpellMask;

std::mutex answersLock;
std::unordered_map<std::uint32_t, std::shared_ptr<Missing const>> answers;

// The slots' types by index (GlyphSlot.dbc, as Player::InitGlyphsForLevel orders them)
std::array<bool, GlyphRules::SLOT_COUNT> const& MinorSlots()
{
    static std::array<bool, GlyphRules::SLOT_COUNT> const minor = []
    {
        std::array<bool, GlyphRules::SLOT_COUNT> read{};
        for (GlyphSlotEntry const* slot : sGlyphSlotStore)
            if (slot && slot->Order && slot->Order <= read.size())
                read[slot->Order - 1] = slot->TypeFlags != 0;
        return read;
    }();
    return minor;
}

SpellMask MaskOf(SpellInfo const* info)
{
    flag96 flags = info->SpellFamilyFlags;
    return {info->SpellFamilyName, {flags[0], flags[1], flags[2]}};
}

// A spell and the ones a talent's rank teaches
void AddSpell(std::vector<SpellMask>& spells, std::uint32_t spellId)
{
    SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
    if (!info)
        return;
    if (SpellMask const mask = MaskOf(info); mask.Any())
        spells.push_back(mask);
    for (SpellEffectInfo const& effect : info->Effects)
        if (effect.Effect == SPELL_EFFECT_LEARN_SPELL)
            if (SpellInfo const* taught = sSpellMgr->GetSpellInfo(effect.TriggerSpell))
                if (SpellMask const mask = MaskOf(taught); mask.Any())
                    spells.push_back(mask);
}

// Every spell the class can learn, all talents included (GlyphRules::ChangesOf): the class's skill lines, where a row
// without a class is its line's, and the talent trees. The dumped spells of glyph-rules-selftest give the same answer
// for every glyph
std::vector<SpellMask> ClassSpells(std::uint32_t classMask)
{
    std::unordered_map<std::uint32_t, std::uint32_t> lineClasses;
    for (SkillLineAbilityEntry const* row : sSkillLineAbilityStore)
        if (SkillLineEntry const* line = row ? sSkillLineStore.LookupEntry(row->SkillLine) : nullptr)
            if (line->categoryId == SKILL_CATEGORY_CLASS)
                lineClasses[row->SkillLine] |= row->ClassMask;

    std::vector<SpellMask> spells;
    for (SkillLineAbilityEntry const* row : sSkillLineAbilityStore)
    {
        auto const line = row ? lineClasses.find(row->SkillLine) : lineClasses.end();
        if (line == lineClasses.end() || !((row->ClassMask ? row->ClassMask : line->second) & classMask))
            continue;
        SpellInfo const* info = sSpellMgr->GetSpellInfo(row->Spell);
        if (info && info->SpellLevel)
            AddSpell(spells, row->Spell);
    }
    for (TalentEntry const* talent : sTalentStore)
        if (TalentTabEntry const* tab = talent ? sTalentTabStore.LookupEntry(talent->TalentTab) : nullptr)
            if (tab->ClassMask & classMask)
                for (std::uint32_t const rank : talent->RankID)
                    AddSpell(spells, rank);
    return spells;
}

// The glyph of an item, item 0 when it has none; read once per item (any thread: a factory pass grants glyphs on the
// bot's map thread)
GlyphRules::Glyph const& GlyphOf(std::uint32_t item)
{
    static std::mutex readLock;
    std::lock_guard<std::mutex> const lock(readLock);
    static std::unordered_map<std::uint32_t, GlyphRules::Glyph> glyphs;
    static std::unordered_map<std::uint32_t, std::vector<SpellMask>> classSpells;
    auto const [known, added] = glyphs.try_emplace(item);
    GlyphRules::Glyph& glyph = known->second;
    ItemTemplate const* proto = added ? sObjectMgr->GetItemTemplate(item) : nullptr;
    if (!proto || proto->Class != ITEM_CLASS_GLYPH)
        return glyph;

    SpellInfo const* use = sSpellMgr->GetSpellInfo(proto->Spells[0].SpellId);
    if (!use)
        return glyph;
    for (SpellEffectInfo const& effect : use->Effects)
    {
        GlyphPropertiesEntry const* properties =
            effect.Effect == SPELL_EFFECT_APPLY_GLYPH ? sGlyphPropertiesStore.LookupEntry(effect.MiscValue) : nullptr;
        SpellInfo const* aura = properties ? sSpellMgr->GetSpellInfo(properties->SpellId) : nullptr;
        if (!aura)
            continue;
        std::vector<GlyphRules::AuraMask> masks;
        for (SpellEffectInfo const& part : aura->Effects)
        {
            flag96 flags = part.SpellClassMask;
            if (part.Effect)
                masks.push_back({static_cast<std::uint32_t>(part.ApplyAuraName), {flags[0], flags[1], flags[2]}});
        }
        std::uint32_t const classMask = proto->AllowableClass & CLASSMASK_ALL_PLAYABLE;
        auto const [spells, unread] = classSpells.try_emplace(classMask);
        if (unread)
            spells->second = ClassSpells(classMask);
        glyph = {item,
                 properties->Id,
                 properties->TypeFlags != 0,
                 proto->RequiredLevel,
                 classMask,
                 GlyphRules::ChangesOf(aura->SpellFamilyName, masks, spells->second)};
        break;
    }
    return glyph;
}

// The spells the bot has with the group active: the ones it knows in it and the group's talents
std::vector<SpellMask> SpellsOf(Player* bot, std::uint8_t group)
{
    std::vector<SpellMask> spells;
    for (auto const& [spellId, spell] : bot->GetSpellMap())
        if (spell->State != PLAYERSPELL_REMOVED && spell->IsInSpec(group))
            if (SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId))
                if (SpellMask const mask = MaskOf(info); mask.Any())
                    spells.push_back(mask);
    for (auto const& [spellId, talent] : bot->GetTalentMap())
        if (talent->State != PLAYERSPELL_REMOVED && talent->IsInSpec(group))
            AddSpell(spells, spellId);
    return spells;
}

// What one group lacks of its spec's list (GlyphRules::Missing)
std::vector<GlyphRules::Place> MissingIn(Player* bot, std::uint8_t group, GlyphRules::Slots const& slots)
{
    std::uint32_t const specNo = PlayerbotFactory::GroupSpecNo(bot, group, false);
    if (specNo >= MAX_SPECNO)
        return {};
    std::vector<GlyphRules::Glyph> list;
    for (std::uint32_t const item : sPlayerbotAIConfig.ParsedSpecGlyph[bot->getClass()][specNo])
        if (GlyphRules::Glyph const& glyph = GlyphOf(item); glyph.item)
            list.push_back(glyph);
    std::vector<SpellMask> const spells = SpellsOf(bot, group);
    return GlyphRules::Missing({list, slots, spells}, {bot->GetLevel(), bot->getClassMask()});
}

class GlyphRefreshOperation : public PlayerbotOperation
{
public:
    explicit GlyphRefreshOperation(ObjectGuid botGuid) : _botGuid(botGuid) {}

    bool Execute() override
    {
        Player* bot = ObjectAccessor::FindConnectedPlayer(_botGuid);
        if (!bot)
            return false;

        Refresh(bot);
        return true;
    }

    ObjectGuid GetBotGuid() const override { return _botGuid; }

    std::string GetName() const override { return "GlyphRefresh"; }

    bool IsValid() const override { return ObjectAccessor::FindConnectedPlayer(_botGuid) != nullptr; }

private:
    ObjectGuid _botGuid;
};
}  // namespace

std::vector<GlyphRules::Slots> SlotsOf(Player* bot)
{
    WorldPacket data(SMSG_TALENTS_INFO, 128);
    bot->BuildPlayerTalentsInfoData(&data);
    data.read<std::uint32_t>();  // free points
    std::uint8_t const count = data.read<std::uint8_t>();
    data.read<std::uint8_t>();  // active group
    std::vector<GlyphRules::Slots> groups(count);
    for (GlyphRules::Slots& slots : groups)
    {
        std::uint8_t const talents = data.read<std::uint8_t>();
        for (std::uint8_t i = 0; i < talents; ++i)
        {
            data.read<std::uint32_t>();
            data.read<std::uint8_t>();
        }
        std::uint8_t const glyphs = data.read<std::uint8_t>();
        for (std::uint8_t i = 0; i < glyphs; ++i)
        {
            std::uint32_t const glyph = data.read<std::uint16_t>();
            if (i < slots.size())
                slots[i] = {MinorSlots()[i], glyph};
        }
    }
    return groups;
}

void Refresh(Player* bot)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GlyphReader::Refresh");
    // Without a stored spec the main group's is read from the active tree, which is the PvP group's now: the last
    // answer stays
    if (!sRandomPlayerbotMgr.IsRandomBot(bot) || (bot->GetActiveSpec() && !sRandomPlayerbotMgr.GetValue(bot, "specNo")))
        return;

    auto missing = std::make_shared<Missing>();
    if (GlyphRules::IsOpen(0, bot->GetLevel()))
    {
        std::vector<GlyphRules::Slots> const slots = SlotsOf(bot);
        for (std::uint8_t group = 0; group < std::min(slots.size(), GROUPS); ++group)
            (*missing)[group] = MissingIn(bot, group, slots[group]);
    }
    std::lock_guard<std::mutex> const lock(answersLock);
    answers[bot->GetGUID().GetCounter()] = std::move(missing);
}

std::vector<GlyphRules::Place> Granted(Player* bot)
{
    std::vector<GlyphRules::Slots> const slots = SlotsOf(bot);
    std::uint8_t const group = bot->GetActiveSpec();
    if (group >= std::min(slots.size(), GROUPS))
        return {};
    std::vector<GlyphRules::Place> places = MissingIn(bot, group, slots[group]);
    std::erase_if(places, [bot](GlyphRules::Place const& place) { return bot->GetGlyph(place.slot) != 0; });
    return places;
}

void RefreshSoon(Player* bot)
{
    PlayerbotWorldThreadProcessor::instance().RunNowOrQueue(std::make_unique<GlyphRefreshOperation>(bot->GetGUID()));
}

void Forget(std::uint32_t guid)
{
    std::lock_guard<std::mutex> const lock(answersLock);
    answers.erase(guid);
}

std::shared_ptr<Missing const> MissingOf(std::uint32_t guid)
{
    std::lock_guard<std::mutex> const lock(answersLock);
    auto const found = answers.find(guid);
    return found == answers.end() ? nullptr : found->second;
}

std::vector<GlyphRules::Want> WantsOf(PlayerbotAI* botAI)
{
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot || !TestConstraints::UsesItemsOnItsOwn(botAI->testConstraints))
        return {};
    std::shared_ptr<Missing const> const kept = MissingOf(bot->GetGUID().GetCounter());
    std::shared_ptr<AuctionRules::Table const> const reference = AuctionReference::Current();
    if (!kept || !reference || std::all_of(kept->begin(), kept->end(), [](auto const& group) { return group.empty(); }))
        return {};

    Missing missing = *kept;
    std::array<std::uint32_t, GlyphRules::SLOT_COUNT> inSlots{};
    for (std::uint8_t slot = 0; slot < inSlots.size(); ++slot)
        inSlots[slot] = bot->GetGlyph(slot);
    if (bot->GetActiveSpec() < missing.size())
        GlyphRules::DropFilled(missing[bot->GetActiveSpec()], inSlots);

    WorldTravel::SlotBand const& band =
        sPlayerbotAIConfig.WorldTravel.SlotBands[WorldTravel::LevelBand(bot->GetLevel())];
    WorldTravel::SlotRates const rates = WorldTravel::CurrentRates(
        botAI->GetAiObjectContext()->GetValue<WorldTravel::SlotMeasure>("slot measure")->RefGet(), band);
    return GlyphRules::WantsOf(
        missing, rates.EarnCopperPerMinute, band.BagHorizonHours, [botAI, bot](std::uint32_t item)
        { return bot->GetItemCount(item, true) + BankMail::UnitsOf(botAI->bankMail.mail.units, item); },
        [&reference](std::uint32_t item)
        {
            AuctionRules::ItemReference const* value = reference->Find(item);
            return value ? static_cast<std::uint32_t>(
                               std::min<std::uint64_t>(value->copper, std::numeric_limits<std::uint32_t>::max()))
                         : 0u;
        });
}

bool Makes(Player* bot, std::uint32_t item)
{
    std::shared_ptr<Recipes::RecipeIndex const> const recipes =
        Planner::RecipeIndexReady() ? Planner::CurrentRecipeIndex() : nullptr;
    std::shared_ptr<AuctionRules::Table const> const reference = AuctionReference::Current();
    if (!recipes || !reference)
        return false;
    // Once per recipe index, reference table and map thread, as item use's list of what a recipe makes
    thread_local std::weak_ptr<Recipes::RecipeIndex const> source;
    thread_local std::weak_ptr<AuctionRules::Table const> priced;
    thread_local std::vector<CraftedUses::GlyphMade> made;
    if (source.lock() != recipes || priced.lock() != reference)
    {
        made = CraftedUses::Glyphs(*recipes, reference.get());
        source = recipes;
        priced = reference;
    }
    auto const found =
        std::lower_bound(made.begin(), made.end(), item,
                         [](CraftedUses::GlyphMade const& glyph, std::uint32_t wanted) { return glyph.item < wanted; });
    return found != made.end() && found->item == item && bot->HasSpell(Recipes::CastSpell(found->spell));
}

std::optional<GlyphRules::HeldAnswer> AnswerOf(Player* bot, std::uint32_t item)
{
    std::shared_ptr<Missing const> const missing = MissingOf(bot->GetGUID().GetCounter());
    if (!missing)
        return std::nullopt;
    std::array<std::uint32_t, GlyphRules::SLOT_COUNT> inSlots{};
    for (std::uint8_t slot = 0; slot < inSlots.size(); ++slot)
        inSlots[slot] = bot->GetGlyph(slot);
    return GlyphRules::AnswerFor(item, *missing, bot->GetActiveSpec(), inSlots);
}

bool Keeps(Player* bot, std::uint32_t item)
{
    std::optional<GlyphRules::HeldAnswer> const answer = AnswerOf(bot, item);
    return answer ? answer->use != GlyphRules::HeldFor::Stock : sRandomPlayerbotMgr.IsRandomBot(bot);
}
}  // namespace GlyphReader
