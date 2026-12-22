/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "DungeonQuests.h"

#include <algorithm>
#include <memory>
#include <mutex>
#include <string_view>
#include <unordered_map>

#include "AssemblyConfig.h"
#include "Creature.h"
#include "DungeonCatalog.h"
#include "DungeonWishRules.h"
#include "EventLog.h"
#include "Formulas.h"
#include "GameObject.h"
#include "Map.h"
#include "ObjectMgr.h"
#include "PlannerIndexViews.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "QuestDef.h"
#include "QuestFailRecord.h"
#include "QuestIndex.h"
#include "QuestGroupBoard.h"
#include "QuestLogRules.h"
#include "TestConstraints.h"
#include "WorldLog.h"

namespace DungeonQuests
{
namespace
{
// One member's takes for its purpose (made: the bot's thread made its list; a share may count before that)
struct Member
{
    std::uint32_t asker = 0;
    bool made = false;
    std::vector<DungeonWish::Take> takes;
    std::uint32_t taken = 0;
    std::uint32_t undone = 0;  // left the list without a take
    std::uint32_t shared = 0;  // got by a member's share
};

std::mutex _lock;
std::unordered_map<std::uint32_t, Member> _members;  // by the bot's guid counter, under _lock
// World thread only: per asker the quests shared in its party (each once per purpose)
std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> _shared;

std::uint32_t KeyOf(Player const* bot) { return bot->GetGUID().GetCounter(); }

bool Holds(Player* bot, std::uint32_t quest)
{
    QuestStatus const status = bot->GetQuestStatus(quest);
    return status == QUEST_STATUS_INCOMPLETE || status == QUEST_STATUS_COMPLETE;
}

void Row(Player* bot, std::uint32_t quest, char const* reason, float yards)
{
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Take, "dungeon_quest", reason, yards, {}, quest);
}

// The bot's thread: the game's take check on each of the dungeon's quests, then the rule
std::vector<DungeonWish::Take> ListOf(Player* bot, PlayerbotAI* botAI, DungeonCatalog::Entry const* entry,
                                      Planner::QuestIndex const* index, std::uint32_t mapId, float x, float y)
{
    if (!entry || !index || !TestConstraints::DungeonTakeAllowed(botAI->testConstraints))
        return {};
    std::vector<std::uint32_t> const givenUp = Planner::QuestLog::Read(QuestFailRecord::RowsOf(KeyOf(bot))).givenUp;
    std::vector<DungeonWish::TakeCandidate> candidates;
    candidates.reserve(entry->quests.size());
    for (std::uint32_t const id : entry->quests)
    {
        Planner::QuestRecord const* const record = index->Find(id);
        Quest const* const quest = sObjectMgr->GetQuestTemplate(id);
        // A quest whose conditions read world states (other threads write them) is not asked, as in the planner's take
        // set (FillTakeable)
        bool const canTake = record && !record->worldState && quest && bot->GetQuestStatus(id) == QUEST_STATUS_NONE &&
                             bot->CanTakeQuest(quest, false) && bot->CanAddQuest(quest, false);
        candidates.push_back({id, canTake, std::binary_search(givenUp.begin(), givenUp.end(), id)});
    }
    DungeonWish::TakeFacts facts;
    facts.team = bot->GetTeamId() == TEAM_HORDE ? 1 : 0;
    facts.greyLevel = Acore::XP::GetGrayLevel(bot->GetLevel());
    facts.mapId = mapId;
    facts.x = x;
    facts.y = y;
    facts.bound = static_cast<float>(sPlayerbotAIConfig.Assembly.DungeonQuestBoundYards);
    return DungeonWish::TakeList(*index, candidates, facts);
}
}  // namespace

