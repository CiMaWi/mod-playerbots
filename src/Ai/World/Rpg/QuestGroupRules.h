/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTGROUPRULES_H
#define _PLAYERBOT_QUESTGROUPRULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

#include "ClassQuestRules.h"
#include "EliteQuestRules.h"
#include "GoalModel.h"
#include "QuestOrderTypes.h"
#include "SeatFit.h"

// Groups-guilds WS2b (plan 3.9 points 3, 4 and 6; decisions WS.3, WS.28, WS.33, WS.34, WS.36): the one rule that
// decides who joins, stays in and leaves a quest group, when the group moves on and whom a bot asks again. Pure: no
// game header, no config, no state but the pair memory its owner holds. tests/quest-group-rules-selftest.cpp proves it
namespace Planner
{
namespace QuestGroupRules
{
constexpr std::size_t MAX_MEMBERS = 4;  // WS.3: a quest group is at most four

// Playerbots.QuestGroup.* (Bot/QuestGroupConfig.h); the defaults are first values, read from the nights
struct Tuning : FitTuning
{
    // 0..50: how far below its own route's rate a member's shared rate may be, and how far that widens for a close
    // friend who is also the most sociable
    std::uint32_t StayMarginPercent = 10;
    std::uint32_t MaxStayMarginPercent = 25;
    std::uint32_t JoinStepPercent = 5;     // 1..50: what a third member raises the join's bar by (WS.57)
    std::uint32_t PairBonusPercent = 20;   // 1..50: how far a pair's join bar and stay test lie below alone (WS.57)
    std::uint32_t FourthStepPercent = 10;  // 1..50: what a fourth member raises the bar by beyond the join step
    std::uint32_t LevelGap = 4;            // 0..10
    std::uint32_t CloseFriendScore = 200;  // 1..1000000: a friendship score (FriendMgr::Knows) that widens fully
    std::uint32_t WaitSeconds = 120;       // 1..3600: a stop change waits this long for a member in an interlude
    std::uint32_t AwaySeconds = 900;       // 1..86400: a member in an interlude this long leaves
    std::uint32_t AskSeconds = 600;        // 1..604800: a refused pair is not asked again in this time
    std::uint32_t EliteFillSeconds = 300;  // 1..3600: WS3a, the expected wait for the members an elite quest lacks
    std::uint32_t PlanSeconds = 600;       // 1..86400: groups-2 GR3b, a group with no board plan this long ends
    // 10..500: groups-2 GR13 (GR.8), how far from the person a company's bots work (GroupRoute::Pin::reachYards); a
    // node's reach (the travel graph's nodes lie about 100 yd apart)
    std::uint32_t PersonReachYards = 100;
};

// What a route earns over its minutes (MemberRoute's worth and minutes: the shared plan's and, from a group of one
// built the same way, the member's own). WS18c (WS.56): `idle`, a member with no stop of its own on the shared plan
// has no figure there: it stays (Stays), falls short by nothing and does not join (Join)
struct Figures
{
    float worth{0.0f};
    float minutes{0.0f};
    bool idle{false};

