/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_SIDETASKS_H
#define PLAYERBOTS_SIDETASKS_H

#include "SideAim.h"
#include "SideTypes.h"

// From the state of a match to the list of tasks with their numbers. One rule for every map: what differs between the
// maps is a row of numbers (MapRules) and the tasks a map adds itself (SideState::Extra).
namespace BgSide
{
struct MapRules
{
    uint8_t QuietGuards = 2;
    uint8_t OnlyPlaceGuards = 3;
    uint8_t SmallSide = 8;  // below it one guard is enough and a group may be of any size
    uint8_t GroupLeast = 4;
    uint8_t UnseenForce = 3;  // how many we expect where an assault runs and nobody of ours is left to count
    uint8_t HomeGuards = 3;   // at our own flag
    uint8_t LeadHomeGuards = 4;
    // So many stay at our flag while our own carrier is on its way home and nobody is known to threaten it; the others
    // go to meet the carrier. 0: all stay
    uint8_t MeetGuards = 0;
    uint8_t Runners = 3;  // for a flag: the carrier, a healer, one who controls
    uint8_t Escorts = 2;
    uint8_t TakeSpare = 0;      // Task::Spare of their flag
    bool FittestTakes = false;  // Task::FittestTakes of their flag at its stand
    bool CarrierTools = true;   // Task::Tools
    bool CarrierTurns = false;  // Task::Turns
    uint8_t CarrierWaits = 0;   // Task::WaitsFor
    uint8_t Muster = 0;         // so many wait for each other before they go for their flag (SideMuster.h); 0: nobody
    uint8_t MusterSeconds = 20;
    uint8_t MusterKeeps = 0;  // who has fewer on the way with it turns back to the point (SideMuster.h). 0: never
    // So do those who go after the carrier of our flag, once it has crossed the middle. 1: always, 2: while both are
    // out
    uint8_t MusterHunt = 0;
    std::optional<Point> MusterAt;
    bool MusterHome = false;  // MusterAt is on the own terrace, not in the field (Warsong)
    // Who goes for a flag and is not in a fight yet turns back to the muster point before so many enemies more than
    // ours (SideMuster.h). 0: never
    uint8_t Shuns = 0;
    bool OneLane = false;       // who goes for their flag crosses the field on one way
    uint8_t Lane = ANY_LANE;    // that one
    bool QuietLane = false;     // our carrier takes the way with the fewest enemies the side knows of
    uint8_t CarryLane = ANY_LANE;
    uint8_t Hunters = 4;        // after the carrier of our flag
    uint8_t FallenHands = 2;    // at a flag that lies on the ground
    bool EscortsStick = false;  // Task::Sticks of the escorts
    bool RestEscorts = false;   // on a map without places: who is left goes with our carrier, else to the middle
    bool Trades = false;        // there: with ours out and theirs at home, who is left goes for theirs, else after ours
    uint8_t EscortsBothOut = 2;  // while both flags are out
    uint8_t EscortsPressing = 1;
    uint8_t EscortsKeeping = 4;    // with a lead
    uint8_t PressMinutes = 8;      // both flags out for so long: at ten a carrier begins to take more damage
    uint8_t Groups = 2;            // at most so many at a time go for places
    // Which places get help. 0: none, their guards are on their own; 1: all; 2: those that are changing hands; 3: those
    // that still stand
    uint8_t Reliefs = 1;
    // So many enemies more than ours at a place that gets no help, and nobody is sent there to guard it. 0: guards stay
    uint8_t Yields = 0;
    bool GoesOn = false;           // whether a side that holds enough places and leads still takes more
    bool ClosesLost = false;       // after an attack that failed no group goes there for a wave (SideLosses.h)
    bool WaitForRest = false;      // a group for a place closes up before it goes in (SideGroups.h)
    uint8_t RideOn = 0;            // Task::RideOn of the tasks at a place
    bool Presses = false;          // Task::Presses of the tasks at a place
    uint8_t PlacesForFlag = 0;     // held before a flag is worth the trip
    bool RestForFlag = false;      // who has nothing else to do goes for a flag of nobody, also before that
    uint8_t MostForFlag = 0;       // of those: the others stay near the places. 0: all go
    // So many keep the stand of a flag that belongs to nobody, also while it is away: who stands there when it comes
    // back takes it. 0: they go once it is there
    uint8_t MiddleHands = 0;
    uint8_t Company = 0;           // of those who go far so many set out together (SideCompany.h); 0: each alone
    uint8_t Variant = 0;           // for a test match on a map with its own rules: another set of their numbers
    float KillSeconds = 22.0f;     // one player needs for one other
    float CastSeconds = 8.0f;      // of the capture
    float AssaultSeconds = 60.0f;  // until a place turns; 0 where heads are counted instead
    float HeadSeconds = 60.0f;     // there: until a place turns with one enemy more than ours
    float GoalStick = 200.0f;      // yards another goal must be nearer by to replace the one under way
    float FoeYards = 0.0f;         // of way a group goes further for each enemy known there less than at another place
    bool BothOut = false;          // both flags have left their stands: a fallen one is part of the same hunt
    Point Middle;                  // where a reserve waits on a map without places
};

namespace Detail
{
constexpr float WORTH_CARRY = 100.0f;
constexpr float WORTH_ESCORT = 90.0f;
constexpr float WORTH_WIN_BACK = 80.0f;
constexpr float WORTH_DROPPED = 78.0f;
constexpr float WORTH_RELIEVE = 70.0f;
constexpr float WORTH_GUARD = 60.0f;
constexpr float WORTH_MIDDLE = 58.0f;
constexpr float WORTH_HOLD = 50.0f;
constexpr float WORTH_RECOVER = 45.0f;
constexpr float WORTH_TAKE = 40.0f;
constexpr float WORTH_RESERVE = 10.0f;
constexpr uint32_t RESERVE_MS = 30000;
constexpr uint8_t HOLD_LEAST = 2;
constexpr int LEAST_TO_GUARD = 3;
constexpr int MOST_HEADS = 5;  // more enemies than this turn a place no faster

inline std::vector<Fit> FitsFor(TaskKey const& key, bool headsCount)
{
    constexpr Fit guard = {ABILITY_STEALTH | ABILITY_RANGED | ABILITY_INTERRUPTS, 0};
    // Where heads turn a place, who hides does not count, and who lives longest holds it longest
    constexpr Fit holder = {ABILITY_STURDY, ABILITY_HEALER};
    constexpr Fit healer = {ABILITY_HEALER, 0};
    constexpr Fit helper = {ABILITY_FREES | ABILITY_CONTROLS, ABILITY_HEALER};
    constexpr Fit carrier = {ABILITY_STURDY | ABILITY_QUICK, ABILITY_HEALER};
    constexpr Fit hunter = {ABILITY_SLOWS | ABILITY_BURST, 0};
    switch (key.Kind)
    {
        case TaskKind::Guard:
            return headsCount && key.Place != NO_PLACE ? std::vector<Fit>{holder, holder}
                                                       : std::vector<Fit>{guard, guard};
        case TaskKind::Take:
            return key.AboutFlag ? std::vector<Fit>{carrier, healer, helper} : std::vector<Fit>{healer};
        case TaskKind::Escort:
            return {healer, helper};
        case TaskKind::Recover:
            return {hunter, healer, hunter};
        default:
            return {};
    }
}

class Lister
{
public:
    Lister(SideState const& state, MapRules const& rules, Aim const& aim) : _state(state), _rules(rules), _aim(aim)
    {
        // Who carries is busy with that, led or not
        for (Member const& member : state.Members)
            _hands += !member.Led || IsCarrier(member);
        _small = _hands < rules.SmallSide;
        for (Place const& place : state.Places)
            _held += place.Owner == Side::Us && place.Assault != Side::Them;
    }

