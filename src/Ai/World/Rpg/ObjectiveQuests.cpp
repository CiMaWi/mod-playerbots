/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */
#include "ObjectiveQuests.h"

#include <limits>
#include <memory>
#include <variant>
#include <vector>

#include "NewRpgHelpers.h"
#include "NewRpgInfo.h"
#include "ObjectMgr.h"
#include "ObjectiveCatalog.h"
#include "ObjectiveRunRules.h"
#include "PlannerIndexViews.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "QuestDef.h"
#include "QuestLogRules.h"
#include "QuestTakeRules.h"
#include "TestConstraints.h"

namespace
{
// The points an open quest lacks
uint8 Lacks(Player* bot, Quest const* quest, Objectives::AreaRow const& row)
{
    uint8 points = 0;
    bool ofPoints = false;
    for (std::size_t at = 0; at < row.points.size(); ++at)
        for (uint8 slot = 0; row.points[at].credit && slot < QUEST_OBJECTIVES_COUNT; ++slot)
        {
            int32 const credit = static_cast<int32>(row.points[at].credit);
            if (quest->RequiredNpcOrGo[slot] != credit)
                continue;
            ofPoints = true;
            if (bot->GetReqKillOrCastCurrentCount(quest->GetQuestId(), credit) < quest->RequiredNpcOrGoCount[slot])
                points |= static_cast<uint8>(1u << at);
        }
    return ofPoints ? points : Objectives::ALL_WANTED;
}
}  // namespace

namespace ObjectiveQuests
{
Errand Of(PlayerbotAI* botAI, Objectives::AreaRow const& row, std::optional<Objectives::AreaState> const& known)
{
    Errand errand;
    Player* const bot = botAI->GetBot();
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    if (!index || bot->GetLevel() < row.minLevel || !TestConstraints::QuestChoicesAllowed(botAI->testConstraints) ||
        !ObjectiveCatalog::Usable(row.area))
        return errand;
    uint8 const side = static_cast<uint8>(bot->GetTeamId());
    Objectives::AreaState const state = known.value_or(Objectives::AreaState());
    std::shared_ptr<Planner::QuestLog::Record const> record;
    std::optional<NewRpgHelpers::LogAccept> accept;
    float nearest = std::numeric_limits<float>::max();
    for (Objectives::ObjectiveQuest const& entry : row.quests)
    {
        Quest const* const quest =
            entry.side == side && entry.earned ? sObjectMgr->GetQuestTemplate(entry.id) : nullptr;
        Planner::QuestRecord const* const facts = quest ? index->Find(entry.id) : nullptr;
        if (!facts)
            continue;
        QuestStatus const status = bot->GetQuestStatus(entry.id);
        bool const held = status == QUEST_STATUS_INCOMPLETE;
        if (!held && status != QUEST_STATUS_NONE && status != QUEST_STATUS_REWARDED)
            continue;
        // A quest too high to be handed in, or grey, is no reason to go (Take::Own's colours). None teaches a craft, so
        // none is a skill path's quest (0, WPC45a)
        Planner::Take::Colour const colour = Planner::Take::ColourOf(*facts, bot->GetLevel(), 0);
        if (colour == Planner::Take::Colour::Red || colour == Planner::Take::Colour::Grey ||
            !Objectives::WantedLeft(row, state, side, held ? Lacks(bot, quest, row) : Objectives::ALL_WANTED, 0))
            continue;
        if (!held)
        {
            if (!record)
                record = NewRpgHelpers::OrderRecord(botAI, bot);
            if (!accept)
                accept.emplace(bot, Objectives::QuestIds());
            // The core's own answer covers the quests it was rewarded for and the day's one (LogAccept asks it)
            Planner::Take::Facts const may{.race = bot->getRace(),
                                           .level = bot->GetLevel(),
                                           .rewarded = {},
                                           .inLog = {},
                                           .givenUp = record->givenUp,
                                           .takeable = {},
                                           .objectiveQuests = Objectives::QuestIds()};
            if (Planner::Take::Own(*facts, may) || !accept->Allows(quest) || !bot->CanAddQuest(quest, false))
                continue;
            bool given = false;
            for (std::uint32_t const at : facts->givers)
            {
                Planner::QuestPlace const* const place = at < index->places.size() ? &index->places[at] : nullptr;
                if (!place || place->mapId != row.map || !Planner::EnderUsable(*place, side))
                    continue;
                given = true;
                float const yards = bot->GetExactDist2d(place->x, place->y);
                if (yards >= nearest)
                    continue;
                nearest = yards;
                errand.giver = *place;
            }
            if (!given)
                continue;
        }
        errand.quests.push_back(entry.id);
        errand.worth += Planner::Take::Worth(index.get(), *facts, bot->GetLevel(), 0, bot->getRace(), bot->getClass(),
                                             0, [](std::uint32_t) { return 0.0f; });
    }
    return errand;
}

std::uint8_t Wanted(Player* bot, Objectives::AreaRow const& row)
{
    uint8 wanted = 0;
    for (Objectives::ObjectiveQuest const& entry : row.quests)
        if (entry.earned && bot->GetQuestStatus(entry.id) == QUEST_STATUS_INCOMPLETE)
            if (Quest const* const quest = sObjectMgr->GetQuestTemplate(entry.id))
                wanted |= Lacks(bot, quest, row);
    return wanted;
}

std::span<std::uint32_t const> OfVisit(PlayerbotAI* botAI)
{
    auto const* const visit = botAI ? std::get_if<NewRpgInfo::OutdoorPvP>(&botAI->rpgInfo.data) : nullptr;
    return visit && visit->quests ? std::span<std::uint32_t const>(Objectives::QuestIds())
                                  : std::span<std::uint32_t const>();
}
}  // namespace ObjectiveQuests