    float Rate() const { return minutes > 0.0f ? worth / minutes : 0.0f; }
};

// A member of a group as it would be, or is: the same value answers the join and the stay
struct Member
{
    Figures shared;
    Figures alone;
    std::uint8_t level{0};
    std::uint32_t friendScore{0};  // the best with another member of this group
    float sociability{0.0f};       // TraitRules::Unit of Sociability, -1..1
    Seat seat;                     // WS17d: its class and spec, for the fit
};

// What a member's chosen goal is to its group (WS.36): the quest goal stays in its order, an interlude keeps the
// member while it is away, an activity leaves
enum class Use : std::uint8_t
{
    Quest,
    Interlude,
    Activity
};

// When the rates are compared (WS.34): at a join and at the natural breaks, never between
enum class Moment : std::uint8_t
{
    Join,
    Checkpoint,  // the planner's: a route order done
    RouteEnd,    // the shared route's
    Between
};

enum class Verdict : std::uint8_t
{
    Stay,
    Activity,  // leaves: chose something that is not the group's
    Away,      // leaves: an interlude too long
    Rate,      // leaves: its own route pays better (the plan's word `rule`)
    Apart      // leaves: its own trip goes to another continent than the group's stop (groups-2 GR26b)
};

enum class Answer : std::uint8_t
{
    Join,
    Grouped,  // the newcomer is in a group: groups do not merge
    Full,
    Gap,    // the level gap (the plan's word `level_gap`)
    Gain,   // the newcomer's gain is under the join step
    Member  // a member would fail its stay test
};

inline char const* Word(Verdict verdict)
{
    switch (verdict)
    {
        case Verdict::Activity:
            return "activity";
        case Verdict::Away:
            return "away";
        case Verdict::Rate:
            return "rule";
        case Verdict::Apart:
            return "apart";
        default:
            return "stay";
    }
}

inline char const* Word(Answer answer)
{
    switch (answer)
    {
        case Answer::Grouped:
            return "grouped";
        case Answer::Full:
            return "full";
        case Answer::Gap:
            return "level_gap";
        case Answer::Gain:
            return "gain";
        case Answer::Member:
            return "member";
        default:
            return "join";
    }
}

// A chosen goal by questing 4's kinds (QU.21, WS.33, WS.36). `classQuest`: a Quest option that is the class quest.
// `runningBack`: the executor's run back after a death, which is no goal kind. A sick wait, a buy trip for strength
// (an Errand) and the hearthstone are interludes; earning for strength is Money. None: nothing chosen, still in order.
// `ownPurpose`: a Join whose target is the asker of the bot's own purpose, the way to its own group's meeting place
// while the group gathers the members its asker asked for (WS3b): the group's own business, so it stays
inline Use Classify(Goals::GoalKind kind, bool classQuest, bool runningBack, bool ownPurpose = false)
{
    if (runningBack)
        return Use::Interlude;

    switch (kind)
    {
        case Goals::GoalKind::None:
            return Use::Quest;
        case Goals::GoalKind::Quest:
            return classQuest ? Use::Activity : Use::Quest;
        // WS3b: the group's own elite request (only its purpose's asker plans one, AsksElite), and dungeons WD26: its
        // dungeon (only the asker, DungeonPartyOf); assembly adds to the group, so asking leaves nothing
        case Goals::GoalKind::EliteQuest:
        case Goals::GoalKind::Dungeon:
            return Use::Quest;
        case Goals::GoalKind::Join:
            return ownPurpose ? Use::Quest : Use::Activity;
        case Goals::GoalKind::Errand:
        case Goals::GoalKind::BuyBag:
        case Goals::GoalKind::SickWait:
        case Goals::GoalKind::Hearth:
            return Use::Interlude;
        default:
            return Use::Activity;
    }
}

// Groups-2 GR26b (GR.19): a member is not on one continent while its group works on another. One test, asked before the
// member's stone home is cast, while its class quest elsewhere is its goal, and at a join: whether a trip of its own
// ends on another continent (`own`, a map id) than the group's stop lies on (`stop`). False when either is unknown or
// no continent (an instance, the tram): there is no sea between them to cross and cross back
constexpr bool IsContinent(std::uint32_t map) { return map == 0 || map == 1 || map == 530 || map == 571; }

constexpr bool Apart(std::optional<std::uint32_t> own, std::optional<std::uint32_t> stop)
{
    return own && stop && *own != *stop && IsContinent(*own) && IsContinent(*stop);
}

// Whether a goal is the class quest's trip, also with the suffix of a place on another map (GoalModel's MarkOtherMap)
inline bool IsClassQuest(Goals::Goal const& goal)
{
    return goal.kind == Goals::GoalKind::Quest && Goals::ReasonOnMap(goal.reason) == ClassQuests::REASON_WORD;
}

// Whether a goal is the bot's own far route (its reasons begin route_far; once arrived the goal is the near route's)
inline bool IsOwnFarRoute(Goals::Goal const& goal)
{
    return goal.kind == Goals::GoalKind::Quest && std::string_view(goal.reason).starts_with(Goals::ROUTE_FAR_REASON);
}

// The map a bot's trip of its own ends on, for Apart: the class quest's next place, the skill path's quest's (WPC45b),
// its far route's first stop, the stone's bind. None for any other goal: the group's share is the way to its stop, an
// errand's place may be unset
inline std::optional<std::uint32_t> OwnTripMap(Goals::Goal const& goal)
{
    if (IsClassQuest(goal) || goal.craftQuest || IsOwnFarRoute(goal) ||
        (goal.kind == Goals::GoalKind::Errand && Goals::HearthErrandReason(goal.reason)))
        return goal.place.map;
    return std::nullopt;
}

// Whether a bot on a trip of its own (`own`) joins no group whose stop lies on `stop`; unknown (two lone bots, a group
// without a plan yet): the group will plan where they stand (`here`, PlanMap)
constexpr bool JoinsApart(std::optional<std::uint32_t> own, std::optional<std::uint32_t> stop, std::uint32_t here)
{
    return Apart(own, stop.value_or(here));
}

// The verdict on a member's own goal: a trip apart leaves whenever it was chosen (the group's stop may move away from
// it); an activity when it was chosen as a member (`asMember`)
constexpr Verdict OwnGoal(bool activity, bool asMember, std::optional<std::uint32_t> ownTrip,
                          std::optional<std::uint32_t> stop)
{
    if (Apart(ownTrip, stop))
        return Verdict::Apart;
    return activity && asMember ? Verdict::Activity : Verdict::Stay;
}

// Groups-guilds WS19f (WS.74): a lone bot's field order looks for players to ask at its scan moments, at most every
// `sightSeconds` (Playerbots.QuestGroup.SightSeconds), since its planner has no moment while the order runs: due when
// it has not looked yet (`lastMs` 0) or `sinceMs` (from its last look, getMSTime) reached that length
constexpr bool SightDue(std::uint32_t lastMs, std::uint32_t sinceMs, std::uint32_t sightSeconds)
{
    return !lastMs || sinceMs >= sightSeconds * 1000u;
}

inline float Share(std::uint32_t percent) { return static_cast<float>(percent) / 100.0f; }

// Groups and guilds WS18c (WS.57): what a pair is given beyond a larger group, in its join bar and its stay test
inline float PairBonus(std::size_t size, Tuning const& tuning)
{
    return size == 2 ? Share(tuning.PairBonusPercent) : 0.0f;
}

// The share of its own rate a member of a group of `size` gives up for it: the base, widened by friendship and
// sociability, each to half the way to the most; a pair's by the pair bonus more (WS18c, WS.57)
inline float Margin(Member const& member, Tuning const& tuning, std::size_t size)
{
    float const base = Share(tuning.StayMarginPercent);
    float const most = Share(std::max(tuning.StayMarginPercent, tuning.MaxStayMarginPercent));
    float const close = static_cast<float>(std::max<std::uint32_t>(tuning.CloseFriendScore, 1));
    float const friendly = std::min(static_cast<float>(member.friendScore) / close, 1.0f);
    float const sociable = std::clamp(member.sociability, 0.0f, 1.0f);
    return base + (most - base) * (friendly + sociable) * 0.5f + PairBonus(size, tuning);
}

// Whether a member of a group of `size` stays by its rates; one with no figure (Figures::idle) stays (WS.56)
inline bool Stays(Member const& member, Tuning const& tuning, std::size_t size)
{
    return member.shared.idle || member.shared.Rate() >= member.alone.Rate() * (1.0f - Margin(member, tuning, size));
}

// How far a member falls short of its stay test, as a share of the rate it needs to stay: 0 while it stays
inline float Shortfall(Member const& member, Tuning const& tuning, std::size_t size)
{
    if (member.shared.idle)
        return 0.0f;
    float const needed = member.alone.Rate() * (1.0f - Margin(member, tuning, size));
    float const shared = member.shared.Rate();
    return needed > 0.0f && shared < needed ? 1.0f - shared / needed : 0.0f;
}

// Groups-2 GR16d (plan 3.4(c), WS.36 with the person a member): a company member's figure on its share near its
// person. WS.56's pass (a member with no stop of its own stays) is a questing group's, formed for shared work; a
// company member's time with its person earns what its own work there earns, so a share with no stop of its own earns
// nothing beside the member's own route
inline Figures AtPerson(Figures shared)
{
    shared.idle = false;
    return shared;
}

// Of the members reviewed at one shared plan (bit i of `reviewed`: members[i], the group's whole roster), the one that
// leaves by the rule: the one that falls shortest (WS.36, groups and guilds WS13c). The others that fail are reviewed
// again on the plan made without it, which no longer holds its stops; -1: everyone reviewed stays
inline int Leaver(std::span<Member const> members, std::uint32_t reviewed, Tuning const& tuning)
{
    int leaver = -1;
    float worst = 0.0f;
    for (std::size_t i = 0; i < members.size() && i < 32; ++i)
    {
        if (!((reviewed >> i) & 1u))
            continue;
        float const shortfall = Shortfall(members[i], tuning, members.size());
        if (shortfall > worst)
        {
            worst = shortfall;
            leaver = static_cast<int>(i);
        }
    }
    return leaver;
}

// Groups-3 GC21: a group's one plan job at a time, and a plan asked for by someone else than a member (a price for a
// person's ask, GC.15). `Due`: a member's planner tick is to fetch the share early, so that its write launches the job
struct PlanTurn
{
    std::uint64_t inFlight = 0;  // the job out (its id), 0: none
    bool wanted = false;

