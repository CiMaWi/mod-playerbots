/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ALTERACRULES_H
#define PLAYERBOTS_ALTERACRULES_H

#include <limits>
#include <utility>

#include "SideTasks.h"

// What a side of Alterac Valley does, from what every player's map shows. Free of game types
// (tests/bg-alterac-selftest.cpp). Nothing here is guarded for its own sake: a tower takes four minutes to burn, which
// is time to ride back and win it again.
namespace BgSide::Alterac
{
// The core's BG_AV_Nodes come first
constexpr PlaceId NODES = 15;
constexpr PlaceId CAPTAIN = 15;
constexpr PlaceId BOSS = 16;
constexpr PlaceId MINE = 17;
constexpr PlaceId OUR_CAPTAIN = 18;

struct Node
{
    PlaceId Id = NO_PLACE;
    Point At;
    bool Tower = false;
    bool Burnt = false;
    Side Owner = Side::Nobody;    // who had it before the assault that runs
    Side Assault = Side::Nobody;  // whose time is running here
    uint32_t TurnsAtMs = 0;
};

struct Field
{
    std::vector<Node> Ours;           // built by us
    std::vector<Node> Theirs;         // in the order we come by them
    Node Middle;                      // the graveyard nobody has at the start
    std::optional<Point> Captain;     // theirs, while alive
    std::optional<Point> OurCaptain;  // while alive
    bool CaptainCalls = false;        // ours fights: his shout is heard in the whole valley
    std::optional<Point> Boss;
    Point Rally;         // where the side gathers before their boss
    Point CaptainRally;  // and before their captain's house
    Point Mine;          // our side's
    bool MineIsOurs = false;
    uint32_t Left = 0;  // our reinforcements
};

struct Rules
{
    int MineHands = 0;  // two of a side for a point a minute, and a mine is full of their miners
    int MiddleHands = 2;
    int TowerHands = 6;  // stay at a tower of theirs until it burns
    int GraveyardHands = 4;
    int RecallHands = 5;  // the fewest that ride back to a place of ours
    int CaptainHands = 20;
    int CaptainLeast = 8;             // gathered before his house, then they go in: he kills fewer one by one
    int CaptainGuards = 10;           // ride back when ours calls and nobody has seen how many are there; 0: never
    int Healers = 3;                  // with those who go for a captain or a boss
    int TowersForBoss = 2;            // burnt before the boss is worth a try: each takes strength from him
    size_t Window = 2;                // so many of their places are attacked at a time
    float FirmYards = 0.0f;           // while the time of one runs, the next is no farther from it; 0: anywhere
    float BossShare = 0.5f;           // of the side, gathered before it goes in
    uint32_t CaptainWaitsMs = 90000;  // of the group for the rest of it, three waves
    float RecallMost = 0.334f;        // of the side, for one place of ours
    bool TowersFirst = false;         // of their places: only a burnt tower costs them reinforcements
    bool RecallsAsOne = false;        // all who ride back go for one place after the other
    bool RecallsTogether = false;     // who rides back waits near the place for the rest of his group (WaitForRest)
    uint8_t RecallsRideOn = 0;        // Task::RideOn of who rides back: they fight at the place, not on the way
    // Reinforcements: when what is under attack would leave no more, half the side rides back
    uint32_t FewLeft = 75;
    bool LastAll = true;  // then that half goes at once, shared by all that is in danger, and before their boss
};

// The captain's group before his house, from one look at the match to the next
struct Gathering
{
    std::optional<uint32_t> FirstMs;  // the first one came
    bool WentIn = false;              // they go on until too few of them are left
    uint32_t NotBeforeMs = 0;         // too few came: until then nobody goes for him
};

namespace Detail
{
constexpr float WORTH_LAST_TOWER = 80.0f;  // near the end; our captain is worth as much then
constexpr float WORTH_BOSS = 75.0f;
constexpr float WORTH_OUR_CAPTAIN = 73.0f;  // his death costs more than a tower
constexpr float WORTH_TOWER_BACK = 72.0f;
constexpr float WORTH_HOLD_TOWER = 70.0f;
constexpr float WORTH_GRAVEYARD_BACK = 62.0f;
constexpr float WORTH_HOLD_GRAVEYARD = 60.0f;
constexpr float WORTH_MINE = 55.0f;
constexpr float WORTH_MIDDLE = 52.0f;
constexpr float WORTH_CAPTAIN = 48.0f;
constexpr float WORTH_ATTACK = 40.0f;
constexpr uint32_t COST_TOWER = 75;  // reinforcements
constexpr uint32_t COST_CAPTAIN = 100;
constexpr float NEAR_BOSS = 200.0f;
constexpr float NEAR_CAPTAIN = 125.0f;      // his house and the way up to it
constexpr float CAPTAIN_HOLDS_OUT = 60.0f;  // seconds, about
constexpr float AT_BOSS = 20.0f;            // nearer than any rally point

class Planner
{
public:
    Planner(SideState const& state, Field const& field, Rules const& rules, Gathering& gathering)
        : _state(state),
          _field(field),
          _rules(rules),
          _gathering(gathering),
          _hands(static_cast<int>(std::count_if(state.Members.begin(), state.Members.end(),
                                                [](Member const& member) { return !member.Led; })))
    {
    }

