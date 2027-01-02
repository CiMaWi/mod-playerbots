/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <chrono>
#include <mutex>
#include <optional>
#include <span>
#include <string_view>
#include <variant>

#include "AwarenessRules.h"
#include "BotKind.h"
#include "BotWatch.h"
#include "DungeonAsk.h"
#include "EventLog.h"
#include "FriendMgr.h"
#include "FriendRules.h"
#include "FriendsConfig.h"
#include "GoalInterface.h"
#include "GoalsJobInputs.h"
#include "Group.h"
#include "GroupMembers.h"
#include "GroupMgr.h"
#include "GroupPurposeMgr.h"
#include "GroupRoute.h"
#include "Log.h"
#include "NewRpgInfo.h"
#include "PerfMonitor.h"
#include "PlannerBotState.h"
#include "PlannerIndexViews.h"
#include "PlannerIndexes.h"
#include "PlannerQuestInternal.h"
#include "PlannerRouteCost.h"
#include "PlannerService.h"
#include "PlannerSnapshot.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "QuestFieldExec.h"
#include "QuestGroupBoard.h"
#include "QuestGroupBoardState.h"
#include "QuestGroupConfig.h"
#include "QuestGroupRules.h"
#include "QuestLogWalk.h"
#include "RandomPlayerbotMgr.h"
#include "ReachRule.h"
#include "TestConstraints.h"
#include "ThreadCheck.h"
#include "Timer.h"
#include "TraitRules.h"
#include "TravelGraph.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"

using GroupPurposeRules::Kind;
using GroupPurposeRules::Purpose;

namespace
{
// Why the bot cannot be a member of a new questing group with the first one, else empty
std::string_view Refusal(Player* bot, Player* first, GroupPurposeMgr const& purposes)
{
    if (!bot || !GET_PLAYERBOT_AI(bot) || IsSelfBot(bot) || !sRandomPlayerbotMgr.IsRandomBot(bot))
        return "not an online random bot";
    if (bot->GetGroup())
        return "in a group";
    if (bot->InBattleground() || bot->InArena())
        return "in a battleground";
    if (purposes.ByAsker(bot->GetGUID().GetCounter()))
        return "has a live purpose";
    if (bot->GetMapId() != first->GetMapId())
        return "on another map";
    return {};
}

// WS13c: a bot as one side of a forming ask: it may form (QuestGroupBoard::MayForm), lives, is in no battleground, and
// is either lone without a live purpose of its own or a member of a questing group (`group`, else null). The bot's
// group is read: its own map thread, or the world thread while no map update runs
bool FreeToQuest(Player* bot, Group*& group)
{
    group = nullptr;
    if (!bot || !bot->IsInWorld() || !bot->IsAlive() || bot->InBattleground() || bot->InArena())
        return false;
    if (!QuestGroupBoard::MayForm(GET_PLAYERBOT_AI(bot)))
        return false;
    std::optional<GroupPurposeMgr::ViewEntry> const purpose = GroupPurposeMgr::Instance().PurposeOf(bot);
    Group* own = bot->GetGroup();
    if (!own)
        return !purpose;
    if (own->isRaidGroup() || !purpose || purpose->kind != Kind::Questing ||
        purpose->group != own->GetGUID().GetCounter())
        return false;
    group = own;
    return true;
}

// The group's online members, sorted guids: the roster every member's board entry keeps (AwayViewOf's order)
std::vector<uint64> OnlineRoster(Group* group)
{
    std::vector<uint64> roster;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        if (Player* member = ref->GetSource())
            roster.push_back(member->GetGUID().GetRawValue());
    std::sort(roster.begin(), roster.end());
    return roster;
}

char const* TriggerWord(QuestGroupBoard::Trigger trigger)
{
    switch (trigger)
    {
        case QuestGroupBoard::Trigger::Friend:
            return "friend";
        case QuestGroupBoard::Trigger::Left:
            return "left";
        case QuestGroupBoard::Trigger::Sight:
            return "sight";
        case QuestGroupBoard::Trigger::Spawn:
            return "spawn";
        default:
            return "tap";
    }
}

// Groups and guilds WS18d (WS.58): whether the bot quests, its running order a quest's; `logToo`: or a quest of its
// log still open (the asker at its planner moment, whose last order may just have ended). The bot's map thread
bool Questing(Player* bot, bool logToo)
{
    PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
    auto const* doing = ai ? std::get_if<NewRpgInfo::DoQuest>(&ai->rpgInfo.data) : nullptr;
    if (doing)
        return true;
    if (!logToo)
        return false;
    bool open = false;
    ForEachLogQuest(bot, [&](uint16 /*slot*/, uint32 quest)
                    { open = open || bot->GetQuestStatus(quest) == QUEST_STATUS_INCOMPLETE; });
    return open;
}

// Questing classic QC8 (QC.4): a quest that waits for company is a reason to group, so a bot that left one may be asked
// though it runs no quest order now. Both bots' map thread
bool WantsCompany(Player* bot)
{
    PlayerbotAI* const ai = GET_PLAYERBOT_AI(bot);
    return ai && !Planner::CompanyQuests(ai).empty();
}

// A join is a moment of every member's planner (WS.34): the moment `group` (reason opportunity_group) and a plan asked
void MarkGroupMoment(Group* group)
{
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        if (Player* member = ref->GetSource())
            if (PlayerbotAI* ai = GET_PLAYERBOT_AI(member))
            {
                ++ai->planner.stateVersion;  // a job out from before the join would spend the moment
                ai->planner.AskPlan(Planner::ASK_SITUATION, Planner::Asker::GroupMoment);
                if (ai->planner.goals)
                    ai->planner.goals->group = true;
            }
}
}  // namespace