    void Want() { wanted = true; }
    void Launch(std::uint64_t job)
    {
        inFlight = job;
        wanted = false;
    }
    // `dropped`: the answer was for an older roster and is not published. The write that brought the new roster could
    // launch nothing while this job was out, so the next plan is wanted (GC22). An empty answer for the present roster
    // wants nothing: such a build can fail for a lasting reason, and PlanBound ends that group. A job of an entry that
    // is gone (its group's purpose ended and began again) is not this one's: it changes nothing
    void Answer(std::uint64_t job, bool dropped = false)
    {
        if (inFlight != job)
            return;
        inFlight = 0;
        wanted = wanted || dropped;
    }
    // `complete`: every member has written or is away
    bool Due(bool complete) const { return wanted && !inFlight && complete; }
};

// WS17d (WS.51): the newcomer's fit with the group of `members`, in points (SeatFit.h)
inline int FitOf(Member const& newcomer, std::span<Member const> members, Tuning const& tuning)
{
    std::array<Seat, MAX_MEMBERS> seats;
    std::size_t const count = std::min(members.size(), seats.size());
    for (std::size_t i = 0; i < count; ++i)
        seats[i] = members[i].seat;
    return Fit(newcomer.seat, std::span<Seat const>(seats.data(), count), tuning);
}

// Groups and guilds WS18c (WS.57): the bar of a group of `size` with the newcomer in, as a share of the newcomer's own
// rate: a pair's lies the pair bonus below it, a third member raises it by the join step and a fourth by the fourth
// step more, so that crowding and one strong target carry a group to four
inline float Step(std::size_t size, Tuning const& tuning)
{
    float step = -Share(tuning.PairBonusPercent);
    if (size >= 3)
        step += Share(tuning.JoinStepPercent);
    if (size >= 4)
        step += Share(tuning.FourthStepPercent);
    return step;
}

// The bar the newcomer's shared rate must pass, a share of its own: one plus the step, less the fit (WS.51) for a third
// and a fourth seat and for a pair only a good fit, so the fit weighs the size and never whether a pair forms (WS.57).
// The fit moves it at most by the stay margin, and it never falls below the stay test of the group's size, so nobody
// joins on figures it would leave on
inline float JoinBar(Member const& newcomer, std::span<Member const> members, Tuning const& tuning)
{
    std::size_t const size = members.size() + 1;
    int const points = FitOf(newcomer, members, tuning);
    float const fit = FitShare(size == 2 ? std::max(points, 0) : points, tuning.StayMarginPercent);
    float const floor = 1.0f - Share(tuning.StayMarginPercent) - PairBonus(size, tuning);
    return std::max(1.0f + Step(size, tuning) - fit, floor);
}

// Whether `newcomer` joins the group of `members` (a lone bot asked is a group of one). The figures and friendships
// are those of the group with the newcomer in
inline Answer Join(Member const& newcomer, bool grouped, std::span<Member const> members, Tuning const& tuning)
{
    if (grouped)
        return Answer::Grouped;

    if (members.size() >= MAX_MEMBERS)
        return Answer::Full;

    for (Member const& member : members)
    {
        std::uint32_t const gap = member.level > newcomer.level
                                      ? static_cast<std::uint32_t>(member.level - newcomer.level)
                                      : static_cast<std::uint32_t>(newcomer.level - member.level);
        if (gap > tuning.LevelGap)
            return Answer::Gap;
    }

    // Strictly more, so two empty routes form no group, nor does a newcomer with no stop of its own (WS18c)
    if (newcomer.shared.idle || !(newcomer.shared.Rate() > newcomer.alone.Rate() * JoinBar(newcomer, members, tuning)))
        return Answer::Gain;

    for (Member const& member : members)
        if (!Stays(member, tuning, members.size() + 1))
            return Answer::Member;

    return Answer::Join;
}

// A member's verdict at a moment, in a group of `size`. An activity leaves at once; an interlude keeps the member until
// AwaySeconds, whatever its rates; the quest goal's rates are compared only at a join and a natural break
inline Verdict Review(Member const& member, Use use, std::uint32_t interludeSeconds, Moment moment,
                      Tuning const& tuning, std::size_t size)
{
    if (use == Use::Activity)
        return Verdict::Activity;

    if (use == Use::Interlude)
        return interludeSeconds >= tuning.AwaySeconds ? Verdict::Away : Verdict::Stay;

    return moment == Moment::Between || Stays(member, tuning, size) ? Verdict::Stay : Verdict::Rate;
}

// Groups and guilds WS20f (plan 3.14 point 8, decision WS.84): a group has a plan, or ends. The plan is made for the
// members on its map (PlanMap); a member elsewhere is away by map, like one on an errand (AwayUse), and its share is
// the trip to the group's stop. A plan that gives no member on its map an order ends the group (NoPlan)

// A member as the map rule reads it: the map it stands on, whether it is away (an errand or interlude: the board's
// InInterlude, GroupRoute::Member::away) and whether it is the group's purpose asker
struct MapStand
{
    std::uint32_t map{0};
    bool away{false};
    bool asker{false};
};

// The plan's map: the held stop's (`heldMap`) while a member not away stands on it; else the map most members not
// away stand on, the purpose asker's at a tie, else the first tied map in the members' order. With every member away,
// all count. One rule for GroupRoute::Build and the board (R1). 0 for no member. O(members^2), members <= MAX_MEMBERS
inline std::uint32_t PlanMap(std::span<MapStand const> members, std::optional<std::uint32_t> heldMap)
{
    bool const anyPresent =
        std::any_of(members.begin(), members.end(), [](MapStand const& member) { return !member.away; });
    auto const counts = [anyPresent](MapStand const& member) { return !member.away || !anyPresent; };
    auto const on = [members, &counts](std::uint32_t map)
    {
        return std::count_if(members.begin(), members.end(),
                             [&counts, map](MapStand const& member) { return counts(member) && member.map == map; });
    };
    if (heldMap && on(*heldMap))
        return *heldMap;
    std::uint32_t best = 0;
    std::ptrdiff_t bestOn = 0;
    bool bestAsker = false;
    for (MapStand const& member : members)
    {
        if (!counts(member))
            continue;
        std::ptrdiff_t const here = on(member.map);
        bool const asker = member.asker;
        if (here > bestOn || (here == bestOn && asker && !bestAsker && member.map != best))
        {
            best = member.map;
            bestOn = here;
            bestAsker = asker;
        }
        else if (member.map == best)
            bestAsker = bestAsker || asker;
    }
    return best;
}

// What the newest plan gives a member: whether it stands off the plan's map and whether its share has an order;
// groups-2 GR13: `person`, the company's person's share
struct PlanShare
{
    bool offMap{false};
    bool ordered{false};
    bool person{false};
};

constexpr char const* NO_PLAN_CAUSE = "no_plan";  // the group's end (`QuestGroup ended`, cause no_plan)

// No plan, no group: true when the plan gives no member on its map an order (also for no member); the group ends and
// each member plans alone again. A member's no-option answer asks the plan anew first (the board's). WSL3g-fix
// (WS13b, WS.84): `leftOut`, a member waited out (away with work at the stop, left out of the plans after WaitSeconds)
// is still the group's and its work the group's plan, so the group does not end until it is back or leaves
// (AwaySeconds). Groups-2 GR13 (GR.7, GR.8): a company never ends by its plan, the person decides: a plan with the
// person's share is never no plan
inline bool NoPlan(std::span<PlanShare const> shares, bool leftOut = false)
{
    return !leftOut && std::none_of(shares.begin(), shares.end(), [](PlanShare const& share)
                                    { return share.person || (!share.offMap && share.ordered); });
}

// Groups-2 GR6 (the WSL3g landing's note, WS13b, WS.84): a board member's away marks. `away`: away by the board's view
// since `awaySince` (the board's clock, 0: present); `waitedOut`: a wait for it ended (the plan moved on), so the jobs
// leave it out until it is back (LeftOut, NoPlan's `leftOut`). A new roster starts every mark clean: a waited-out mark
// kept across it would leave the member out the moment it is away again, with no wait having ended for it. The
// awaySince clock is read only while `away` is set, so clearing it with the rest is the same
struct AwayMarks
{
    bool away{false};
    std::uint32_t awaySince{0};
    bool waitedOut{false};

