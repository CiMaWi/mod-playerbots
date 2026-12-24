/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "QuestPlaceGate.h"

#include <algorithm>
#include <vector>

#include "ObjectMgr.h"
#include "Player.h"
#include "QuestIndex.h"
#include "RaceMgr.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "ThreadCheck.h"

namespace Planner::PlaceGate
{
namespace
{
constexpr std::uint8_t BOTH_SIDES = 3;

// Whether the spell's own auras put a player into one of the phases, or make the faction serve it
bool Opens(uint32 spellId, uint32 phaseMask, uint32 faction)
{
    SpellInfo const* const info = sSpellMgr->GetSpellInfo(spellId);
    if (!info)
        return false;
    for (SpellEffectInfo const& effect : info->GetEffects())
        if (phaseMask ? effect.ApplyAuraName == SPELL_AURA_PHASE && (static_cast<uint32>(effect.MiscValue) & phaseMask)
                      : effect.ApplyAuraName == SPELL_AURA_FORCE_REACTION &&
                            static_cast<uint32>(effect.MiscValue) == faction && effect.CalcValue() > REP_UNFRIENDLY)
            return true;
    return false;
}

// The same with the auras the spell brings along (spell_linked_spell)
bool RowOpens(uint32 spellId, uint32 phaseMask, uint32 faction)
{
    if (Opens(spellId, phaseMask, faction))
        return true;
    std::vector<int32> const* const linked =
        sSpellMgr->GetSpellLinked(static_cast<int32>(spellId) + static_cast<int32>(SPELL_LINK_AURA));
    return linked && std::any_of(linked->begin(), linked->end(), [phaseMask, faction](int32 spell)
                                 { return spell > 0 && Opens(static_cast<uint32>(spell), phaseMask, faction); });
}

// Whether `test` takes a row of the area or the zone that the core applies by itself and that opens the gate
template <typename Test>
bool AnyRow(uint32 zoneId, uint32 areaId, uint32 phaseMask, uint32 faction, Test const& test)
{
    for (uint32 const at : {areaId, zoneId == areaId ? 0u : zoneId})
    {
        if (!at)
            continue;
        SpellAreaForAreaMapBounds const rows = sSpellMgr->GetSpellAreaForAreaMapBounds(at);
        for (auto row = rows.first; row != rows.second; ++row)
            if (row->second->autocast && RowOpens(row->second->spellId, phaseMask, faction) && test(*row->second))
                return true;
    }
    return false;
}

// The sides a row can open the gate for. A row that asks for another aura says nothing about when it holds
uint8 SidesOpened(uint32 zoneId, uint32 areaId, uint32 phaseMask, uint32 faction)
{
    uint8 sides = 0;
    AnyRow(zoneId, areaId, phaseMask, faction,
           [&sides](SpellArea const& row)
           {
               if (row.auraSpell > 0)
                   return false;
               if (!row.raceMask || (row.raceMask & RaceMgr::GetAllianceRaceMask()))
                   sides |= 1u << TEAM_ALLIANCE;
               if (!row.raceMask || (row.raceMask & RaceMgr::GetHordeRaceMask()))
                   sides |= 1u << TEAM_HORDE;
               return sides == BOTH_SIDES;
           });
    return sides;
}

bool Holds(Player const* bot, QuestPlace const& place, uint32 phaseMask, uint32 faction)
{
    return AnyRow(place.zoneId, place.areaId, phaseMask, faction, [bot, &place](SpellArea const& row)
                  { return row.IsFitToRequirements(bot, place.zoneId, place.areaId); });
}
// The phases the spell's own auras put a player into
uint32 PhasesOf(uint32 spellId)
{
    uint32 phases = 0;
    if (SpellInfo const* const info = sSpellMgr->GetSpellInfo(spellId))
        for (SpellEffectInfo const& effect : info->GetEffects())
            if (effect.ApplyAuraName == SPELL_AURA_PHASE)
                phases |= static_cast<uint32>(effect.MiscValue);
    return phases;
}

// The phases the place's rows put the bot into, 0 for none: it is in the default phase there
uint32 PhasesAt(Player const* bot, QuestPlace const& place)
{
    uint32 phases = 0;
    AnyRow(place.zoneId, place.areaId, PHASEMASK_ANYWHERE, 0,
           [bot, &place, &phases](SpellArea const& row)
           {
               if (!row.IsFitToRequirements(bot, place.zoneId, place.areaId))
                   return false;
               phases |= PhasesOf(row.spellId);
               if (std::vector<int32> const* const linked = sSpellMgr->GetSpellLinked(
                       static_cast<int32>(row.spellId) + static_cast<int32>(SPELL_LINK_AURA)))
                   for (int32 const spell : *linked)
                       if (spell > 0)
                           phases |= PhasesOf(static_cast<uint32>(spell));
               return false;
           });
    return phases;
}

// Whether a place of the default phase is out of the bot's sight: a phase aura takes the default phase away
// (AuraEffect::HandlePhase), so who stands in that phase alone is gone while the area's row holds
bool LeftBehind(Player const* bot, QuestPlace const& place)
{
    uint32 const phases = PhasesAt(bot, place);
    if (!phases || (phases & PHASEMASK_NORMAL))
        return false;
    SpawnData const* const spawn = place.isObject
                                       ? static_cast<SpawnData const*>(sObjectMgr->GetGameObjectData(place.spawn))
                                       : static_cast<SpawnData const*>(sObjectMgr->GetCreatureData(place.spawn));
    return spawn && !(spawn->phaseMask & phases);
}
}  // namespace

void Mark(QuestPlace& place, uint32 phaseMask, uint32 faction)
{
    PLAYERBOT_CHECK_WORLD_THREAD("Planner::PlaceGate::Mark");
    if (place.otherPhase)
    {
        uint8 const sides = SidesOpened(place.zoneId, place.areaId, phaseMask, 0);
        if (!sides)
            return;
        place.otherPhase = false;
        place.gatePhase = phaseMask;
        place.hostileTo |= BOTH_SIDES & ~sides;
    }
    if (!place.hostileTo || !faction)
        return;
    if (uint8 const sides = place.hostileTo & SidesOpened(place.zoneId, place.areaId, 0, faction))
    {
        place.gateFaction = faction;
        place.gateSides = sides;
        place.hostileTo &= ~sides;
    }
}

bool OpenFor(Player const* bot, QuestPlace const& place)
{
    if (place.gatePhase && !Holds(bot, place, place.gatePhase, 0))
        return false;
    if (!place.gatePhase && LeftBehind(bot, place))
        return false;
    return !(place.gateSides & (1u << bot->GetTeamId())) || Holds(bot, place, 0, place.gateFaction);
}

bool GiverOpen(Player const* bot, QuestIndex const& index, QuestRecord const& quest)
{
    uint8 const team = static_cast<uint8>(bot->GetTeamId());
    bool usable = false;
    for (uint32 const at : quest.givers)
        if (at < index.places.size() && EnderUsable(index.places[at], team))
        {
            usable = true;
            if (OpenFor(bot, index.places[at]))
                return true;
        }
    return !usable;
}
}  // namespace Planner::PlaceGate