    std::vector<Task> Run()
    {
        if (!_hands)
        {
            _gathering.WentIn = false;
            return {};
        }

        if (_rules.RecallsAsOne)
            WinBackAsOne();
        else
        {
            for (Node const& node : _field.Ours)
                WinBack(node);
        }

        SaveCaptain();
        ShareLast();
        if (_rules.MineHands && !_field.MineIsOurs)
            Add(TaskKind::Take, MINE, _field.Mine, Share(_rules.MineHands), 1, WORTH_MINE);

        TakeMiddle();
        for (Node const& node : _field.Theirs)
        {
            // Taken by us before, and they want it back
            if (node.Owner == Side::Us)
                WinBack(node);
            else
                Hold(node);
        }

        if (GoesForBoss())
        {
            _gathering.WentIn = false;
            AddBoss();
        }
        else
            Attack();

        return std::move(_tasks);
    }

private:
    // Numbers are for forty a side
    int Share(int hands) const
    {
        constexpr int full = 40;
        return std::max(1, (hands * _hands + full / 2) / full);
    }

    Task& Add(TaskKind kind, PlaceId place, Point const& at, int wanted, int least, float worth)
    {
        Task task;
        task.Key.Kind = kind;
        task.Key.Place = place;
        task.At = at;
        task.Wanted = static_cast<uint8_t>(std::clamp(wanted, 1, _hands));
        task.Least = static_cast<uint8_t>(std::clamp<int>(least, 1, task.Wanted));
        task.Worth = worth;
        task.End = TaskEnd::Turned;
        _tasks.push_back(std::move(task));
        return _tasks.back();
    }

    int Foes(Point const& at) const { return _state.Enemies(at).Number; }

    // How long until so many of ours can be there
    float SecondsFor(Point const& at, int hands) const
    {
        std::vector<float> ways;
        for (Member const& member : _state.Members)
        {
            if (!member.Led)
                ways.push_back(SecondsTo(_state, member, at));
        }

        std::sort(ways.begin(), ways.end());
        return ways[std::clamp<int>(hands, 1, static_cast<int>(ways.size())) - 1];
    }

    void TakeMiddle()
    {
        Node const& node = _field.Middle;
        if (node.Owner == Side::Us || node.Assault == Side::Us)
        {
            WinBack(node);
            return;
        }

        int const usual = Share(_rules.MiddleHands);
        int const hands = std::max(usual, Foes(node.At) + 1);
        if (hands <= 2 * usual)
            Add(TaskKind::Take, node.Id, node.At, hands, 1, WORTH_MIDDLE);
    }