    std::vector<Task> Run()
    {
        _tasks = _state.Extra;
        for (Task& task : _tasks)
            task.Least = std::max<uint8_t>(task.Least, 1);
        for (Place const& place : _state.Places)
            AddPlace(place);
        for (Flag const& flag : _state.Flags)
            AddFlag(flag);
        KeepMiddle();
        AddSpare();
        Fill();
        for (Task& task : _tasks)
        {
            task.RideOn = task.Key.Place != NO_PLACE ? _rules.RideOn : 0;
            task.Presses = task.Key.Place != NO_PLACE && _rules.Presses;
        }
        return std::move(_tasks);
    }

private:
    uint8_t FriendsAt(Point const& point) const
    {
        uint8_t friends = 0;
        for (Member const& member : _state.Members)
            friends += member.Alive && Straight(member.At, point) <= AT_PLACE;
        return friends;
    }

    // Those of ours who work at this place and have arrived
    int WorkersAt(Place const& place) const
    {
        return static_cast<int>(std::count_if(_state.Members.begin(), _state.Members.end(),
                                              [&](Member const& member)
                                              {
                                                  return member.Alive && member.Holds &&
                                                         member.Holds->Place == place.Id &&
                                                         Straight(member.At, place.At) <= AT_PLACE;
                                              }));
    }

