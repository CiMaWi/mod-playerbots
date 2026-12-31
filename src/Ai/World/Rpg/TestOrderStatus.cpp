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
#include "Creature.h"
#include "ErrandTypes.h"
#include "GameObject.h"
#include "Log.h"
#include "Map.h"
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
#include "TestConstraintStates.h"
#include "TestOrders.h"
#include "TravelMgr.h"

namespace
{
// `route start` (tests, WT64e): a status started at the order's place with what its own pick would give it. grind,
// camp: the spot; gather: the node's spawn; pvp: the capture point's object entry, or a load's source object for one
// delivery (0: the area of the place's zone); flight: the bot's nearest flight master, which must be the order's (the
// case starts the bot at that master's town), and one of its flights; vendor, trainer, banker, mail, auction,
// guildbank: an errand trip of one stop; approach, approach_object: wander_npc at the creature's or the object's spawn
// (the entry its spawn id): the walk to a stand at it; wander_npc, roam: no place (the status picks around the bot's
// start); fish: a fishing trip at the place, the entry its minutes (0: Fish::TRIP_MINUTES)
constexpr char const* STATUS_WORDS[] = {
    "grind", "camp",    "gather",    "pvp",        "flight", "vendor", "trainer",  "banker",
    "mail",  "auction", "guildbank", "wander_npc", "roam",   "fish",   "approach", "approach_object"};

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
    if (word == "approach" || word == "approach_object")
    {
        // On the bot's map, where its grid is loaded
        ObjectGuid guid;
        if (word == "approach")
        {
            auto const spawns = bot->GetMap()->GetCreatureBySpawnIdStore().equal_range(order.entry);
            if (spawns.first != spawns.second)
                guid = spawns.first->second->GetGUID();
        }
        else
        {
            std::vector<GameObject*> objects;
            bot->GetMap()->GetGameObjectsBySpawnId(order.entry, objects);
            if (!objects.empty())
                guid = objects.front()->GetGUID();
        }
        if (!guid)
        {
            refusal = "the spawn is not on the bot's map";
            return std::nullopt;
        }
        return NewRpgInfo::WanderNpc{.npcOrGo = guid};
    }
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
    WorldTravel::ErrandTask task{.Entry = order.entry};
    if (word == "vendor")
        task.Step = WorldTravel::ErrandStep::Vendor;
    else if (word == "trainer")
    {
        task.Step = WorldTravel::ErrandStep::Trainer;
        task.Kind = WorldTravel::ErrandKind::Train;
    }
    else if (word == "banker")
    {
        // A deposit only
        task.Step = WorldTravel::ErrandStep::BankDeposit;
        task.Kind = WorldTravel::ErrandKind::BankDeposit;
    }
    else if (word == "mail")
    {
        task.Step = WorldTravel::ErrandStep::Mail;
        task.Kind = WorldTravel::ErrandKind::Mail;
    }
    else if (word == "auction")
    {
        task.Step = WorldTravel::ErrandStep::Auction;
        task.Kind = WorldTravel::ErrandKind::Auction;
    }
    else if (word == "guildbank")
    {
        task.Step = WorldTravel::ErrandStep::GuildBank;
        task.Kind = WorldTravel::ErrandKind::GuildBank;
    }
    else
    {
        refusal = "unknown status";
        return std::nullopt;
    }
    stop.tasks.push_back(task);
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
        run.post = run.crafted = false;
        run.held.clear();
        run.vendor.clear();
        run.part = {};
        run.kept = {};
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