    // Five for each of three places meet the same enemies one after the other
    void WinBackAsOne()
    {
        auto const before = static_cast<std::ptrdiff_t>(_tasks.size());
        for (Node const& node : _field.Ours)
            WinBack(node);

        // Who holds a place we are taking back stays there
        auto const isHeld = [](Task const& task) { return task.Key.Kind == TaskKind::HoldAssault; };
        auto const first = std::stable_partition(_tasks.begin() + before, _tasks.end(), isHeld);
        if (std::distance(first, _tasks.end()) < 2)
            return;

        // A tower before a graveyard, then the one whose time runs out first: those behind it can still be reached.
        // One that is theirs already has no time left to run
        auto const turnsAt = [](Task const& task)
        { return task.EndsAtMs ? task.EndsAtMs : std::numeric_limits<uint32_t>::max(); };
        auto const next =
            std::ranges::min_element(first, _tasks.end(), [&](Task const& a, Task const& b)
                                     { return std::pair(-a.Worth, turnsAt(a)) < std::pair(-b.Worth, turnsAt(b)); });
        std::iter_swap(first, next);
        _tasks.erase(first + 1, _tasks.end());
    }

    // What is under attack counts as lost: with two towers attacked the match hangs on them earlier than with one.
    // "More" is what else falls. Our captain's call comes and goes, so it must not decide whether the end is near
    bool HangsOnIt(uint32_t more = 0) const
    {
        auto const isAttacked = [](Node const& node)
        { return node.Tower && !node.Burnt && node.Assault == Side::Them; };
        uint32_t const cost = COST_TOWER * static_cast<uint32_t>(std::ranges::count_if(_field.Ours, isAttacked));
        return _field.Left <= _rules.FewLeft + cost + more;
    }

    // Near the end half the side saves what would cost most of what is left; the other half goes on. Only what somebody
    // is sent to counts: a place that cannot be saved must not take its part of the half
    void ShareLast()
    {
        auto const isLast = [](Task const& task)
        { return task.Key.Kind == TaskKind::Relieve && task.Worth == WORTH_LAST_TOWER; };
        int const inDanger = static_cast<int>(std::ranges::count_if(_tasks, isLast));
        for (Task& task : _tasks)
        {
            if (!isLast(task))
                continue;

            int share = std::max(_hands / 2 / inDanger, 1);
            if (task.Key.Place == OUR_CAPTAIN)
            {
                // One enemy alone can make him call: until somebody sees how many they are, a quarter at the most
                share = std::min(share, std::max(_hands / 4, 1));
                if (Foes(task.At) || share <= task.Wanted || SecondsFor(task.At, share) > CAPTAIN_HOLDS_OUT)
                    continue;

                task.Least = static_cast<uint8_t>((share + 1) / 2);
            }
            else
            {
                // The last of them may come too late: then as many as are there in time
                while (share > task.Wanted && !InTime(task.At, share, task.EndsAtMs))
                    --share;

                if (share <= task.Wanted)
                    continue;
            }

            task.Wanted = static_cast<uint8_t>(share);
        }
    }

    bool InTime(Point const& at, int hands, uint32_t turnsAtMs) const
    {
        constexpr float toTurnIt = 12.0f;
        float const left = turnsAtMs > _state.NowMs ? (turnsAtMs - _state.NowMs) / SECOND_MS : 0.0f;
        return SecondsFor(at, hands) + toTurnIt <= left;
    }

    void WinBack(Node const& node)
    {
        if (node.Burnt || (node.Owner == Side::Us && node.Assault != Side::Them))
            return;

        if (node.Assault == Side::Us)
        {
            Hold(node);
            return;
        }

        int const hands = std::max(Share(_rules.RecallHands), Foes(node.At) + 1);
        // More than a third of the side for one place loses more than the place, until the match hangs on it
        int const usual = static_cast<int>(static_cast<float>(_hands) * _rules.RecallMost);
        bool const isLast = node.Tower && HangsOnIt();
        int const most = isLast ? std::max(_hands / 2, usual) : usual;
        if (hands > std::max(most, Share(_rules.RecallHands)))
            return;

        if (node.Tower && !InTime(node.At, hands, node.TurnsAtMs))
            return;

        // The least are those needed for whom somebody saw; nobody may have seen how many hold it
        Task& task = Add(TaskKind::Relieve, node.Id, node.At, hands, hands,
                         isLast && _rules.LastAll ? WORTH_LAST_TOWER
                         : node.Tower             ? WORTH_TOWER_BACK
                                                  : WORTH_GRAVEYARD_BACK);
        task.EndsAtMs = node.TurnsAtMs;
        task.End = TaskEnd::Relieved;
        task.Together = _rules.RecallsTogether;
        task.RideOn = _rules.RecallsRideOn;
    }

