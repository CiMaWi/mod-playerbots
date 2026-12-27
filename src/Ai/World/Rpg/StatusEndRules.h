/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_STATUSENDRULES_H
#define PLAYERBOTS_STATUSENDRULES_H

// How an RPG status ends (consolidation CS14, R6), game-free: the nine outcomes of an end, the Status row's word of
// each, which status runs its own clean-up for which outcome, and the reset rule. The status core (RpgStatus::End)
// carries the decisions out on the bot's map thread; tests/status-end-selftest.cpp checks every cell. No game types
// here: the status numbers are kept as plain constants and the game side static_asserts them against RPG_*.

#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>

#include "StatusEndTypes.h"

namespace StatusEnd
{
// The NewRpgStatus values (PlayerbotAIConfig.h, RPG_IDLE ... RPG_ERRANDS, RPG_STATUS_END).
constexpr std::uint32_t STATUS_IDLE = 0;
constexpr std::uint32_t STATUS_GO_GRIND = 1;
constexpr std::uint32_t STATUS_GO_CAMP = 2;
constexpr std::uint32_t STATUS_WANDER_RANDOM = 3;
constexpr std::uint32_t STATUS_WANDER_NPC = 4;
constexpr std::uint32_t STATUS_DO_QUEST = 5;
constexpr std::uint32_t STATUS_TRAVEL_FLIGHT = 6;
constexpr std::uint32_t STATUS_REST = 7;
constexpr std::uint32_t STATUS_OUTDOOR_PVP = 8;
constexpr std::uint32_t STATUS_DO_GATHER = 9;
constexpr std::uint32_t STATUS_TRAVEL = 10;
constexpr std::uint32_t STATUS_ERRANDS = 11;
constexpr std::uint32_t STATUS_DO_FISH = 12;
constexpr std::uint32_t STATUS_DO_JOIN = 13;
constexpr std::uint32_t STATUS_COUNT = 14;

// What an end's rows say beyond the outcome. Literals only (an end allocates nothing); every field is optional.
struct Note
{
    char const* word{nullptr};    // the Status row's reason; null: the outcome's default word
    char const* source{nullptr};  // the status's own event source: a trip's "abort:<reason>"
    char const* text{nullptr};    // the server log's phrase for it ("stuck aboard")
    bool here{false};             // a danger of the place alone (world PvP WP68): its zone stays open to the bot
};

// The Status row's default word of an outcome.
constexpr char const* Word(Outcome outcome)
{
    switch (outcome)
    {
        case Outcome::Arrived:
            return "arrived";
        case Outcome::Finished:
            return "finished";
        case Outcome::TimedOut:
            return "timeout";
        case Outcome::Stuck:
            return "stuck";
        case Outcome::Abandoned:
            return "abandoned";
        case Outcome::Interrupted:
            return "interrupted";
        case Outcome::Ordered:
            return "order";
        case Outcome::Sick:
            return "sick";
        case Outcome::Danger:
            return "danger";
    }
    return "";
}

// Whether the planner judges the run that ended (progress compared with the run's start): not when something outside
// the goal ended it.
constexpr bool Judged(Outcome outcome)
{
    return outcome != Outcome::Interrupted && outcome != Outcome::Ordered && outcome != Outcome::Sick;
}

// One bit per outcome: nine since AW38b's Danger, so 16 bits wide
constexpr std::uint16_t OutcomeBit(Outcome outcome)
{
    return static_cast<std::uint16_t>(1u << static_cast<std::uint8_t>(outcome));
}

constexpr std::uint16_t NO_OUTCOME = 0;
constexpr std::uint16_t EVERY_OUTCOME = static_cast<std::uint16_t>((1u << OUTCOME_COUNT) - 1);
static_assert(OUTCOME_COUNT <= 16, "an outcome mask holds every outcome");

// Whether something outside the status took the bot from it (another start, a reset, an order), so an end without
// result is no failure of its work
constexpr bool Cut(Outcome outcome) { return outcome == Outcome::Interrupted || outcome == Outcome::Ordered; }

// One row per status. A status that has a clean-up runs it at every end, so none goes without its end row.
// durationIsNormalEnd: TimedOut is the status's normal end, not a failure to do its work.
struct StatusRow
{
    std::uint16_t cleansUp;
    bool durationIsNormalEnd;
};

inline constexpr StatusRow STATUS_ROWS[] = {
    {NO_OUTCOME, false},     // idle
    {NO_OUTCOME, false},     // go grind
    {NO_OUTCOME, false},     // go camp
    {NO_OUTCOME, true},      // wander random
    {NO_OUTCOME, true},      // wander npc
    {NO_OUTCOME, false},     // do quest
    {NO_OUTCOME, false},     // travel flight
    {NO_OUTCOME, true},      // rest
    {EVERY_OUTCOME, true},   // outdoor PvP: the area's memory at every end
    {NO_OUTCOME, false},     // do gather
    {EVERY_OUTCOME, false},  // travel
    {EVERY_OUTCOME, false},  // errands
    {EVERY_OUTCOME, false},  // do fish: the weapon back and the FishTrip row at every end
    {NO_OUTCOME, false},     // do join
};
static_assert(sizeof(STATUS_ROWS) / sizeof(STATUS_ROWS[0]) == STATUS_COUNT, "every status has a row");

// Whether ending `status` with `outcome` runs the status's own clean-up before the status is replaced.
constexpr bool CleansUp(std::uint32_t status, Outcome outcome)
{
    return status < STATUS_COUNT && (STATUS_ROWS[status].cleansUp & OutcomeBit(outcome)) != 0;
}

// Whether a TimedOut end of `status` is its normal end (wander random, wander npc, rest, outdoor PvP).
constexpr bool DurationIsNormalEnd(std::uint32_t status)
{
    return status < STATUS_COUNT && STATUS_ROWS[status].durationIsNormalEnd;
}

// Whether a bot that takes `status` sets out on work or a trip: every status but idle and a rest (the bot's own, a sick
// one's, the leaving of awareness)
constexpr bool SetsOut(std::uint32_t status)
{
    return status < STATUS_COUNT && status != STATUS_IDLE && status != STATUS_REST;
}

// The reset rule: a reset ends the status as Interrupted, except that a held trip keeps its holder's status across a
// far teleport.
constexpr bool KeepsStatus(bool farTeleport, bool holdsTrip) { return farTeleport && holdsTrip; }

// A reset's effect on one member group of the bot's RPG state: the group starts fresh or stays as it is
enum class ResetEffect : std::uint8_t
{
    Fresh,
    Kept
};

// The one list of what a reset (RpgStatus::Reset) does to the bot's RPG member groups: the status starts over unless
// KeepsStatus keeps it (a kept trip keeps its start); the planner's view goes with the status, as its goal is what the
// trip is for (CN.64); the RPG memos start fresh; travel's record of failed attempts stays (only a logout drops it); a
// test's constraints stay; the skill path stays, the bot's profession plan, which the next plan replaces
// (Planner::ResetPlanner). The bank and mail state has its own rule
// (BankMail::AfterReset: the visits end, the knowledge stays); the route request ids are BotTravel's, which a reset
// does not touch
struct ResetList
{
    ResetEffect status;
    ResetEffect planner;
    ResetEffect rpgMemos;
    ResetEffect failures;
    ResetEffect testConstraints;
    ResetEffect skillPath;
};

constexpr ResetList ResetOf(bool farTeleport, bool holdsTrip)
{
    ResetEffect const status = KeepsStatus(farTeleport, holdsTrip) ? ResetEffect::Kept : ResetEffect::Fresh;
    return {status, status, ResetEffect::Fresh, ResetEffect::Kept, ResetEffect::Kept, ResetEffect::Kept};
}

// Whether a reset that ends `status` runs the status's own clean-up, as every other end that interrupts it does
constexpr bool ResetCleansUp(std::uint32_t status, ResetList const& list)
{
    return list.status == ResetEffect::Fresh && CleansUp(status, Outcome::Interrupted);
}

// The errand status's deadline clock (WT64c): its age without the time its trips ran, the ended ones' (endedMs) and
// the one it holds now (heldMs): a trip held for the status counts nothing
constexpr std::uint32_t NoTripMs(std::uint32_t statusMs, std::uint32_t endedMs, std::uint32_t heldMs)
{
    std::uint64_t const tripsMs = static_cast<std::uint64_t>(endedMs) + heldMs;
    return statusMs > tripsMs ? static_cast<std::uint32_t>(statusMs - tripsMs) : 0;
}

// Applies one entry of the reset list to its group
template <class Group>
void ApplyReset(ResetEffect effect, Group& group)
{
    if (effect == ResetEffect::Fresh)
        group = Group{};
}

// The held trip (WT64f; PLAN 3.20 (3), INTERFACE 1): a status holds a trip that lives in the bot's travel block, not
// in the status data. Who acts first: the route follower while the bot's status holds the trip, the status's own
// executor otherwise (the trip has ended, or none was begun). O(1)
enum class FirstActor : std::uint8_t
{
    Holder,
    Follower
};

constexpr FirstActor WhoActsFirst(bool held, std::uint32_t holder, std::uint32_t status)
{
    return held && holder == status ? FirstActor::Follower : FirstActor::Holder;
}

// QT38, PT.2 (QS.6: a bot takes every quest it comes across): the follower of a held trip runs the giver search on the
// way, whatever the trip is for: every status's trip but outdoor PvP's (a fight that is not to be turned aside) and
// a group follow trip (FOLLOW_HOLDER, past the last status: cohesion, not errands). It does so only on foot on a walk:
// a flight, a vessel's leg (its approach to the dock too) and a route still asked for keep going; a fight never
// reaches the follower. The search's own bounds hold (its reach, its give-up and its skip), so the detour has no
// second rule
constexpr bool HolderTakesGivers(std::uint32_t holder) { return holder < STATUS_COUNT && holder != STATUS_OUTDOOR_PVP; }

constexpr bool FollowerTakesGivers(std::uint32_t holder, bool onFoot, bool walking)
{
    return onFoot && walking && HolderTakesGivers(holder);
}

// A ghost's trip (pathing-instances PI8): the second holder past the last status, after FOLLOW_HOLDER (STATUS_COUNT).
// The follower steps a living bot's trip while it lives, and a ghost's while it is dead: the revive ends it
// (RpgStatus::GhostRevived)
constexpr std::uint32_t GHOST_HOLDER = STATUS_COUNT + 1;

constexpr bool FollowerSteps(std::uint32_t holder, bool alive) { return alive != (holder == GHOST_HOLDER); }

// What the follower does after that search (QT38 review). A search that holds the bot turns the trip aside, and its
// clocks pause, but an approach that waits on a trip (its own for a stand reached only far round, GoTo::ApproachBound,
// or the status's to the giver) cannot be walked off the held trip: the giver is skipped as a failed approach's is,
// and the trip steps on the same tick, so no paused clock stands over a bot that does not move
enum class TripGiver : std::uint8_t
{
    Step,   // no giver holds the bot: the trip steps
    Aside,  // the approach or the take holds the bot: the trip yields
    Skip    // the approach waits on a trip: the giver is skipped and the trip steps
};

constexpr TripGiver FollowerGiver(bool held, bool byTrip)
{
    return !held ? TripGiver::Step : (byTrip ? TripGiver::Skip : TripGiver::Aside);
}

// A giver that is the held trip's own goal (PD.3): on a trip to a giver only the trip's end judges that giver. Far
// from it, the trip steps. Near it, the approach is asked first: the trip ends as arrived only when the bot is there or
// walks on its own feet. A way that fails or needs a trip (a floor above or below) leaves the trip to its end
enum class GoalGiver : std::uint8_t
{
    Other,  // not the trip's goal: as any giver
    Step,   // the trip steps and no skip is written
    Ask,    // ask the approach
    Arrive  // the trip ends as arrived
};

enum class GiverWalk : std::uint8_t
{
    Unasked,
    Feet,    // there, or on the way on its own feet
    ByTrip,  // the approach waits on a trip
    Failed
};

constexpr GoalGiver TripGoalGiver(bool ownGoal, bool inReach, GiverWalk walk)
{
    if (!ownGoal)
        return GoalGiver::Other;
    if (!inReach || walk == GiverWalk::ByTrip || walk == GiverWalk::Failed)
        return GoalGiver::Step;
    return walk == GiverWalk::Unasked ? GoalGiver::Ask : GoalGiver::Arrive;
}

// Whose end a held trip's own end is (WT64b): travel's status is its trip, so that status ends with it; any other
// holder's status goes on and reads the end once (TripHold::Finish, TakeEnd)
constexpr bool TripEndsHolder(std::uint32_t holder) { return holder == STATUS_TRAVEL; }
static_assert(TripEndsHolder(STATUS_TRAVEL) && !TripEndsHolder(STATUS_IDLE) && !TripEndsHolder(STATUS_GO_GRIND) &&
                  !TripEndsHolder(STATUS_ERRANDS),
              "only travel's status ends with its trip");

// How a held trip ended: its holder's outcome and the end's word (a literal; Note)
struct TripEnd
{
    Outcome outcome{Outcome::Interrupted};
    char const* word{nullptr};
    float yards{0.0f};  // an end left unread (Finish): the bot to the trip's destination as the trip left it
};

// One held trip and its holder. The status core begins it with its holder's status and ends it before that status
// ends or is replaced, with the same outcome (End); a reset keeps it with its holder across a far teleport
// (KeepsStatus) and ends any other as Interrupted (Reset). A trip that ends by itself while its holder goes on
// (Finish: arrived, or a typed failure) leaves its end unread for that holder, who takes it once (TakeEnd, GoTo's
// step 3, GoToRules.h). The Player-side work (the passenger motion) is the core's.
template <class Trip>
class TripHold
{
public:
    Trip* Held() { return trip ? &*trip : nullptr; }
    Trip const* Held() const { return trip ? &*trip : nullptr; }
    std::uint32_t Holder() const { return holder; }
    TripEnd const& LastEnd() const { return lastEnd; }