    // Those already sent to relieve this place
    int SentTo(TaskKey const& relief) const
    {
        return static_cast<int>(std::count_if(_state.Members.begin(), _state.Members.end(),
                                              [&](Member const& member) { return member.Holds == relief; }));
    }

    bool IsCarrier(Member const& member) const
    {
        return std::any_of(_state.Flags.begin(), _state.Flags.end(), [&](Flag const& flag)
                           { return flag.CarriedBy == Side::Us && flag.Carrier == member.Id; });
    }

    // Bound to a held place: its guards do not count as help for another
    bool Bound(Member const& member) const
    {
        for (Place const& place : _state.Places)
            if (place.Owner == Side::Us && place.Assault != Side::Them && Straight(member.At, place.At) <= AT_PLACE)
                return FriendsAt(place.At) <= _rules.QuietGuards;
        return false;
    }

    std::vector<float> HelpTo(Point const& point) const
    {
        std::vector<float> seconds;
        for (Member const& member : _state.Members)
            if (!member.Led && !(member.Alive && Straight(member.At, point) <= AT_PLACE) && !Bound(member))
                seconds.push_back(SecondsTo(_state, member, point));
        std::sort(seconds.begin(), seconds.end());
        return seconds;
    }

    static bool InTime(std::vector<float> const& help, int count, float within)
    {
        return count <= 0 || (static_cast<size_t>(count) <= help.size() && help[count - 1] <= within);
    }

    // What the other held places need stays with them
    int Spare(Point const& point) const
    {
        int elsewhere = 0;
        for (Place const& place : _state.Places)
            if (place.Owner == Side::Us && place.Assault != Side::Them && Straight(place.At, point) > AT_PLACE)
                ++elsewhere;
        return static_cast<int>(_hands) - elsewhere * QuietGuards();
    }

    // One or two alone win nothing by standing guard
    int Quiet(int full) const { return _hands < LEAST_TO_GUARD ? 0 : _small ? 1 : full; }
    int QuietGuards() const { return Quiet(_rules.QuietGuards); }

    Task& Add(TaskKind kind, Point const& at, int wanted, int least, float worth, TaskEnd end)
    {
        Task task;
        task.Key.Kind = kind;
        task.At = at;
        task.Wanted = static_cast<uint8_t>(std::clamp<int>(wanted, 1, std::numeric_limits<uint8_t>::max()));
        task.Least = static_cast<uint8_t>(std::clamp<int>(least, 1, task.Wanted));
        task.Worth = worth;
        task.End = end;
        _tasks.push_back(task);
        return _tasks.back();
    }

    // Whether the enemies at a place of ours can be beaten, and with how many: before our guards there are down and
    // the capture is through, or, later but before it turns, by those who come alone. 0: let it go.
    int Relief(Point const& point, TaskKey const& relief, int enemies, float seconds) const
    {
        int const friends = FriendsAt(point);
        std::vector<float> const help = HelpTo(point);
        int const missing = enemies + 1 - friends;
        if (enemies + 1 > Spare(point))
            return 0;
        float const guardsLive = friends * _rules.KillSeconds / static_cast<float>(enemies);
        int const alone = std::min<int>(friends, _rules.QuietGuards) + enemies + 1;
        bool const inTime = InTime(help, missing, std::min(seconds, guardsLive + _rules.CastSeconds));
        bool const canStill = alone <= Spare(point) && InTime(help, enemies + 1, seconds);
        int const fresh = inTime ? enemies + 1 : canStill ? alone : 0;
        // A relief under way goes on, and keeps its number, while the enemies stay
        if (int const sent = SentTo(relief); sent >= enemies)
            return std::clamp(std::max(sent, fresh), enemies + 1, enemies + 1 + _rules.QuietGuards);
        return fresh;
    }