    void SaveCaptain()
    {
        bool const isLast = _rules.LastAll && HangsOnIt(COST_CAPTAIN);
        if ((!_rules.CaptainGuards && !isLast) || !_field.OurCaptain || !_field.CaptainCalls)
            return;

        Point const& at = *_field.OurCaptain;
        int const foes = Foes(at);
        int const usual = Share(std::max(_rules.CaptainGuards, _rules.RecallHands));
        int const hands = foes ? std::max(foes + 1, Share(_rules.RecallHands)) : usual;
        int const most = std::max(_hands / 2, 1);
        if (hands > most || SecondsFor(at, hands) > CAPTAIN_HOLDS_OUT)
            return;

        Task& task = Add(TaskKind::Relieve, OUR_CAPTAIN, at, hands, (hands + 1) / 2,
                         isLast ? WORTH_LAST_TOWER : WORTH_OUR_CAPTAIN);
        task.End = TaskEnd::Relieved;
        task.Together = true;
    }

    void Hold(Node const& node)
    {
        if (node.Assault != Side::Us)
            return;

        int const usual = Share(node.Tower ? _rules.TowerHands : _rules.GraveyardHands);
        Task& task = Add(TaskKind::HoldAssault, node.Id, node.At,
                         std::clamp(Foes(node.At) + 1, usual, std::max(usual, 2 * usual)), 1,
                         node.Tower ? WORTH_HOLD_TOWER : WORTH_HOLD_GRAVEYARD);
        task.EndsAtMs = node.TurnsAtMs;
    }

    bool GoesForBoss() const
    {
        if (!_field.Boss)
            return false;

        int const burnt = static_cast<int>(
            std::count_if(_field.Theirs.begin(), _field.Theirs.end(), [](Node const& node) { return node.Burnt; }));
        return burnt >= _rules.TowersForBoss || Goals().empty();
    }

    // Their places that still stand and that nobody of ours works on
    std::vector<Node> Goals() const
    {
        std::vector<Node> goals;
        for (Node const& node : _field.Theirs)
        {
            if (!node.Burnt && node.Owner != Side::Us && node.Assault != Side::Us)
                goals.push_back(node);
        }

        if (_rules.TowersFirst)
            std::ranges::stable_partition(goals, [](Node const& node) { return node.Tower; });

        return goals;
    }

    void AddGroup(PlaceId place, Point const& at, int wanted, int least, float worth)
    {
        Task& task = Add(TaskKind::BossGroup, place, at, wanted, least, worth);
        task.Together = true;
        task.Fits.push_back({ABILITY_STURDY, ABILITY_HEALER});
        task.Fits.insert(task.Fits.end(), std::max(Share(_rules.Healers), 1), Fit{ABILITY_HEALER, 0});
    }

    // Enough of ours are gathered near him; once they fight they go on when some of them have fallen
    template <typename Counts>
    bool GoesIn(Point const& at, float yards, int needed, Counts const& counts) const
    {
        auto const within = [&](float radius)
        {
            return static_cast<int>(
                std::ranges::count_if(_state.Members, [&](Member const& member)
                                      { return member.Alive && counts(member) && Straight(member.At, at) <= radius; }));
        };
        int const gathered = within(yards);
        return gathered >= needed || (within(AT_BOSS) && 2 * gathered >= needed);
    }

    void AddBoss()
    {
        int const needed = std::max(1, static_cast<int>(static_cast<float>(_hands) * _rules.BossShare));
        // All who have nothing better go
        AddGroup(
            BOSS,
            GoesIn(*_field.Boss, NEAR_BOSS, needed, [](Member const&) { return true; }) ? *_field.Boss : _field.Rally,
            _hands, needed, WORTH_BOSS);
    }

