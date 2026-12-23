/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "SearchTacticStrategy.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <string>
#include <vector>

#include "AoeValues.h"
#include "AreaRules.h"
#include "BotTactics.h"
#include "CellImpl.h"
#include "CombatManager.h"
#include "CombatTarget.h"
#include "Event.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "HiddenMemory.h"
#include "Map.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "SpellHistory.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include "TotemsShamanStrategy.h"

// The hidden enemy is never looked up here, and a unit is read only after HiddenMemory::Perceives said yes
// (tests/hidden-search-selftest.cpp searches this file for both)
namespace
{
constexpr float STEP_UP_YARDS = 5.0f;  // a spot's ground may lie so far above or below the last seen place
constexpr float RANGE_SPARE_YARDS = 0.5f;
constexpr float TOTEM_KEEP_YARDS = 30.0f;

// The rank that costs least; of equal ones the highest
SpellInfo const* CheapestRank(Player* bot, std::uint32_t highest)
{
    SpellInfo const* best = nullptr;
    std::int32_t bestCost = 0;
    for (std::uint32_t id = sSpellMgr->GetFirstSpellInChain(highest); id; id = sSpellMgr->GetNextSpellInChain(id))
    {
        SpellInfo const* const info = sSpellMgr->GetSpellInfo(id);
        if (!info || !bot->HasActiveSpell(id))
            continue;
        std::int32_t const cost = info->CalcPowerCost(bot, info->GetSchoolMask());
        if (best && cost > bestCost)
            continue;
        best = info;
        bestCost = cost;
    }
    return best;
}

// The spell as the rule reads it; false when the bot cannot press it now
bool AreaOf(Player* bot, SpellInfo const* info, HiddenSearch::Reveal const& reveal, HiddenSearch::Area& area)
{
    SpellHistory const* const history = bot->GetSpellHistory();
    if (info->CalcCastTime(bot) || history->HasCooldown(info->Id) || history->HasGlobalCooldown(info) ||
        (info->IsChanneled() && bot->isMoving()))
        return false;
    if (info->PowerType == POWER_MANA)
    {
        float const left = static_cast<float>(bot->GetPower(POWER_MANA)) -
                           static_cast<float>(info->CalcPowerCost(bot, info->GetSchoolMask()));
        if (left * 100.0f < HiddenSearch::MANA_LEFT_PCT * static_cast<float>(bot->GetMaxPower(POWER_MANA)))
            return false;
    }
    AreaRules::Shape const shape = AreaShapeOf(bot, info);
    if (shape.kind != AreaRules::ShapeKind::Circle)
        return false;
    area.spell = info->Id;
    area.radius = shape.radius;
    area.self = !(info->Targets & TARGET_FLAG_DEST_LOCATION);
    area.range = area.self ? 0.0f : info->GetMaxRange(false, bot) - RANGE_SPARE_YARDS;
    area.harms = reveal.by != HiddenSearch::By::Light;
    area.ticks = reveal.by == HiddenSearch::By::Tick;
    area.lasts = area.ticks && !info->IsChanneled();
    area.hitMs = reveal.hitMs;
    if (area.ticks)
        for (SpellEffectInfo const& effect : info->GetEffects())
            if (effect.Amplitude > 0 && (!area.hitMs || effect.Amplitude < static_cast<std::int32_t>(area.hitMs)))
                area.hitMs = static_cast<std::uint32_t>(effect.Amplitude);
    // Round the bot a missile flies to each it hits; at a spot the rule counts the way
    if (!area.self)
        area.speed = area.ticks ? 0.0f : info->Speed;
    else if (info->Speed > 0.0f)
        area.hitMs += static_cast<std::uint32_t>(area.radius / info->Speed * 1000.0f);
    return true;
}

// A shaman's one fire area would take the place of its Fire Elemental Totem, as SetTotemTrigger's exception
bool FireElementalStands(Player* bot)
{
    if (bot->getClass() != CLASS_SHAMAN)
        return false;
    Creature* const totem = bot->GetMap()->GetCreature(bot->m_SummonSlot[SUMMON_SLOT_TOTEM_FIRE]);
    return totem && totem->GetDistance(bot) <= TOTEM_KEEP_YARDS &&
           std::ranges::find(FIRE_ELEMENTAL_TOTEM, totem->GetUInt32Value(UNIT_CREATED_BY_SPELL)) !=
               std::end(FIRE_ELEMENTAL_TOTEM);
}

// The area would break its control, or begin a fight with it: an attackable unit that nobody of the bot's side fights
bool KeepClear(PlayerbotAI* botAI, Player* bot, std::span<Player* const> side, Unit* unit)
{
    if (!HiddenMemory::Perceives(bot, unit))
        return false;
    if (unit == bot || unit->IsTotem() || !bot->IsValidAttackTarget(unit))
        return false;
    if (CombatTarget::BreakableControl(botAI, unit))
        return true;
    if (unit->IsCritter())
        return false;
    // Every player of the other side of a match is in the fight
    if (bot->InBattleground() && unit->IsControlledByPlayer())
        return false;
    if (bot->duel && bot->duel->Opponent == unit)
        return false;
    return std::none_of(side.begin(), side.end(), [unit](Player* mate) { return mate->IsInCombatWith(unit); });
}

std::vector<HiddenSearch::Clear> ClearsNear(PlayerbotAI* botAI, Player* bot, std::span<HiddenSearch::Area const> areas)
{
    std::vector<HiddenSearch::Clear> clears;
    float yards = 0.0f;
    for (HiddenSearch::Area const& area : areas)
        if (area.harms)
            yards = std::max(yards, area.range + area.radius + HiddenSearch::ClearOf(area));
    if (yards <= 0.0f)
        return clears;
    std::vector<Unit*> units;
    Acore::AnyUnitInObjectRangeCheck check(bot, yards);
    Acore::UnitListSearcher<Acore::AnyUnitInObjectRangeCheck> searcher(bot, units, check);
    Cell::VisitObjects(bot, searcher, yards);
    std::vector<Player*> side = ReachRule::MembersInReach(bot);
    side.push_back(bot);
    for (Unit* const unit : units)
        if (KeepClear(botAI, bot, side, unit))
            clears.push_back({unit->GetPositionX(), unit->GetPositionY(), unit->GetCombatReach()});
    return clears;
}

// The ground at a spot near the height of the last seen place; false without one, or with a wall before it
bool GroundAt(Player* bot, float x, float y, float nearZ, float& z)
{
    z = bot->GetMap()->GetHeight(bot->GetPhaseMask(), x, y, nearZ + 2.0f, true, 2.0f * STEP_UP_YARDS);
    return z > INVALID_HEIGHT && std::fabs(z - nearZ) <= STEP_UP_YARDS && bot->IsWithinLOS(x, y, z);
}
}  // namespace

void TacticSearchStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    triggers.push_back(new TriggerNode("search hidden", {NextAction("search hidden", ACTION_HIGH)}));
}

bool SearchHiddenTrigger::IsActive() { return HiddenMemory::SearchDue(botAI); }

// Not out of the bot's own hiding, nor over a channel: a cast at a spot would end an Evocation
bool SearchHiddenAction::isUseful()
{
    return HiddenMemory::SearchDue(botAI) && !botAI->IsInVehicle() && !bot->HasStealthAura() &&
           !bot->HasInvisibilityAura() && !bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
}

bool SearchHiddenAction::Execute(Event /*event*/)
{
    HiddenRules::Memory const* const memory = HiddenMemory::Read(botAI);
    HiddenRules::Record const* const record = memory ? HiddenRules::Latest(*memory) : nullptr;
    if (!record)
        return false;
    PerfMonitorScope const scope(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "Hidden::Search")
                                                          : nullptr);
    std::array<HiddenSearch::Area, HiddenSearch::AREAS_MAX> areas;
    std::size_t count = 0;
    bool knows = false;
    bool const elemental = FireElementalStands(bot);
    for (HiddenSearch::Reveal const& reveal : HiddenSearch::REVEALS)
    {
        std::uint32_t const id = reveal.playerClass == bot->getClass() && count < areas.size()
                                     ? AI_VALUE2(uint32, "spell id", std::string(reveal.spell))
                                     : 0;
        SpellInfo const* const info = id ? CheapestRank(bot, id) : nullptr;
        // One that its form, its totem or the enemy's hiding rules out is none
        if (!info || elemental || info->CheckShapeshift(bot->GetShapeshiftForm()) != SPELL_CAST_OK ||
            !HiddenSearch::Works(*record, reveal.by == HiddenSearch::By::Tick, getMSTime()))
            continue;
        knows = true;
        HiddenSearch::Area area;
        if (AreaOf(bot, info, reveal, area))
            areas[count++] = area;
    }
    std::span<HiddenSearch::Area const> ready{areas.data(), count};
    HiddenSearch::Facts facts;
    facts.bot = {bot->GetPositionX(), bot->GetPositionY()};
    facts.busy = HiddenMemory::Shown(botAI, AI_VALUE(Unit*, "current target"));
    facts.areas = ready;
    std::vector<HiddenSearch::Clear> clears;
    if (HiddenSearch::Wanted(*record, facts, getMSTime()))
        clears = ClearsNear(botAI, bot, ready);
    facts.clear = clears;
    float const nearZ = record->last.z;
    auto const reach = [&](HiddenSearch::Area const&, float x, float y)
    {
        float z = 0.0f;
        return GroundAt(bot, x, y, nearZ, z);
    };
    HiddenSearch::Order order =
        HiddenSearch::Choose(*record, HiddenMemory::SearchSkill(botAI), facts, getMSTime(), reach);
    if (!knows)
        order.answer = HiddenSearch::Answer::Over;
    // One the bot cannot pay for, or the game refuses, leaves the choice to the others
    while (order.answer == HiddenSearch::Answer::Cast)
    {
        HiddenSearch::Area const area = areas[order.area];
        float z = 0.0f;
        bool const pressed = area.self ? botAI->CanCastSpell(area.spell, bot) && botAI->CastSpell(area.spell, bot)
                                       : GroundAt(bot, order.x, order.y, nearZ, z) &&
                                             botAI->CanCastSpell(area.spell, order.x, order.y, z) &&
                                             botAI->CastSpell(area.spell, order.x, order.y, z);
        if (pressed)
        {
            HiddenMemory::NoteSearch(botAI, order, area, sSpellMgr->GetSpellInfo(area.spell)->IsChanneled());
            botAI->GetTactics().NoteTacticUse(TacticId::Search);
            return true;
        }
        std::copy(areas.begin() + order.area + 1, areas.begin() + count, areas.begin() + order.area);
        facts.areas = ready = {areas.data(), --count};
        order = HiddenSearch::Choose(*record, HiddenMemory::SearchSkill(botAI), facts, getMSTime(), reach);
        if (order.answer == HiddenSearch::Answer::Over)
            order.answer = HiddenSearch::Answer::Wait;
    }
    HiddenMemory::NoteNoSearch(botAI, order.answer);
    return false;
}