std::string QuestGroupBoard::Form(std::vector<Player*> const& bots)
{
    PLAYERBOT_CHECK_WORLD_THREAD("QuestGroupBoard::Form");
    if (bots.size() < MIN_MEMBERS || bots.size() > MAX_MEMBERS)
        return "a questing group has 2 to 4 members";

    GroupPurposeMgr& purposes = GroupPurposeMgr::Instance();
    for (size_t i = 0; i < bots.size(); ++i)
    {
        Player* const bot = bots[i];
        std::string_view const wrong = Refusal(bot, bots[0], purposes);
        if (!wrong.empty())
            return (bot ? bot->GetName() : std::string("?")) + " is " + std::string(wrong);
        for (size_t j = 0; j < i; ++j)
            if (bots[j] == bot)
                return bot->GetName() + " is named twice";
    }

    // No master, no summon, no invitation (as assembly joins): the first holds the leader flag
    Group* group = GroupMembers::Make(bots[0]);
    if (!group)
        return "the group could not be made";
    for (size_t i = 1; i < bots.size(); ++i)
    {
        if (GroupMembers::Add(group, bots[i]))
            continue;
        // It has no purpose yet: its disband ends nothing
        group->Disband(true);
        return bots[i]->GetName() + " was refused by the group";
    }

    // WS.27: loot free for all, so a member's tagged kill and its loot are open to every member (set after Create,
    // which stores group loot: a restart's group comes back with that)
    group->SetLootMethod(FREE_FOR_ALL);
    group->SendUpdate();

    GroupPurposeRules::SetOrder order;
    order.kind = Kind::Questing;
    order.map = bots[0]->GetMapId();
    order.x = bots[0]->GetPositionX();
    order.y = bots[0]->GetPositionY();
    order.z = bots[0]->GetPositionZ();
    order.seconds = 0;
    std::string const refused = purposes.Set(bots[0], order);
    if (!refused.empty())
    {
        group->Disband(true);
        return refused;
    }

    uint32 const id = group->GetGUID().GetCounter();
    std::string names;
    for (Player* bot : bots)
    {
        EventLog::Emit(bot, EventLog::EventType::QuestGroup, "formed", id, static_cast<int64>(bots.size()));
        names += (names.empty() ? "" : ",") + bot->GetName();
    }
    LOG_INFO("playerbots", "Quest group: {} formed ({})", id, names);
    return "";
}

bool QuestGroupBoard::MayForm(PlayerbotAI* botAI)
{
    if (!botAI || botAI->GetMaster() ||
        !TestConstraints::FormsQuestGroups(botAI->testConstraints, QuestGroupConfigStorage().FreeForming))
        return false;
    Player* bot = botAI->GetBot();
    // WS20f2 (WS.84): a bot under way on its own far trip neither asks nor is asked (a member's trip to its group's
    // stop is its near route's share, not a far goal)
    if (Planner::GoalApply::BotGoals const* goals = botAI->planner.goals.get())
        if (Planner::GoalApply::OnFarTrip(*goals))
            return false;
    // The planner's own test of a bot that plays free (PlannerIndexes ListedInWho): the persistent flag in a living
    // world, the manager's answer otherwise
    return bot && (BotKind::LivingWorld() ? botAI->IsPersistentBot() : sRandomPlayerbotMgr.IsRandomBot(bot));
}