    // Of their places whose time runs for us the one that turns last
    Task* Newest()
    {
        Task* newest = nullptr;
        for (Task& task : _tasks)
        {
            bool const isTheirs =
                std::ranges::any_of(_field.Theirs, [&](Node const& node) { return node.Id == task.Key.Place; });
            if (isTheirs && task.Key.Kind == TaskKind::HoldAssault && (!newest || task.EndsAtMs > newest->EndsAtMs))
                newest = &task;
        }

        return newest;
    }

    void GoForCaptain()
    {
        bool const wentIn = std::exchange(_gathering.WentIn, false);
        if (!_field.Captain || _state.NowMs < _gathering.NotBeforeMs)
            return;

        int const hands = Share(_rules.CaptainHands);
        // The group may be no more than half of whom it wants
        int const half = std::max(hands / 2, 1);
        int const needed = std::min(Share(_rules.CaptainLeast), half);
        int const bots = static_cast<int>(
            std::ranges::count_if(_state.Members, [](Member const& member) { return !member.Led && !member.Human; }));
        // Persons go where they like: without enough others the group would wait for them
        if (bots < std::min(hands, 2 * needed + 1))
            return;

        TaskKey key;
        key.Kind = TaskKind::BossGroup;
        key.Place = CAPTAIN;
        // The tower beside his house has its own group
        auto const isOfGroup = [&](Member const& member) { return member.Human || member.Holds == key; };
        auto const isSent = [&](Member const& member) { return member.Holds == key; };
        int const fewest = (needed + 1) / 2;
        _gathering.WentIn = GoesIn(*_field.Captain, NEAR_CAPTAIN, wentIn ? fewest : needed, isOfGroup);
        if (_gathering.WentIn || !GoesIn(*_field.Captain, NEAR_CAPTAIN, 1, isSent))
            _gathering.FirstMs.reset();
        else if (!_gathering.FirstMs)
            _gathering.FirstMs = _state.NowMs;
        else if (_state.NowMs - *_gathering.FirstMs >= _rules.CaptainWaitsMs)
        {
            // Worthier tasks have taken the others
            if (!GoesIn(*_field.Captain, NEAR_CAPTAIN, fewest, isOfGroup))
            {
                _gathering = {};
                _gathering.NotBeforeMs = _state.NowMs + 2 * _rules.CaptainWaitsMs;
                return;
            }

            _gathering = {};
            _gathering.WentIn = true;
        }

        AddGroup(CAPTAIN, _gathering.WentIn ? *_field.Captain : _field.CaptainRally, hands, half, WORTH_CAPTAIN);
    }

    void Attack()
    {
        GoForCaptain();
        std::vector<Node> goals = Goals();
        int free = _hands;
        for (Task const& task : _tasks)
            free -= task.Wanted;

        // Whoever goes on too early meets their whole side alone, and those who stay lose the place again
        if (Task* const held = Newest(); held && _rules.FirmYards > 0.0f)
        {
            std::erase_if(goals, [&](Node const& node) { return Straight(node.At, held->At) > _rules.FirmYards; });
            if (goals.empty() && free > 0)
                held->Wanted = static_cast<uint8_t>(held->Wanted + free);
        }

        size_t const count = std::min(_rules.Window, goals.size());
        for (size_t i = 0; i < count && free > 0; ++i)
        {
            int const size = (free + static_cast<int>(count - i) - 1) / static_cast<int>(count - i);
            Task& task = Add(TaskKind::Take, goals[i].Id, goals[i].At, size, 1, WORTH_ATTACK - static_cast<float>(i));
            task.End = TaskEnd::Assaulted;
            task.Together = true;
            free -= size;
        }
    }

    SideState const& _state;
    Field const& _field;
    Rules const& _rules;
    Gathering& _gathering;
    int const _hands;
    std::vector<Task> _tasks;
};
}  // namespace Detail

inline std::vector<Task> Tasks(SideState const& state, Field const& field, Rules const& rules, Gathering& gathering)
{
    return Detail::Planner(state, field, rules, gathering).Run();
}
}  // namespace BgSide::Alterac

#endif