    // Seconds a place of ours lasts from the first enemy there
    float HoldsOut(int more) const
    {
        return _rules.AssaultSeconds > 0.0f ? _rules.CastSeconds + _rules.AssaultSeconds
                                            : _rules.HeadSeconds / static_cast<float>(std::clamp(more, 1, MOST_HEADS));
    }

    void AddPlace(Place const& place)
    {
        int const enemies = _state.Enemies(place.At).Number;
        int const friends = FriendsAt(place.At);
        TaskKey relief;
        relief.Kind = TaskKind::Relieve;
        relief.Place = place.Id;
        float const turnsIn =
            place.TurnsAtMs > _state.NowMs ? (place.TurnsAtMs - _state.NowMs) / SECOND_MS : _rules.AssaultSeconds;

        if (place.Assault == Side::Us)
        {
            int const workers = std::max<int>(HOLD_LEAST, WorkersAt(place));
            bool const canMatch =
                enemies + 1 <= Spare(place.At) && InTime(HelpTo(place.At), enemies + 1 - friends, turnsIn);
            Task& task = Add(TaskKind::HoldAssault, place.At, canMatch ? std::max(workers, enemies + 1) : workers,
                             std::max(QuietGuards(), 1), WORTH_HOLD * place.Worth, TaskEnd::Turned);
            task.Key.Place = place.Id;
            task.EndsAtMs = place.TurnsAtMs;
            return;
        }
        if (place.Owner != Side::Us)
            return;

        if (place.Assault == Side::Them)
        {
            int const force = enemies || friends ? std::max(enemies, 1) : _rules.UnseenForce;
            bool const helps = _rules.Reliefs == 1 || _rules.Reliefs == 2;
            if (int const wanted = helps ? Relief(place.At, relief, force, turnsIn) : 0)
            {
                Task& task =
                    Add(TaskKind::Relieve, place.At, wanted, force, WORTH_WIN_BACK * place.Worth, TaskEnd::Relieved);
                task.Key.Place = place.Id;
                task.EndsAtMs = place.TurnsAtMs;
                task.Together = true;
            }
            return;
        }

        int const quiet = _held == 1 ? Quiet(_rules.OnlyPlaceGuards) : QuietGuards();
        bool const helps = enemies && (_rules.Reliefs == 1 || _rules.Reliefs == 3);
        int const wanted = helps ? Relief(place.At, relief, enemies, HoldsOut(enemies - friends)) : 0;
        if (wanted > quiet)
        {
            Task& task =
                Add(TaskKind::Relieve, place.At, wanted, enemies, WORTH_RELIEVE * place.Worth, TaskEnd::Relieved);
            task.Key.Place = place.Id;
            return;
        }
        if (!quiet || (_rules.Yields && enemies >= friends + _rules.Yields))
            return;
        // Quiet, held as it is, or let go: the guards stay, delay and call
        Task& task = Add(TaskKind::Guard, place.At, quiet, 1, WORTH_GUARD * place.Worth, TaskEnd::PlaceLost);
        task.Key.Place = place.Id;
    }

    void MarkFlag(Task& task, Flag const& flag, uint32_t endsAtMs = 0)
    {
        task.Key.AboutFlag = true;
        if (task.Key.Kind == TaskKind::Take)
            task.Lane = _rules.Lane;
        else if (task.Key.Kind == TaskKind::Carry)
            task.Lane = _rules.CarryLane;
        task.Sticks = _rules.EscortsStick && task.Key.Kind == TaskKind::Escort;
        task.Turns = _rules.CarrierTurns && task.Key.Kind == TaskKind::Carry;
        task.WaitsFor = task.Key.Kind == TaskKind::Carry ? _rules.CarrierWaits : 0;
        task.Tools = _rules.CarrierTools && task.Key.Kind == TaskKind::Carry;
        task.FittestTakes = _rules.FittestTakes && task.Key.Kind == TaskKind::Take;
        task.Key.FlagOf = flag.Owner;
        task.EndsAtMs = endsAtMs;
    }