bool QuestGroupBoard::InInterlude(Player* bot)
{
    PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
    if (!ai)
        return false;
    Planner::GoalApply::BotGoals const* goals = ai->planner.goals.get();
    // Groups-guilds WS18g (WS.65): an errand trip under the Quest route goal is the member's share of its group's
    // service stop, with the group; a goal of an interlude kind (a sick bot's errand) and a lone bot's trip stay away
    bool const groupService = goals && goals->slot.Query().kind == Planner::Goals::GoalKind::Quest &&
                              goals->route.running && goals->route.running->stop == Planner::QuestStopKind::Service;
    if (ai->rpgInfo.GetStatus() == RPG_ERRANDS && !groupService)
        return true;
    return goals && Planner::QuestGroupRules::Classify(goals->slot.Query().kind, false, false) ==
                        Planner::QuestGroupRules::Use::Interlude;
}

bool QuestGroupBoard::AskBotsSeen(Player* bot, Trigger cause, Planner::GoalsInputs const* inputs, Player* tapper,
                                  std::string_view* gate)
{
    // WS.70: a lone bot waiting at the node it saw empty (nothing found since) is the spawn trigger's
    // (AskSpawnMate), asker or asked: it learns the respawn there and asks by it, or moves on and is seen again
    auto const awaitsRespawn = [](Player* player)
    {
        PlayerbotAI* const ai = GET_PLAYERBOT_AI(player);
        auto const* doing = ai ? std::get_if<NewRpgInfo::DoQuest>(&ai->rpgInfo.data) : nullptr;
        return doing && Planner::QuestFieldExec::EmptyHolds(doing->order);
    };
    bool const sight = cause == Trigger::Sight;
    if (sight && awaitsRespawn(bot))
        return false;
    // The cheap gates first: a free lone bot, alive, not in an interlude, questing; then the look
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI || !MayForm(botAI) || bot->GetGroup() || !bot->IsInWorld() || !bot->IsAlive() || InInterlude(bot) ||
        !Questing(bot, true))
        return false;
    namespace Rules = Planner::QuestGroupRules;
    QuestGroupConfig const& config = QuestGroupConfigStorage();
    // The AI's look is the sight distance's: an AskYards above it reaches no farther
    float const reach = static_cast<float>(config.AskYards);
    uint32 const level = bot->GetLevel();
    Rules::Seat const mine = DungeonAsk::SeatOf(bot);
    struct Candidate
    {
        Rules::Partner rank;
        Player* player;
    };
    std::vector<Candidate> candidates;
    // WS19f (WS.74): the gate of the player seen that came farthest, by stage (0: nobody seen)
    uint8 stage = 0;
    auto const failed = [gate, &stage](uint8 at, std::string_view word)
    {
        if (gate && at > stage)
        {
            stage = at;
            *gate = word;
        }
    };
    // A lone questing bot, or a member of a questing group with a free seat (the group seen through its nearest
    // member), on the bot's map within reach and the level gap, free to quest. O(the players in sight)
    auto const consider = [&](Player* other)
    {
        if (!other || other == bot || !other->IsInWorld() || other->GetMap() != bot->GetMap())
            return;
        float const yards = bot->GetDistance(other);
        uint32 const otherLevel = other->GetLevel();
        Group* group = nullptr;
        if (yards > reach)
            return failed(1, "reach");
        if ((otherLevel > level ? otherLevel - level : level - otherLevel) > config.LevelGap)
            return failed(2, "level");
        if (!FreeToQuest(other, group))
            return failed(3, "free");
        // Before the seats: neither side may be on a trip of its own to another continent (groups-2 GR26b)
        if (JoinsApart(bot, other, group))
            return failed(4, "apart");
        int fit = 0;
        if (group)
        {
            if (GroupPurposeMgr::BotSeats(group) >= MAX_MEMBERS)
                return failed(4, "full");
            std::vector<Rules::Seat> seats;
            for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
                if (Player* member = ref->GetSource())
                    seats.push_back(DungeonAsk::SeatSeenBy(member, bot));  // a member on another map: its class
            fit = Rules::Fit(mine, seats, config);
        }
        else
        {
            if ((!Questing(other, false) && !WantsCompany(other)) || (sight && awaitsRespawn(other)))
                return failed(4, "lone");
            fit = Rules::Fit(DungeonAsk::SeatOf(other), std::span<Rules::Seat const>(&mine, 1), config);
        }
        uint64 const side = group ? group->GetGUID().GetRawValue() : other->GetGUID().GetRawValue();
        Rules::Partner const rank{fit, yards, side};
        auto const seen = std::find_if(candidates.begin(), candidates.end(),
                                       [side](Candidate const& known) { return known.rank.guid == side; });
        if (seen == candidates.end())
            candidates.push_back({rank, other});
        else if (yards < seen->rank.yards)
            *seen = {rank, other};
    };
    // At a tap the tapper is a candidate, in sight or not
    consider(tapper);
    for (ObjectGuid const& guid : botAI->GetAiObjectContext()->GetValue<GuidVector>("nearest friendly players")->Get())
        consider(ObjectAccessor::GetPlayer(*bot, guid));
    if (candidates.empty())
        return false;
    // Only the pairs that may be asked now: one refused or asking neighbour does not keep the bot from the others
    uint64 const self = bot->GetGUID().GetRawValue();
    uint32 const now = static_cast<uint32>(GameTime::GetGameTime().count());
    {
        std::lock_guard<std::mutex> lock(_state->formMutex);
        std::erase_if(candidates, [this, self, now, &config](Candidate const& candidate)
                      { return !_state->pairs.MayAsk(self, candidate.rank.guid, now, config); });
    }
    if (candidates.empty())
        failed(5, "pair");
    // WS17d (WS.51), WS.63: the best fit, then the nearest, then the lower guid; the first that is asked
    std::sort(candidates.begin(), candidates.end(),
              [](Candidate const& a, Candidate const& b) { return Rules::BetterPartner(a.rank, b.rank); });
    for (Candidate const& candidate : candidates)
    {
        std::string_view refused;
        if (Ask(bot, candidate.player, cause, inputs, nullptr, gate ? &refused : nullptr))
            return true;
        failed(6, refused);  // the best candidate's refusal
    }
    return false;
}

