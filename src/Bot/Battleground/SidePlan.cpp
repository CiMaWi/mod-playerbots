/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */
#include "SidePlan.h"

#include <mutex>

#include "Battlefield.h"
#include "BattlefieldMgr.h"
#include "Battleground.h"
#include "BattlegroundIC.h"
#include "BridgeNames.h"
#include "Chat.h"
#include "GameGraveyard.h"
#include "Group.h"
#include "ObjectAccessor.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotTextMgr.h"
#include "Playerbots.h"
#include "RandomPlayerbotMgr.h"
#include "SideGroups.h"
#include "Timer.h"
#include "World.h"
#include "WorldLog.h"

namespace
{
constexpr std::string_view NO_PLAN = "off";
using namespace BgSide;

constexpr uint32 PASS_MS = 5 * IN_MILLISECONDS;
constexpr uint32 SEE_MS = IN_MILLISECONDS;
constexpr uint32 ABILITIES_MS = MINUTE * IN_MILLISECONDS;  // talents may still change before the doors open
constexpr uint16 RIDES = 75;                               // the riding skill
constexpr uint16 RIDES_FAST = 150;
constexpr float RIDE_SPEED = RUN_SPEED * 1.6f;
constexpr float FAST_RIDE_SPEED = RUN_SPEED * 2.0f;
constexpr float RUN_FORM_SPEED = RUN_SPEED * 1.4f;
constexpr uint32 TRAVEL_FORM = 783;
constexpr uint32 GHOST_WOLF = 2645;

constexpr std::array<std::string_view, static_cast<size_t>(TaskKind::Count)> TASK_WORDS = {
    "guard",   "relieve", "take", "hold",   "carry",      "escort",     "recover",
    "reserve", "crew",    "gun",  "engine", "carry_bomb", "boss_group",
};

std::string_view WordOf(TaskKind kind) { return TASK_WORDS[static_cast<size_t>(kind)]; }

std::string_view WordOf(Side side) { return side == Side::Us ? "alliance" : side == Side::Them ? "horde" : "nobody"; }

std::string_view WordOf(FlagState state)
{
    switch (state)
    {
        case FlagState::Home:
            return "home";
        case FlagState::Carried:
            return "carried";
        case FlagState::Dropped:
            return "dropped";
        default:
            return "away";
    }
}

float PlaceNumber(TaskKey const& key) { return key.Place == NO_PLACE ? -1.0f : static_cast<float>(key.Place); }

// By class; the role adds the rest
uint16 ClassAbilities(uint8 playerClass)
{
    switch (playerClass)
    {
        case CLASS_WARRIOR:
            return ABILITY_STURDY | ABILITY_INTERRUPTS | ABILITY_SLOWS;
        case CLASS_PALADIN:
            return ABILITY_STURDY | ABILITY_FREES;
        case CLASS_HUNTER:
            return ABILITY_CONTROLS | ABILITY_SLOWS;
        case CLASS_ROGUE:
            return ABILITY_QUICK | ABILITY_STEALTH | ABILITY_CONTROLS | ABILITY_INTERRUPTS | ABILITY_SLOWS;
        case CLASS_PRIEST:
            return ABILITY_FREES;
        case CLASS_DEATH_KNIGHT:
            return ABILITY_STURDY | ABILITY_INTERRUPTS | ABILITY_SLOWS;
        case CLASS_SHAMAN:
            return ABILITY_QUICK | ABILITY_INTERRUPTS | ABILITY_SLOWS;
        case CLASS_MAGE:
            return ABILITY_CONTROLS | ABILITY_INTERRUPTS | ABILITY_SLOWS;
        case CLASS_WARLOCK:
            return ABILITY_CONTROLS | ABILITY_SLOWS;
        case CLASS_DRUID:
            return ABILITY_QUICK | ABILITY_STEALTH | ABILITY_CONTROLS;
        default:
            return 0;
    }
}

// What the class only learns later than a battleground takes it
uint16 AbilitiesToCome(uint8 playerClass, uint8 level)
{
    constexpr uint8 shieldBash = 12;
    constexpr uint8 kick = 12;
    constexpr uint8 runForm = 16;
    constexpr uint8 windShear = 16;
    constexpr uint8 handOfFreedom = 18;
    constexpr uint8 dispelMagic = 18;
    constexpr uint8 freezingTrap = 20;
    constexpr uint8 cripplingPoison = 20;
    constexpr uint8 catForm = 20;
    constexpr uint8 counterspell = 24;
    constexpr uint8 curseOfExhaustion = 30;
    switch (playerClass)
    {
        case CLASS_WARRIOR:
            return level < shieldBash ? ABILITY_INTERRUPTS : 0;
        case CLASS_PALADIN:
            return level < handOfFreedom ? ABILITY_FREES : 0;
        case CLASS_PRIEST:
            return level < dispelMagic ? ABILITY_FREES : 0;
        case CLASS_SHAMAN:
            return (level < runForm ? ABILITY_QUICK : 0) | (level < windShear ? ABILITY_INTERRUPTS : 0);
        case CLASS_HUNTER:
            return level < freezingTrap ? ABILITY_CONTROLS : 0;
        case CLASS_ROGUE:
            return (level < kick ? ABILITY_INTERRUPTS : 0) | (level < cripplingPoison ? ABILITY_SLOWS : 0);
        case CLASS_MAGE:
            return level < counterspell ? ABILITY_INTERRUPTS : 0;
        case CLASS_WARLOCK:
            return level < curseOfExhaustion ? ABILITY_SLOWS : 0;
        case CLASS_DRUID:
            return (level < runForm ? ABILITY_QUICK : 0) | (level < catForm ? ABILITY_STEALTH : 0);
        default:
            return 0;
    }
}

uint16 AbilitiesOf(Player* player)
{
    uint16 abilities = ClassAbilities(player->getClass()) & ~AbilitiesToCome(player->getClass(), player->GetLevel());
    if (PlayerbotAI::IsHeal(player, true))
        abilities |= ABILITY_HEALER;
    else if (PlayerbotAI::IsTank(player, true))
        abilities |= ABILITY_STURDY;
    else
        abilities |= ABILITY_BURST;
    if (PlayerbotAI::IsRanged(player, true))
        abilities |= ABILITY_RANGED;
    return abilities;
}

float SpeedOf(Player const* player)
{
    uint16 const riding = player->GetSkillValue(SKILL_RIDING);
    if (riding < RIDES && (player->HasSpell(TRAVEL_FORM) || player->HasSpell(GHOST_WOLF)))
        return RUN_FORM_SPEED;
    return riding >= RIDES_FAST ? FAST_RIDE_SPEED : riding >= RIDES ? RIDE_SPEED : RUN_SPEED;
}

// The person whose own bot this is, while both are in the match; nullptr for everyone else. A random bot is that of the
// person it came with in one group: its master says nothing here, that is the raid's leader if a person and else nobody
Player* ItsPlayer(SideMatch const& match, Player* player)
{
    Battlefield* const war = match.Bg() ? nullptr : sBattlefieldMgr->GetBattlefieldByBattleId(BATTLEFIELD_BATTLEID_WG);
    auto const isItsPerson = [&](Player* person)
    {
        if (!person || person == player || !IsPersonPlayer(person) || person->GetBgTeamId() != player->GetBgTeamId())
            return false;

        return match.Bg() ? person->GetBattlegroundId() == player->GetBattlegroundId()
                          : war && war->IsPlayerInBattlefield(person->GetGUID());
    };

    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(player);
    if (!botAI)
        return nullptr;

    if (!sRandomPlayerbotMgr.IsRandomBot(player))
        return isItsPerson(botAI->GetMaster()) ? botAI->GetMaster() : nullptr;

    if (Group* const group = player->GetOriginalGroup())
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
            if (isItsPerson(ref->GetSource()))
                return ref->GetSource();

    return nullptr;
}

MemberId IdOf(Player const* player) { return player->GetGUID().GetCounter(); }

Member MemberOf(SideMatch const& match, Player* player, uint32 nowMs)
{
    Member member;
    member.Id = IdOf(player);
    member.At = {player->GetPositionX(), player->GetPositionY()};
    member.Alive = player->IsAlive();
    member.Human = IsPersonPlayer(player);
    if (Player const* const leader = ItsPlayer(match, player))
    {
        member.Led = true;
        member.Leader = IdOf(leader);
    }
    member.Drives = player->GetVehicle() && player->GetVehicleBase()->GetEntry() != NPC_KEEP_CANNON;
    member.Fights = player->IsInCombat();
    member.Speed = SpeedOf(player);
    if (member.Alive)
        return member;

    member.At = match.GraveyardOf(player).value_or(member.At);
    uint32 const waited = std::min<uint32>(match.SinceLastWaveMs(), RESURRECTION_INTERVAL);
    member.StandsUpAtMs = nowMs + RESURRECTION_INTERVAL - waited;
    return member;
}

class BattlegroundMatch : public SideMatch
{
public:
    explicit BattlegroundMatch(Battleground& bg) : _bg(bg) {}