    Trip& Begin(std::uint32_t status, Trip next)
    {
        trip = std::move(next);
        holder = status;
        unread = false;
        return *trip;
    }

    // The holder ends or is replaced: its trip ends with the same outcome, and nobody is left to read it, nor the
    // unread end of its earlier trip (the follow code's own stays: it is no status). False: no trip was held
    bool End(Outcome outcome, char const* word)
    {
        if (!trip)
        {
            unread = unread && endHolder >= STATUS_COUNT;
            return false;
        }
        lastEnd = {outcome, word};
        trip.reset();
        holder = STATUS_IDLE;
        unread = false;
        return true;
    }

    // The trip ended by itself (the follower's arrival or a failed leg); its holder's status goes on and reads the end
    // once. False: no trip was held
    bool Finish(Outcome outcome, char const* word, float yards = 0.0f)
    {
        std::uint32_t const by = holder;
        if (!End(outcome, word))
            return false;
        lastEnd.yards = yards;
        unread = true;
        endHolder = by;
        return true;
    }

    // The unread end of the trip this status held, once; nothing for another status or after the first read
    std::optional<TripEnd> TakeEnd(std::uint32_t status)
    {
        if (!unread || endHolder != status)
            return std::nullopt;
        unread = false;
        return lastEnd;
    }