void QuestGroupBoard::AskSpawnMate(Player* bot, Player* partner) { Ask(bot, partner, Trigger::Spawn, nullptr); }

void QuestGroupBoard::ClearAsked(Player* bot)
{
    uint64 const self = bot->GetGUID().GetRawValue();
    Group const* group = bot->GetGroup();
    uint64 const groupGuid = group ? group->GetGUID().GetRawValue() : 0;
    std::lock_guard<std::mutex> lock(_state->formMutex);
    _state->pairs.Clear(self);
    if (groupGuid)
        _state->pairs.Clear(groupGuid);
}

void QuestGroupBoard::AtMoment(Player* bot, Planner::GoalsInputs const& inputs)
{
    if (!MayForm(GET_PLAYERBOT_AI(bot)))
        return;
    // The friend trigger first, then the sight trigger when it asked nobody: one ask a moment
    auto const askFriend = [this, bot, &inputs]()
    {
        if (Group const* group = bot->GetGroup(); group && GroupPurposeMgr::BotSeats(group) >= MAX_MEMBERS)
            return false;
        std::shared_ptr<FriendRules::FriendView const> const view = Friends::View();
        std::vector<std::pair<uint32, uint32>> const& pairs = view->Of(bot->GetGUID().GetCounter());
        if (pairs.empty())
            return false;
        std::shared_ptr<Planner::WhoSnapshot const> const who = Planner::Who();
        if (!who)
            return false;
        uint32 const friendScore = sPlayerbotAIConfig.Friends.FriendScore;
        uint32 const levelGap = QuestGroupConfigStorage().LevelGap;
        uint32 const level = bot->GetLevel();
        for (auto const& [partner, score] : pairs)
        {
            if (score < friendScore)
                continue;
            // Online in the bot's zone and instance within the level gap, by the crowding pass's who (up to one pass
            // old; Ask reads the bots themselves)
            Planner::WhoEntry const* entry = who->Find(partner);
            if (!entry || entry->zoneId != bot->GetZoneId() || entry->mapId != bot->GetMapId() ||
                entry->instanceId != bot->GetInstanceId())
                continue;
            uint32 const gap = entry->level > level ? entry->level - level : level - entry->level;
            if (gap > levelGap)
                continue;
            Player* other = ObjectAccessor::GetPlayer(bot->GetMap(), ObjectGuid::Create<HighGuid::Player>(partner));
            if (other && Ask(bot, other, Trigger::Friend, &inputs))
                return true;
        }
        return false;
    };
    if (!askFriend())
        AskBotsSeen(bot, Trigger::Sight, &inputs);
}