    uint32 Id() const override { return _bg.GetInstanceID(); }
    uint32 SinceLastWaveMs() const override { return _bg.GetLastResurrectTime(); }
    Battleground* Bg() const override { return &_bg; }

    std::vector<Player*> Players() const override
    {
        std::vector<Player*> players;
        players.reserve(_bg.GetPlayers().size());
        for (auto const& [guid, player] : _bg.GetPlayers())
            players.push_back(player);

        return players;
    }

    std::optional<Point> GraveyardOf(Player* dead) const override
    {
        GraveyardStruct const* const graveyard = _bg.GetClosestGraveyard(dead);
        return graveyard ? std::optional(Point{graveyard->x, graveyard->y}) : std::nullopt;
    }

private:
    Battleground& _bg;
};

constexpr uint32 WAR = std::numeric_limits<uint32>::max();  // no battleground gets so far

class WarMatch : public SideMatch
{
public:
    explicit WarMatch(Battlefield& war) : _war(war)
    {
        for (TeamId const team : {TEAM_ALLIANCE, TEAM_HORDE})
            for (ObjectGuid const& guid : war.GetPlayersInWarSet(team))
                if (Player* const player = ObjectAccessor::FindPlayer(guid);
                    player && player->GetZoneId() == war.GetZoneId())
                    _players.push_back(player);
    }