    // The same, only where the end's word is this one: any other end stays unread
    std::optional<TripEnd> TakeEnd(std::uint32_t status, std::string_view word)
    {
        if (!unread || !lastEnd.word || word != lastEnd.word)
            return std::nullopt;
        return TakeEnd(status);
    }

    // A reset: Kept, the trip and its holder go on (a far teleport); Fresh, the holder starts over without its trip
    ResetEffect Reset(bool farTeleport)
    {
        if (KeepsStatus(farTeleport, trip.has_value()))
            return ResetEffect::Kept;
        End(Outcome::Interrupted, "reset");
        return ResetEffect::Fresh;
    }

private:
    std::optional<Trip> trip;
    std::uint32_t holder{STATUS_IDLE};
    TripEnd lastEnd;
    bool unread{false};                    // lastEnd waits for its holder (Finish)
    std::uint32_t endHolder{STATUS_IDLE};  // the status that held the finished trip
};

// A trip's abort source when its end names none: "abort:" and the outcome's word (the Travel event's source; after the
// prefix, the reason of the trip's abort decision and of the server-log line)
constexpr char const* TripAbortSource(Outcome outcome)
{
    switch (outcome)
    {
        case Outcome::Arrived:
            return "abort:arrived";
        case Outcome::Finished:
            return "abort:finished";
        case Outcome::TimedOut:
            return "abort:timeout";
        case Outcome::Stuck:
            return "abort:stuck";
        case Outcome::Abandoned:
            return "abort:abandoned";
        case Outcome::Interrupted:
            return "abort:interrupted";
        case Outcome::Ordered:
            return "abort:order";
        case Outcome::Sick:
            return "abort:sick";
        case Outcome::Danger:
            return "abort:danger";
    }
    return "abort:abandoned";
}

// Whether a trip's abort line goes to the server log at INFO: a trip to a named place, and every ordered end (a test
// reads a GM's hold or stop from the log); any other at DEBUG
constexpr bool TripAbortLogsInfo(bool hasPlace, Outcome outcome) { return hasPlace || outcome == Outcome::Ordered; }
}  // namespace StatusEnd

#endif
