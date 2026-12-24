/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <limits>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

#include "NewRpgOutdoorPvP.h"
#include "ObjectiveBoard.h"
#include "ObjectiveCatalog.h"
#include "ObjectiveCrowd.h"
#include "ObjectiveMemory.h"
#include "ObjectiveQuests.h"
#include "ObjectiveTokens.h"
#include "ObjectiveWishRules.h"
#include "PlannerInternal.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Timer.h"
#include "UpkeepNeedRules.h"
#include "WorldPvpConfig.h"

namespace Planner
{
std::vector<Goals::ObjectiveCandidate> ObjectivesOf(PlayerbotAI* botAI, Player* bot)
{
    std::vector<Goals::ObjectiveCandidate> candidates;
    if (!sPlayerbotAIConfig.WorldPvp.Enable || !botAI->IsPersistentBot())
        return candidates;
    uint8 const side = bot->GetTeamId() == TEAM_HORDE ? Objectives::SIDE_HORDE : Objectives::SIDE_ALLIANCE;
    // The clock is read at each question: ObjectiveBoard::See stamps its sighting within the loop
    auto const minutesAgo = [](uint32 since) -> std::optional<float>
    {
        if (!since)
            return std::nullopt;
        return static_cast<float>(GetMSTimeDiffToNow(since)) / (MINUTE * IN_MILLISECONDS);
    };
    bool const grouped = NewRpgOutdoorPvpAction::WithUnflaggedPerson(bot);
    auto const* const visit = std::get_if<NewRpgInfo::OutdoorPvP>(&botAI->rpgInfo.data);
    for (Objectives::AreaRow const& row : Objectives::AREAS)
    {
        if (row.map != bot->GetMapId())
            continue;
        Goals::ObjectiveCandidate candidate;
        candidate.area = row.area;
        candidate.place = {row.map, row.depots[side].x, row.depots[side].y, row.depots[side].z};
        float nearest = std::numeric_limits<float>::max();
        for (Objectives::Point const& point : row.points)
            if (float const yards = bot->GetExactDist2d(point.x, point.y); yards < nearest)
            {
                nearest = yards;
                candidate.place = {row.map, point.FootX(), point.FootY(), point.FootZ()};
            }
        candidate.walkMinutes = std::numeric_limits<float>::quiet_NaN();
        candidate.crowding = Objectives::Crowding(row, side, visit && visit->area == row.area);
        Objectives::WishFacts& facts = candidate.facts;
        facts.usable = ObjectiveCatalog::Usable(row.area);
        facts.open = ContentLocks::Open(row.map, row.zone);
        facts.fit = bot->IsAlive() && !bot->HasAura(Upkeep::SPELL_RESURRECTION_SICKNESS);
        facts.grouped = grouped;
        facts.known = ObjectiveBoard::See(botAI, row.area);
        Objectives::AreaMemory const& memory = botAI->objectiveMemory.Of(row.area);
        facts.knownMinutesAgo = static_cast<uint32>(minutesAgo(memory.seenMs).value_or(0.0f));
        facts.leftMinutesAgo = minutesAgo(memory.leftMs);
        facts.failedMinutesAgo = minutesAgo(memory.failedMs);
        facts.askedMinutesAgo = minutesAgo(memory.askedMs);
        facts.side = side;
        ObjectiveQuests::Errand const errand =
            ObjectiveQuests::Of(botAI, row, Objectives::Fresh(facts) ? facts.known : std::nullopt);
        facts.questWorth = errand.worth;
        if (facts.usable && bot->GetLevel() >= row.minLevel)
            facts.currencyMinutes = ObjectiveTokens::MinutesOf(botAI, row, errand.quests);
        if (Objectives::NeedsParty(row, facts))
            candidate.place = {row.map, row.camps[side].x, row.camps[side].y, row.camps[side].z};
        if (errand.giver)  // a quest not taken yet: the visit's first way
            candidate.place = {errand.giver->mapId, errand.giver->x, errand.giver->y, errand.giver->z};
        candidates.push_back(std::move(candidate));
    }
    return candidates;
}
}  // namespace Planner