    uint32 Id() const override { return WAR; }
    std::vector<Player*> Players() const override { return _players; }
    // The war does not tell when its next wave stands up
    uint32 SinceLastWaveMs() const override { return RESURRECTION_INTERVAL / 2; }

    std::optional<Point> GraveyardOf(Player* dead) const override
    {
        GraveyardStruct const* const graveyard = _war.GetClosestGraveyard(dead);
        return graveyard ? std::optional(Point{graveyard->x, graveyard->y}) : std::nullopt;
    }

private:
    Battlefield& _war;
    std::vector<Player*> _players;
};
}  // namespace

SidePlan::SidePlan(uint32 match, std::unique_ptr<MapSide> map) : _match(match), _map(std::move(map)) {}

void SidePlan::Update(SideMatch const& match)
{
    uint32 const nowMs = getMSTime();
    PerfMonitorScope scope(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "battleground side pass")
                                                    : nullptr);
    bool const watched = _map->Watch(match, nowMs);
    bool const moved = TakeMembers(match, nowMs);
    NoteArrivals(match, nowMs);
    if (watched)
    {
        SideState state = StateOf(match, TEAM_ALLIANCE, nowMs);
        _map->Read(match, TEAM_ALLIANCE, state);
        NotePlaces(state);
    }
    bool const passes = watched || moved || static_cast<int32>(nowMs - _nextPassMs) >= 0;
    if (passes)
        _nextPassMs = nowMs + PASS_MS;
    for (TeamId const team : {TEAM_ALLIANCE, TEAM_HORDE})
    {
        if (_sides[team].Off)
            continue;
        if (passes)
            Pass(match, team, nowMs);
        if (_sides[team].TurnsBackTo || _sides[team].ShunsOnTheWay)
            TurnBack(match, team, nowMs);
    }
}

bool SidePlan::Order(TeamId team, std::string const& order)
{
    if (order == NO_PLAN && !_map->HasOldPlay())
        return false;

    _sides[team].Off = order == NO_PLAN;
    return _sides[team].Off || _map->SetRules(team, order);
}

bool SidePlan::TakeMembers(SideMatch const& match, uint32 nowMs)
{
    bool changed = false;
    std::unordered_map<MemberId, TeamId> here;
    for (Player const* const player : match.Players())
        here[IdOf(player)] = player->GetBgTeamId();

    for (TeamId const team : {TEAM_ALLIANCE, TEAM_HORDE})
    {
        OneSide& side = _sides[team];
        changed |= std::erase_if(side.Holders,
                                 [&](auto const& entry)
                                 {
                                     auto const it = here.find(entry.first);
                                     bool const gone = it == here.end() || it->second != team;
                                     if (gone)
                                         side.Sightings.Leave(entry.first);
                                     return gone;
                                 }) > 0;
    }
    for (Player* const player : match.Players())
    {
        OneSide& side = _sides[player->GetBgTeamId()];
        MemberId const id = IdOf(player);
        auto const [it, isNew] = side.Holders.try_emplace(id);
        if (isNew)
            side.Sightings.Join(id, TellDelay(id));
        changed |= isNew || it->second.Alive != player->IsAlive();
        it->second.Alive = player->IsAlive();
        if (IsPersonPlayer(player))
            it->second.Person.See({player->GetPositionX(), player->GetPositionY()}, player->IsAlive(),
                                  player->IsInCombat(), nowMs);

        if (isNew || nowMs - it->second.AbilitiesMs >= ABILITIES_MS)
        {
            it->second.Abilities = AbilitiesOf(player);
            it->second.AbilitiesMs = nowMs;
        }
    }
    return changed;
}

