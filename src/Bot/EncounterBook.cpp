/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "EncounterBook.h"

#include <algorithm>
#include <optional>
#include <set>
#include <string>

#include "Chat.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "EncounterBookConfig.h"
#include "GameTime.h"
#include "Group.h"
#include "Log.h"
#include "Map.h"
#include "ObjectMgr.h"
#include "PlannerIndexes.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotsDatabase.h"
#include "StringConvert.h"
#include "StringFormat.h"
#include "Timer.h"
#include "WorldLog.h"
#include "WorldSession.h"

using namespace EncounterBookRules;

namespace
{
// The published view: swapped whole at every change, readers keep theirs
Planner::SharedSlot<EncounterBook::View> viewSlot;

// A command's encounter id; an answer when it is none
std::optional<uint32> ReadEncounter(ChatHandler* handler, char const* args)
{
    std::optional<uint32> const encounter = Acore::StringTo<uint32>(args ? args : "");
    if (!encounter || !sDungeonEncounterStore.LookupEntry(*encounter))
    {
        handler->PSendSysMessage("No encounter '{}': give an id of DungeonEncounter.dbc", args ? args : "");
        return std::nullopt;
    }
    return encounter;
}
}  // namespace

void EncounterBook::Load()
{
    uint32 const start = getMSTime();
    std::set<uint32> maps;
    for (DungeonEncounterEntry const* entry : sDungeonEncounterStore)
        maps.insert(entry->mapId);

    std::lock_guard<std::mutex> guard(_lock);
    for (uint32 const map : maps)
        for (uint8 difficulty = 0; difficulty < MAX_DIFFICULTY; ++difficulty)
            if (DungeonEncounterList const* encounters =
                    sObjectMgr->GetDungeonEncounterList(map, Difficulty(difficulty)))
                for (DungeonEncounter const* encounter : *encounters)
                    _book.Add(encounter->dbcEntry->id, difficulty,
                              {map, static_cast<uint32>(encounter->creditType), encounter->creditEntry});

    if (QueryResult result = PlayerbotsDatabase.Query(
            "SELECT encounter, time FROM playerbots_encounter_clears ORDER BY time, encounter"))
        do
        {
            Field* fields = result->Fetch();
            uint32 const encounter = fields[0].Get<uint32>();
            if (_book.Exists(encounter))
                _book.Learn(encounter, fields[1].Get<uint32>());
            else
                LOG_WARN("playerbots", "Table playerbots_encounter_clears: encounter {} does not exist", encounter);
        } while (result->NextRow());

    _knowledge = KnowledgeOf(EncounterBookConfigStorage().Knowledge).value_or(Knowledge::Cleared);
    Publish();
    LOG_INFO("server.loading", ">> Loaded {} opened encounters in {} ms", _book.Clears().size(),
             GetMSTimeDiffToNow(start));
}

void EncounterBook::LoadConfig()
{
    std::lock_guard<std::mutex> guard(_lock);
    _knowledge = KnowledgeOf(EncounterBookConfigStorage().Knowledge).value_or(Knowledge::Cleared);
    Publish();
}

std::shared_ptr<EncounterBook::View const> EncounterBook::Current() const { return viewSlot.Current(); }

void EncounterBook::Publish()
{
    auto view = std::make_shared<View>();
    view->All = _knowledge == Knowledge::All;
    view->Opened = _book.Opened();
    view->OpenedInstances = _book.OpenedInstances();
    viewSlot.Publish(std::move(view));
}

bool EncounterBook::Learn(uint32 encounter)
{
    std::lock_guard<std::mutex> guard(_lock);
    std::optional<Clear> const clear = _book.Learn(encounter, static_cast<uint32>(GameTime::GetGameTime().count()));
    if (!clear)
        return false;

    PlayerbotsDatabase.Execute(
        Acore::StringFormat("REPLACE INTO playerbots_encounter_clears (encounter, map, time) VALUES ({}, {}, {})",
                            clear->Encounter, clear->Map, clear->Time));
    Publish();
    return true;
}

void EncounterBook::OnCredit(Map* map, std::vector<uint32> const& encounters)
{
    std::vector<Present> present;
    for (auto const& reference : map->GetPlayers())
        if (Player* player = reference.GetSource())
            present.push_back(
                {IsPersonPlayer(player), player->GetGroup() ? player->GetGroup()->GetGUID().GetCounter() : 0});

    if (!ClearedByPerson(present))
        return;

    for (uint32 const encounter : encounters)
        if (Learn(encounter))
            WorldLog::ServerDecision(
                WorldLogFormat::DecisionKind::Encounter, "opened", "cleared", static_cast<float>(present.size()),
                {{"map", static_cast<float>(map->GetId())}, {"difficulty", static_cast<float>(map->GetDifficulty())}},
                encounter);
}

bool EncounterBook::HandleListCommand(ChatHandler* handler, char const* /*args*/)
{
    EncounterBook& book = Instance();
    std::vector<Clear> clears;
    bool all = false;
    {
        std::lock_guard<std::mutex> guard(book._lock);
        clears = book._book.Clears();
        all = book._knowledge == Knowledge::All;
    }

    std::sort(clears.begin(), clears.end(), [](Clear const& left, Clear const& right)
              { return std::tie(left.Time, left.Encounter) < std::tie(right.Time, right.Encounter); });
    handler->PSendSysMessage("ENCOUNTERS opened {} knowledge {}", clears.size(), all ? "all" : "cleared");
    for (Clear const& clear : clears)
    {
        DungeonEncounterEntry const* entry = sDungeonEncounterStore.LookupEntry(clear.Encounter);
        handler->PSendSysMessage("ENCOUNTER {} map {} since {} {}", clear.Encounter, clear.Map,
                                 Acore::Time::TimeToTimestampStr(Seconds(clear.Time)),
                                 entry ? entry->encounterName[handler->GetSessionDbcLocale()] : "");
    }
    return true;
}

bool EncounterBook::HandleLearnCommand(ChatHandler* handler, char const* args)
{
    std::optional<uint32> const encounter = ReadEncounter(handler, args);
    if (!encounter)
        return true;

    bool const opened = Instance().Learn(*encounter);
    if (opened)
        WorldLog::ServerDecision(WorldLogFormat::DecisionKind::Encounter, "opened", "command", 0.0f, {}, *encounter);
    handler->PSendSysMessage("ENCOUNTER {} {}", *encounter, opened ? "opened" : "was open already");
    return true;
}

bool EncounterBook::HandleForgetCommand(ChatHandler* handler, char const* args)
{
    std::optional<uint32> const encounter = ReadEncounter(handler, args);
    if (!encounter)
        return true;

    EncounterBook& book = Instance();
    std::optional<Clear> clear;
    {
        std::lock_guard<std::mutex> guard(book._lock);
        clear = book._book.Forget(*encounter);
        if (clear)
        {
            PlayerbotsDatabase.Execute(
                Acore::StringFormat("DELETE FROM playerbots_encounter_clears WHERE encounter = {}", clear->Encounter));
            book.Publish();
        }
    }

    if (clear)
        WorldLog::ServerDecision(WorldLogFormat::DecisionKind::Encounter, "closed", "command", 0.0f, {}, *encounter);
    handler->PSendSysMessage("ENCOUNTER {} {}", *encounter, clear ? "closed" : "was not open");
    return true;
}