    void NewRoster()
    {
        away = false;
        awaySince = 0;
        waitedOut = false;
    }

    // The board's view of the member this pass: gone (away) or present
    void Seen(bool gone, std::uint32_t now)
    {
        if (gone && !away)
            awaySince = now;
        if (!gone)
        {
            awaySince = 0;
            waitedOut = false;
        }
        away = gone;
    }

    bool LeftOut() const { return away && waitedOut; }
};

// A member off its plan's map is away like one on an errand: its quest goal (the trip to the group's stop) counts as
// an interlude, so it leaves at AwaySeconds (Review); an activity leaves at once, as on the plan's map
constexpr Use AwayUse(Use use, bool offMap) { return offMap && use == Use::Quest ? Use::Interlude : use; }

// Groups-2 GR3b (decision GR.5, WS.84: no plan, no group): a questing purpose has a board plan or ends `no_plan`. The
// board's world-thread sweep reads each questing group at ready with a member online; `planned`: its board entry holds
// a published plan. Whatever kept it out (no member wrote, a build that keeps failing, a member that never writes) the
// clock starts at the first sweep without a plan and stops at one with it; once the bound has passed the end is due,
// once: a refused end is due again a bound later. A group no sweep sees (no member online) keeps no clock
struct PlanBound
{
    std::uint32_t since{0};  // ms (getMSTime), 0: no clock