bool QuestGroupBoard::Ask(Player* asker, Player* candidate, Trigger trigger, Planner::GoalsInputs const* askerInputs,
                          FormAnswer const* again, std::string_view* gate)
{
    auto const refuse = [gate](std::string_view word)
    {
        if (gate)
            *gate = word;
        return false;
    };
    // Both sides' states are read below: the candidate only within the asker's reach
    if (!asker || !candidate || asker == candidate || !ReachRule::InReach(asker, candidate))
        return refuse("free");
    Group* askerGroup = nullptr;
    Group* candidateGroup = nullptr;
    if (!FreeToQuest(asker, askerGroup) || !FreeToQuest(candidate, candidateGroup))
        return refuse("free");
    // WS16d-2 (WS.41): a bot in an interlude neither asks nor is asked, a refusal that writes nothing, so the pair is
    // asked again at its next moment (PairMemory::TakeAsk; a player going to sell does not join at the camp)
    bool const interlude = InInterlude(asker) || InInterlude(candidate);
    // Two groups never merge, and a member's own group is no ask
    if (askerGroup && candidateGroup)
        return refuse("groups");
    // The lone bot is the newcomer; of two lone bots the asker, the other being a group of one
    Player* const newcomer = askerGroup ? candidate : asker;
    Player* const other = askerGroup ? asker : candidate;
    Group* const group = askerGroup ? askerGroup : candidateGroup;
    // An ask again is about a group (a lone side's inputs are read on its map thread only)
    if (again && (!group || newcomer != asker))
        return refuse("again");
    // Groups-2 GR26b (GR.19): a refusal that writes nothing and takes no ask, as an interlude's
    if (JoinsApart(newcomer, other, group))
        return refuse("apart");
    uint64 const self = newcomer->GetGUID().GetRawValue();
    uint64 const side = group ? group->GetGUID().GetRawValue() : other->GetGUID().GetRawValue();
    uint32 const ref = group ? group->GetGUID().GetCounter() : other->GetGUID().GetCounter();
    Planner::QuestGroupRules::Tuning const tuning = QuestGroupConfigStorage();
    uint32 const now = static_cast<uint32>(GameTime::GetGameTime().count());

    // The side's members in roster order: a group's from its board (a group whose members have not all written yet is
    // asked later), a lone bot's built here
    std::vector<uint64> roster;
    std::vector<Inputs> inputs;
    std::vector<uint8> levels;
    bool const full = group && GroupPurposeMgr::BotSeats(group) >= MAX_MEMBERS;
    if (group && !full)
    {
        std::lock_guard<std::mutex> lock(_state->mutex);
        auto const found = _state->groups.find(group->GetGUID().GetCounter());
        if (found == _state->groups.end())
            return refuse("board");
        if (found->second.roster != OnlineRoster(group))
            return refuse("roster");
        for (uint64 guid : found->second.roster)
        {
            auto const member = found->second.members.find(guid);
            if (member == found->second.members.end() || !member->second.inputs.snapshot)
                return refuse("inputs");
            roster.push_back(guid);
            inputs.push_back(member->second.inputs);
            levels.push_back(static_cast<uint8>(member->second.inputs.snapshot->level));
        }
    }
    {
        std::lock_guard<std::mutex> lock(_state->formMutex);
        if (!_state->pairs.TakeAsk(self, side, now, tuning, interlude))
            return refuse(interlude ? "interlude" : "pair");
        ++_state->asks;
    }
    // WS18d: the ask taken, on the asker with its cause, ref the other side (the lone bot or the group); an ask again
    // is the dropped yes's own ask
    if (!again)
        WorldLog::Decision(asker, WorldLogFormat::DecisionKind::QGroup, "ask", TriggerWord(trigger), 0.0f, {},
                           askerGroup ? newcomer->GetGUID().GetCounter() : ref);
    // A full group and the level gap are answered here, before any plan is built (QuestGroupRules::Join's order)
    if (!group)
        levels.push_back(static_cast<uint8>(other->GetLevel()));
    uint8 const level = static_cast<uint8>(newcomer->GetLevel());
    bool const gap = std::any_of(levels.begin(), levels.end(), [level, &tuning](uint8 member)
                                 { return (member > level ? member - level : level - member) > tuning.LevelGap; });
    if (full || gap)
    {
        Answer const answer = full ? Answer::Full : Answer::Gap;
        WorldLog::Decision(newcomer, WorldLogFormat::DecisionKind::QGroup, "refused",
                           Planner::QuestGroupRules::Word(answer), 0.0f, {}, ref);
        std::lock_guard<std::mutex> lock(_state->formMutex);
        _state->pairs.Refused(self, side, now);
        ++_state->refused;
        return true;
    }

    // The lone bots' inputs, as their goals jobs take them (one map: the asker's thread updates both)
    auto const own = [](Player* bot, Planner::GoalsInputs const* given)
    {
        if (given)
            return Inputs{std::make_shared<Planner::Snapshot const>(given->snapshot),
                          std::make_shared<Planner::Goals::Situation const>(given->situation)};
        PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
        Planner::GoalsInputs built = Planner::GoalsInputsOf(ai, bot, ai->planner.stateVersion, getMSTime());
        return Inputs{std::make_shared<Planner::Snapshot const>(std::move(built.snapshot)),
                      std::make_shared<Planner::Goals::Situation const>(std::move(built.situation))};
    };
    if (!group)
    {
        roster.push_back(other->GetGUID().GetRawValue());
        inputs.push_back(own(other, nullptr));
    }
    inputs.push_back(again ? again->lone : own(newcomer, newcomer == asker ? askerInputs : nullptr));

    // Each member of the group as it would be: its level, its best friendship with another member, its sociability
    std::vector<uint64> everyone = roster;
    everyone.push_back(self);
    levels.push_back(level);
    std::vector<Planner::QuestGroupRules::Member> members = SocialOf(everyone, levels, asker);

    FormAnswer answer;
    answer.asker = asker->GetGUID().GetRawValue();
    answer.newcomer = self;
    answer.other = group ? 0 : other->GetGUID().GetRawValue();
    answer.group = group ? group->GetGUID().GetCounter() : 0;
    answer.roster = group ? roster : std::vector<uint64>{};
    answer.trigger = trigger;
    std::span<Planner::QuestGroupRules::Member const> const asked(members.data(), members.size() - 1);
    answer.step = Planner::QuestGroupRules::JoinBar(members.back(), asked, tuning) - 1.0f;
    answer.fit = Planner::QuestGroupRules::FitOf(members.back(), asked, tuning);
    answer.lone = inputs.back();
    answer.tries = again ? static_cast<uint8>(again->tries + 1) : 0;

    // The evaluation job (a planner worker): the shared plan with the newcomer, then the newcomer's own route; the
    // members' own routes only when its gain passes, since the one rule answers the gain first
    Planner::QuestJobData data = Planner::QuestJobDataNow();
    Planner::RouteCostInputs route = Planner::RouteCostInputsNow();
    bool const posted = Planner::Pool().Post(
        [this, answer = std::move(answer), members = std::move(members), inputs = std::move(inputs),
         data = std::move(data), route = std::move(route), tuning]() mutable
        {
            auto const started = std::chrono::steady_clock::now();
            try
            {
                size_t const count = inputs.size();
                if (data.quests && data.nodes)
                {
                    Planner::GroupRoute::Plan const shared = BuildMembers(data, route, inputs, 0, {}, false);
                    if (shared.members.size() == count)
                    {
                        answer.built = true;
                        for (size_t i = 0; i < count; ++i)
                            members[i].shared = FiguresOf(shared.members[i].route);
                        auto const aloneOf = [&](size_t i)
                        {
                            Planner::GroupRoute::Plan const own = BuildMembers(data, route, {inputs[i]}, 0, {}, true);
                            return own.members.size() == 1 ? FiguresOf(own.members[0].route) : Figures{};
                        };
                        Planner::QuestGroupRules::Member& newcomer = members.back();
                        newcomer.alone = aloneOf(count - 1);
                        std::span<Planner::QuestGroupRules::Member const> const side(members.data(), count - 1);
                        // The members' own routes still zero: each passes its stay test, so the answer is the gain's
                        answer.answer = Planner::QuestGroupRules::Join(newcomer, false, side, tuning);
                        if (answer.answer == Answer::Join)
                        {
                            for (size_t i = 0; i + 1 < count; ++i)
                                members[i].alone = aloneOf(i);
                            answer.answer = Planner::QuestGroupRules::Join(newcomer, false, side, tuning);
                        }
                        for (size_t i = 0; answer.answer == Answer::Member && i + 1 < count; ++i)
                            if (!Planner::QuestGroupRules::Stays(members[i], tuning, count))
                            {
                                answer.memberShared = members[i].shared;
                                answer.memberAlone = members[i].alone;
                                break;
                            }
                        answer.shared = newcomer.shared;
                        answer.alone = newcomer.alone;
                    }
                }
            }
            catch (...)
            {
                answer.built = false;
            }
            {
                std::lock_guard<std::mutex> lock(_state->formMutex);
                _state->answers.push_back(std::move(answer));
                _state->answersWaiting.store(true, std::memory_order_release);
            }
            if (PerformanceData* row = sPerfMonitor.acquire(PERF_MON_TOTAL, "planner qgroup ask"))
                row->Record(static_cast<uint64>(std::max<long long>(
                    std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started)
                        .count(),
                    0)));
        });
    std::lock_guard<std::mutex> lock(_state->formMutex);
    if (posted)
        ++_state->jobs;
    else
    {
        ++_state->dropped;
        _state->pairs.Release(self, side);  // no answer comes: the pair may be asked again at once
    }
    return true;
}