SideState SidePlan::StateOf(SideMatch const& match, TeamId team, uint32 nowMs) const
{
    SideState state;
    state.NowMs = nowMs;
    state.Enemies = _sides[team].Sightings.Known(nowMs);
    state.EnemiesClose = _sides[team].Sightings.Known(nowMs, CLOSE);
    for (Player* const player : match.Players())
    {
        if (player->GetBgTeamId() != team)
            continue;
        Member member = MemberOf(match, player, nowMs);
        if (auto const it = _sides[team].Holders.find(member.Id); it != _sides[team].Holders.end())
        {
            member.Abilities = it->second.Abilities;
            if (it->second.Task)
                member.Holds = it->second.Task->Key;
        }
        state.Members.push_back(std::move(member));
    }
    return state;
}

void SidePlan::Pass(SideMatch const& match, TeamId team, uint32 nowMs)
{
    OneSide& side = _sides[team];
    SideState state = StateOf(match, team, nowMs);
    Aim const aim = _map->Read(match, team, state);
    for (Member& member : state.Members)
    {
        if (!member.Human)
            continue;

        PersonWatch const& person = side.Holders[member.Id].Person;
        member.Heading = person.Heading(state.Places.empty() ? state.Named : state.Places);
        member.Passing = !person.WorksAt(member.At);
    }

    // Nobody rides with the flag
    for (Flag const& flag : state.Flags)
        for (Member& member : state.Members)
            if (flag.CarriedBy == Side::Us && flag.Carrier == member.Id)
                member.Speed = RUN_SPEED;

    MapRules const rules = _map->Decide(team, aim, state);
    side.Shuns = rules.Shuns;
    side.TurnsBackTo = rules.Shuns && aim.Kind != AimKind::MustScore ? rules.MusterAt : std::nullopt;
    side.ShunsOnTheWay = rules.Shuns && !rules.MusterAt && !state.Places.empty();
    side.Tasks = ListTasks(state, rules, aim);
    side.Orders.Write(state, side.Tasks);
    std::vector<int> const given = AssignTasks(state, side.Tasks);
    for (size_t i = 0; i < state.Members.size(); ++i)
    {
        Member const& member = state.Members[i];
        std::optional<Task> own;
        // In Wintergrasp they keep the seat their player gave them
        if (given[i] == NO_TASK && member.Led && match.Bg())
            if (auto const player = std::ranges::find(state.Members, member.Leader, &Member::Id);
                player != state.Members.end())
                own = WithItsPlayer(*player);

        Give(member, side.Holders[member.Id],
             own                   ? &*own
             : given[i] == NO_TASK ? nullptr
                                   : &side.Tasks[given[i]],
             nowMs);
    }

    std::vector<std::optional<TaskKey>> next;
    next.reserve(state.Members.size());
    for (Member const& member : state.Members)
    {
        std::optional<Task> const& task = side.Holders[member.Id].Task;
        next.push_back(task ? std::optional(task->Key) : std::nullopt);
    }

    Tell(match, team, side.Calls.Listen(state, next));
    if (rules.WaitForRest)
        CloseUp(side, state);
    if (rules.Company)
        SetOutTogether(side, state, rules.Company);
    if (!rules.Muster || !rules.MusterAt)
        return;
    Gather(side, state, rules);
}

void SidePlan::Tell(SideMatch const& match, TeamId team, std::vector<Call> const& calls) const
{
    struct Words
    {
        std::string_view Log;
        char const* Text;
        char const* Default;
    };
    static constexpr std::array<Words, static_cast<size_t>(CallKind::Count)> WORDS = {
        {{"coming", "bg_call_coming", "%number inc %place"},
         {"help", "bg_call_help", "need help at %place, %number of them"},
         {"clear", "bg_call_clear", "%place is clear"},
         {"carrier", "bg_call_carrier", "their carrier is near %place"},
         {"leaving", "bg_call_leaving", "leaving %place"}}};

    if (calls.empty())
        return;

    std::vector<Player*> const players = match.Players();
    std::vector<Player*> readers;
    for (Player* const player : players)
    {
        if (player->GetBgTeamId() == team && IsPersonPlayer(player))
            readers.push_back(player);
    }

    std::vector<MapSide::Landmark> const marks = _map->Landmarks(team);
    for (Call const& call : calls)
    {
        Words const& words = WORDS[static_cast<size_t>(call.Kind)];
        WorldLog::Decision(call.By, WorldLogFormat::DecisionKind::SideCall, words.Log, readers.empty() ? "log" : "chat",
                           static_cast<float>(call.Number), {{"x", call.At.X}, {"y", call.At.Y}}, _match);
        auto const speaker =
            std::ranges::find_if(players, [&](Player const* player) { return IdOf(player) == call.By; });
        if (readers.empty() || speaker == players.end())
            continue;

        auto const mark = std::min_element(marks.begin(), marks.end(), [&](auto const& a, auto const& b)
                                           { return Straight(a.At, call.At) < Straight(b.At, call.At); });
        std::string const place = PlayerbotTextMgr::instance().GetBotTextOrDefault(mark->Text, mark->Name, {});
        std::string const text = PlayerbotTextMgr::instance().GetBotTextOrDefault(
            words.Text, words.Default, {{"%place", place}, {"%number", std::to_string(call.Number)}});
        WorldPacket packet;
        ChatHandler::BuildChatPacket(packet, match.Bg() ? CHAT_MSG_BATTLEGROUND : CHAT_MSG_RAID, LANG_UNIVERSAL,
                                     (*speaker)->GetGUID(), {}, text, CHAT_TAG_NONE, (*speaker)->GetName());
        for (Player* const reader : readers)
            reader->SendDirectMessage(&packet);
    }
}