    // Enough for the defenders seen there. A middle group that has the field to itself goes along, and stays with the
    // runners while it lives.
    int RunnersFor(Flag const& flag) const
    {
        int runners = std::max<int>(_rules.Runners, _state.Enemies(flag.At).Number + 1);
        bool const oursIsHome = std::any_of(_state.Flags.begin(), _state.Flags.end(), [](Flag const& other)
                                            { return other.Owner == Side::Us && other.State == FlagState::Home; });
        if (!_state.Places.empty() || !oursIsHome)
            return runners;
        TaskKey const take = {TaskKind::Take, NO_PLACE, flag.Owner, true};
        int const sent = SentTo(take);
        int const middle = FriendsAt(_rules.Middle);
        if (sent <= _rules.Runners && middle >= _rules.GroupLeast && middle >= 2 * _state.Enemies(_rules.Middle).Number)
            return std::max(runners, sent + middle);
        return std::max(runners, sent);
    }

    // While our own carrier has the flag it needs its escorts, and the stand its next takers
    void KeepMiddle()
    {
        if (!_rules.MiddleHands || _held < _rules.PlacesForFlag)
            return;

        for (Flag const& flag : _state.Flags)
        {
            if (flag.Owner != Side::Nobody || flag.State == FlagState::Dropped)
                continue;

            bool const theyHaveIt = flag.State == FlagState::Carried && flag.CarriedBy == Side::Them;
            int const foes = _state.Enemies(theyHaveIt ? flag.At : _rules.Middle).Number;
            int const hands = std::max<int>(_rules.MiddleHands, std::min(foes + 1, 2 * _rules.MiddleHands));
            for (Task& task : _tasks)
            {
                if (task.Key.AboutFlag && task.Key.Kind == (theyHaveIt ? TaskKind::Recover : TaskKind::Take))
                {
                    task.Wanted = static_cast<uint8_t>(std::max<int>(task.Wanted, hands));
                    task.Worth = WORTH_MIDDLE;
                    return;
                }
            }

            Task& task = Add(TaskKind::Take, _rules.Middle, hands, 1, WORTH_MIDDLE, TaskEnd::FlagTaken);
            MarkFlag(task, flag);
            task.Together = true;
            return;
        }
    }

    void AddFlag(Flag const& flag)
    {
        bool const ours = flag.Owner == Side::Us;
        bool const worthATrip = _held >= _rules.PlacesForFlag;
        switch (flag.State)
        {
            case FlagState::Home:
            {
                if (!ours)
                {
                    if (!worthATrip)
                        return;
                    Task& task = Add(TaskKind::Take, flag.At, RunnersFor(flag), _small ? 1 : _rules.Escorts, WORTH_TAKE,
                                     TaskEnd::FlagTaken);
                    MarkFlag(task, flag);
                    task.Together = true;
                    task.Spare = _aim.Kind == AimKind::MustScore ? 0 : _rules.TakeSpare;
                    return;
                }
                int const enemies = _state.Enemies(flag.At).Number;
                int guards = _aim.Kind == AimKind::MustScore  ? 1
                             : _aim.Kind == AimKind::KeepLead ? _rules.LeadHomeGuards
                                                              : _rules.HomeGuards;
                bool const oursComes =
                    std::any_of(_state.Flags.begin(), _state.Flags.end(), [](Flag const& other)
                                { return other.State == FlagState::Carried && other.CarriedBy == Side::Us; });
                if (_rules.MeetGuards && oursComes && !enemies)
                    guards = std::min<int>(guards, _rules.MeetGuards);

                int const quiet = Quiet(guards);
                TaskKey const relief = {TaskKind::Relieve, NO_PLACE, Side::Us, true};
                int const wanted =
                    enemies && _rules.Reliefs ? Relief(flag.At, relief, enemies, _rules.AssaultSeconds) : 0;
                bool const relieve = wanted > quiet;
                if (!relieve && !quiet)
                    return;
                MarkFlag(Add(relieve ? TaskKind::Relieve : TaskKind::Guard, flag.At, relieve ? wanted : quiet,
                             relieve ? enemies : 1, relieve ? WORTH_RELIEVE : WORTH_GUARD,
                             relieve ? TaskEnd::Relieved : TaskEnd::FlagTaken),
                         flag);
                return;
            }
            case FlagState::Carried:
            {
                if (flag.CarriedBy == Side::Us)
                {
                    MarkFlag(Add(TaskKind::Carry, flag.CarryTo.value_or(flag.At), 1, 1, WORTH_CARRY, TaskEnd::FlagHome),
                             flag);
                    int const foes = _state.Enemies(flag.At).Number;
                    MarkFlag(Add(TaskKind::Escort, flag.At, std::max<int>(_rules.Escorts, foes), 1, WORTH_ESCORT,
                                 TaskEnd::FlagHome),
                             flag);
                    return;
                }
                if (!ours && !worthATrip)
                    return;
                // With places on the map one group goes, else everyone who is left
                Task& task = Add(TaskKind::Recover, flag.At, _rules.Hunters, 1, WORTH_RECOVER, TaskEnd::FlagHome);
                MarkFlag(task, flag);
                task.Together = true;
                return;
            }
            case FlagState::Dropped:
                if (ours && _rules.BothOut)
                {
                    Task& hunt =
                        Add(TaskKind::Recover, flag.At, _rules.GroupLeast, 1, WORTH_DROPPED, TaskEnd::FlagHome);
                    MarkFlag(hunt, flag, flag.ReturnsAtMs);
                    hunt.Together = true;
                    return;
                }
                MarkFlag(Add(ours ? TaskKind::Recover : TaskKind::Take, flag.At, _rules.FallenHands, 1, WORTH_DROPPED,
                             ours ? TaskEnd::FlagHome : TaskEnd::FlagTaken),
                         flag, flag.ReturnsAtMs);
                return;
            case FlagState::Away:
                // It comes back to its stand: the guards wait there
                if (ours)
                    MarkFlag(Add(TaskKind::Guard, flag.At, _small ? 1 : _rules.HomeGuards, 1, WORTH_GUARD,
                                 TaskEnd::FlagTaken),
                             flag);
                return;
        }
    }