    bool Due(bool planned, std::uint32_t now, std::uint32_t boundMs)
    {
        if (planned)
        {
            since = 0;
            return false;
        }
        if (!since)
        {
            since = std::max<std::uint32_t>(now, 1);
            return false;
        }
        if (now - since < boundMs)  // unsigned: the clock's wrap counts on
            return false;
        since = std::max<std::uint32_t>(now, 1);
        return true;
    }
};

// Groups and guilds WS17b (plan 3.11 points 1 and 5; decisions WS.46, WS.48, WS.52): the group's one held stop. The
// board's entry holds it from the plan that first leads there until StopOver says it is over, and GroupRoute::Build
// takes it as the route's first stop while the members' needs and memories still list it. The stop is its node: a
// plan whose first order is at that node, whatever its word, is at the stop. Times are getMSTime's; only differences
// are compared, so the clock's wrap ends nothing early
struct Stop
{
    QuestOrderWord word{QuestOrderWord::Field};
    std::uint32_t node{0};  // 0: none held
    std::uint32_t begunMs{0};
    std::uint32_t boundMs{0};  // begunMs and BoundMs of the order that took it
    std::uint32_t mapId{0};    // that order's map

    bool Held() const { return node != 0; }
};

// Why a held stop is over; the code is the `QuestGroup stop_over` row's amount (None: not over)
enum class StopEnd : std::uint8_t
{
    None = 0,
    Done = 1,    // no present member has own work there, nor an away one
    Failed = 2,  // a present member's order there ended without success: dry, time, danger, unreached
    Waited = 3,  // the wait for the away members with work there lasted WaitSeconds
    Bound = 4    // its bound passed
};

inline char const* Word(StopEnd end)
{
    switch (end)
    {
        case StopEnd::Done:
            return "done";
        case StopEnd::Failed:
            return "failed";
        case StopEnd::Waited:
            return "waited";
        case StopEnd::Bound:
            return "bound";
        default:
            return "none";
    }
}

// What the group knows of its held stop: from the newest plan (whether a present member, and an away one, has own
// work there; a plan that does not lead there says neither), a present member's order there that ended without
// success, and how long the wait for the away members has lasted
struct StopFacts
{
    bool presentWork{false};
    bool awayWork{false};
    bool failed{false};
    std::uint32_t waitedSeconds{0};
};

// The longest a stop is held: twice the planned walk and stay of the order that took it, at least WaitSeconds (so an
// order planned at no minutes still ends) and at most a day
inline std::uint32_t BoundMs(float walkMinutes, float stayMinutes, Tuning const& tuning)
{
    constexpr double MOST_MS = 86400000.0;
    double const planned = (walkMinutes > 0.0f ? walkMinutes : 0.0f) + (stayMinutes > 0.0f ? stayMinutes : 0.0f);
    double const ms = std::min(2.0 * planned * 60000.0, MOST_MS);
    std::uint32_t const least = std::min<std::uint32_t>(tuning.WaitSeconds, 86400) * 1000u;
    return std::max(static_cast<std::uint32_t>(ms), least);
}

// Whether the held stop is over, and why; the first reason in this order: failed, done, waited, bound
inline StopEnd StopOver(Stop const& stop, StopFacts const& facts, std::uint32_t nowMs, Tuning const& tuning)
{
    if (!stop.Held())
        return StopEnd::None;
    if (facts.failed)
        return StopEnd::Failed;
    if (!facts.presentWork && !facts.awayWork)
        return StopEnd::Done;
    if (!facts.presentWork && facts.waitedSeconds >= tuning.WaitSeconds)
        return StopEnd::Waited;
    if (nowMs - stop.begunMs >= stop.boundMs - stop.begunMs)
        return StopEnd::Bound;
    return StopEnd::None;
}

// Groups and guilds WS17e (plan 3.11 point 3, WS.50): what a party stop is worked against, for a member: its node's
// danger entry and the elite target of an elite or group quest worked there (EliteQuest::FoeOf), either or both
struct PartyFoe
{
    std::optional<DangerNode> danger;
    std::optional<EliteQuest::Foe> elite;
};

// Whether the members at the spot (present, within helpYards of it; an away member is none of them) hold together
// against the party stop's foes, so a member may begin a fight there; with none it waits (wait_party). No foe: ready
inline bool PartyReady(std::span<EliteQuest::Fighter const> atSpot, PartyFoe const& foe)
{
    EliteQuest::Party const party = EliteQuest::FightStrength(atSpot);
    if (foe.danger && !EliteQuest::HoldsStrength(party, foe.danger->strength, foe.danger->level))
        return false;
    return !foe.elite || EliteQuest::Holds(party, *foe.elite);
}

// Groups and guilds WS20e2: why a member takes at a party stop (`quest_exec party_take`): its memory names no foe at
// the node (Unnamed), it holds the foes by itself (Alone, PartyReady over its own fighter), or only the members with it
// hold them (Ready)
enum class PartyTake : std::uint8_t
{
    Unnamed,
    Alone,
    Ready
};

inline char const* PartyTakeWord(PartyTake take)
{
    switch (take)
    {
        case PartyTake::Unnamed:
            return "unnamed";
        case PartyTake::Alone:
            return "alone";
        default:
            return "ready";
    }
}

inline PartyTake PartyTakeOf(EliteQuest::Fighter const& self, PartyFoe const& foe)
{
    if (!foe.danger && !foe.elite)
        return PartyTake::Unnamed;
    return PartyReady(std::span<EliteQuest::Fighter const>(&self, 1), foe) ? PartyTake::Alone : PartyTake::Ready;
}

// WS17f round 8: where the first look of a member at its group's held stop that sees a target sets the spot. At a group
// stop the member's aim (its drawn wait place, else where it stands), so the order's own walk and the walk to the spot
// have one aim; at a party stop where the member stands: the drawn place lies beside the spawn of a foe one member
// alone does not hold, and the party gathers out of its reach (run 8: both leads' walks to it ended in the elite's
// danger, and no party wait began)
// Round 10: the aim carries its height, the drawn place's or the member's own, and the spot keeps it: every member
// walks to that point (run 9: another member's height guess put a spot 10 yd under the ground, and the walk was
// refused)
struct SpotAim
{
    float x;
    float y;
    float z;
};

inline SpotAim FirstSpotAim(bool party, bool drawn, float waitX, float waitY, float waitZ, float x, float y, float z)
{
    return party || !drawn ? SpotAim{x, y, z} : SpotAim{waitX, waitY, waitZ};
}

// WS17f round 10 (WS.50): a party stop's step for a take. Who holds together are the members within helpYards of the
// member itself, as awareness counts the helpers of a fight. A ready party takes where it stands, so the foe becomes
// each member's own target and the walk to it a walk to a target, not one past a danger (run 9: the lead's take moved
// the spot onto the elite, and the partner's walk to the spot alone was refused as a danger); a member that is not
// with a ready party walks to the spot, and at the spot it waits (its wait clock and row)
enum class PartyStep : std::uint8_t
{
    Take,
    Walk,
    Wait
};

inline PartyStep PartyStepOf(bool ready, bool atSpot)
{
    return ready ? PartyStep::Take : (atSpot ? PartyStep::Wait : PartyStep::Walk);
}

// WS18e-b (party-away-lead): whether a take at the group's held stop asks the party step. A stop the group's plan
// marked for the party, or one whose danger entry the member's memory holds: its own look can learn that danger at the
// stop after the plan (the member's own order took the stop before the group's plan marked it), and the party wait
// then comes first; the member's judgement alone does not end the order `danger` while the party is still coming
inline bool PartyStop(bool marked, bool dangerKnown) { return marked || dangerKnown; }

// WS17f review 2 (WS.50): whether another member holds together with the member at a party stop. Within helpYards
// of the member itself, or of the spot while a member is busy there: a party that already took there is followed,
// and its foe becomes the member's own target (run 10: a look after the mover had left took the walk to the moved
// spot alone, and steering refused it). An idle spot does not count those at it from afar, so a member arriving at a
// waiting party walks to the spot first
inline bool WithParty(float toMemberYards, float toSpotYards, bool spotBusy, float helpYards)
{
    return toMemberYards <= helpYards || (spotBusy && toSpotYards <= helpYards);
}

// Map chunks 2 MD4a: how a member counts for another's party step. In reach it is read (WithParty). Beyond it, on the
// map, only the board speaks for it: missing, so the party waits, unless the board has it away. Away, or on another
// map, it is left out of the step. `away`: its own state in reach, the board's mark beyond it
enum class PartyMate : std::uint8_t
{
    Read,
    Missing,
    Out
};

constexpr PartyMate PartyMateOf(bool onMap, bool inReach, bool away)
{
    if (!onMap || away)
        return PartyMate::Out;
    return inReach ? PartyMate::Read : PartyMate::Missing;
}

// Groups-guilds WS18e (WS.56, WS.64; plan 3.12 point 4): a member beside a mate's fight joins it. A creature in a fight
// with a present mate counts when that mate stands within helpYards of the member, as awareness counts the helpers of
// a fight; of those the member takes the one nearest to itself (the first of equals)
struct AssistFoe
{
    float mateYards{0.0f};  // the mate it fights, to the member
    float foeYards{0.0f};   // the creature, to the member
};

inline bool BesideMate(float mateYards, float helpYards) { return mateYards <= helpYards; }

inline std::optional<std::size_t> AssistPick(std::span<AssistFoe const> foes, float helpYards)
{
    std::optional<std::size_t> best;
    for (std::size_t i = 0; i < foes.size(); ++i)
        if (BesideMate(foes[i].mateYards, helpYards) && (!best || foes[i].foeYards < foes[*best].foeYards))
            best = i;
    return best;
}

// Whether the wait for a member missing at a party stop, begun at `sinceMs` (getMSTime's; 0: no wait), lasted
// WaitSeconds: the member then counts as away (Member::away, GroupRoute::Build), so the plan is made anew for those
// there
inline bool PartyWaitOver(std::uint32_t sinceMs, std::uint32_t nowMs, Tuning const& tuning)
{
    return sinceMs && nowMs - sinceMs >= std::min<std::uint32_t>(tuning.WaitSeconds, 86400) * 1000u;
}

// planner-5 PY15c (PY.12): the core lets only the recipient's current group loot, so no member leaves by the board's
// verdict within this time of a kill of its group
constexpr std::uint32_t KILL_LEAVE_WAIT_MS = 10000;

// Whether a member's leave waits: `stampMs` is its group's last kill that began a wait (getMSTime's; 0: none)
inline bool LeaveWaits(std::uint32_t stampMs, std::uint32_t nowMs)
{
    return stampMs && nowMs - stampMs < KILL_LEAVE_WAIT_MS;
}

// The stamp after a kill at `nowMs` (never 0): a kill inside the wait does not renew it, so the wait always ends
inline std::uint32_t KillStamp(std::uint32_t stampMs, std::uint32_t nowMs)
{
    if (LeaveWaits(stampMs, nowMs))
        return stampMs;
    return nowMs ? nowMs : 1;
}

// Groups and guilds WS18h (plan 3.12 point 5): the rest hold. At the group's stop a member begins no pull while a
// present mate within helpYards rests (out of combat and not full, Upkeep::RestGoesOn), for at most WaitSeconds per
// wait. Once a wait ran out no new one begins until no mate in reach rests, so a mate that cannot get to full never
// holds the member in WaitSeconds slices. The clock is the member's own order run's (a new stop starts clean)
struct RestWait
{
    std::uint32_t sinceMs{0};  // getMSTime when the wait began (never 0); 0: none
    std::uint32_t seenMs{0};   // the last look that held
    bool over{false};          // the wait ran out and the same rest still goes on
};

enum class RestStep : std::uint8_t
{
    Take,  // no mate rests, or the wait for this rest ran out before: the pull goes on
    Hold,  // the member stands
    Over   // the wait ran out at this look: the pull goes on, and the row says so
};

struct RestAnswer
{
    RestStep step{RestStep::Take};
    bool begun{false};  // the wait's clock started at this look (its row)
};

// Three looks (QuestFieldExec::SCAN_MS) without a hold: a fight lay between, the next rest is another one
constexpr std::uint32_t REST_WAIT_GAP_MS = 6000;

// Each look of a member that would begin a pull (out of combat), `mateRests`: a present mate in reach rests
inline RestAnswer RestStepOf(RestWait& wait, bool mateRests, std::uint32_t nowMs, Tuning const& tuning)
{
    if (!mateRests)
    {
        wait = {};
        return {};
    }
    if (wait.over)
        return {};
    bool const anew = !wait.sinceMs || nowMs - wait.seenMs >= REST_WAIT_GAP_MS;
    wait.seenMs = nowMs;
    if (anew)
    {
        wait.sinceMs = nowMs ? nowMs : 1;
        return {RestStep::Hold, true};
    }
    if (PartyWaitOver(wait.sinceMs, nowMs, tuning))
    {
        wait = {0, 0, true};
        return {RestStep::Over, false};
    }
    return {RestStep::Hold, false};
}

// The hold of one group's stop, the board entry's (under its mutex; plain data, any thread). Each call answers what
// changed: the stop that ended and why, and whether a new one is held; the board writes the rows and marks the plan
// old on an end. A stop over stays shut for the group (Left, in every member's memory for its jobs) until the next one
// is over, so the plan does not lead back to it. tests/quest-group-rules-selftest.cpp drives this machine
class Hold
{
public:
    struct Change
    {
        StopEnd ended{StopEnd::None};
        std::uint32_t endedNode{0};
        bool taken{false};  // a new stop is held: Held()
        // An empty plan (no first order, or one at no node) while nothing is held opened the stop left again: the
        // group's remaining work may lie there, so the board asks the next plan with nothing shut
        bool reopened{false};
        // The next stop is another one than the plans of a lesson visit led to (Plan, `lesson`)
        bool turned{false};
    };