void SidePlan::CloseUp(OneSide& side, SideState const& state) const
{
    // Out of the reach of those who stand at the place, and not on the whole way there
    constexpr float nearest = 65.0f;
    constexpr float farthest = 130.0f;
    std::unordered_map<PlaceId, std::vector<float>> arrivals;
    for (Member const& member : state.Members)
        if (std::optional<Task> const& task = side.Holders[member.Id].Task;
            task && task->Together && task->Key.Place != NO_PLACE)
            arrivals[task->Key.Place].push_back(SecondsTo(state, member, task->At));
    for (Member const& member : state.Members)
    {
        Holder& holder = side.Holders[member.Id];
        if (!holder.Task || !holder.Task->Together || holder.Task->Key.Place == NO_PLACE || !member.Alive)
        {
            holder.ClosesUpAt = NO_PLACE;
            continue;
        }
        Task& task = *holder.Task;
        float const yards = Straight(member.At, task.At);
        if (yards < nearest || yards > farthest)
        {
            holder.ClosesUpAt = NO_PLACE;
            continue;
        }
        if (holder.ClosesUpAt != task.Key.Place)
        {
            holder.ClosesUpAt = task.Key.Place;
            holder.ClosesUpSinceMs = state.NowMs;
            holder.WaitsAt.reset();
        }
        std::optional<float> const turnsIn =
            task.EndsAtMs > state.NowMs ? std::optional((task.EndsAtMs - state.NowMs) / SECOND_MS) : std::nullopt;
        if (WaitsForGroup(SecondsTo(state, member, task.At), arrivals[task.Key.Place],
                          (state.NowMs - holder.ClosesUpSinceMs) / SECOND_MS, turnsIn))
        {
            if (!holder.WaitsAt)
                holder.WaitsAt = member.At;
            task.WaitsAt = holder.WaitsAt;
        }
    }
}

void SidePlan::SetOutTogether(OneSide& side, SideState const& state, int least) const
{
    std::vector<Company::Goer> goers;
    for (Member const& member : state.Members)
    {
        std::optional<Task> const& task = side.Holders[member.Id].Task;
        if (!task || !member.Alive || member.Human || member.Drives)
            continue;

        if ((task->Key.Kind == TaskKind::Escort && task->Key.Place != NO_PLACE) || task->Key.Kind == TaskKind::Take ||
            task->Key.Kind == TaskKind::BossGroup)
            goers.push_back({member.Id, member.At, task->At});
    }

    for (auto const& [id, at] : side.Company.Waiting(goers, least, state.NowMs))
        side.Holders[id].Task->WaitsAt = at;
}

// Who goes for their flag and who hunts its carrier take the same way: one group, stronger than two
void SidePlan::Gather(OneSide& side, SideState const& state, MapRules const& rules) const
{
    constexpr float acrossTheMiddle = 150.0f;
    // One that lies on the ground does not wait
    bool const oursIsCarried = std::any_of(state.Flags.begin(), state.Flags.end(), [](Flag const& flag)
                                           { return flag.Owner == Side::Us && flag.State == FlagState::Carried; });
    bool const huntersGather = oursIsCarried && (rules.MusterHunt == 1 || (rules.MusterHunt && rules.BothOut));
    auto const gathers = [&](Task const& task)
    {
        if (!task.Together)
            return false;
        return task.Key.Kind == TaskKind::Take ||
               (huntersGather && task.Key.Kind == TaskKind::Recover && task.Key.FlagOf == Side::Us &&
                Straight(task.At, state.Home) > Straight(*rules.MusterAt, state.Home) + acrossTheMiddle);
    };
    std::vector<Muster::Goer> goers;
    for (Member const& member : state.Members)
        if (std::optional<Task> const& task = side.Holders[member.Id].Task; task && gathers(*task) && !member.Human)
            goers.push_back({member.Id, member.At, member.Alive, task->At});
    std::vector<MemberId> const waiting = side.Muster.Waiting(
        goers, *rules.MusterAt, rules.Muster, rules.MusterSeconds * IN_MILLISECONDS, state.NowMs, rules.MusterKeeps);
    for (MemberId const id : waiting)
        side.Holders[id].Task->WaitsAt = rules.MusterAt;

    auto const there = std::count_if(goers.begin(), goers.end(), [&](Muster::Goer const& goer)
                                     { return goer.Alive && Straight(goer.At, *rules.MusterAt) <= MUSTER_RADIUS; });
    for (Muster::Goer const& goer : goers)
    {
        Holder& holder = side.Holders[goer.Id];
        bool const gathers = goer.Alive && std::ranges::find(waiting, goer.Id) != waiting.end();
        if (goer.Alive && gathers != holder.Gathers)
            WorldLog::Decision(goer.Id, WorldLogFormat::DecisionKind::SideTurn, gathers ? "gathers" : "sets_out",
                               WordOf(holder.Task->Key.Kind), static_cast<float>(there),
                               {{"yards", Straight(goer.At, *rules.MusterAt)}}, _match);
        holder.Gathers = gathers;
    }
}