std::optional<Visit> Next(Player* bot, PlayerbotAI* botAI, std::uint32_t asker, DungeonCatalog::Entry const* entry,
                          std::uint32_t mapId, float x, float y)
{
    std::uint32_t const key = KeyOf(bot);
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::QuestsReady() ? Planner::Quests() : nullptr;
    std::vector<DungeonWish::Take> takes;
    bool made = false;
    {
        std::lock_guard<std::mutex> const guard(_lock);
        auto const it = _members.find(key);
        made = it != _members.end() && it->second.asker == asker && it->second.made;
        if (made)
            takes = it->second.takes;
    }
    if (!made)
    {
        takes = ListOf(bot, botAI, entry, index.get(), mapId, x, y);
        std::lock_guard<std::mutex> const guard(_lock);
        Member& member = _members[key];
        if (member.asker != asker)
            member = Member{};
        member.asker = asker;
        member.made = true;
        member.takes = takes;
    }

    // A quest the bot holds meanwhile (a member's share) leaves the list, neither taken nor undone
    auto const held = [bot](DungeonWish::Take const& take)
    { return bot->GetQuestStatus(take.quest) != QUEST_STATUS_NONE; };
    if (std::any_of(takes.begin(), takes.end(), held))
    {
        std::erase_if(takes, held);
        std::lock_guard<std::mutex> const guard(_lock);
        if (auto const it = _members.find(key); it != _members.end() && it->second.asker == asker)
            it->second.takes = takes;
    }
    if (takes.empty() || !index)
        return std::nullopt;

    DungeonWish::Take const first = takes.front();
    if (first.giver >= index->places.size())
    {
        DropGiver(bot, asker, first.giver, "no_giver", first.yards);
        return std::nullopt;
    }
    Planner::QuestPlace const& place = index->places[first.giver];
    Visit visit;
    visit.giver = first.giver;
    visit.entry = place.entry;
    visit.isObject = place.isObject;
    visit.mapId = place.mapId;
    visit.x = place.x;
    visit.y = place.y;
    visit.z = place.z;
    visit.yards = first.yards;
    for (DungeonWish::Take const& take : takes)
        if (take.giver == first.giver)
            visit.quests.push_back(take.quest);
    return visit;
}

void Done(Player* bot, std::uint32_t asker, std::uint32_t quest, char const* reason, float yards)
{
    bool const taken = std::string_view(reason) == "taken";
    {
        std::lock_guard<std::mutex> const guard(_lock);
        auto const it = _members.find(KeyOf(bot));
        if (it != _members.end() && it->second.asker == asker &&
            std::erase_if(it->second.takes, [quest](DungeonWish::Take const& take) { return take.quest == quest; }))
            ++(taken ? it->second.taken : it->second.undone);
    }
    Row(bot, quest, reason, yards);
}

void DropGiver(Player* bot, std::uint32_t asker, std::uint32_t giver, char const* reason, float yards)
{
    std::vector<std::uint32_t> dropped;
    {
        std::lock_guard<std::mutex> const guard(_lock);
        auto const it = _members.find(KeyOf(bot));
        if (it == _members.end() || it->second.asker != asker)
            return;
        for (DungeonWish::Take const& take : it->second.takes)
            if (take.giver == giver)
                dropped.push_back(take.quest);
        std::erase_if(it->second.takes, [giver](DungeonWish::Take const& take) { return take.giver == giver; });
        it->second.undone += static_cast<std::uint32_t>(dropped.size());
    }
    for (std::uint32_t const quest : dropped)
        Row(bot, quest, reason, yards);
}

std::uint32_t Pending(std::vector<Player*> const& members, std::uint32_t asker)
{
    std::uint32_t pending = 0;
    std::lock_guard<std::mutex> const guard(_lock);
    for (Player* member : members)
    {
        auto const it = _members.find(KeyOf(member));
        if (it == _members.end() || it->second.asker != asker || !it->second.made || !it->second.takes.empty())
            ++pending;
    }
    return pending;
}