    int Free() const
    {
        int free = _hands;
        for (Task const& task : _tasks)
            free -= task.Wanted;
        return std::max(free, 0);
    }

    // What nobody else needs goes in one or two groups to the nearest goals, or waits as a reserve
    void AddSpare()
    {
        int const free = Free();
        if (!free)
            return;

        if (_state.Places.empty())
        {
            bool const oursIsOut = std::any_of(_state.Flags.begin(), _state.Flags.end(),
                                               [](Flag const& flag) {
                                                   return flag.Owner == Side::Us && (flag.State == FlagState::Carried ||
                                                                                     flag.State == FlagState::Dropped);
                                               });
            bool const theirsIsHome =
                std::any_of(_state.Flags.begin(), _state.Flags.end(),
                            [](Flag const& flag) { return flag.Owner == Side::Them && flag.State == FlagState::Home; });
            if (_rules.Trades && oursIsOut && theirsIsHome && GiveRest(TaskKind::Take, free))
                return;
            for (Task& task : _tasks)
                if (task.Together && task.Key.Kind == TaskKind::Recover)
                {
                    task.Wanted = static_cast<uint8_t>(task.Wanted + free);
                    return;
                }
            if (_aim.Kind == AimKind::MustScore)
                for (Task& task : _tasks)
                    if (task.Key.Kind == TaskKind::Take)
                    {
                        task.Wanted = static_cast<uint8_t>(task.Wanted + free);
                        task.Together = true;
                        return;
                    }
            if (_rules.RestEscorts && GiveRest(TaskKind::Escort, free))
                return;
            AddReserve(_rules.Middle, free);
            return;
        }

        bool const enough = _aim.Kind == AimKind::KeepLead && _aim.Places && _held >= _aim.Places;
        if ((!enough || _rules.GoesOn) && (free >= _rules.GroupLeast || _small))
            AddGroups(free);
        if (int const left = Free())
        {
            // Too few for a place of their own: they strengthen the middle
            if (_rules.MiddleHands && (GiveRest(TaskKind::Recover, left) || GiveRest(TaskKind::Take, left, true)))
                return;
            // A person who has no task cannot be sent: counted for the flag it would cost a place its bots
            int const bots = std::max(left - IdlePersons(), 0);
            int const goers = _rules.MostForFlag ? std::min<int>(bots, _rules.MostForFlag) : bots;
            // Too few would only fall one by one
            if (_rules.RestForFlag && (bots >= _rules.GroupLeast || _small) && SendForFlag(goers))
            {
                if (left > goers)
                    AddReserve(Centre(), left - goers);
                return;
            }

            AddReserve(Centre(), left);
        }
    }