    Stop const& Held() const { return _stop; }
    std::uint32_t Left() const { return _left; }
    std::uint32_t WaitFromMs() const { return _waitFromMs; }  // the wait for away members began; 0: none
    StopFacts const& Facts() const { return _facts; }
    // Groups-2 GR26b: the map of the group's stop: the held one's, else where its newest plan leads (`planned`: none
    // without a plan)
    std::optional<std::uint32_t> StopMap(std::optional<std::uint32_t> planned) const
    {
        return _stop.Held() ? std::optional<std::uint32_t>(_stop.mapId) : planned;
    }

    // A published plan, its first order (null: none) and that order's stop's facts. At the held stop it renews them
    // and starts or ends the wait; elsewhere nobody's needs list the held stop any more. A plan whose first stop is the
    // one left (a job asked before that stop was over) takes nothing; any other first stop is taken when none is held.
    // An empty plan built while the stop left was shut reopens it (it holds nothing next, so nothing else would);
    // not one that left away members out (`mayReopen` false: the plan after a wait, whose emptiness says nothing of
    // their work; reopening would wait for them again at once). CN.71, `lesson`: the plan begins with a visit for a
    // lesson, made between two stops. It ends the held stop as any plan does and takes and reopens none: a held stop
    // would hide the visit from the next plan while the members walk to it. The stop behind the visit is not held, so
    // a later plan can lead elsewhere (`turned`)
    Change Plan(QuestOrder const* first, bool presentWork, bool awayWork, std::uint32_t nowMs, Tuning const& tuning,
                bool mayReopen = true, bool lesson = false)
    {
        Change change;
        if (_stop.Held())
        {
            bool const here = first && first->node == _stop.node;
            Renew(here && presentWork, here && awayWork, nowMs);
            change = Check(nowMs, tuning);
            if (_stop.Held())
                return change;
        }
        if (lesson)
        {
            LeadsTo(first, change);
            return change;
        }
        if ((!first || !first->node) && _left && mayReopen && change.ended == StopEnd::None)
        {
            _left = 0;
            change.reopened = true;
            return change;
        }
        if (first && first->node && first->node != _left)
        {
            _stop = {first->word, first->node, nowMs, nowMs + BoundMs(first->walkMinutes, first->minutes, tuning),
                     first->mapId};
            _facts = {};
            _waitFromMs = 0;
            Renew(presentWork, awayWork, nowMs);
            LeadsTo(first, change);
            _ahead = 0;
            change.taken = true;
        }
        return change;
    }

