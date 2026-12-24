/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <memory>
#include <optional>
#include <vector>

#include "CellImpl.h"
#include "CraftRules.h"
#include "CraftVisit.h"
#include "GameObject.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "PlannerIndexViews.h"
#include "PlannerIndexes.h"
#include "Player.h"
#include "SpellHistory.h"
#include "SpellInfo.h"
#include "SpellMgr.h"

// Where a craft finds its station: the bot's own fire, a fire that burns beside it, the nearest spawned one
namespace BankMail
{
CraftRules::OwnFire OwnFireOf(Player* bot, uint32 focus)
{
    using CraftRules::OwnFire;
    uint32 const spell = CraftRules::OwnStationSpell(focus);
    SpellInfo const* info = spell && bot->HasSpell(spell) ? sSpellMgr->GetSpellInfo(spell) : nullptr;
    if (!info)
        return OwnFire::None;
    // The cast's own item tests (Spell::CheckItems): the reagents unless the bot casts without them, then the tools
    // (Basic Campfire: Simple Wood and Flint and Tinder, WR15 run 4: no tool, LastPrepareResult -1)
    if (!bot->CanNoReagentCast(info))
        for (uint32 i = 0; i < MAX_SPELL_REAGENTS; ++i)
            if (info->Reagent[i] > 0 &&
                !bot->HasItemCount(static_cast<uint32>(info->Reagent[i]), info->ReagentCount[i]))
                return OwnFire::None;
    for (uint32 const tool : info->Totem)
        if (tool && !bot->HasItemCount(tool))
            return OwnFire::None;
    for (uint32 const category : info->TotemCategory)
        if (category && !bot->HasItemTotemCategory(category))
            return OwnFire::None;
    return bot->GetSpellHistory()->HasCooldown(info) ? OwnFire::Cooling : OwnFire::Ready;
}

bool FireBurnsNear(Player* bot, uint32 focus)
{
    // The core's own check (Spell::CheckCast), so a fire found here serves the cast
    GameObject* fire = nullptr;
    Acore::GameObjectFocusCheck check(bot, focus);
    Acore::GameObjectSearcher<Acore::GameObjectFocusCheck> searcher(bot, fire, check);
    Cell::VisitObjects(bot, searcher, STATION_SEARCH_YARDS);
    return fire != nullptr;
}

std::optional<StationSpot> FindStationSpot(Player* bot, uint32 focus, char const*& refusal)
{
    refusal = nullptr;
    std::shared_ptr<Planner::PlannerIndexes const> const indexes =
        Planner::IndexesReady() ? Planner::Indexes() : nullptr;
    if (!bot || !indexes)
    {
        refusal = "the planner's indexes are not ready";
        return std::nullopt;
    }
    std::vector<Planner::Nearby> const nearest = indexes->StationNearest(focus, bot->GetMapId(), bot->GetPositionX(),
                                                                         bot->GetPositionY(), bot->GetPositionZ(), 1);
    if (nearest.empty())
    {
        refusal = "no_spot (no station of the focus on the map)";
        return std::nullopt;
    }
    Planner::Service const& service = indexes->services[nearest.front().index];
    return StationSpot{service.mapId, service.x, service.y, service.z, service.entry, nearest.front().distance};
}
}  // namespace BankMail