    // Persons who fill none of the tasks so far and do not stand by the flag. Counted from where they are, not from
    // what they hold: that comes from the last pass, and the tasks would change with every one
    int IdlePersons() const
    {
        std::vector<int> open;
        for (Task const& task : _tasks)
            open.push_back(task.Key.Kind == TaskKind::Carry ? 0 : task.Wanted);  // the carrier's alone

        int idle = 0;
        for (Member const& member : _state.Members)
            if (member.Human && !member.Led && !IsCarrier(member) && !(member.Alive && FillsOne(member, open)))
                ++idle;
        return idle;
    }

    bool FillsOne(Member const& person, std::vector<int>& open) const
    {
        for (size_t t = 0; t < _tasks.size(); ++t)
        {
            bool const there = !person.Passing && Straight(person.At, _tasks[t].At) <= AT_PLACE;
            bool const onTheWay = person.Heading != NO_PLACE && person.Heading == _tasks[t].Key.Place;
            if (open[t] > 0 && (there || onTheWay))
            {
                --open[t];
                return true;
            }
        }
        return std::any_of(_state.Flags.begin(), _state.Flags.end(),
                           [&](Flag const& flag) {
                               return flag.Owner == Side::Nobody && !person.Passing &&
                                      Straight(person.At, flag.At) <= AT_PLACE;
                           });
    }

    // With a place to bring it to
    bool SendForFlag(int hands)
    {
        if (!_held || hands < 1)
            return false;

        for (Flag const& flag : _state.Flags)
        {
            if (flag.Owner != Side::Nobody)
                continue;
            if (flag.CarriedBy == Side::Us)
                return GiveRest(TaskKind::Escort, hands);
            bool const theyHaveIt = flag.State == FlagState::Carried;
            if (GiveRest(theyHaveIt ? TaskKind::Recover : TaskKind::Take, hands, true))
                return true;

            Task& task = Add(theyHaveIt ? TaskKind::Recover : TaskKind::Take, flag.At, hands, 1, WORTH_RESERVE,
                             theyHaveIt ? TaskEnd::FlagHome : TaskEnd::FlagTaken);
            MarkFlag(task, flag);
            task.Together = true;
            return true;
        }
        return false;
    }

    bool GiveRest(TaskKind kind, int free, bool ofFlag = false)
    {
        for (Task& task : _tasks)
            if (task.Key.Kind == kind && (!ofFlag || task.Key.AboutFlag))
            {
                task.Wanted = static_cast<uint8_t>(task.Wanted + free);
                return true;
            }
        return false;
    }

    void AddReserve(Point const& at, int wanted)
    {
        Task& task = Add(TaskKind::Reserve, at, wanted, 1, WORTH_RESERVE, TaskEnd::Time);
        task.EndsAtMs = _state.NowMs + RESERVE_MS;
        task.Together = true;
    }

    // The held place nearest to all others we hold
    Point Centre() const
    {
        Point centre = _state.Home;
        float best = std::numeric_limits<float>::max();
        for (Place const& place : _state.Places)
        {
            if (place.Owner != Side::Us || place.Assault == Side::Them)
                continue;
            float sum = 0.0f;
            for (Place const& other : _state.Places)
                if (other.Owner == Side::Us)
                    sum += _state.Way(place.At, other.At);
            if (sum < best)
            {
                best = sum;
                centre = place.At;
            }
        }
        return centre;
    }

    bool IsTasked(PlaceId place) const
    {
        return std::any_of(_tasks.begin(), _tasks.end(), [&](Task const& task) { return task.Key.Place == place; });
    }

