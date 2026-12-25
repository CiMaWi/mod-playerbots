/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "TestOrderStatus.h"

#include <algorithm>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "BankMailState.h"
#include "BotTravel.h"
#include "Log.h"
#include "MapMgr.h"
#include "NewRpgInfo.h"
#include "NewRpgStatusEnd.h"
#include "ObjectMgr.h"
#include "ObjectiveTable.h"
#include "PlannerIndexViews.h"
#include "PlannerIndexes.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "QuestDef.h"
#include "QuestPlaceRules.h"
#include "TestConstraintStates.h"
#include "TestOrders.h"
#include "TravelMgr.h"

namespace
{
// `route start` (tests, WT64e): a status started at the order's place with what its own pick would give it. grind,
// camp: the spot; quest: the quest in the bot's log, its first open objective at the place; gather: the node's spawn;
// pvp: the capture point's object entry, or a load's source object for one delivery (0: the area of the place's zone);
// flight: the bot's nearest flight master, which must be the order's (the case starts the bot at that master's town),
// and one of its flights; vendor, trainer, banker, mail, auction, guildbank: an errand trip of one stop; wander_npc,
// roam: no place (the status picks around the bot's start); fish: a fishing trip at the place, the entry its minutes
// (0: Fish::TRIP_MINUTES)
constexpr char const* STATUS_WORDS[] = {"grind",   "camp",      "quest",      "gather", "pvp",
                                        "flight",  "vendor",    "trainer",    "banker", "mail",
                                        "auction", "guildbank", "wander_npc", "roam",   "fish"};

int32 FirstOpenObjective(Player* bot, Quest const* quest)
{
    QuestStatusData const& status = bot->getQuestStatusMap().at(quest->GetQuestId());
    for (int32 i = 0; i < QUEST_OBJECTIVES_COUNT; ++i)
        if (status.CreatureOrGOCount[i] < quest->RequiredNpcOrGoCount[i])
            return i;
    for (int32 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
        if (status.ItemCount[i] < quest->RequiredItemCount[i])
            return QUEST_OBJECTIVES_COUNT + i;
    return 0;
}

// The quest-log slot of the open objective whose place lies nearest the order's place (WT64b: the destination's
// objective, where the first open one sent the status to a place it then replaced); the first open one where the
// quest index knows no place for the quest
int32 ObjectiveAt(Player* bot, Quest const* quest, WorldPosition const& dest)
{
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    Planner::QuestRecord const* const record = index ? index->Find(quest->GetQuestId()) : nullptr;
    if (!record || bot->GetQuestStatus(quest->GetQuestId()) != QUEST_STATUS_INCOMPLETE)
        return FirstOpenObjective(bot, quest);
    QuestStatusData const& progress = bot->getQuestStatusMap().at(quest->GetQuestId());
    auto const open = [quest, &progress](int32 slot)
    {
        if (slot >= 0 && slot < QUEST_OBJECTIVES_COUNT)
            return quest->RequiredNpcOrGo[slot] != 0 &&
                   progress.CreatureOrGOCount[slot] < quest->RequiredNpcOrGoCount[slot];
        int32 const item = slot - QUEST_OBJECTIVES_COUNT;
        return item >= 0 && item < QUEST_ITEM_OBJECTIVES_COUNT && quest->RequiredItemId[item] != 0 &&
               progress.ItemCount[item] < quest->RequiredItemCount[item];
    };
    auto const hasSkill = [bot](uint16 skill, uint16 rank) { return bot->GetSkillValue(skill) >= rank; };
    // Nearest first from the order's place
    for (Planner::QuestPlaces::Place const& place : Planner::QuestPlaces::OpenPlaces(
             *record, dest.GetMapId(), dest.GetPositionX(), dest.GetPositionY(), static_cast<uint8>(bot->GetTeamId()),
             open, hasSkill, Planner::QuestPlaces::Skip{}))
        return record->objectives[place.objective].poiIndex;
    return FirstOpenObjective(bot, quest);
}

std::optional<NewRpgInfo::RpgData> OrderedStatus(Player* bot, TravelOrder const& order, char const*& refusal)
{
    std::string const& word = order.status;
    if (word == "grind")
        return NewRpgInfo::GoGrind{order.dest};
    if (word == "camp")
        return NewRpgInfo::GoCamp{order.dest};
    if (word == "roam")
        return NewRpgInfo::WanderRandom{};
    if (word == "wander_npc")
        return NewRpgInfo::WanderNpc{};
    if (word == "gather")
        return NewRpgInfo::DoGather{.nodeSpawnId = order.entry, .nodePos = order.dest};
    if (word == "pvp")
    {
        // The area of the capture point (its game object's entry), or of the place's zone without one
        for (Objectives::AreaRow const& row : Objectives::AREAS)
            for (std::size_t at = 0; at < row.points.size(); ++at)
                if (order.entry && row.points[at].entry == order.entry)
                    return NewRpgInfo::OutdoorPvP{.area = row.area, .point = static_cast<uint8>(at), .single = true};
        for (Objectives::AreaRow const& row : Objectives::AREAS)
            if (order.entry && row.load.source == order.entry)
                return NewRpgInfo::OutdoorPvP{.area = row.area, .single = true};
        Objectives::AreaRow const* const row =
            order.entry ? nullptr : Objectives::RowOfZone(sMapMgr->GetZoneId(PHASEMASK_NORMAL, order.dest));
        if (!row)
        {
            refusal = order.entry ? "no such capture point" : "no objective in the zone";
            return std::nullopt;
        }
        return NewRpgInfo::OutdoorPvP{.area = row->area, .quests = true};
    }
    if (word == "fish")
        return NewRpgInfo::DoFish{.shore = order.dest, .planMs = order.entry * MINUTE * IN_MILLISECONDS};
    if (word == "quest")
    {
        Quest const* quest = sObjectMgr->GetQuestTemplate(order.entry);
        QuestStatus const questStatus = bot->GetQuestStatus(order.entry);
        if (!quest || (questStatus != QUEST_STATUS_INCOMPLETE && questStatus != QUEST_STATUS_COMPLETE))
        {
            refusal = "the quest is not in the log";
            return std::nullopt;
        }
        return NewRpgInfo::DoQuest{.quest = quest,
                                   .questId = order.entry,
                                   .objectiveIdx = ObjectiveAt(bot, quest, order.dest),
                                   .pos = order.dest};
    }
    if (word == "flight")
    {
        auto const* info = sTravelMgr.GetNearestFlightMasterInfo(bot);
        std::vector<std::vector<uint32>> paths = sTravelMgr.GetOptimalFlightDestinations(bot);
        if (!info || info->templateEntry != order.entry || paths.empty())
        {
            refusal = !info || info->templateEntry != order.entry ? "the nearest flight master is another"
                                                                  : "no flight from the nearest flight master";
            return std::nullopt;
        }
        std::vector<uint32> path = std::move(paths[urand(0, paths.size() - 1)]);
        return NewRpgInfo::TravelFlight{info->templateEntry, info->pos, std::move(path)};
    }
    NewRpgInfo::ErrandStop stop;
    stop.pos = order.dest;
    if (word == "vendor")
        stop.vendorEntry = order.entry;
    else if (word == "trainer")
        stop.trainerEntry = order.entry;
    else if (word == "banker")
        stop.bankAfter = true;  // a deposit only: no vendor part
    else if (word == "mail")
        stop.mail = true;
    else if (word == "auction")
        stop.auction = true;
    else if (word == "guildbank")
        stop.guildBank = true;
    else
    {
        refusal = "unknown status";
        return std::nullopt;
    }
    std::vector<NewRpgInfo::ErrandStop> stops;
    stops.push_back(std::move(stop));
    return RpgStatus::ErrandTrip(std::move(stops), bot->GetMoney());
}
}  // namespace

bool TravelOrders::StartStatus(PlayerbotAI* botAI, Player* bot, TravelOrder const& order)
{
    char const* refusal = "";
    std::optional<NewRpgInfo::RpgData> next = OrderedStatus(bot, order, refusal);
    if (!next)
    {
        LOG_INFO("playerbots", "[Route] {} status {} at {} (entry {}) refused: {}", bot->GetName(), order.status,
                 order.place, order.entry, refusal);
        return false;
    }
    LOG_INFO("playerbots", "[Route] {} status {} at {} ({}, {:.0f}, {:.0f}, {:.0f}) entry {} ordered", bot->GetName(),
             order.status, order.place, order.dest.GetMapId(), order.dest.GetPositionX(), order.dest.GetPositionY(),
             order.dest.GetPositionZ(), order.entry);
    botAI->GetTravel().CancelLootInteraction("order");
    // Economy EC15b: an ordered errand trip plans no town run (only a planned trip's NoteTownRun sets one), so the run
    // state of an earlier trip must not buy, craft or post at its stop
    if (std::holds_alternative<NewRpgInfo::Errands>(*next))
    {
        BankMail::TownRun& run = botAI->bankMail.townRun;
        botAI->bankMail.saleRun = {};
        run.recipe = run.casts = 0;
        run.post = run.crafted = run.postDue = run.began = run.greenDue = false;
        run.held.clear();
        run.vendor.clear();
        run.part = {};
        run.herb = {};
    }
    // walkflush: the moves before the order are written ahead of its Status row, so the walk's rows are its own
    TravelOrders::FlushWalk(botAI);
    RpgStatus::Start(botAI, std::move(*next), "order", StatusEnd::Outcome::Ordered);
    return true;
}

bool TravelOrders::KnownStatus(std::string const& word)
{
    return std::find(std::begin(STATUS_WORDS), std::end(STATUS_WORDS), word) != std::end(STATUS_WORDS);
}

std::string TravelOrders::StatusWords()
{
    std::string words;
    for (char const* word : STATUS_WORDS)
        words += (words.empty() ? "" : "|") + std::string(word);
    return words;
}