    // Each planner tick of a member (O(1)): the wait and the bound
    Change Tick(std::uint32_t nowMs, Tuning const& tuning) { return Check(nowMs, tuning); }

    // A present member's order at `node` ended without success (an order elsewhere ends nothing; the bound still holds)
    Change Failed(std::uint32_t node, std::uint32_t nowMs, Tuning const& tuning)
    {
        if (_stop.Held() && node == _stop.node)
            _facts.failed = true;
        return Check(nowMs, tuning);
    }

    // A new roster: nothing held, nothing left
    void Reset() { *this = Hold{}; }

private:
    void LeadsTo(QuestOrder const* first, Change& change)
    {
        if (!first || !first->node)
            return;
        change.turned = _ahead && _ahead != first->node;
        _ahead = first->node;
    }

    void Renew(bool presentWork, bool awayWork, std::uint32_t nowMs)
    {
        _facts.presentWork = presentWork;
        _facts.awayWork = awayWork;
        if (presentWork || !awayWork)
            _waitFromMs = 0;
        else if (!_waitFromMs)
            _waitFromMs = nowMs ? nowMs : 1;
    }

    Change Check(std::uint32_t nowMs, Tuning const& tuning)
    {
        StopFacts facts = _facts;
        facts.waitedSeconds = _waitFromMs ? (nowMs - _waitFromMs) / 1000u : 0;
        Change change;
        change.ended = StopOver(_stop, facts, nowMs, tuning);
        if (change.ended == StopEnd::None)
            return change;
        change.endedNode = _stop.node;
        _left = _stop.node;
        _stop = {};
        _facts = {};
        _waitFromMs = 0;
        return change;
    }