void QuestGroupBoard::Apply(FormAnswer const& answer)
{
    auto const count = [this](uint32 State::* counter)
    {
        std::lock_guard<std::mutex> lock(_state->formMutex);
        ++((*_state).*counter);
    };
    // WS18d (WS.63): the ask's pair is settled once, as the answer comes: a refusal stamps it for AskSeconds; a yes,
    // joined or dropped below (an ask again is a new pair's ask), lets it be asked again at once
    bool const refusal = !answer.built || answer.answer != Answer::Join;
    {
        uint64 const side =
            answer.group ? ObjectGuid::Create<HighGuid::Group>(answer.group).GetRawValue() : answer.other;
        std::lock_guard<std::mutex> lock(_state->formMutex);
        if (refusal)
            _state->pairs.Refused(answer.newcomer, side, static_cast<uint32>(GameTime::GetGameTime().count()));
        else
            _state->pairs.Release(answer.newcomer, side);
    }
    Player* newcomer = ObjectAccessor::FindConnectedPlayer(ObjectGuid(answer.newcomer));
    if (!newcomer)
        return count(&State::dropped);
    float const alone = answer.alone.Rate();
    float const shared = answer.shared.Rate();
    // A Member refusal names the member below its stay test in place of the step (five alternatives at most)
    bool const member = answer.built && answer.answer == Answer::Member;
    WorldLogFormat::Alternatives figures{{"alone", alone}, {"shared", shared}, {"fit", static_cast<float>(answer.fit)}};
    if (member)
    {
        figures.Add({"m_alone", answer.memberAlone.Rate()});
        figures.Add({"m_shared", answer.memberShared.Rate()});
    }
    else
        figures.Add({"step", answer.step});
    float const value = alone > 0.0f ? shared / alone : 0.0f;
    uint32 const ref = answer.group ? answer.group : ObjectGuid(answer.other).GetCounter();
    if (refusal)
    {
        WorldLog::Decision(newcomer, WorldLogFormat::DecisionKind::QGroup, "refused",
                           answer.built ? Planner::QuestGroupRules::Word(answer.answer) : "no_plan", value, figures,
                           ref);
        return count(&State::refused);
    }

    // The yes holds only while both sides are as the job read them; a side that joined a group or a group that changed
    // is asked again, a few times within AGAIN_MS
    Group* lone = nullptr;
    if (!FreeToQuest(newcomer, lone) || lone)
        return count(&State::dropped);
    auto const askAgain = [this, &answer](Player* member)
    {
        std::lock_guard<std::mutex> lock(_state->formMutex);
        ++_state->dropped;
        if (!member || answer.tries >= AGAIN_TRIES)
            return;
        FormAnswer retry = answer;
        retry.asker = answer.newcomer;
        retry.other = member->GetGUID().GetRawValue();
        retry.againUntil = getMSTime() + AGAIN_MS;
        _state->again.push_back(std::move(retry));
        _state->againWaiting.store(true, std::memory_order_release);
    };
    Group* joined = nullptr;
    if (!answer.group)
    {
        Player* other = ObjectAccessor::FindConnectedPlayer(ObjectGuid(answer.other));
        Group* otherGroup = nullptr;
        if (!other || other->GetMap() != newcomer->GetMap() || !FreeToQuest(other, otherGroup))
            return count(&State::dropped);
        if (otherGroup)
            return askAgain(other);
        if (JoinsApart(newcomer, other, nullptr))  // a trip begun while the job ran
            return count(&State::dropped);
        // The asker forms the group and holds the game's leader flag, which decides nothing (WS.23)
        std::vector<Player*> const bots = answer.asker == answer.newcomer ? std::vector<Player*>{newcomer, other}
                                                                          : std::vector<Player*>{other, newcomer};
        std::string const refused = Form(bots);
        if (!refused.empty())
        {
            LOG_DEBUG("playerbots", "Quest group: {} and {} not formed, {}", bots[0]->GetName(), bots[1]->GetName(),
                      refused);
            return count(&State::dropped);
        }
        joined = newcomer->GetGroup();
    }
    else
    {
        Group* group = sGroupMgr->GetGroupByGUID(answer.group);
        Purpose const* purpose = group ? GroupPurposeMgr::Instance().ByGroup(answer.group) : nullptr;
        if (!group || !purpose || purpose->kind != Kind::Questing ||
            !GroupPurposeMgr::Instance().HasLivePurpose(answer.group) || group->isRaidGroup())
            return count(&State::dropped);
        // Grown or changed since the job read it: asked again (a full group answers full then)
        if (GroupPurposeMgr::BotSeats(group) >= MAX_MEMBERS || OnlineRoster(group) != answer.roster)
        {
            Player* member = nullptr;
            for (GroupReference* ref = group->GetFirstMember(); ref && !member; ref = ref->next())
                member =
                    ref->GetSource() && ref->GetSource()->GetMap() == newcomer->GetMap() ? ref->GetSource() : nullptr;
            return askAgain(member);
        }
        // One member at least on the newcomer's map (no `near`: an empty macro of the Windows headers)
        bool close = false;
        for (GroupReference* ref = group->GetFirstMember(); ref && !close; ref = ref->next())
            close = ref->GetSource() && ref->GetSource()->GetMap() == newcomer->GetMap();
        if (!close || JoinsApart(newcomer, nullptr, group) || !GroupMembers::Add(group, newcomer))
            return count(&State::dropped);
        joined = group;
        uint32 const members = group->GetMembersCount();
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
            if (Player* member = ref->GetSource())
                EventLog::Emit(member, EventLog::EventType::QuestGroup, "joined", answer.group,
                               static_cast<int64>(members));
        LOG_INFO("playerbots", "Quest group: {} joined {} ({} members)", newcomer->GetName(), answer.group, members);
    }
    if (!joined)
        return count(&State::dropped);
    WorldLog::Decision(newcomer, WorldLogFormat::DecisionKind::QGroup, "join", TriggerWord(answer.trigger), value,
                       figures, joined->GetGUID().GetCounter());
    // WS.44: each member already in says who came (value the members now, ref the newcomer)
    for (GroupReference* ref = joined->GetFirstMember(); ref; ref = ref->next())
        if (Player* member = ref->GetSource(); member && member != newcomer)
            WorldLog::Decision(member, WorldLogFormat::DecisionKind::QGroup, "joined", TriggerWord(answer.trigger),
                               static_cast<float>(joined->GetMembersCount()), {}, newcomer->GetGUID().GetCounter());
    MarkGroupMoment(joined);
    count(&State::joins);
}