void Share(std::vector<Player*> const& members, std::uint32_t asker, DungeonCatalog::Entry const& entry)
{
    std::vector<std::uint32_t>& shared = _shared[asker];
    for (Player* holder : members)
        for (std::uint32_t const id : entry.quests)
        {
            if (std::find(shared.begin(), shared.end(), id) != shared.end())
                continue;
            Quest const* const quest = sObjectMgr->GetQuestTemplate(id);
            if (!quest || !quest->HasFlag(QUEST_FLAGS_SHARABLE) || !Holds(holder, id))
                continue;
            std::vector<Player*> lacking;
            for (Player* member : members)
                if (member != holder && member->IsInMap(holder) && !QuestShare::ShareRefusal(member, quest))
                    lacking.push_back(member);
            if (lacking.empty())
                continue;
            shared.push_back(id);
            QuestShare::GiveShare(holder, id, 0);
            std::lock_guard<std::mutex> const guard(_lock);
            for (Player* member : lacking)
            {
                if (!Holds(member, id))
                    continue;
                Member& counted = _members[KeyOf(member)];
                if (counted.asker != asker)
                    counted = Member{};
                counted.asker = asker;
                ++counted.shared;
            }
        }
}

void NoteSetOut(std::vector<Player*> const& members, std::uint32_t asker, DungeonCatalog::Entry const& entry)
{
    for (Player* member : members)
    {
        Member counts;
        {
            std::lock_guard<std::mutex> const guard(_lock);
            if (auto const it = _members.find(KeyOf(member)); it != _members.end() && it->second.asker == asker)
            {
                counts = std::move(it->second);
                _members.erase(it);
            }
        }
        auto const holds = [member](std::uint32_t quest) { return Holds(member, quest); };
        auto const held = static_cast<std::uint32_t>(std::count_if(entry.quests.begin(), entry.quests.end(), holds));
        std::uint32_t const undone = counts.undone + static_cast<std::uint32_t>(counts.takes.size());
        EventLog::DungeonRun(member, entry.mapId, "quests", counts.taken, counts.shared);
        EventLog::DungeonRun(member, entry.mapId, "quests_held", held, undone);
    }
    _shared.erase(asker);
}

void Forget(std::uint32_t asker)
{
    {
        std::lock_guard<std::mutex> const guard(_lock);
        std::erase_if(_members, [asker](auto const& member) { return member.second.asker == asker; });
    }
    _shared.erase(asker);
}

std::vector<InsideEnder> EndersInside(Player* bot)
{
    std::vector<InsideEnder> enders;
    Map* const map = bot->GetMap();
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::QuestsReady() ? Planner::Quests() : nullptr;
    if (!map || !map->IsDungeon() || !index)
        return enders;
    std::uint8_t const team = static_cast<std::uint8_t>(bot->GetTeamId());
    for (std::uint16_t slot = 0; slot < bot->GetQuestLogSize(); ++slot)
    {
        std::uint32_t const quest = bot->GetQuestSlotQuestId(slot);
        Planner::QuestRecord const* const record = quest ? index->Find(quest) : nullptr;
        if (!record || bot->GetQuestStatus(quest) != QUEST_STATUS_COMPLETE)
            continue;
        for (std::uint32_t const place : record->enders)
        {
            if (place >= index->places.size())
                continue;
            Planner::QuestPlace const& at = index->places[place];
            if (at.mapId != map->GetId() || !at.spawn || !Planner::EnderUsable(at, team))
                continue;
            WorldObject* found = nullptr;
            bool alive = false;
            if (at.isObject)
            {
                auto const spawns = map->GetGameObjectBySpawnIdStore().equal_range(at.spawn);
                for (auto it = spawns.first; it != spawns.second && !alive; ++it)
                {
                    found = it->second;
                    alive = it->second->isSpawned();
                }
            }
            else
            {
                auto const spawns = map->GetCreatureBySpawnIdStore().equal_range(at.spawn);
                for (auto it = spawns.first; it != spawns.second && !alive; ++it)
                {
                    found = it->second;
                    alive = it->second->IsAlive();
                }
            }
            if (found)
                enders.push_back({quest, found->GetGUID(), alive, found->GetPositionX(), found->GetPositionY(),
                                  found->GetPositionZ()});
        }
    }
    return enders;
}
}  // namespace DungeonQuests