    Stop _stop;
    StopFacts _facts;
    std::uint32_t _waitFromMs{0};
    std::uint32_t _left{0};
    std::uint32_t _ahead{0};  // the stop behind the newest lesson visit, not held yet; 0: none
};

// Groups and guilds WS18d (WS.63): the pairs of bots asked, whoever asks (plan 3.12 point 3). A pair whose ask is in
// flight is not asked again until its answer; a refusal stamps the pair for AskSeconds; a yes, joined or dropped, and
// a job that never went out stamp nothing, so the pair may be asked again at once; a new `left` judgement of a bot
// clears its stamps (Clear). Every wait ends: Prune forgets an ask in flight after FLIGHT_SECONDS. Its owner's thread
// only
class PairMemory
{
public:
    // An ask whose answer never comes (a pool stopped) blocks its pair this long at most
    static constexpr std::uint32_t FLIGHT_SECONDS = 120;

    bool MayAsk(std::uint64_t first, std::uint64_t second, std::uint32_t now, Tuning const& tuning) const
    {
        auto const key = Key(first, second);
        if (_flight.contains(key))
            return false;
        auto const found = _stamps.find(key);
        return found == _stamps.end() || now - found->second >= tuning.AskSeconds;
    }

    // The ask of the pair now, in flight until its answer; refused with nothing written while a side is in an
    // interlude (an errand, the sick wait, the hearth: WS.41), so that pair is asked again at its next moment
    bool TakeAsk(std::uint64_t first, std::uint64_t second, std::uint32_t now, Tuning const& tuning, bool interlude)
    {
        if (interlude || !MayAsk(first, second, now, tuning))
            return false;
        _flight[Key(first, second)] = now;
        return true;
    }

    // The answer was a refusal: the pair is not asked again for AskSeconds
    void Refused(std::uint64_t first, std::uint64_t second, std::uint32_t now)
    {
        auto const key = Key(first, second);
        _flight.erase(key);
        _stamps[key] = now;
    }

    // The ask ended without a refusal (a join, a yes that could not be applied, a job not posted): asked again at once
    void Release(std::uint64_t first, std::uint64_t second) { _flight.erase(Key(first, second)); }

    // A new `left` judgement of the bot (or group) `guid`: its refusals are forgotten; its asks in flight stay
    void Clear(std::uint64_t guid)
    {
        std::erase_if(_stamps,
                      [guid](auto const& entry) { return entry.first.first == guid || entry.first.second == guid; });
    }

    // Forgets the stamps that are over and the asks in flight longer than FLIGHT_SECONDS
    void Prune(std::uint32_t now, Tuning const& tuning)
    {
        std::erase_if(_stamps, [&](auto const& entry) { return now - entry.second >= tuning.AskSeconds; });
        std::erase_if(_flight, [now](auto const& entry) { return now - entry.second >= FLIGHT_SECONDS; });
    }

    std::size_t Stamped() const { return _stamps.size(); }
    std::size_t InFlight() const { return _flight.size(); }

private:
    using PairKey = std::pair<std::uint64_t, std::uint64_t>;

    static PairKey Key(std::uint64_t first, std::uint64_t second) { return std::minmax(first, second); }

    std::map<PairKey, std::uint32_t> _stamps;  // refusals: the game second of the answer
    std::map<PairKey, std::uint32_t> _flight;  // asks in flight: the game second of the ask
};
}  // namespace QuestGroupRules
}  // namespace Planner

#endif