void SidePlan::TurnBack(SideMatch const& match, TeamId team, uint32 nowMs)
{
    OneSide& side = _sides[team];
    std::vector<Member> members;
    for (Player* const player : match.Players())
        if (player->GetBgTeamId() == team)
            members.push_back(MemberOf(match, player, nowMs));

    auto const known = side.Sightings.Known(nowMs, MEETING_THEIRS);
    std::vector<Point> people;
    for (Member const& member : members)
        if (member.Alive && !side.Holders[member.Id].GivesWaySinceMs)
            people.push_back(member.At);
    for (Member const& member : members)
    {
        Holder& holder = side.Holders[member.Id];
        bool const forFlag = holder.Task && holder.Task->Key.AboutFlag &&
                             (holder.Task->Key.Kind == TaskKind::Take || holder.Task->Key.Kind == TaskKind::Recover);
        bool const forPlace = holder.Task && holder.Task->Key.Place != NO_PLACE &&
                              holder.Task->Key.OrderedBy == NO_MEMBER && holder.Task->Key.Kind != TaskKind::Crew &&
                              Straight(member.At, holder.Task->At) > MEETING_THEIRS;
        bool const isGoer = side.ShunsOnTheWay ? forPlace : forFlag;
        if (!isGoer || !member.Alive || member.Human || member.Led)
        {
            holder.GivesWaySinceMs = 0;
            continue;
        }

        Meeting meeting;
        meeting.Ours =
            static_cast<int>(std::count_if(members.begin(), members.end(), [&](Member const& other)
                                           { return other.Alive && Straight(other.At, member.At) <= MEETING_OURS; }));
        meeting.Theirs = known(member.At).Number;
        meeting.Fights = member.Fights;
        bool const before = holder.GivesWaySinceMs != 0;
        bool const stands = before && !member.Fights && nowMs - holder.GivesWaySinceMs < VERDICT_MS;
        std::optional<Point> back = side.TurnsBackTo;
        bool const mayTurn = !side.ShunsOnTheWay || MayTurn(holder.GaveWay, before);
        bool const turns = stands || (mayTurn && GivesWay(meeting, side.Shuns, before));
        if (turns && side.ShunsOnTheWay)
            back = BackTo(member.At, std::max(meeting.Theirs, 1), people, known);
        if (turns && back)
        {
            if (!before)
            {
                holder.GivesWaySinceMs = nowMs;
                ++holder.GaveWay;
                WorldLog::Decision(member.Id, WorldLogFormat::DecisionKind::SideTurn, "gives_way",
                                   WordOf(holder.Task->Key.Kind), static_cast<float>(meeting.Theirs),
                                   {{"ours", static_cast<float>(meeting.Ours)}}, _match);
            }
            holder.Task->GivesWay = true;
            holder.Task->WaitsAt = back;
            continue;
        }

        holder.GivesWaySinceMs = 0;
        if (holder.Task->GivesWay)
        {
            holder.Task->GivesWay = false;
            holder.Task->WaitsAt.reset();
        }
    }
}

void SidePlan::Give(Member const& member, Holder& holder, Task const* task, uint32 nowMs)
{
    using namespace WorldLogFormat;
    bool const same = task ? holder.Task && holder.Task->Key == task->Key : !holder.Task;
    if (!same)
    {
        float const held = holder.Task ? getMSTimeDiff(holder.SinceMs, nowMs) / SECOND_MS : 0.0f;
        std::string_view const before = holder.Task ? WordOf(holder.Task->Key.Kind) : "none";
        TaskKey const key = task ? task->Key : TaskKey();
        WorldLog::Decision(member.Id, DecisionKind::SideTask, task ? WordOf(key.Kind) : "none", before, held,
                           {{"place", PlaceNumber(key)},
                            {"wanted", task ? static_cast<float>(task->Wanted) : 0.0f},
                            {"yards", task ? Straight(member.At, task->At) : 0.0f}},
                           _match);
        holder.SinceMs = nowMs;
        holder.There = false;
        holder.GaveWay = 0;
    }
    if (task)
        holder.Task = *task;
    else
        holder.Task.reset();
}