    void AddGroups(int free)
    {
        struct Goal
        {
            Place const* At;
            float Cost;
            int Enemies;
        };
        std::vector<Goal> goals;
        for (Place const& place : _state.Places)
        {
            // One of ours without a task is let go: there is nothing to take before the enemy has
            if (IsTasked(place.Id) || (place.Owner == Side::Us && place.Assault != Side::Them))
                continue;
            TaskKey key;
            key.Kind = TaskKind::Take;
            key.Place = place.Id;
            float way = 0.0f;
            int counted = 0;
            bool underWay = false;
            for (Member const& member : _state.Members)
            {
                if (member.Led || Bound(member))
                    continue;
                way += SecondsTo(_state, member, place.At) * member.Speed;
                ++counted;
                underWay |= member.Holds == key;
            }
            float const mean = counted ? way / static_cast<float>(counted) : 0.0f;
            int const enemies = _state.Enemies(place.At).Number;
            goals.push_back({&place,
                             (mean + _rules.FoeYards * static_cast<float>(enemies)) / place.Worth -
                                 (underWay ? _rules.GoalStick : 0.0f),
                             enemies});
        }
        std::sort(goals.begin(), goals.end(), [](Goal const& a, Goal const& b) { return a.Cost < b.Cost; });

        int groups = std::clamp<int>(free / std::max<int>(_rules.GroupLeast, 1), 1, std::max<int>(_rules.Groups, 1));
        // Where an attack has just failed nobody goes while there is another goal, and all go to those
        auto const isClosed = [&](Goal const& goal)
        { return std::ranges::find(_state.Closed, goal.At->Id) != _state.Closed.end(); };
        if (std::ranges::any_of(goals, isClosed) && !std::ranges::all_of(goals, isClosed))
        {
            std::erase_if(goals, isClosed);
            groups = std::min(groups, static_cast<int>(goals.size()));
        }
        for (Goal const& goal : goals)
        {
            if (!groups || !free)
                return;
            int size = (free + groups - 1) / groups;
            // Two groups become one where one is not enough
            if (size <= goal.Enemies)
            {
                if (free <= goal.Enemies)
                    continue;
                size = goal.Enemies + 1;
                if (free - size < _rules.GroupLeast)
                {
                    size = free;
                    groups = 1;
                }
            }
            int const least = _small ? 1 : std::max<int>(_rules.GroupLeast, goal.Enemies + 1);
            Task& task = Add(TaskKind::Take, goal.At->At, size, least, WORTH_TAKE * goal.At->Worth,
                             _rules.AssaultSeconds > 0.0f ? TaskEnd::Assaulted : TaskEnd::Turned);
            task.Key.Place = goal.At->Id;
            task.Together = true;
            free -= size;
            --groups;
        }
    }

    // Gives out the hands there are: first the least each task needs, in order of worth, then the rest
    void Fill()
    {
        std::stable_sort(_tasks.begin(), _tasks.end(), [](Task const& a, Task const& b) { return a.Worth > b.Worth; });
        int left = _hands;
        std::vector<int> given(_tasks.size(), 0);
        for (size_t i = 0; i < _tasks.size(); ++i)
            if (_tasks[i].Least <= left)
            {
                given[i] = _tasks[i].Least;
                left -= given[i];
            }
        for (size_t i = 0; i < _tasks.size(); ++i)
            if (given[i])
            {
                int const more = std::min(left, _tasks[i].Wanted - given[i]);
                given[i] += more;
                left -= more;
            }

        std::vector<Task> filled;
        for (size_t i = 0; i < _tasks.size(); ++i)
        {
            if (!given[i])
                continue;
            _tasks[i].Wanted = static_cast<uint8_t>(given[i]);
            if (_tasks[i].Fits.empty())
                _tasks[i].Fits = FitsFor(_tasks[i].Key, _rules.AssaultSeconds <= 0.0f);
            filled.push_back(std::move(_tasks[i]));
        }
        _tasks = std::move(filled);
        if (!left)
            return;
        for (Task& task : _tasks)
            if (task.Key.Kind == TaskKind::Reserve)
            {
                task.Wanted = static_cast<uint8_t>(task.Wanted + left);
                return;
            }
        AddReserve(_state.Places.empty() ? _rules.Middle : Centre(), left);
    }

    SideState const& _state;
    MapRules const& _rules;
    Aim const& _aim;
    std::vector<Task> _tasks;
    int _hands = 0;
    int _held = 0;
    bool _small = false;
};
}  // namespace Detail

// In order of worth; the wanted numbers together are the side's hands (its own players' bots left out)
inline std::vector<Task> ListTasks(SideState const& state, MapRules const& rules, Aim const& aim)
{
    return Detail::Lister(state, rules, aim).Run();
}
}  // namespace BgSide

#endif