void SidePlan::NoteArrivals(SideMatch const& match, uint32 nowMs)
{
    using namespace WorldLogFormat;
    for (Player* const player : match.Players())
    {
        Holder& holder = _sides[player->GetBgTeamId()].Holders[IdOf(player)];
        Point const at = {player->GetPositionX(), player->GetPositionY()};
        if (!holder.Task || holder.There || !holder.Alive || Straight(at, holder.Task->At) > AT_PLACE)
            continue;
        holder.There = true;
        WorldLog::Decision(
            IdOf(player), DecisionKind::SideTask, "there", WordOf(holder.Task->Key.Kind),
            getMSTimeDiff(holder.SinceMs, nowMs) / SECOND_MS,
            {{"place", PlaceNumber(holder.Task->Key)}, {"side", static_cast<float>(player->GetBgTeamId())}}, _match);
    }
}

// As the alliance's side reads them
void SidePlan::NotePlaces(SideState const& state) const
{
    using WorldLogFormat::DecisionKind;
    auto const membersAt = [&](Point const& point)
    {
        return static_cast<float>(std::count_if(state.Members.begin(), state.Members.end(), [&](Member const& member)
                                                { return member.Alive && Straight(member.At, point) <= AT_PLACE; }));
    };
    for (Place const& place : state.Places)
        WorldLog::ServerDecision(DecisionKind::SidePlace, WordOf(place.Owner), WordOf(place.Assault),
                                 membersAt(place.At), {{"place", static_cast<float>(place.Id)}}, _match);
    for (Flag const& flag : state.Flags)
        WorldLog::ServerDecision(DecisionKind::SidePlace, WordOf(flag.Owner), WordOf(flag.State), membersAt(flag.At),
                                 {{"flag", 1.0f}}, _match);
}

void SidePlan::See(Player* member, GuidVector const& enemies)
{
    OneSide& side = _sides[member->GetBgTeamId()];
    auto const it = side.Holders.find(IdOf(member));
    uint32 const nowMs = getMSTime();
    if (it == side.Holders.end() || nowMs - it->second.SeenMs < SEE_MS)
        return;
    it->second.SeenMs = nowMs;

    // Who heals does not show: nobody reads an enemy's talents
    std::vector<SeenEnemy> seen;
    seen.reserve(enemies.size());
    for (ObjectGuid const& guid : enemies)
        if (Player const* const enemy = ObjectAccessor::GetPlayer(*member, guid); enemy && enemy->IsAlive())
            seen.push_back({guid.GetRawValue(), {enemy->GetPositionX(), enemy->GetPositionY()}});
    std::lock_guard<std::mutex> const lock(side.SightingLock);
    side.Sightings.See(it->first, seen, nowMs);
}

bool SidePlan::IsLookDue(Player const* member) const
{
    OneSide const& side = _sides[member->GetBgTeamId()];
    auto const it = side.Holders.find(IdOf(member));
    return !side.Off && it != side.Holders.end() && getMSTime() - it->second.SeenMs >= SEE_MS;
}

void SidePlan::Fell(Player const* killer, Player const* killed)
{
    OneSide& side = _sides[killer->GetBgTeamId()];
    std::lock_guard<std::mutex> const lock(side.SightingLock);
    side.Sightings.Fell(IdOf(killer), killed->GetGUID().GetRawValue(), getMSTime());
}

SidePlan::Asked SidePlan::Ask(Player* person, OrderKind kind, std::string const& place, int number)
{
    BgSide::Order order;
    order.From = IdOf(person);
    order.Kind = kind;
    order.Leads = person->GetGroup() && person->GetGroup()->IsLeader(person->GetGUID());
    order.At = {person->GetPositionX(), person->GetPositionY()};
    order.Height = person->GetPositionZ();
    order.Number = number;
    if (!place.empty() && kind != OrderKind::Free && kind != OrderKind::WithMe)
    {
        std::vector<MapSide::Landmark> const marks = _map->Landmarks(person->GetBgTeamId());
        std::vector<PlayerbotBridge::NameCandidate> names;
        for (MapSide::Landmark const& mark : marks)
            names.push_back({mark.Name, names.size(), Straight(mark.At, order.At)});

        PlayerbotBridge::NameResult const match = PlayerbotBridge::ResolveName(place, names);
        if (match.Kind == PlayerbotBridge::NameMatch::None)
            return Asked::NoPlace;

        order.At = marks[match.Index].At;
        order.Height.reset();
    }

    if (!_sides[person->GetBgTeamId()].Orders.Give(order, getMSTime()))
        return Asked::Nothing;

    _nextPassMs = getMSTime();
    return Asked::Taken;
}

std::optional<Task> SidePlan::TaskOf(Player const* member) const
{
    OneSide const& side = _sides[member->GetBgTeamId()];
    auto const it = side.Holders.find(IdOf(member));
    return it == side.Holders.end() ? std::nullopt : it->second.Task;
}

bool SidePlan::Has(Player const* player) const { return _sides[player->GetBgTeamId()].Holders.contains(IdOf(player)); }

namespace
{
std::mutex plansMutex;
std::unordered_map<uint32, std::shared_ptr<SidePlan>> plans;

std::shared_ptr<SidePlan> Find(uint32 match)
{
    std::lock_guard<std::mutex> const lock(plansMutex);
    auto const it = plans.find(match);
    return it == plans.end() ? nullptr : it->second;
}
}  // namespace

namespace
{
std::shared_ptr<SidePlan> Keep(uint32 match, std::unique_ptr<MapSide> map)
{
    std::shared_ptr<SidePlan> plan = std::make_shared<SidePlan>(match, std::move(map));
    std::lock_guard<std::mutex> const lock(plansMutex);
    plans[match] = plan;
    return plan;
}

// The match's plan, made when it has none yet; null on a map without one
std::shared_ptr<SidePlan> Make(Battleground const& bg)
{
    uint32 const match = bg.GetInstanceID();
    if (std::shared_ptr<SidePlan> const plan = Find(match))
        return plan;
    std::unique_ptr<MapSide> map = MapSide::For(bg);
    return map ? Keep(match, std::move(map)) : nullptr;
}

std::shared_ptr<SidePlan> Make(Battlefield& war)
{
    std::shared_ptr<SidePlan> const plan = Find(WAR);
    return plan ? plan : Keep(WAR, MakeWintergraspSide(war));
}
}  // namespace

bool SidePlans::IsOrder(std::string const& order)
{
    BgSide::MapRules rules;
    return order == NO_PLAN || MapSide::SetRules(rules, order);
}

bool SidePlans::Order(Battleground* bg, TeamId team, std::string const& order)
{
    std::shared_ptr<SidePlan> const plan = Make(*bg);
    return plan && plan->Order(team, order);
}

bool SidePlans::Order(Battlefield& war, TeamId team, std::string const& order) { return Make(war)->Order(team, order); }

void SidePlans::UpdateWar(Battlefield& war)
{
    if (war.IsEnabled() && war.IsWarTime())
        Make(war)->Update(WarMatch(war));
    else if (Find(WAR))
        Remove(WAR);
}

void SidePlans::Update(Battleground* bg)
{
    uint32 const match = bg->GetInstanceID();
    std::shared_ptr<SidePlan> plan = Find(match);
    bool const running = bg->GetStatus() == STATUS_WAIT_JOIN || bg->GetStatus() == STATUS_IN_PROGRESS;
    if (plan && (plan->Ended() || !running))
    {
        Remove(match);
        return;
    }
    if (!running || !bg->FindBgMap())
        return;
    plan = Make(*bg);
    if (plan)
        plan->Update(BattlegroundMatch(*bg));
}

void SidePlans::End(uint32 match)
{
    if (std::shared_ptr<SidePlan> const plan = Find(match))
        plan->End();
}

void SidePlans::Remove(uint32 match)
{
    std::lock_guard<std::mutex> const lock(plansMutex);
    auto const it = plans.find(match);
    if (it == plans.end())
        return;
    it->second->End();  // for the bots that keep it
    plans.erase(it);
}

std::shared_ptr<SidePlan> SidePlans::Of(Player const* player)
{
    uint32 const match = MatchOf(player);
    return match ? Find(match) : nullptr;
}

uint32 SidePlans::MatchOf(Player const* player)
{
    if (player->InBattleground())
        return player->GetBattlegroundId();

    return player->GetZoneId() == AREA_WINTERGRASP ? WAR : 0;
}

bool SidePlans::InMatch(Player const* player)
{
    if (player->InBattleground())
        return true;

    std::shared_ptr<SidePlan> const plan = Of(player);
    return plan && plan->Has(player);
}

void SidePlans::NoteKill(Player const* killer, Player const* killed)
{
    if (!killer || !killed || killer->GetBgTeamId() == killed->GetBgTeamId())
        return;
    if (std::shared_ptr<SidePlan> const plan = Of(killer))
        plan->Fell(killer, killed);
}
