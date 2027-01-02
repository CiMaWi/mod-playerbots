/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Steering.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "AiFactory.h"
#include "AiObjectContext.h"
#include "ArenaCc.h"
#include "ArenaInterrupt.h"
#include "ArenaInterruptSpells.h"
#include "Awareness.h"
#include "AwarenessStore.h"
#include "Battleground.h"
#include "BotEvents.h"
#include "BotMotion.h"
#include "BotSkill.h"
#include "BotTactics.h"
#include "CastBreakRules.h"
#include "CcState.h"
#include "CellImpl.h"
#include "Chat.h"
#include "CheckMountStateAction.h"
#include "CombatManager.h"
#include "CombatRecord.h"
#include "CombatTarget.h"
#include "CombatTrace.h"
#include "ControlStrategy.h"
#include "Creature.h"
#include "CreatureFacts.h"
#include "EnemyHarms.h"
#include "EnemyPicture.h"
#include "EngineRules.h"
#include "EventLog.h"
#include "EventWanted.h"
#include "FightAreaRules.h"
#include "FightAreas.h"
#include "FightCircles.h"
#include "FightCover.h"
#include "FightShiftRules.h"
#include "FightStandRules.h"
#include "Formulas.h"
#include "FreeFeetRules.h"
#include "GameTime.h"
#include "GridNotifiers.h"
#include "Group.h"
#include "HiddenMemory.h"
#include "JumpProbe.h"
#include "LastMovementValue.h"
#include "LastOrderRules.h"
#include "Log.h"
#include "Map.h"
#include "MapCollisionData.h"
#include "MotionMaster.h"
#include "MoveSpline.h"
#include "MoveSplineInit.h"
#include "MovementGenerator.h"
#include "Multiplier.h"
#include "NaturalPath.h"
#include "NaturalTurnConfig.h"
#include "NewRpgAction.h"
#include "NewRpgInfo.h"
#include "NewRpgInternal.h"
#include "ObjectAccessor.h"
#include "PathGenerator.h"
#include "PerfMonitor.h"
#include "Pet.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PointMovementGenerator.h"
#include "PullAsk.h"
#include "PvpCover.h"
#include "PvpFlag.h"
#include "PvpThreat.h"
#include "PvpValues.h"
#include "ReachRule.h"
#include "ReactionParams.h"
#include "RunUpProbe.h"
#include "SidePlan.h"
#include "SkillChoice.h"
#include "Spell.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "SteeringSourceRules.h"
#include "SteeringStore.h"
#include "StringFormat.h"
#include "SwimState.h"
#include "TargetedMovementGenerator.h"
#include "TestConstraints.h"
#include "TestOrders.h"
#include "ThreatWalkRules.h"
#include "Timer.h"
#include "TravelLegRules.h"
#include "Tune.h"
#include "WalkWay.h"
#include "WaterBoxes.h"
#include "WayCircleRules.h"
#include "World.h"
#include "WorldLog.h"

namespace Steering
{
// The shift source's side of a store: the rule's state, what the rule asks of each unit of Store::units beside it, and
// whether this fight's row of lost entries was written
struct ShiftStore
{
    FightShiftRules::State state;
    std::array<FightShiftRules::UnitFacts, SteeringRules::UNITS_MAX> more{};
    bool lostTold = false;
};

// The stand source's side of a store (positioning VP14a): the rule's state, the search's (made at the first want), what
// the two keep between them, and which whys of an open stance this one's rows told
struct StandStore
{
    FightStandRules::State state;
    FightStandRules::Orders orders;
    std::string orderName;
    std::unique_ptr<FightCover::Store> cover;
    std::uint64_t mainEnemy = 0;
    std::uint64_t patient = 0;
    FightCoverRules::Place way;                                         // the held place with the way as last drawn ...
    FightStandRules::Watched watched = FightStandRules::Watched::None;  // ... and what its anchor is
    bool exitKnown = false;  // the exit it was chosen for, looked at on a long way there
    FightCoverRules::Cell exit;
    std::uint32_t drawnMs = 0;  // the last try to draw it anew that found none
    bool noWay = false;         // ... was the last one
    std::uint32_t lookedMs = 0;
    bool again = false;  // the held place ended for good: solve without waiting for the next sweep
    // The anchor's sight, asked here only for one the fight does not ask about
    std::uint64_t sightId = 0;
    std::uint32_t sightMs = 0;
    bool sight = false;
    std::uint32_t toldOpen = 0;  // a bit per Why
    // Behind cover (VP17): the bars it reads, stopsReach and the plan of the last step, the look at the held place, and
    // whether that place was found bad already
    FightStandRules::Watches watches;
    bool holds = false;
    std::uint32_t castsUntilMs = 0;
    bool placeSeen = false;
    bool placeBad = false;
    FightStandRules::Chase chase;  // VP19: a melee bot's target
    // Circling (VP21): the obstacles of map `ringsMap`, the one the bot goes round; who is after it and since when; the
    // longest cast of the last step, and when one was last refused because the bot moves
    FightCircles::Rings rings;
    std::uint32_t ringsMap = 0;
    std::size_t ring = 0;
    std::uint64_t chaser = 0;
    std::uint32_t chaserMs = 0;
    bool chaserSkipped = false;  // the last step left its ray to a solve that waited
    std::uint32_t circleCastMs = 0;
    std::uint32_t castWantedMs = 0;  // 0: none
    std::uint32_t castLengthMs = 0;  // ... and how long that one takes
    std::uint32_t castWantedId = 0;
    std::uint32_t castTurnsMs = 0;  // when a cast last waited only for the bot's turn (NoteCastTurns); 0: none
    // The step out for a control (VP18b): the wish as last asked, when its enemy was last seen, the bot's controls when
    // the stance began, the points its search refused
    CcWished wish;
    std::uint32_t wishMs = 0;
    std::uint64_t wishSeen = 0;
    std::uint32_t wishSeenMs = 0;
    std::uint32_t outLookedMs = 0;
    std::uint32_t outCasts = 0;
    FightCoverRules::Point outFrom;  // where the bot stood then
    bool outThere = false;
    FightCoverRules::Refused refused;
    FightStandRules::Tally tally;
    bool anchorSeen = false;
    std::uint32_t steppedMs = 0;
    std::uint32_t idleMs = 0;  // the last step in which a ranged bot could do no damage (FightStandRules::Idles)
    // The walk on free feet (pvp-2 VZ4a): switched on; the attack on the bot, and whether it leaves the walk out this
    // time; its last cast bar; the last look for places; the height of the place it walks to and whether the patient
    // is seen from there
    bool walks = false;
    bool needsBar = false;  // no walk in the last step: a patient about to die needs a cast
    FreeFeetRules::Attack attack;
    bool attackIgnored = false;
    std::uint32_t barMs = 0;
    std::uint32_t waysMs = 0;
    float walkZ = 0.0f;
    std::uint32_t walkSeesMs = 0;
    bool walkSees = false;
    bool asksStanding = false;  // the cast check runs as if the bot stood (CastWishRefused)
    // A named place (VP16b): the way back asked of the navmesh ends short of it; the last try found none; whether the
    // points of a hide and of a step out keep it in sight and reach, as last asked
    struct Kept
    {
        FightCoverRules::Cell at;
        bool known = false;
        bool yes = false;
    };
    bool wayCut = false;
    bool wayless = false;
    Kept exitKept;
    Kept outKept;
};

struct HiddenStore
{
    std::uint32_t mapId = 0;
    std::uint32_t instanceId = 0;
    FightCover::Query query;
    HealersSeen healers;  // the enemies seen healing
    // HiddenHolds' last answer
    FightCoverRules::Held held = FightCoverRules::Held::Holds;
    FightCoverRules::Cell heldAt;
    HiddenWish heldWish;
    std::uint32_t heldMs = 0;  // 0: none
    // The wish of the question, its answer with the way there, and the hide taken from it (GoHide)
    HiddenWish askedWish;
    FightCoverRules::Place found;
    HiddenWish hideWish;
    FightCoverRules::Place hide;
    std::uint32_t drawnMs = 0;
};

Store::Store() = default;
Store::~Store() = default;

namespace
{
using SteeringRules::Entry;

// An order under way is renewed when this little of it is left: a step and a margin, so a late update finds the bot
// still moving (§7: the order is two to three steps long)
constexpr std::uint32_t RENEW_MS = STEP_MS + 50;
// The test source renews its entries at every step with this lapse; a source that stops renewing lapses by it
constexpr std::uint32_t RENEW_LAPSE_MS = 1000;
// The hide's owner asks once a second (EngineRules::ASK_MS); one that asks no more lets the bot go
constexpr std::uint32_t HIDE_LAPSE_MS = 3000;
// "Hold still": within a fraction of a yard of the bot's own point (§4)
constexpr float HOLD_STILL_YARDS = 0.3f;
// A test post its constraint never reached is dropped (as TravelOrders drops an order not taken in a minute)
constexpr std::uint32_t POST_TTL_MS = 60 * 1000;
constexpr float DEGREE = SteeringRules::TWO_PI / 360.0f;
// No rank at or above WAKE_RANK is broken (Store::brokenHigh)
constexpr std::uint8_t NO_BREAK = 0xFF;
// At most one `Steer wobble` row per bot in this time (AS5c): one case to draw, not a row per step
constexpr std::uint32_t WOBBLE_ROW_GAP_MS = 10 * 1000;
// The recovery's stay (AS15, AS.30): within about this many yards of where the bot rested
constexpr float RECOVER_SPOT_YARDS = 2.0f;
// WP67a: a near picture older than this says nothing of where a player's reach lies now (GoneRound)
constexpr std::uint32_t THREATS_READ_MS = 2000;

// Server-wide counters (§13)
std::atomic<std::uint64_t> stepsAll{0};
std::atomic<std::uint64_t> ordersAll{0};
std::atomic<std::uint64_t> groundAll{0};
std::atomic<std::uint64_t> jumpsAll{0};  // JM13b: the layer's jumps, and the arcs its steps asked
std::atomic<std::uint64_t> arcsAll{0};
std::atomic<std::uint64_t> refusedRawAll{0};
std::atomic<std::uint64_t> watchStepsAll{0};
std::atomic<std::uint64_t> watchMsAll{0};
std::atomic<std::uint64_t> watchWakesAll{0};
std::atomic<std::uint64_t> sightPictureAll{0};  // AT1b: the near fill's sights read from the awareness picture
std::atomic<std::uint64_t> sightRaysAll{0};     // and asked of the engine
std::atomic<std::uint64_t> carriedAll{0};       // AT7: steps a spell's movement carried the bot (no order, no stop)
std::atomic<std::uint64_t> shiftAsksAll{0};     // AU12a: the shift's ground and sight asks
std::atomic<std::uint32_t> shiftAsksMost{0};    // ... and the most of one step
std::atomic<std::uint64_t> walkAsksAll{0};      // AV4a: the walk's questions, and the time its source held a bot
std::atomic<std::uint64_t> walkHeldAll{0};

// The rows (§13), named once: the active layer's four; the watch's read and rule, and its whole step by the units seen
enum RowOf : std::uint8_t
{
    ROW_NEAR,
    ROW_DECIDE,
    ROW_DECIDE_WAY,  // the same with a way under it (AV4a)
    ROW_GROUND,
    ROW_WATER,  // the same question in the water boxes (water-movement WM11)
    ROW_SHORE,  // the shore of a unit that cannot come to the bot (WM13)
    ROW_ARCS,   // one arc of a step's jumps, or of a launch (JM13b); those of a step lie inside its decide
    ROW_ORDER,
    ROW_WATCH_READ,
    ROW_WATCH_RULE,
    ROW_WATCH_NONE,     // a watch step that saw no unit
    ROW_WATCH_FEW,      // 1 to 8
    ROW_WATCH_MANY,     // 9 to 32
    ROW_WALK_CHOICE,    // the walk's question at a step of the watch or of the walk source, all of it (AV4a)
    ROW_CARRIED,        // a step a spell's movement carried the bot: its count is the orders held (AT7)
    ROW_FIGHT,          // the fight source's facts and rule at a step (CF13c), beside the decide
    ROW_DANGER_SEARCH,  // the search for harmful areas near a harmed bot in a fight (CF19a, CF.116), at most 1/s
    ROW_HARM_SEARCH,    // AZ9: the search for enemies that harm those around them, 1/s in a fight; their places
    ROW_SHIFT,          // the shift source's facts and rule at a step (AU12a), its asks in it
    ROW_SHIFT_NEAR,     // the near fill of a step only the shift asked for
    ROW_STAND,          // the stand source's facts and rule at a step (positioning VP14a), the search in it
    ROW_STAND_LOOK,     // AZ20b: the near read for a bot that only stands, at most 1/s
    ROWS
};

PerformanceData* Row(RowOf which)
{
    static std::array<PerformanceData*, ROWS> const rows{
        sPerfMonitor.acquire(PERF_MON_VALUE, "steering near"),
        sPerfMonitor.acquire(PERF_MON_VALUE, "steering decide"),
        sPerfMonitor.acquire(PERF_MON_VALUE, "steering decide way"),
        sPerfMonitor.acquire(PERF_MON_VALUE, "steering ground"),
        sPerfMonitor.acquire(PERF_MON_VALUE, "water ground"),
        sPerfMonitor.acquire(PERF_MON_VALUE, "steering shore"),
        sPerfMonitor.acquire(PERF_MON_VALUE, "steering arcs"),
        sPerfMonitor.acquire(PERF_MON_VALUE, "steering order"),
        sPerfMonitor.acquire(PERF_MON_VALUE, "steering watch read"),
        sPerfMonitor.acquire(PERF_MON_VALUE, "steering watch rule"),
        sPerfMonitor.acquire(PERF_MON_VALUE, "steering watch step 0 units"),
        sPerfMonitor.acquire(PERF_MON_VALUE, "steering watch step 1-8 units"),
        sPerfMonitor.acquire(PERF_MON_VALUE, "steering watch step 9-32 units"),
        sPerfMonitor.acquire(PERF_MON_VALUE, "steering walk choice"),
        sPerfMonitor.acquire(PERF_MON_VALUE, "steering carried"),
        sPerfMonitor.acquire(PERF_MON_VALUE, "steering fight"),
        sPerfMonitor.acquire(PERF_MON_VALUE, "steering danger search"),
        sPerfMonitor.acquire(PERF_MON_VALUE, "steering harm search"),
        sPerfMonitor.acquire(PERF_MON_VALUE, "steering shift"),
        sPerfMonitor.acquire(PERF_MON_VALUE, "steering shift near"),
        sPerfMonitor.acquire(PERF_MON_VALUE, "steering stand"),
        sPerfMonitor.acquire(PERF_MON_VALUE, "steering stand look")};
    if (!PerfMonitor::IsEnabled())
        return nullptr;
    return rows[which];
}

// The test source's posts: `aw steer` on the world thread, taken on the bot's map thread at its next update
struct Item
{
    enum class What : std::uint8_t
    {
        Place,    // place <x> <y> <range>
        Away,     // away <degrees> <yards> <range>: a place from where the bot stands at the take
        Farther,  // farther <entry> <yards>: the nearest creature of the entry, at the take
        Within,   // within <entry> <yards>; both also at a fight's ranks: reach, beside (within), back (farther)
        Flee,     // flee <entry>: away from that creature, as a flight's homes
        Hold      // hold: still, at the bot's place at the take
    };
    What what = What::Place;
    float a = 0.0f;
    float b = 0.0f;
    float c = 0.0f;
    std::uint32_t entry = 0;
    Rank rank = Rank::TestPlace;  // Farther, Within, Flee
};

struct Post
{
    bool clear = false;
    bool withAi = false;  // the bot's own AI goes on beside the entries (no passive): its raw orders meet the refusal
    bool once = false;
    std::uint32_t lapseMs = 0;
    std::optional<std::uint32_t> commitMs;  // how long the bot keeps a heading; none: its skill's (KeepsMs)
    std::vector<Item> items;
    bool leaves = false;  // named off: LeavePlace
    std::optional<NamedPlace> named;
    std::uint32_t postedMs = 0;
};

std::mutex postsLock;
std::unordered_map<std::uint64_t, std::vector<Post>> posts;
std::atomic<std::uint32_t> postCount{0};

Store& StoreOf(PlayerbotAI* botAI)
{
    if (!botAI->steering)
        botAI->steering = std::make_unique<Store>();
    return *botAI->steering;
}

// How long the bot keeps a heading (AX36): by its focus. Asked at every step, since a skill may be set at any time
std::uint32_t KeepsMs(PlayerbotAI* botAI)
{
    BotSkill const& skill = botAI->GetBotSkill();
    return SteeringRules::CommitMs(skill.Full() ? 1.0f : SkillPosition(skill.GetAttribute(BotAttribute::Focus)));
}

// The list and the test source's entries go, with the rule's memory and the last step's state
void Empty(Store& store)
{
    SteeringRules::Empty(store.list);
    store.flightWay = FlightWay{};
    store.keepsDry = false;
    store.walkDry = false;
    store.testCount = 0;
    store.testRenew = false;
    store.memory = SteeringRules::Memory{};
    store.orderedCandidate = SteeringRules::NO_DIRECTION;
    // The AI moves the bot from here on: the next decision to stand stops it again
    store.stopped = false;
    store.walkWord = nullptr;
    store.last.report = SteeringRules::Report{};
    store.last.decision = SteeringRules::Decision{};
    store.brokenHigh = NO_BREAK;
    store.cleared = false;
    store.moveA = SteeringRules::NO_MOVE_YET;
    store.moveB = SteeringRules::NO_MOVE_YET;
    store.refusedBefore = {};
}

// How the layer's time with the bot ended (§10): its entries were cleared or lapsed (the step), the bot died or left
// the map or was teleported (the update, the teleport)
enum class EndWhy : std::uint8_t
{
    Cleared,
    Lapsed,
    Died,
    Moved
};

// The wake (§9): the scheduler's event, so the check it brings shows as one (cause event, woken by steer) and never
// comes before a wait an action asked for
void WakeAI(PlayerbotAI* botAI, Store& store)
{
    botAI->Notify(BotEvents::Steer);
    ++store.wakes;
}

// The world log's `Steer` rows (AS5c): on changes only, never per step; src is the word and what follows it, amount
// the ms since the layer took the bot
char const* SourceWord(std::uint8_t source)
{
    switch (static_cast<Source>(source))
    {
        case Source::Test:
            return "test";
        case Source::Flight:
            return "flight";
        case Source::Walk:
            return "walk";
        case Source::Recover:
            return "recover";
        case Source::Fight:
            return "fight";
        case Source::Shift:
            return "shift";
        case Source::Stand:
            return "stand";
        case Source::PvpFlight:
            return "pvp_flight";
        case Source::Breath:
            return "breath";
        case Source::Hide:
            return "hide";
        default:
            return "other";
    }
}

char const* StateWord(SteeringRules::State state)
{
    switch (state)
    {
        case SteeringRules::State::Inactive:
            return "inactive";
        case SteeringRules::State::Held:
            return "held";
        case SteeringRules::State::Pressed:
            return "pressed";
        case SteeringRules::State::Blocked:
            return "blocked";
        case SteeringRules::State::NoProgress:
            return "noprogress";
        case SteeringRules::State::CannotMove:
            return "cannotmove";
        case SteeringRules::State::NoGround:
            return "noground";
        case SteeringRules::State::NoWay:
            return "noway";
        case SteeringRules::State::Carried:
            return "carried";
    }
    return "other";
}

char const* EndWord(EndWhy why)
{
    switch (why)
    {
        case EndWhy::Cleared:
            return "cleared";
        case EndWhy::Lapsed:
            return "lapsed";
        case EndWhy::Died:
            return "died";
        case EndWhy::Moved:
            return "moved";
    }
    return "other";
}

// Each source with entries once, in the list's order, a space before each
std::string SourceWords(SteeringRules::List const& list)
{
    std::string text;
    std::uint32_t seen = 0;
    for (std::size_t i = 0; i < list.count; ++i)
    {
        std::uint8_t const source = list.entries[i].source;
        std::uint32_t const bit = source < 32 ? 1u << source : 0x80000000u;
        if (seen & bit)
            continue;
        seen |= bit;
        text += ' ';
        text += SourceWord(source);
    }
    return text;
}

// `begin <sources>`: the sources with entries; id the entries
void BeginRow(Player* bot, Store const& store)
{
    if (!EventLog::Wanted(EventLog::EventType::Steer))
        return;
    std::string const text = "begin" + SourceWords(store.list);
    EventLog::Emit(bot, EventLog::EventType::Steer, text.c_str(), static_cast<std::uint32_t>(store.list.count), 0);
}

// `place rest` when FightPlace's failed tries end the row for PLACE_REST_MS, `place again` when its tries begin anew
// on the same target after it (FP5, CF13g); id the failed tries, amount the rest's ms; on changes only
void PlaceRestRow(Player* bot, FightPlaceRules::Memory const& before, FightPlaceRules::Memory const& after)
{
    bool const rest = !before.resting && after.resting;
    bool const again = before.resting && !after.resting && before.targetId == after.targetId;
    if ((!rest && !again) || !EventLog::Wanted(EventLog::EventType::Steer))
        return;
    EventLog::Emit(bot, EventLog::EventType::Steer, rest ? "place rest" : "place again", FightPlaceRules::PLACE_TRIES,
                   FightPlaceRules::PLACE_REST_MS);
}

// `place yield` when a point move of other code ends FightPlace's row (CF.114); id the move's generator type,
// amount the ms it had run
void PlaceYieldRow(Player* bot, std::uint8_t generator, std::uint32_t ranMs)
{
    if (EventLog::Wanted(EventLog::EventType::Steer))
        EventLog::Emit(bot, EventLog::EventType::Steer, "place yield", generator, ranMs);
}

// The areas in the fight step's facts (FP6, AZ9; Store::facts)
std::size_t FactAreas(Store const& store) { return store.factCount; }

// `danger stay pulse` or `danger stay death` (AZ9) when the bot stands in the circle of an enemy's pulse, or of a near
// death, that its role stays in; id the harms near it; once per stretch
void DangerStayRow(Player* bot, Store& store, FightPlaceRules::AreaSource stays)
{
    using FightPlaceRules::AreaSource;
    if (stays != store.harmStays && stays != AreaSource::Ground && EventLog::Wanted(EventLog::EventType::Steer))
        EventLog::Emit(bot, EventLog::EventType::Steer,
                       stays == AreaSource::Pulse ? "danger stay pulse" : "danger stay death",
                       static_cast<std::uint32_t>(store.harms.count), 0);
    store.harmStays = stays;
}

// `danger end` when the escape out of harmful ground ends (CF.117): id 0 out, 1 the areas gone (ended, vetoed or no
// longer found), 2 the Fight source ended; amount the escape's ms
void DangerEndRow(Player* bot, Store& store, std::uint32_t why, std::uint32_t now)
{
    if (!store.dangerFromMs)
        return;
    if (EventLog::Wanted(EventLog::EventType::Steer))
        EventLog::Emit(bot, EventLog::EventType::Steer, "danger end", why, getMSTimeDiff(store.dangerFromMs, now));
    store.dangerFromMs = 0;
}

// What cut the escape under way while its areas are still there (awareness-8 BA6), before its `danger end` 2:
// `stopped by <action>` or `moved by <action>` (id its generator) where another stop or move has the bot,
// `cut by <why>` (path, cannotorder, ended, entries) for every other reason of the step; amount the escape's ms
void DangerCutRow(PlayerbotAI* botAI, Player* bot, Store const& store, FightPlaceRules::Why why, std::uint32_t now)
{
    if (!store.dangerFromMs || !FactAreas(store) || !EventLog::Wanted(EventLog::EventType::Steer))
        return;

    bool const moved = why == FightPlaceRules::Why::ForeignMove;
    std::string text = moved ? "moved by " : why == FightPlaceRules::Why::ForeignStop ? "stopped by " : "cut by ";
    text += moved || why == FightPlaceRules::Why::ForeignStop
                ? BotMotion::StopperName(botAI, FightPlaceRules::FOREIGN_STOP_MS)
                : FightPlaceRules::WhyWord(why);
    EventLog::Emit(bot, EventLog::EventType::Steer, text.c_str(), moved ? store.moves.otherGenerator : 0,
                   getMSTimeDiff(store.dangerFromMs, now));
}

// `danger` when the step's highest broken entry becomes FightDanger's (CF.117; id the areas in the facts), its end
// when it no longer is; on changes only. `danger pulse`, `danger death`: the bot stands deepest in an enemy's (AZ9)
void DangerRows(Player* bot, Store& store, bool danger, std::uint32_t now)
{
    if (!danger)
    {
        DangerEndRow(bot, store, FactAreas(store) ? 0 : 1, now);
        return;
    }
    if (store.dangerFromMs)
        return;
    store.dangerFromMs = std::max<std::uint32_t>(now, 1);
    if (EventLog::Wanted(EventLog::EventType::Steer))
    {
        using FightPlaceRules::AreaSource;
        AreaSource const source = FactAreas(store) ? store.facts[0].source : AreaSource::Ground;
        EventLog::Emit(bot, EventLog::EventType::Steer,
                       source == AreaSource::Pulse   ? "danger pulse"
                       : source == AreaSource::Death ? "danger death"
                                                     : "danger",
                       static_cast<std::uint32_t>(FactAreas(store)), 0);
    }
}

// `kite end <word>` (AU60d): what came of the step; id the tenths of a yard to the enemy, amount ms since the step
// began
void KiteEndRow(Player* bot, Store& store, FightPlaceRules::KiteEnd end, float apart)
{
    using FightPlaceRules::KiteEnd;
    if (EventLog::Wanted(EventLog::EventType::Steer))
    {
        char const* const text = end == KiteEnd::Cast      ? "kite end cast"
                                 : end == KiteEnd::Reached ? "kite end reached"
                                 : end == KiteEnd::Late    ? "kite end late"
                                                           : "kite end left";
        EventLog::Emit(bot, EventLog::EventType::Steer, text, static_cast<std::uint32_t>(apart * 10.0f),
                       getMSTimeDiff(store.kiteFromMs, getMSTime()));
    }
    store.kiteEnemy = 0;
}

// The `kite` rows of FightBack's step from a held or slower enemy (AU60d): `kite held`, `kite slowed` or `kite slow`
// (by nature) where it begins (id the tenths of a yard to the enemy, amount the tenths it goes to), then one `kite end`
void KiteRows(Player* bot, Store& store, FightPlaceRules::Facts const& f, FightPlaceRules::BackStep const& step,
              std::uint32_t now)
{
    using FightPlaceRules::KiteEnd;
    bool const walks = step.yards > 0.0f;
    if (!walks && !store.kiteEnemy)
        return;
    FightPlaceRules::Unit const* const enemy = FightPlaceRules::Find(f, f.enemyId);
    float const apart = enemy ? std::hypot(enemy->x - f.x, enemy->y - f.y) : 0.0f;
    if (walks && (!store.kiteEnemy || store.kiteFromMs != step.beganMs))
    {
        if (store.kiteEnemy)
            KiteEndRow(bot, store, KiteEnd::Left, apart);
        store.kiteEnemy = step.enemyId;
        store.kiteFromMs = step.beganMs;
        store.kiteWalks = true;
        store.kiteChannel = false;
        if (EventLog::Wanted(EventLog::EventType::Steer))
            EventLog::Emit(bot, EventLog::EventType::Steer,
                           !f.enemyMoves                                         ? "kite held"
                           : f.slowLeftSeconds < FightPlaceRules::NO_END_SECONDS ? "kite slowed"
                                                                                 : "kite slow",
                           static_cast<std::uint32_t>(apart * 10.0f), static_cast<std::int64_t>(step.yards * 10.0f));
        return;
    }
    store.kiteWalks = walks;
    KiteEnd const end =
        FightPlaceRules::KiteEnds(walks, enemy && f.enemyId == store.kiteEnemy, apart <= f.enemyReach,
                                  store.kiteChannel && !f.casting, getMSTimeDiff(store.kiteFromMs, now));
    if (end != KiteEnd::None)
        KiteEndRow(bot, store, end, apart);
}

// `danger wait` once per stretch in which the bot has had danger rows and its target out of reach for DANGER_WAIT_MS
// (CF.108, CF.117); id the areas in the facts, amount the ms
void DangerWaitRow(Player* bot, Store& store, bool waiting, std::uint32_t now)
{
    if (!waiting)
    {
        store.dangerWaitFromMs = 0;
        store.dangerWaitWritten = false;
        return;
    }
    if (!store.dangerWaitFromMs)
    {
        store.dangerWaitFromMs = std::max<std::uint32_t>(now, 1);
        return;
    }
    std::uint32_t const ms = getMSTimeDiff(store.dangerWaitFromMs, now);
    if (store.dangerWaitWritten || ms < FightAreaRules::DANGER_WAIT_MS)
        return;
    store.dangerWaitWritten = true;
    if (EventLog::Wanted(EventLog::EventType::Steer))
        EventLog::Emit(bot, EventLog::EventType::Steer, "danger wait", static_cast<std::uint32_t>(FactAreas(store)),
                       ms);
}

// `danger veto <multiplier>` when a veto leaves the areas out and the step before left none out (CF.117); id the areas
void DangerVetoRow(Player* bot, Store const& store, Multiplier* by)
{
    if (!EventLog::Wanted(EventLog::EventType::Steer))
        return;
    std::string const text = "danger veto " + (by ? by->getName() : std::string("unknown"));
    EventLog::Emit(bot, EventLog::EventType::Steer, text.c_str(),
                   static_cast<std::uint32_t>(store.areaCount + store.harms.count), 0);
}

// `state <word>`; id the entries
void StateRow(Player* bot, Store const& store, std::uint32_t now)
{
    if (!EventLog::Wanted(EventLog::EventType::Steer))
        return;
    std::string const text = std::string("state ") + StateWord(store.last.report.state);
    EventLog::Emit(bot, EventLog::EventType::Steer, text.c_str(), static_cast<std::uint32_t>(store.list.count),
                   getMSTimeDiff(store.beginMs, now));
}

// `wobble ...` (SteeringRules::WobbleText, AS.23): the step's place is the row's; id the entries written, at most one
// row in WOBBLE_ROW_GAP_MS. `prepared`: the step's, in space after a step of the water rule
template <typename P>
void WobbleRow(Player* bot, Store& store, SteeringRules::PreparedAt<P> const& prepared, std::uint8_t move,
               std::uint32_t now)
{
    ++store.wobbles;
    if (store.wobbleRows && getMSTimeDiff(store.wobbleRowMs, now) < WOBBLE_ROW_GAP_MS)
        return;
    if (!EventLog::Wanted(EventLog::EventType::Steer))
        return;
    std::array<char, SteeringRules::WOBBLE_TEXT_MAX> text{};
    SteeringRules::WobbleCut const made = SteeringRules::WobbleText(
        text.data(), text.size(), store.moveA, store.moveB, move, prepared, store.refusedNow, store.reached.data());
    EventLog::Emit(bot, EventLog::EventType::Steer, text.data(), static_cast<std::uint32_t>(made.written),
                   static_cast<std::int64_t>(made.cut));
    ++store.wobbleRows;
    store.wobbleRowMs = now;
}

bool CanMove(Unit const* unit)
{
    return unit->IsAlive() && !unit->IsRooted() &&
           !unit->HasUnitState(UNIT_STATE_ROOT | UNIT_STATE_STUNNED | UNIT_STATE_CONFUSED | UNIT_STATE_FLEEING);
}

// A swimmer's run is its swim: the core launches its moves at that speed (MovementInfo::GetSpeedType)
float RunSpeed(Unit const* unit)
{
    return unit->GetSpeed(unit->HasUnitMovementFlag(MOVEMENTFLAG_SWIMMING) ? MOVE_SWIM : MOVE_RUN);
}

// The speed a unit moves with now (§3, SteeringRules::AllowedSpeed): its running spline's own speed when it has one
// (a walking creature carries no walk flag), else walk or run by its flag. The bot's own speed, which its candidates
// go at, ignores its spline: a bot runs or stands (§6)
float AllowedSpeed(Unit const* unit, bool bySpline)
{
    SteeringRules::SpeedOf in;
    in.canMove = CanMove(unit);
    Movement::MoveSpline const* spline = unit->movespline;
    in.onSpline = bySpline && spline && spline->Initialized() && !spline->Finalized();
    in.splineSpeed = in.onSpline ? spline->Velocity() : 0.0f;
    in.walkFlag = unit->IsWalking();
    in.walk = unit->GetSpeed(MOVE_WALK);
    in.top = RunSpeed(unit);
    if (unit->IsFlying())
        in.top = std::max(in.top, unit->GetSpeed(MOVE_FLIGHT));
    return SteeringRules::AllowedSpeed(in);
}

// One grid visit of the near radius: enemies, and the units an entry names (§3); the nearest UNITS_MAX are kept
struct NearWorker
{
    Player* bot;
    float yards = NEAR_YARDS;
    std::array<std::uint64_t, SteeringRules::LIST_MAX> named{};
    std::size_t namedCount = 0;
    std::array<Unit*, SteeringRules::UNITS_MAX> kept{};
    std::array<float, SteeringRules::UNITS_MAX> keptDistance{};
    std::size_t keptCount = 0;

    void Visit(PlayerMapType& m)
    {
        for (PlayerMapType::iterator itr = m.begin(); itr != m.end(); ++itr)
            Offer(itr->GetSource());
    }

    void Visit(CreatureMapType& m)
    {
        for (CreatureMapType::iterator itr = m.begin(); itr != m.end(); ++itr)
            Offer(itr->GetSource());
    }

    template <class NOT_INTERESTED>
    void Visit(GridRefMgr<NOT_INTERESTED>&)
    {
    }

    bool Named(std::uint64_t id) const
    {
        for (std::size_t i = 0; i < namedCount; ++i)
            if (named[i] == id)
                return true;
        return false;
    }

    // An enemy: a creature that would attack the bot on sight (none attacks a unit immune to creatures) or fights the
    // bot's side; a hostile player or pet
    bool Enemy(Unit* unit, Creature* creature) const
    {
        if ((creature && creature->IsTrigger()) || unit->HasUnitFlag(UNIT_FLAG_NON_ATTACKABLE) ||
            unit->HasUnitFlag(UNIT_FLAG_NON_ATTACKABLE_2))
            return false;
        bool const hostile = unit->IsHostileTo(bot);
        if (unit->IsControlledByPlayer())
            return hostile;
        Unit* victim = unit->GetVictim();
        if (unit->IsInCombat() && victim && (victim == bot || victim->IsFriendlyTo(bot)))
            return true;
        return hostile && creature && !bot->IsImmuneToNPC() && creature->HasReactState(REACT_AGGRESSIVE) &&
               !creature->IsCivilian() && !creature->IsImmuneToPC() && !unit->IsCritter();
    }

    void Offer(Unit* unit)
    {
        if (unit == bot || !unit->IsInWorld() || !unit->IsAlive() || !unit->InSamePhase(bot))
            return;
        float const distance = unit->GetExactDist2d(bot);
        if (distance > yards)
            return;
        // Being named shows no enemy player the bot does not perceive (VP.1)
        bool const isNamed = Named(unit->GetGUID().GetRawValue()) && !IsHiddenEnemyPlayer(bot, unit);
        if (!isNamed && (!Enemy(unit, unit->ToCreature()) || !bot->CanSeeOrDetect(unit)))
            return;
        // A named unit is kept before any other
        Keep(unit, isNamed ? KEPT_FIRST : distance);
    }

    // WP67a: a player the bot keeps away from, at WorldPvp's own distance: kept before the others too
    void OfferThreat(Player* player)
    {
        for (std::size_t i = 0; i < keptCount; ++i)
            if (kept[i] == player)
            {
                keptDistance[i] = KEPT_FIRST;
                return;
            }
        Keep(player, KEPT_FIRST);
    }

    static constexpr float KEPT_FIRST = -1.0f;

    void Keep(Unit* unit, float rank)
    {
        if (keptCount < kept.size())
        {
            kept[keptCount] = unit;
            keptDistance[keptCount++] = rank;
            return;
        }
        std::size_t farthest = 0;
        for (std::size_t i = 1; i < keptCount; ++i)
            if (keptDistance[i] > keptDistance[farthest])
                farthest = i;
        if (rank < keptDistance[farthest])
        {
            kept[farthest] = unit;
            keptDistance[farthest] = rank;
        }
    }
};

// AT2a3: the bot's place and its live spline's points on, with their heights: where the bot will stand when a
// creature's range passes, so the band is measured there (SteeringRules::HeightToWay). A bot that stands has its place
SteeringRules::WayHeights HeightsNow(Player* bot)
{
    SteeringRules::WayHeights way;
    way.points[0] = {bot->GetPositionX(), bot->GetPositionY()};
    way.z[0] = bot->GetPositionZ();
    way.count = 1;
    Movement::MoveSpline const* spline = bot->movespline;
    if (spline->Finalized())
        return way;
    auto const& curve = spline->_Spline();
    for (int i = spline->_currentSplineIdx() + 1; i <= curve.last() && way.count < way.points.size(); ++i)
    {
        G3D::Vector3 const& point = curve.getPoint(i);
        way.points[way.count] = {point.x, point.y};
        way.z[way.count++] = point.z;
    }
    return way;
}

// The same while the walk source holds the bot (AV.35): its place and the way it walks. The route it left may lead
// right past a creature that the way goes round or under
SteeringRules::WayHeights HeightsOfWay(Player* bot, WayStore const& walk)
{
    SteeringRules::WayHeights way;
    std::array<WayRoundRules::Spot, SteeringRules::WAY_POINTS> places{};
    way.count = WalkChoiceRules::PlacesAhead(walk.state,
                                             {bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()}, places);
    for (std::size_t i = 0; i < way.count; ++i)
    {
        way.points[i] = {places[i].x, places[i].y};
        way.z[i] = places[i].z;
    }
    return way;
}

// Whether the unit is after the bot: a player by its target, else by its victim
bool AfterBot(Player const* bot, Unit const* unit)
{
    Player const* const player = unit->ToPlayer();
    return player ? player->GetTarget() == bot->GetGUID() : unit->GetVictim() == bot;
}

// WM13: the shore of a creature that cannot come to where the bot is. In water is contact with it, as the engine asks
// (Unit::isInAccessiblePlaceFor). Few creatures read the map: flyers that do not enter water, swimmers that do not
// leave it
float ShoreOf(Player const* bot, Creature const* creature)
{
    bool const enters = creature->CanEnterWater();
    bool const leaves = creature->CanWalk() || creature->CanFly();
    if (enters && leaves)
        return SteeringRules::NO_SHORE_YARDS;
    PerfMonitorScope const scope(Row(ROW_SHORE));
    G3D::Vector3 const from(creature->GetPositionX(), creature->GetPositionY(), creature->GetPositionZ());
    G3D::Vector3 const way = G3D::Vector3(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()) - from;
    // Asked from the higher of the two, so the bed between them does not hide the water over it
    float const z = std::max(from.z, from.z + way.z) + 1.0f;
    return SteeringRules::ShoreYards(enters, leaves, TouchesWater(bot), std::hypot(way.x, way.y),
                                     [bot, &from, &way, z](float share)
                                     {
                                         return bot->GetMap()
                                                    ->GetLiquidData(bot->GetPhaseMask(), from.x + way.x * share,
                                                                    from.y + way.y * share, z,
                                                                    bot->GetCollisionHeight(), {})
                                                    .Status != LIQUID_MAP_NO_WATER;
                                     });
}

// `threatReach`: of a player the bot keeps away from (WP67a), 0 for every other unit
SteeringRules::Unit Describe(Player* bot, Unit* unit, SteeringRules::WayHeights const& way, float threatReach)
{
    SteeringRules::Unit seen;
    Creature* creature = unit->ToCreature();
    Player* player = unit->ToPlayer();
    bool const pet = !player && unit->IsControlledByPlayer();
    bool const npc = creature && !pet;
    seen.player = player != nullptr;
    seen.id = unit->GetGUID().GetRawValue();
    bool const hostile = unit->IsHostileTo(bot);
    // A neutral unit is here because it fights the bot's side or an entry names it: an enemy to this layer
    seen.side = Awareness::SideOf(bot, unit, hostile) == AwarenessRules::Side::Ally ? SteeringRules::Side::Ally
                                                                                    : SteeringRules::Side::Enemy;
    seen.x = unit->GetPositionX();
    seen.y = unit->GetPositionY();
    seen.z = unit->GetPositionZ();
    seen.facing = unit->GetOrientation();
    seen.allowedSpeed = AllowedSpeed(unit, true);

    // The direction of the server's current move; a client's player from its movement keys and facing. A swimmer's
    // slant too: one that moves straight up or down moves for the water rule alone (InSpace)
    bool const swims = unit->HasUnitMovementFlag(MOVEMENTFLAG_SWIMMING);
    Movement::MoveSpline const* spline = unit->movespline;
    if (spline && spline->Initialized() && !spline->Finalized())
    {
        G3D::Vector3 const next = spline->CurrentDestination();
        float const dx = next.x - seen.x;
        float const dy = next.y - seen.y;
        if (dx * dx + dy * dy > 0.01f)
        {
            seen.moving = true;
            seen.moveAngle = std::atan2(dy, dx);
        }
        if (float const dz = next.z - seen.z; swims && std::abs(dz) > 0.1f)
            seen.movePitch = std::atan2(dz, seen.moving ? std::hypot(dx, dy) : 0.0f);
    }
    else if (player)
    {
        float const ahead = (unit->HasUnitMovementFlag(MOVEMENTFLAG_FORWARD) ? 1.0f : 0.0f) -
                            (unit->HasUnitMovementFlag(MOVEMENTFLAG_BACKWARD) ? 1.0f : 0.0f);
        float const left = (unit->HasUnitMovementFlag(MOVEMENTFLAG_STRAFE_LEFT) ? 1.0f : 0.0f) -
                           (unit->HasUnitMovementFlag(MOVEMENTFLAG_STRAFE_RIGHT) ? 1.0f : 0.0f);
        if (ahead != 0.0f || left != 0.0f)
        {
            seen.moving = true;
            seen.moveAngle = seen.facing + std::atan2(left, ahead);
        }
        if (swims)
        {
            // It swims where it looks; sideways it stays level
            float const pitch = unit->m_movementInfo.pitch;
            float const up = ahead * std::sin(pitch) +
                             (unit->HasUnitMovementFlag(MOVEMENTFLAG_ASCENDING) ? 1.0f : 0.0f) -
                             (unit->HasUnitMovementFlag(MOVEMENTFLAG_DESCENDING) ? 1.0f : 0.0f);
            if (std::abs(up) > 0.01f)
                seen.movePitch = std::atan2(up, std::hypot(ahead * std::cos(pitch), left));
        }
    }

    Unit* victim = unit->GetVictim();
    if (seen.side == SteeringRules::Side::Enemy)
        seen.targetsBot = AfterBot(bot, unit);
    if (creature && creature->IsInEvadeMode())
        seen.state = SteeringRules::UnitState::RunsHome;
    else if (unit->IsInCombat() && victim)
        seen.state = victim == bot ? SteeringRules::UnitState::FightsBot : SteeringRules::UnitState::FightsOther;

    // None for a neutral creature, whatever it fights: it attacks nobody on sight
    if (npc && hostile && !bot->IsImmuneToNPC())
        seen.aggroReach = Awareness::AggroReach(creature, bot);
    // Where its chase ends (ChaseMovementGenerator: both hitboxes plus contact), inside its strike reach
    seen.closesTo = unit->GetCombatReach() + bot->GetCombatReach() + CONTACT_DISTANCE;
    seen.attacksFromRange = player ? Awareness::AttacksFromRangeByClass(player->getClass())
                                   : Awareness::FightsFromRange(unit, npc ? creature : nullptr);

    // Home (§4): where it runs when it gives up
    Position const leash = Awareness::LeashPoint(unit);
    seen.homeX = leash.GetPositionX();
    seen.homeY = leash.GetPositionY();
    // The band, and the height to the keep-out's anchor where the bot stands or will within the keep-out's radius
    // (AT2a3)
    if (npc)
    {
        seen.bandYards = Awareness::HeightBand(creature, bot);
        SteeringRules::EndAtShore(seen, ShoreOf(bot, creature));
    }
    // WP67a: the bot fights nobody while a player has a reach (ThreatsNow), so one that has it selected fights it not
    if (threatReach > 0.0f)
    {
        seen.aggroReach = threatReach;
        seen.bandYards = WorldPvp::REACH_HEIGHT_YARDS;
        seen.targetsBot = false;
        if (seen.state == SteeringRules::UnitState::FightsBot)
            seen.state = SteeringRules::UnitState::FightsOther;
    }
    seen.heightToBot = SteeringRules::HeightToWay(SteeringRules::KeepOutAnchor(seen), seen.z,
                                                  seen.aggroReach + SteeringRules::AGGRO_MARGIN_YARDS + PetYards(bot),
                                                  way.points.data(), way.z.data(), way.count);
    return seen;
}

SteeringRules::Watcher WatcherOf(Player* bot);

// AT1b: the awareness picture as it stands, when it is fresh by its own age (Awareness::Read): a near read never
// rebuilds it
AwarenessRules::Picture const* FreshPicture(PlayerbotAI* botAI, Player* bot, std::uint32_t now)
{
    Awareness::Store const* awareness = botAI ? botAI->awareness.get() : nullptr;
    if (!awareness || !awareness->built ||
        !AwarenessRules::IsFresh(getMSTimeDiff(awareness->picture.builtMs, now), bot->IsInCombat() || !bot->IsAlive()))
        return nullptr;
    return &awareness->picture;
}

// The fight source's rows (Store::fightAllow): one bit per FightRow; the rows an action latches until the target
// changes (FP2)
constexpr std::uint8_t FightBit(FightRow row) { return static_cast<std::uint8_t>(1u << static_cast<unsigned>(row)); }
constexpr std::uint8_t FIGHT_LATCHED = FightBit(FightRow::Reach) | FightBit(FightRow::Place) | FightBit(FightRow::Back);

// The reach's anchor (FightPlaceRules::Facts::targetId): the one an action latched while one of its rows is on, else
// the bot's selected target
std::uint64_t FightAnchor(Player const* bot, Store const& store)
{
    if ((store.fightAllow & FIGHT_LATCHED) && store.fightAnchor)
        return store.fightAnchor;
    return bot->GetTarget().GetRawValue();
}

// FP2's latch (FightPlaceRules::Latch) as the store keeps it
FightPlaceRules::Latch LatchOf(Store const& store)
{
    FightPlaceRules::Latch latch;
    latch.rows = static_cast<std::uint8_t>(store.fightAllow & FIGHT_LATCHED);
    latch.target = store.fightLatchTarget;
    latch.anchor = store.fightAnchor;
    latch.reach = store.fightReach;
    latch.melee = store.fightMelee;
    return latch;
}

// CF.122: the bound ended the walk to this anchor and reach (the latched anchor when the grant names none)
bool WalkGivenUpFor(Store const& store, std::uint64_t anchorId, float reach)
{
    return FightPlaceRules::WalkGivenUp(store.fightMemory, anchorId ? anchorId : store.fightAnchor,
                                        reach > 0.0f ? reach : store.fightReach);
}

void SetLatch(Store& store, FightPlaceRules::Latch const& latch)
{
    store.fightAllow = static_cast<std::uint8_t>((store.fightAllow & ~FIGHT_LATCHED) | latch.rows);
    store.fightLatchTarget = latch.target;
    store.fightAnchor = latch.anchor;
    store.fightReach = latch.reach;
    store.fightMelee = latch.melee;
}

// A tank's FightPlace fact (TankFaceAction's group angle): the direction from the target to the group's ranged
// members in sight distance; false with none
bool GroupAngle(Player* bot, Unit const* target, float& angle)
{
    Group* group = bot->GetGroup();
    if (!group)
        return false;
    float sumX = 0.0f;
    float sumY = 0.0f;
    bool seen = false;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();
        if (!member || member == bot || !ReachRule::InReach(bot, member) || !member->IsAlive() || member->IsCharmed() ||
            !PlayerbotAI::IsRanged(member) || bot->GetDistance2d(member) > sPlayerbotAIConfig.SightDistance)
            continue;
        sumX += member->GetPositionX() - target->GetPositionX();
        sumY += member->GetPositionY() - target->GetPositionY();
        seen = true;
    }
    if (!seen)
        return false;
    angle = std::atan2(sumY, sumX);
    return true;
}

// FightPlace's condition (FightPlaceRules::PlaceWanted) from the target itself, and a tank's group angle; asked only
// while the place row is on
bool PlaceWantedNow(Player* bot, FightPlaceRules::Role role, std::uint64_t targetId, float& groupAngle)
{
    Unit* target = targetId ? ObjectAccessor::GetUnit(*bot, ObjectGuid(targetId)) : nullptr;
    if (!target)
        return false;
    bool const stands = !target->isMoving();
    bool const inMelee = bot->IsWithinMeleeRange(target);
    bool const afterBot = target->GetVictim() == bot;
    bool const group =
        role == FightPlaceRules::Role::Tank && stands && inMelee && afterBot && GroupAngle(bot, target, groupAngle);
    return FightPlaceRules::PlaceWanted(role, stands, inMelee, afterBot, group);
}

// FightPlaceRules::Facts::fightsUs: the unit fights the bot or its group (its victim, or a fight with the bot)
bool FightsUs(Player* bot, Unit* unit)
{
    Unit* victim = unit->GetVictim();
    if (victim == bot || unit->IsInCombatWith(bot))
        return true;
    Player* owner = victim ? victim->GetCharmerOrOwnerPlayerOrPlayerItself() : nullptr;
    return owner && bot->IsInSameRaidWith(owner);
}

// What the shift's rule asks of a unit beside SteeringRules::Unit
FightShiftRules::UnitFacts ShiftFactsOf(Player* bot, Unit* unit)
{
    FightShiftRules::UnitFacts more;
    Creature const* creature = unit->IsControlledByPlayer() ? nullptr : unit->ToCreature();
    more.creature = creature != nullptr;
    more.hostile = unit->IsHostileTo(bot);
    more.onPath = creature && Awareness::OnPath(creature);
    more.casting = EnemyCasts(unit);
    more.canMove = CanMove(unit);
    more.dead = !unit->IsAlive();
    return more;
}

// Whether the bot is in the air. The flag alone does not say it: a bot that has landed on its flying mount carries it
// until its next move (TravelLegs::FlyFlagOf), and one with a flying leader on the ground too
bool InTheAir(Player* bot)
{
    if (!bot->IsFlying())
        return false;
    auto const [groundZ, waterZ] = CheckMountStateAction::FloorBelow(bot);
    return TravelLegs::InTheAir(bot->GetPositionZ(), std::max(groundZ, waterZ));
}

// WP67a: whether the bot heeds the players it keeps away from. Not while it fights or flees, whose rules move it then
// (a player's keep-out would take it from the creature it fights); not a follower, whose leader keeps away for all; not
// in the air, for the layer's steps need the ground (it would hang there); nor while it swims, or stands at a ship's
// dock or deck. A way round or a wait that led it into the water goes on there: it would walk back out into the reach,
// again and again
bool HeedsThreats(PlayerbotAI* botAI, Player* bot, Store const& store)
{
    bool const led = store.threatLed && SteeringRules::Holds(store.list, SourceValue(Source::Walk));
    if (!WorldPvp::Enabled() || store.fightArmed || bot->IsInCombat() || (bot->IsInWater() && !led) ||
        bot->GetTransport() || bot->GetVehicle() || Awareness::Fleeing(botAI) || HoldsFlight(store.list) ||
        NewRpgTravelAction::AtTransport(botAI) || InTheAir(bot))
        return false;
    Player const* const leader = botAI->GetMaster();
    return !leader || leader == bot || !ReachRule::InReach(bot, leader) ||
           !bot->IsWithinDistInMap(leader, sPlayerbotAIConfig.SightDistance);
}

// The players the bot keeps away from now (WorldPvp::LookForThreats), for one that heeds them (HeedsThreats). None once
// it goes past them, but for its walk, which passes on their far side (THREAT_PASS_YARDS)
WorldPvp::NearThreats ThreatsNow(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t now)
{
    WorldPvp::NearThreats threats = WorldPvp::LookForThreats(botAI);
    if (SteeringRules::GoesPast(store.threatStop, bot->IsPvP(), threats.count > 0, now))
    {
        bool const walks = bot->isMoving() || SteeringRules::Holds(store.list, SourceValue(Source::Walk));
        bool const rests = SteeringRules::Holds(store.list, SourceValue(Source::Recover));
        return walks && !rests ? threats : WorldPvp::NearThreats{};
    }
    WorldPvp::OpenService(botAI, threats);
    return threats;
}

static_assert(SteeringRules::THREATS_KNOWN_MAX == WorldPvp::THREATS_NEAR_MAX,
              "the walk knows every player of the look");

// AV.52: the players `threats` gives are noted as `store.units` has them. One it no longer gives because the way round
// it led the bot out of the look (SteeringRules::StaysKnown) stays in the near picture where it was last, standing, for
// the walk and for the layer alike, while `keeps`; else it is gone. `count`: the units; returns them with those that
// stay
std::size_t KeepOutOfLook(Player* bot, Store& store, WorldPvp::NearThreats const& threats, bool keeps,
                          std::array<SteeringRules::SightMemo, SteeringRules::UNITS_MAX>& sight, std::size_t count,
                          SteeringRules::WayHeights const& way, std::uint32_t now)
{
    std::array<SteeringRules::ThreatSeen, SteeringRules::THREATS_KNOWN_MAX> const before = store.threatsSeen;
    std::size_t const beforeCount = store.threatsSeenCount;
    auto const at = [&store, &count](std::uint64_t id)
    {
        return static_cast<std::size_t>(std::find_if(store.units.begin(), store.units.begin() + count,
                                                     [id](SteeringRules::Unit const& unit) { return unit.id == id; }) -
                                        store.units.begin());
    };
    store.threatsSeenCount = 0;
    for (std::size_t i = 0; i < threats.count; ++i)
        if (std::size_t const u = at(threats.each[i].player->GetGUID().GetRawValue()); u < count)
            store.threatsSeen[store.threatsSeenCount++] = {store.units[u], now};
    std::size_t const given = store.threatsSeenCount;
    SteeringRules::Point const here{bot->GetPositionX(), bot->GetPositionY()};
    for (std::size_t i = 0; keeps && i < beforeCount && store.threatsSeenCount < store.threatsSeen.size(); ++i)
    {
        SteeringRules::ThreatSeen seen = before[i];
        if (std::any_of(store.threatsSeen.begin(), store.threatsSeen.begin() + given,
                        [&seen](SteeringRules::ThreatSeen const& one) { return one.unit.id == seen.unit.id; }) ||
            !SteeringRules::StaysKnown({seen.unit.x, seen.unit.y}, here, WorldPvp::THREAT_LOOK_YARDS,
                                       getMSTimeDiff(seen.seenMs, now)))
            continue;
        // The near picture still holds it as any other player, or not at all
        std::size_t const u = at(seen.unit.id);
        if (u >= store.units.size())
            break;
        seen.unit.moving = false;
        // The bot's own flag may have changed since
        seen.unit.aggroReach =
            WorldPvp::ThreatReachYards(bot->IsPvP() ? WorldPvp::Threat::Attackable : WorldPvp::Threat::Near);
        seen.unit.heightToBot =
            SteeringRules::HeightToWay(SteeringRules::KeepOutAnchor(seen.unit), seen.unit.z,
                                       seen.unit.aggroReach + SteeringRules::AGGRO_MARGIN_YARDS + PetYards(bot),
                                       way.points.data(), way.z.data(), way.count);
        store.threatsSeen[store.threatsSeenCount++] = seen;
        store.units[u] = seen.unit;
        if (u < count)
            continue;
        ++count;
        sight[u].id = seen.unit.id;
        for (std::size_t m = 0; m < store.sightCount; ++m)
            if (store.sight[m].id == seen.unit.id)
                sight[u] = store.sight[m];
    }
    return count;
}

// `players`: with the players the bot keeps away from (HeedsThreats); without, what is known of them stays as it was
void FillNear(PlayerbotAI* botAI, Player* bot, Store& store, RowOf row, bool players = true)
{
    PerfMonitorScope const scope(Row(row));
    NearWorker worker{bot};
    for (std::size_t i = 0; i < store.list.count; ++i)
    {
        Entry const& entry = store.list.entries[i];
        if (entry.anchor != SteeringRules::Anchor::Point && entry.unitId && worker.namedCount < worker.named.size() &&
            !worker.Named(entry.unitId))
            worker.named[worker.namedCount++] = entry.unitId;
    }
    // A fight's anchor is in the picture whatever its side (a healer's patient)
    if (store.fightArmed)
    {
        std::uint64_t const anchor = FightAnchor(bot, store);
        if (anchor && worker.namedCount < worker.named.size() && !worker.Named(anchor))
            worker.named[worker.namedCount++] = anchor;
    }
    // AZ20b: the creature a bot is led off stays in the picture until the stay ends
    if (store.standCause && SteeringRules::Holds(store.list, SourceValue(Source::Recover)))
        worker.yards = SteeringRules::STRONG_NEAR_YARDS;
    Cell::VisitObjects(bot, worker, worker.yards);
    bool const heeds = players && HeedsThreats(botAI, bot, store);
    WorldPvp::NearThreats const threats = heeds ? ThreatsNow(botAI, bot, store, getMSTime()) : WorldPvp::NearThreats{};
    for (std::size_t i = 0; i < threats.count; ++i)
        worker.OfferThreat(threats.each[i].player);
    if (players)
        store.threatMs = threats.count ? std::max<std::uint32_t>(getMSTime(), 1) : 0;
    // A rest is led farther off than a walk goes round (SteeringRules::AnyRestNear)
    bool const rests = SteeringRules::Holds(store.list, SourceValue(Source::Recover));
    float const reachNow =
        WorldPvp::ThreatReachYards(threats.threat) + (rests ? SteeringRules::THREAT_REST_YARDS : 0.0f);
    float const threatReach = store.threatStop.passes ? SteeringRules::THREAT_PASS_YARDS : reachNow;
    // AT1b (AT.5): each unit's sight where it enters the rules (SightMatters): the awareness picture's while that is
    // fresh, the engine's for a unit whose sight decides the step (SightDecides) when no answer of the last
    // SIGHT_RECHECK_MS is held, else what the bot last knew
    std::uint32_t const now = getMSTime();
    AwarenessRules::Picture const* picture = FreshPicture(botAI, bot, now);
    SteeringRules::Watcher const watcher = WatcherOf(bot);
    std::array<SteeringRules::SightMemo, SteeringRules::UNITS_MAX> sight{};
    std::uint32_t pictured = 0;
    std::uint32_t rays = 0;
    bool const none = !worker.keptCount && !store.threatsSeenCount;
    SteeringRules::WayHeights const way = none ? SteeringRules::WayHeights{}
                                          : store.way && SteeringRules::Holds(store.list, SourceValue(Source::Walk))
                                              ? HeightsOfWay(bot, *store.way)
                                              : HeightsNow(bot);
    float const petYards = worker.keptCount ? PetYards(bot) : 0.0f;
    // VP28: the enemy player a melee bot runs after, seen late; the near picture itself keeps it where it is
    std::uint32_t const chaseLag =
        store.fightArmed && store.fightRole == FightPlaceRules::Role::Melee
            ? FightPlaceRules::ChaseLagMs(Tune::Value(botAI, Tune::Key::ChaseLag, FightPlaceRules::CHASE_LAG_MS),
                                          botAI->GetPvpSkill())
            : 0;
    std::uint64_t const chased = chaseLag ? FightAnchor(bot, store) : 0;
    store.chased = {};
    for (std::size_t i = 0; i < worker.keptCount; ++i)
    {
        bool const threat =
            std::any_of(threats.each.begin(), threats.each.begin() + threats.count,
                        [&](WorldPvp::NearThreat const& entry) { return entry.player == worker.kept[i]; });
        SteeringRules::Unit& unit = store.units[i] = Describe(bot, worker.kept[i], way, threat ? threatReach : 0.0f);
        if (chased && unit.id == chased && unit.player && unit.side == SteeringRules::Side::Enemy)
            store.chased = FightPlaceRules::ChasedAt(store.chaseView, unit, {bot->GetPositionX(), bot->GetPositionY()},
                                                     std::max(store.fightReach, unit.closesTo), now, chaseLag);
        if (store.fightArmed)
        {
            store.fightsUs[i] = FightsUs(bot, worker.kept[i]);
            store.shift->more[i] = ShiftFactsOf(bot, worker.kept[i]);
        }
        SteeringRules::SightMemo& memo = sight[i];
        memo.id = unit.id;
        for (std::size_t m = 0; m < store.sightCount; ++m)
            if (store.sight[m].id == unit.id)
            {
                memo = store.sight[m];
                break;
            }
        if (!SteeringRules::SightMatters(unit))
            continue;
        std::int16_t const slot = picture ? AwarenessRules::SlotOf(*picture, unit.id) : AwarenessRules::NOT_IN_PICTURE;
        if (slot >= 0)
        {
            SteeringRules::TakeSight(memo, picture->units[slot].inSight, picture->builtMs);
            ++pictured;
        }
        else if (SteeringRules::SightStale(memo, now) && SteeringRules::SightDecides(watcher, unit))
        {
            SteeringRules::TakeSight(memo, worker.kept[i]->IsWithinLOSInMap(bot), now);
            ++rays;
        }
        // AT2a3 (AT.5): out of sight where the bot stands, the unit is asked from the point of its way nearest to it,
        // where the engine will ask (WaySightPoint); the line ends at the bot's eyes there (as EndBlindIn's)
        if (memo.known && !memo.sight && SteeringRules::WaySightStale(memo, now) &&
            SteeringRules::SightDecides(watcher, unit))
        {
            SteeringRules::Point at;
            float atZ = 0.0f;
            bool waySight = false;
            if (SteeringRules::WaySightPoint(SteeringRules::KeepOutAnchor(unit),
                                             unit.aggroReach + SteeringRules::AGGRO_MARGIN_YARDS + petYards,
                                             way.points.data(), way.z.data(), way.count, at, atZ))
            {
                Unit const* seen = worker.kept[i];
                waySight = seen->IsWithinLOS(at.x, at.y, atZ + bot->GetCollisionHeight() - seen->GetCollisionHeight());
                ++rays;
            }
            SteeringRules::TakeWaySight(memo, waySight, now);
        }
        SteeringRules::SightInto(memo, now, unit);
    }
    store.unitCount = worker.keptCount;
    if (players && (threats.count || store.threatsSeenCount))
        store.unitCount =
            KeepOutOfLook(bot, store, threats,
                          heeds && !store.threatStop.passes &&
                              SteeringRules::Holds(store.list, SourceValue(Source::Walk)) && WorldPvp::KeepsAway(botAI),
                          sight, worker.keptCount, way, now);
    store.sight = sight;
    store.sightCount = store.unitCount;
    store.nearMs = std::max<std::uint32_t>(now, 1);
    if (pictured)
        sightPictureAll.fetch_add(pictured, std::memory_order_relaxed);
    if (rays)
        sightRaysAll.fetch_add(rays, std::memory_order_relaxed);
}

// The layer's own jump (JM13b) still runs, from its run-up to the landing
bool OwnJumpRuns(Player* bot, Store const& store)
{
    MotionMaster const* const motion = bot->GetMotionMaster();
    return store.jumpOrder && motion->IsArcInFlight() &&
           motion->GetOrderNumber(MOTION_SLOT_CONTROLLED) == store.jumpOrder;
}

// Something else than the layer's own jump carries the bot
bool CarriedOff(Player* bot, Store const& store) { return Carried(bot) && !OwnJumpRuns(bot, store); }

// VP2: the next WAY_SECONDS of the path that runs for Fight, from where the bot is; no point for a path aboard, whose
// points are the vessel's
std::size_t PathAhead(Player* bot, std::array<SteeringRules::Point, FightPlaceRules::WAY_MAX>& way)
{
    Movement::MoveSpline const* const spline = bot->movespline;
    if (spline->Finalized() || spline->onTransport)
        return 0;
    std::size_t count = 0;
    way[count++] = {bot->GetPositionX(), bot->GetPositionY()};
    float left = spline->Velocity() * FightPlaceRules::WAY_SECONDS;
    for (std::int32_t i = spline->_currentSplineIdx() + 1; i <= spline->_Spline().last() && count < way.size(); ++i)
    {
        G3D::Vector3 const& point = spline->_Spline().getPoint(i);
        SteeringRules::Point const to = SteeringRules::Sub({point.x, point.y}, way[count - 1]);
        float const yards = SteeringRules::Length(to);
        if (yards >= left)
        {
            way[count] = SteeringRules::Add(way[count - 1], SteeringRules::Scale(to, yards > 0.0f ? left / yards : 0));
            return count + 1;
        }
        way[count++] = {point.x, point.y};
        left -= yards;
    }
    return count;
}

// Whose order the layer gives now: a source of safety goes before the fight's (BotMotionRules::StandingOf)
std::uint8_t LayerSource(Store const& store)
{
    std::uint8_t source = SourceValue(Source::Fight);
    for (std::size_t i = 0; i < store.list.count; ++i)
    {
        source = store.list.entries[i].source;
        if (!(FIGHT_SOURCES & 1u << source))
            break;
    }
    return source;
}

// The layer's stop, noted at the door before anything ends the move
void NoteLayerStop(PlayerbotAI* botAI, Player* bot, Store const& store)
{
    BotMotion::NoteStop(botAI, *bot, BotMotionRules::Owner::Layer, LayerSource(store));
}

// VP2: the areas break Fight's path off. "last movement" is cleared, so the time the path would have taken does not
// hold back the next one. At the edge the bot stops here, its generator with it; out of an area the order replaces it
void BreakPath(PlayerbotAI* botAI, Player* bot, Store& store, bool stop)
{
    botAI->GetAiObjectContext()->GetValue<LastMovement&>("last movement")->Get().clear();
    // The engine's own move (a fear, a knockback) is no path of the bot's: clearing it would end what carries the bot
    if (!stop || Carried(bot))
        return;
    NoteLayerStop(botAI, bot, store);
    MotionMaster* const motion = bot->GetMotionMaster();
    if (motion->GetCurrentMovementGeneratorType() != IDLE_MOTION_TYPE)
        motion->Clear();
    bot->StopMoving();
    ++store.stops;
    store.moves.path = false;
}

// LaunchMove (Steering.h) with the caller's own questions: ground(from, angle, yards) for a piece of the turn,
// keeps(path) for the whole curve. A refusal leaves the straight order. A swimmer sent straight up or down keeps its
// facing: such a line names none
template <typename Ground, typename Keeps>
std::size_t LaunchTurn(Player* bot, PathVec const& end, bool turns, Ground&& ground, Keeps&& keeps)
{
    PathVec const from{bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    TurnPath path;
    // A standing bot has no way to bend: its turn is FaceTarget's (AV.18)
    if (turns && !bot->movespline->Finalized())
        path = PlanTurn(from, bot->GetOrientation(), end,
                        [&ground](PathVec const& a, PathVec& b)
                        {
                            float const yards = PathDistance2d(a, b);
                            SteeringRules::GroundAnswer const answer =
                                ground(G3D::Vector3(a.X, a.Y, a.Z), std::atan2(b.Y - a.Y, b.X - a.X), yards);
                            b.Z = answer.endZ;
                            return SteeringRules::Passes(answer, yards);
                        });
    if (!path.Curved() || !keeps(path))
    {
        path.Count = 2;
        path.Points[0] = from;
        path.Points[1] = end;
    }

    // A generator still on the stack (chase, follow, point) would overwrite the spline at its next update
    MotionMaster* motion = bot->GetMotionMaster();
    if (motion->GetCurrentMovementGeneratorType() != IDLE_MOTION_TYPE)
        motion->Clear();
    // a seated bot stands before it is moved (AT8)
    if (bot->IsSitState())
        bot->SetStandState(UNIT_STAND_STATE_STAND);
    Movement::PointsArray points;
    points.reserve(path.Count);
    for (std::size_t i = 0; i < path.Count; ++i)
        points.emplace_back(path.Points[i].X, path.Points[i].Y, path.Points[i].Z);
    Movement::MoveSplineInit init(bot);
    init.MovebyPath(points);
    if (bot->IsInWater() && PathDistance2d(from, end) < 0.1f && std::abs(end.Z - from.Z) > 0.1f)
        init.SetOrientationFixed(true);
    return init.Launch() ? path.Count : 0;
}

// Where a decision may be a jump (JM.20): in a match that runs; elsewhere only for a flight without a way
SteeringRules::Jumps JumpsOffered(Player* bot)
{
    if (!Acore::JumpArc::CrossesByArc(*bot) || bot->IsInWater())
        return SteeringRules::Jumps::Never;
    if (!bot->GetMap()->IsBattlegroundOrArena())
        return SteeringRules::Jumps::NoWay;
    Battleground const* const battle = bot->GetBattleground();
    return battle && battle->GetStatus() == STATUS_IN_PROGRESS ? SteeringRules::Jumps::Any
                                                               : SteeringRules::Jumps::NoWay;
}

// The arcs of one step, all from the bot's place (JM13b). The bot's body and the floor are read for the first one asked
class StepArcs
{
public:
    StepArcs(Player* bot, float speed) : _bot(bot), _speed(speed) {}

    // The rule's question (§6, point 7)
    SteeringRules::ArcAnswer Ask(SteeringRules::ArcAsk const& ask)
    {
        SteeringRules::ArcAnswer answer;
        if (!Prepare(ask.goalId))
            return answer;
        _fall = ask.fall;
        Acore::NearMove::RunUpArc const arc = Fly(ask.angle, ask.runUp, ask.takeOff);
        answer.lands = arc.lands;
        answer.floor = arc.leadsOn ? SteeringRules::LandingFloor::Joined
                       : arc.lands ? SteeringRules::LandingFloor::Apart
                                   : SteeringRules::LandingFloor::None;
        answer.wall = arc.answer.block == Acore::JumpArc::Block::Wall;
        answer.seconds = arc.seconds;
        answer.damage = arc.damageOfHealth;
        answer.x = arc.answer.arc.landing.x;
        answer.y = arc.answer.arc.landing.y;
        answer.z = arc.answer.arc.landing.z;
        return answer;
    }

    // Asks the decided arc once more and sends the bot onto it. False: it has none now, or cannot leave
    bool Launch(PlayerbotAI* botAI, Store const& store, SteeringRules::Decision const& decision)
    {
        if (!_arcs)
            return false;
        Acore::NearMove::RunUpArc const arc = Fly(decision.angle, decision.yards, decision.takeOff);
        if (!arc.leadsOn)
            return false;
        // As before a walk (LaunchTurn): the generator would go on after the landing, and a seated bot stands first
        MotionMaster* const motion = _bot->GetMotionMaster();
        if (motion->GetCurrentMovementGeneratorType() != IDLE_MOTION_TYPE)
        {
            NoteLayerStop(botAI, _bot, store);
            motion->Clear();
        }
        if (_bot->IsSitState())
            _bot->SetStandState(UNIT_STAND_STATE_STAND);
        // No spline of an arc turns the bot on the server (Unit::UpdateSplinePosition)
        _bot->SetOrientation(decision.angle);
        return Acore::JumpArc::TakeOff(*_bot, {Acore::JumpArc::CrossingStep::Fly, "none", arc.answer},
                                       Acore::JumpArc::ASKER_STEER);
    }

private:
    // False: the unit a landing must lead to is gone, or in the air, where it has no floor
    bool Prepare(std::uint64_t goalId)
    {
        if (_asked)
            return _arcs.has_value();
        _asked = true;
        std::optional<Acore::JumpArc::Point> goal;
        if (goalId)
        {
            Unit const* const unit = ObjectAccessor::GetUnit(*_bot, ObjectGuid(goalId));
            if (!unit || unit->IsFlying() || unit->IsFalling() || unit->GetMotionMaster()->IsArcInFlight())
                return false;
            goal = {unit->GetPositionX(), unit->GetPositionY(), unit->GetPositionZ()};
        }
        _arcs.emplace(*_bot, _speed, goal);
        return true;
    }

    Acore::NearMove::RunUpArc Fly(float angle, float runUp, SteeringRules::TakeOff takeOff)
    {
        PerfMonitorScope const scope(Row(ROW_ARCS));
        // A direction's first two arcs leave from one place
        if (angle != _angle || runUp != _runUp)
            _floorZ =
                GroundFrom(_bot, _bot->GetPositionX(), _bot->GetPositionY(), _bot->GetPositionZ(), angle, runUp).endZ;
        _angle = angle;
        _runUp = runUp;
        return _arcs->Ask(
            {angle, runUp, _floorZ,
             takeOff == SteeringRules::TakeOff::Jump ? Acore::JumpArc::Takeoff::Jump : Acore::JumpArc::Takeoff::RunOff,
             _fall});
    }

    Player* _bot;
    float _speed;
    bool _asked = false;
    std::optional<Acore::NearMove::RunUpArcs> _arcs;
    float _fall = 0.0f;  // one step's asks share it
    float _angle = 0.0f;
    float _runUp = -1.0f;  // none yet
    float _floorZ = 0.0f;
};

// The jump (JM13b): one launch, and the bot is carried until it lands. False: it stays where it is
bool OrderJump(PlayerbotAI* botAI, Player* bot, Store& store, SteeringRules::Decision const& decision, StepArcs& arcs)
{
    PerfMonitorScope const scope(Row(ROW_ORDER));
    store.orderedCandidate = SteeringRules::NO_DIRECTION;
    if (!arcs.Launch(botAI, store, decision))
    {
        ++store.refusedLaunches;
        return false;
    }
    BotMotionRules::Order order;
    order.owner = BotMotionRules::Owner::Layer;
    order.source = LayerSource(store);
    order.word = BotMotionRules::Word::Jump;
    order.place = {decision.endX, decision.endY, decision.endZ};
    BotMotion::NoteLaunch(botAI, *bot, order, {});
    // The jump took the place of Fight's path: nobody stopped that
    store.moves.path = false;
    store.stopped = false;
    store.jumpOrder = bot->GetMotionMaster()->GetOrderNumber(MOTION_SLOT_CONTROLLED);
    ++store.jumps;
    ++store.orders;
    jumpsAll.fetch_add(1, std::memory_order_relaxed);
    ordersAll.fetch_add(1, std::memory_order_relaxed);
    return true;
}

// The order (§7): on a change of the decision or when the order under way is nearly used up, a bare move to the end the
// ground gave, a running bot's turn into it as a curve (AV9b) whose pieces ask `ground` as the decision asked it; a
// decision to stand stops a moving bot once. A jump is OrderJump's. In water (`turns` false) the order is the straight
// line the boxes were asked for
template <typename Ground>
void Order(PlayerbotAI* botAI, Player* bot, Store& store, SteeringRules::Decision const& decision, bool turns,
           Ground&& ground)
{
    PerfMonitorScope const scope(Row(ROW_ORDER));
    if (decision.move == SteeringRules::Move::Stand)
    {
        if (!bot->movespline->Finalized() && !store.stopped)
        {
            NoteLayerStop(botAI, bot, store);
            bot->StopMoving();
            store.stopped = true;
            ++store.stops;
        }
        return;
    }
    if (decision.move != SteeringRules::Move::Go)
        return;
    if (decision.candidate == store.orderedCandidate && !decision.last && BotMotion::LayerMoves(botAI) &&
        bot->movespline->Duration() - bot->movespline->timePassed() > static_cast<std::int32_t>(RENEW_MS))
        return;

    // LaunchTurn clears a generator first, also when its own launch then fails
    if (bot->GetMotionMaster()->GetCurrentMovementGeneratorType() != IDLE_MOTION_TYPE)
        NoteLayerStop(botAI, bot, store);
    std::size_t const points = LaunchTurn(
        bot, PathVec{decision.endX, decision.endY, decision.endZ}, turns,
        [&store, &ground](G3D::Vector3 const& from, float angle, float yards)
        {
            ++store.groundTests;
            groundAll.fetch_add(1, std::memory_order_relaxed);
            return ground(from, angle, yards);
        },
        [&store](TurnPath const& path)
        {
            std::array<SteeringRules::Point, TURN_POINTS> way;
            for (std::size_t i = 0; i < path.Count; ++i)
                way[i] = {path.Points[i].X, path.Points[i].Y};
            return SteeringRules::CurveKeeps(store.last.prepared, way.data(), path.Count);
        });
    if (!points)
    {
        ++store.refusedLaunches;
        return;
    }
    if (points > 2)
        ++store.curves;
    BotMotionRules::Order order;
    order.owner = BotMotionRules::Owner::Layer;
    order.source = LayerSource(store);
    order.place = {decision.endX, decision.endY, decision.endZ};
    BotMotion::NoteGlide(botAI, *bot, order);
    store.stopped = false;
    store.orderedCandidate = decision.candidate;
    ++store.orders;
    ordersAll.fetch_add(1, std::memory_order_relaxed);
}

// The end (§10): the list is empty. The layer's own order under way ends with a clear or a lapse; when the layer had
// the bot, it hands it back: "last movement" is cleared, so no wait for a move given before the layer took over and no
// duplicate test of it holds the bot, and the AI is woken. Pathing's follower plans from where the bot stands
// The watch disarms (AS16): its list goes with it
void Disarm(Store& store)
{
    store.watching = false;
    store.attention = SteeringRules::AttentionList{};
    store.chosen = SteeringRules::WalkChosen{};  // AT62: the bot stands, fights, died, boards or flies
}

// The shift's `decision` rows (AU12a): a lead's begin (`end` None) and its end
void ShiftRow(Player* bot, Store const& store, FightShiftRules::Lead const& lead, FightShiftRules::End end,
              std::uint32_t now)
{
    ObjectGuid const cause(lead.causeId);
    WorldLogFormat::Alternatives alternatives;
    if (end != FightShiftRules::End::None)
    {
        alternatives.Add({"left", bot->GetExactDist2d(lead.at.x, lead.at.y)});
        alternatives.Add({"guid", static_cast<float>(cause.GetCounter())});
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Shift, "end", FightShiftRules::Word(end),
                           static_cast<float>(getMSTimeDiff(lead.beganMs, now)) / 1000.0f, alternatives,
                           cause.GetEntry());
        return;
    }
    for (std::size_t i = 0; i < store.unitCount; ++i)
        if (store.units[i].id == lead.causeId)
            alternatives.Add({FightShiftRules::Word(lead.cause),
                              FightShiftRules::Apart(FightShiftRules::At(store.units[i]), lead.from)});
    alternatives.Add({"enemies", static_cast<float>(lead.enemyCount)});
    alternatives.Add({"shift", static_cast<float>(store.shift->state.shifts)});
    alternatives.Add({"guid", static_cast<float>(cause.GetCounter())});
    if (lead.heldBy != FightShiftRules::Held::None)
        alternatives.Add({FightShiftRules::Word(lead.heldBy), static_cast<float>(lead.heldMs) / 1000.0f});
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Shift, "lead", FightShiftRules::Word(lead.pass),
                       FightShiftRules::Apart(lead.from, lead.at), alternatives, cause.GetEntry());
}

// The shift source starts anew (AU12a), with the fight's end or a teleport: its entries and its state go, a lead under
// way with its row
void ForgetShift(Player* bot, Store& store, FightShiftRules::End why)
{
    SteeringRules::Clear(store.list, SourceValue(Source::Shift));
    if (!store.shift)
        return;
    if (store.shift->state.lead.runs)
        ShiftRow(bot, store, store.shift->state.lead, why, getMSTime());
    store.shift->state = FightShiftRules::State{};
    store.shift->lostTold = false;
}

// The walk on free feet begins, or has ended for `end` (the decision `fight_feet`): why, how long it lasted, and the
// spell it ended for
void FeetRow(Player* bot, FightStandRules::Why why)
{
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::FightFeet, "walk",
                       why == FightStandRules::Why::Shot ? "shooter" : "melee", 0.0f);
}

void FeetRow(Player* bot, StandStore const& stand, FightStandRules::State const& was, FightStandRules::End end,
             std::uint32_t now)
{
    using FightStandRules::End;
    char const* const reason = end == End::Hides    ? "cover"
                               : end == End::Bar    ? "cast"
                               : end == End::Needed ? "patient"
                                                    : FightStandRules::WordOf(end);
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::FightFeet, "end", reason,
                       static_cast<float>(getMSTimeDiff(was.sinceMs, now)) / 1000.0f, {},
                       end == End::Bar && stand.castWantedMs ? stand.castWantedId : 0);
}

// The end of a stance or its place (positioning VP14a, `Stand` rows): an order with the action's name; id the anchor's
// kind, a hide's the spell; amount the ms it was held
void StandEndRow(Player* bot, StandStore const& stand, FightStandRules::State const& was, FightStandRules::End end,
                 std::uint32_t now)
{
    if (!EventLog::Wanted(EventLog::EventType::Stand))
        return;
    std::string text = std::string("end ") + FightStandRules::WordOf(end);
    if (end == FightStandRules::End::Order && !stand.orderName.empty())
        text += " " + stand.orderName;
    if (was.stance == FightStandRules::Stance::Behind)
    {
        EventLog::Emit(bot, EventLog::EventType::Stand, text.c_str(), was.cast.spell, getMSTimeDiff(was.sinceMs, now));
        return;
    }
    if (was.stance == FightStandRules::Stance::Circle)
    {
        EventLog::Emit(bot, EventLog::EventType::Stand, text.c_str(), stand.state.strikes,
                       getMSTimeDiff(was.sinceMs, now));
        return;
    }
    if (was.stance == FightStandRules::Stance::StepOut)
    {
        EventLog::Emit(bot, EventLog::EventType::Stand, text.c_str(), was.outSpell, getMSTimeDiff(was.sinceMs, now));
        return;
    }
    if (was.stance == FightStandRules::Stance::Feet)
    {
        EventLog::Emit(bot, EventLog::EventType::Stand, text.c_str(), 0, getMSTimeDiff(was.sinceMs, now));
        return;
    }
    EventLog::Emit(bot, EventLog::EventType::Stand, text.c_str(), static_cast<std::uint32_t>(stand.watched),
                   getMSTimeDiff(was.placedMs, now));
}

// What the fight's stances came to (positioning INTERFACE.md §1.14), a row for each that is not 0
void StandSumRows(Player* bot, FightStandRules::Tally const& tally)
{
    using namespace FightStandRules;
    if (!EventLog::Wanted(EventLog::EventType::Stand))
        return;
    auto const row = [bot](std::string const& what, std::uint32_t amount, std::uint32_t id = 0)
    {
        if (amount)
            EventLog::Emit(bot, EventLog::EventType::Stand, ("sum " + what).c_str(), id, amount);
    };
    for (std::size_t s = 0; s < tally.ms.size(); ++s)
        row(WordOf(static_cast<Stance>(s)), tally.ms[s]);
    row("exit", tally.exitMs);
    row("hides", tally.hides, tally.broken);
    row("landed", tally.landed);
    row("circles", tally.circles, tally.strikes);
    row("circle casts", tally.circleCasts);
    row("stepouts", tally.outs, tally.outCasts);
    row("away", tally.awayMs);
    for (std::size_t s = 0; s < tally.stays.size(); ++s)
        row(std::string("stay ") + WordOf(static_cast<Stay>(s)), tally.stays[s]);
}

// The stand source starts anew, with the fight's end or a teleport: its entry, state and search go
void ForgetStand(Player* bot, Store& store, FightStandRules::End why)
{
    SteeringRules::Clear(store.list, SourceValue(Source::Stand));
    if (!store.stand)
        return;
    if (store.stand->state.stance != FightStandRules::Stance::Open)
        StandEndRow(bot, *store.stand, store.stand->state, why, getMSTime());
    if (store.stand->state.stance == FightStandRules::Stance::Feet)
        FeetRow(bot, *store.stand, store.stand->state, why, getMSTime());
    StandSumRows(bot, store.stand->tally);
    store.stand.reset();
}

// The named place goes (VP16b), with the stance it gave and the layer's walk there
void ForgetPlace(Player* bot, Store& store)
{
    if (!store.place)
        return;
    store.place.reset();
    if (store.stand)
        store.stand->orderName = "place";
    ForgetStand(bot, store, FightStandRules::End::Order);
    if (PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot);
        !SteeringRules::Active(store.list) && BotMotion::LayerMoves(botAI) && !Carried(bot))
    {
        NoteLayerStop(botAI, bot, store);
        bot->StopMoving();
        ++store.stops;
    }
    store.cleared = true;
    store.due = true;
}

// A fight begins or ends beside a named place: a stand there is held on, any other stance is the fight's
void ForgetFightStand(Player* bot, Store& store)
{
    using FightStandRules::Stance;
    bool const holds = store.place && store.stand &&
                       (store.stand->state.stance == Stance::Near || store.stand->state.stance == Stance::Open) &&
                       !FightStandRules::Circling(store.stand->state);
    if (!holds)
        return ForgetStand(bot, store, FightStandRules::End::Fight);
    StandSumRows(bot, store.stand->tally);
    store.stand->tally = {};
}

// The fight source disarms (CF13c): its entries, rows, memory and clocks go, the shift and the stand with it
void ForgetFight(Player* bot, Store& store)
{
    ForgetShift(bot, store, FightShiftRules::End::FightOver);
    ForgetFightStand(bot, store);
    BotMotionRules::Begin(store.moves, BotMotion::Read(GET_PLAYERBOT_AI(bot)));
    if (store.kiteEnemy)
        KiteEndRow(bot, store, FightPlaceRules::KiteEnd::Left, 0.0f);
    SteeringRules::Clear(store.list, SourceValue(Source::Fight));
    store.fightArmed = false;
    store.fightAllow = 0;
    store.fightAnchor = 0;
    store.fightReach = 0.0f;
    store.fightMelee = false;
    store.fightWalkFirst = false;
    store.fightMemory = FightPlaceRules::Memory{};
    store.chaseView = {};
    store.chased = {};
    store.fightRefused = false;
    store.fightSawCast = false;
    store.fightCastEnded = false;
    store.fightCastMs = 0;
    store.fightCastWait = FightPlaceRules::CastWait{};
    store.fightSightId = 0;
    store.fightWhyAnchor = 0;
    store.fightStepped = 0;
    store.fightHeld = 0;
    store.fightToldWhy.reset();
    store.fightBack = Store::BackAnswer{};
    store.ownHealer = 0;
    store.ownHealerMs = 0;
    store.placeHealer = FightPlaceRules::HealerLook{};
    store.fightPathing = false;
    store.fightRowPath = false;
    store.fightRowWayMs = 0;
    store.fightPathYields = false;
    store.areaSearchMs = 0;
    store.areaHealth = 0;
    store.areaHarmed = false;
    store.areaVetoed = false;
    store.areaCount = 0;
    store.harmSearchMs = 0;
    store.harms.count = 0;
    store.harmMemory = {};
    store.harmStays = FightPlaceRules::AreaSource::Ground;
    store.factCount = 0;
    store.dangerFromMs = 0;
    store.dangerWaitFromMs = 0;
    store.dangerWaitWritten = false;
}

void End(PlayerbotAI* botAI, Player* bot, Store& store, EndWhy why)
{
    if ((why == EndWhy::Cleared || why == EndWhy::Lapsed) && BotMotion::LayerMoves(botAI) && !Carried(bot))
    {
        NoteLayerStop(botAI, bot, store);
        bot->StopMoving();
        ++store.stops;
    }
    if (why == EndWhy::Died || why == EndWhy::Moved)
        Disarm(store);
    // A death ends the fight (a teleport leaves it to the fight's next step, which ends it when the engine left combat)
    if (why == EndWhy::Died)
        ForgetFight(bot, store);
    // ... and a move ends a lead and a stance: their points lie where the bot no longer is
    else if (why == EndWhy::Moved)
    {
        ForgetShift(bot, store, FightShiftRules::End::Passed);
        ForgetStand(bot, store, FightStandRules::End::Moved);
    }
    // AS15 (AS.56): a recovering bot keeps its watch; after a move (a teleport, another map) its recovery's next step
    // arms it again where the bot is now (AS15 run 2: a bot teleported while it rested was attacked with no watch)
    if (why == EndWhy::Moved && botAI->awareness && botAI->awareness->recovery.on)
        botAI->awareness->recoverArm = true;
    bool const handBack = store.running;
    Empty(store);
    if (!handBack)
        return;
    store.running = false;
    if (EventLog::Wanted(EventLog::EventType::Steer))
    {
        std::string const text = std::string("end ") + EndWord(why);
        EventLog::Emit(bot, EventLog::EventType::Steer, text.c_str(), store.quick.count,
                       getMSTimeDiff(store.beginMs, getMSTime()));
    }
    botAI->GetAiObjectContext()->GetValue<LastMovement&>("last movement")->Get().clear();
    WakeAI(botAI, store);
}

// The highest rank at or above WAKE_RANK the last step found broken
std::uint8_t HighestBroken(SteeringRules::Output const& out)
{
    std::uint8_t highest = NO_BREAK;
    for (std::size_t i = 0; i < out.prepared.entryCount; ++i)
    {
        std::uint8_t const rank = out.prepared.entries[i].rank;
        if (out.report.entries[i].state == SteeringRules::EntryState::Broken && rank <= RankValue(WAKE_RANK))
            highest = std::min(highest, rank);
    }
    return highest;
}

// The open water a bot swims in (water-movement WM11): the boxes of its map, the height it floats at with its head out
// at its place, and whether a box holds it
struct Swum
{
    Acore::WaterBoxes::Water const* water = nullptr;
    float ceiling = std::numeric_limits<float>::max();
    bool inBox = false;
};

// The height of a box cell. The surface runs through a cell the boxes leave out where the water does not fill it
constexpr float BOX_CELL_YARDS = 1.05f;

// The place as the boxes have it: itself, else, where `below` allows it, the place a cell under it
std::optional<Acore::WaterBoxes::Point> InBoxes(Acore::WaterBoxes::Water const& water, SteeringRules::Point3 const& at,
                                                bool below)
{
    Acore::WaterBoxes::Point place{at.x, at.y, at.z};
    if (water.BoxAt(place) != Acore::WaterBoxes::NONE)
        return place;
    place.Z -= BOX_CELL_YARDS;
    if (below && water.BoxAt(place) != Acore::WaterBoxes::NONE)
        return place;
    return std::nullopt;
}

Swum SwumOf(Player const* bot)
{
    Swum swum;
    if (!bot->IsInWater())
        return swum;
    swum.water = bot->GetMap()->GetMapCollisionData().GetWater();
    if (!swum.water)
        return swum;
    swum.ceiling = bot->GetLiquidData().Level - bot->GetMinHeightInWater();
    swum.inBox =
        InBoxes(*swum.water, {bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()}, true).has_value();
    return swum;
}

// MeasuresInSpace, with the bot's water at hand
bool InSpace(Player const* bot, Swum const& swum, float unitZ)
{
    return swum.inBox && (UnderSurface(bot) || swum.ceiling - unitZ > SteeringRules::WISH_BELOW_YARDS);
}

// The water rule's ground: whether the straight line is open water. A cut line names no yards (FillReached)
SteeringRules::GroundAnswer WaterAt(Swum const& swum, SteeringRules::Point3 const& from,
                                    SteeringRules::Point3 const& to)
{
    SteeringRules::GroundAnswer answer;
    auto const start = InBoxes(*swum.water, from, true);
    if (!start)
    {
        answer.status = SteeringRules::Ground::NoFloor;
        return answer;
    }
    answer.status = SteeringRules::Ground::Floor;
    auto const end = InBoxes(*swum.water, to, to.z > swum.ceiling - BOX_CELL_YARDS);
    if (!end || !swum.water->IsClear(*start, *end))
        return answer;
    answer.reached = SteeringRules::Length(SteeringRules::Sub(to, from));
    answer.endX = to.x;
    answer.endY = to.y;
    answer.endZ = to.z;
    return answer;
}

// A corner of the way to air nearer than this is passed where the line to the next one is open
constexpr float AIR_CORNER_YARDS = 0.3f;
// How far under the ceiling a bot still has air, for the wish
constexpr float AIR_LEVEL_YARDS = 0.1f;

// The way to air from the bot's place: straight up, or the next corner of the boxes' stored way
struct AirWay
{
    AirYards way;
    SteeringRules::Point3 corner;
};

std::optional<AirWay> AirFrom(Player* bot, Swum const& swum)
{
    if (!swum.water || !swum.inBox)
        return std::nullopt;
    SteeringRules::Point3 const at{bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    auto const open = [&swum, &at](SteeringRules::Point3 const& to)
    { return SteeringRules::Passes(WaterAt(swum, at, to), SteeringRules::Length(SteeringRules::Sub(to, at))); };
    AirWay air;
    air.way.yards = std::max(swum.ceiling - at.z, 0.0f);
    air.way.straight = air.way.yards <= AIR_LEVEL_YARDS || open({at.x, at.y, swum.ceiling});
    if (air.way.straight)
        return air;
    Acore::WaterBoxes::Way const way = swum.water->ToAir(*InBoxes(*swum.water, at, true));
    if (way.Is != Acore::WaterBoxes::Answer::Found || way.Points.size() < 2)
        return std::nullopt;
    air.way.yards = static_cast<float>(way.Yards);
    auto const corner = [&way, &swum](std::size_t i)
    {
        Acore::WaterBoxes::Point const& point = way.Points[i];
        return SteeringRules::Point3{static_cast<float>(point.X), static_cast<float>(point.Y),
                                     std::min(static_cast<float>(point.Z), swum.ceiling)};
    };
    std::size_t next = 1;
    while (next + 1 < way.Points.size() &&
           SteeringRules::Length(SteeringRules::Sub(corner(next), at)) <= AIR_CORNER_YARDS && open(corner(next + 1)))
        ++next;
    air.corner = corner(next);
    return air;
}

Entry AirEntry(AirWay const& air, Swum const& swum)
{
    Entry entry;
    entry.rank = RankValue(Rank::Breath);
    entry.kind = SteeringRules::Kind::Within;
    if (air.way.straight)
    {
        entry.span = SteeringRules::Span::Height;
        entry.z = swum.ceiling;
        entry.range = AIR_LEVEL_YARDS;
        return entry;
    }
    entry.span = SteeringRules::Span::Space;
    entry.close = true;
    entry.x = air.corner.x;
    entry.y = air.corner.y;
    entry.z = air.corner.z;
    return entry;
}

// The yards of open water along each direction the step refused, for the wobble row and the print: to an eighth of the
// stretch. 0 for one that rises at the surface
void FillReached(Swum const& swum, SteeringRules::OutputAt<SteeringRules::Point3> const& out, Store& store)
{
    SteeringRules::PreparedAt<SteeringRules::Point3> const& p = out.prepared;
    SteeringRules::Point3 const from{p.bot.x, p.bot.y, p.bot.z};
    for (std::size_t k = 0; k < SteeringRules::DIRECTIONS_IN_SPACE; ++k)
    {
        if (!out.closed.Has(k))
            continue;
        store.reached[k] = 0.0f;
        if (p.ceiling - p.bot.z < SteeringRules::SURFACE_ROOM_YARDS &&
            SteeringRules::DirectionIn<SteeringRules::Point3>(k).z > 0.0f)
            continue;
        SteeringRules::Point3 const step = SteeringRules::StepAlong(p, k, p.yards);
        float open = 0.0f;
        for (float share = 0.5f; share > 0.1f; share *= 0.5f)
            if (WaterAt(swum, from, SteeringRules::Add(from, SteeringRules::Scale(step, open + share))).reached > 0.0f)
                open += share;
        store.reached[k] = open * SteeringRules::Length(step);
    }
}

// The step of the water rule as the store's readers have every step: what a step on land alone fills stays empty, and
// of the prepared entries only what the readers ask
void KeepSwum(Store& store, SteeringRules::OutputAt<SteeringRules::Point3> const& out)
{
    store.last = SteeringRules::Output{};
    store.last.decision = out.decision;
    store.last.report = out.report;
    store.last.memory = out.memory;
    store.last.groundTests = out.groundTests;
    store.last.refused = out.refused;
    store.last.measured = out.measured;
    store.last.committed = out.committed;
    store.last.looked = out.looked;
    store.last.closed = out.closed;
    store.last.prepared.bot = out.prepared.bot;
    store.last.prepared.entries = out.prepared.entries;
    store.last.prepared.entryCount = out.prepared.entryCount;
    store.last.prepared.listCount = out.prepared.listCount;
    store.last.prepared.measured = out.prepared.measured;
    store.last.prepared.ceiling = out.prepared.ceiling;
}

// The bot as the rule reads it
SteeringRules::Bot BotOf(Player* bot)
{
    SteeringRules::Bot me;
    me.x = bot->GetPositionX();
    me.y = bot->GetPositionY();
    me.z = bot->GetPositionZ();
    me.facing = bot->GetOrientation();
    me.canMove = CanMove(bot) && !bot->IsInFlight() && !bot->GetVehicle();
    me.carried = Carried(bot);
    me.speed = me.canMove ? AllowedSpeed(bot, false) : 0.0f;
    me.petYards = PetYards(bot);
    return me;
}

}  // namespace

float PetYards(Player const* bot)
{
    Pet const* pet = bot->GetPet();
    if (!pet || !pet->IsInWorld() || !pet->IsAlive())
        return 0.0f;
    return pet->GetCombatReach() + PET_FOLLOW_DIST;
}

bool TouchesWater(Player const* bot) { return (bot->GetLiquidData().Status & MAP_LIQUID_STATUS_IN_CONTACT) != 0; }

bool SwimsAt(Player const* bot, float x, float y, float z)
{
    LiquidData const liquid =
        bot->GetMap()->GetLiquidData(bot->GetPhaseMask(), x, y, z + 1.0f, bot->GetCollisionHeight(), {});
    return liquid.Status != LIQUID_MAP_NO_WATER && z < liquid.Level + 1.0f &&
           liquid.Level - liquid.DepthLevel > bot->GetCollisionHeight() * Acore::SwimState::OUT_DEPTH;
}

void KeepDry(PlayerbotAI* botAI, bool dry) { StoreOf(botAI).keepsDry = dry; }

SteeringRules::GroundAnswer GroundAt(Player* bot, G3D::Vector3 const& from, float angle, float yards)
{
    PerfMonitorScope const scope(Row(ROW_GROUND));
    return GroundFrom(bot, from.x, from.y, from.z, angle, yards);
}

std::size_t LaunchMove(Player* bot, float x, float y, float z, bool turns)
{
    std::size_t const points = LaunchTurn(
        bot, PathVec{x, y, z}, turns, [bot](G3D::Vector3 const& from, float angle, float yards)
        { return GroundAt(bot, from, angle, yards); }, [](TurnPath const&) { return true; });
    if (points)
    {
        BotMotionRules::Order order;
        order.owner = BotMotionRules::Owner::Test;  // the redirect test alone launches here
        order.place = {x, y, z};
        BotMotion::NoteGlide(GET_PLAYERBOT_AI(bot), *bot, order);
    }
    return points;
}

Movement::PointsArray RoundedWay(Player* bot, Movement::PointsArray const& way,
                                 Acore::PathStretches::Stretches& stretches)
{
    std::vector<PathVec> points;
    points.reserve(way.size());
    for (G3D::Vector3 const& point : way)
        points.push_back({point.x, point.y, point.z});
    std::optional<float> heading;
    if (!bot->movespline->Finalized())
        heading = bot->GetOrientation();
    std::size_t rounded = 0;
    std::vector<PathVec> const curved = RoundCorners(
        points, heading,
        [bot](PathVec const& a, PathVec& b)
        {
            float const yards = PathDistance2d(a, b);
            SteeringRules::GroundAnswer const answer =
                GroundAt(bot, G3D::Vector3(a.X, a.Y, a.Z), std::atan2(b.Y - a.Y, b.X - a.X), yards);
            b.Z = answer.endZ;
            return SteeringRules::Passes(answer, yards);
        },
        rounded, stretches);

    // A count row, one per rounded corner
    for (std::size_t i = 0; PerfMonitor::IsEnabled() && i < rounded; ++i)
    {
        static PerformanceData* const corners = sPerfMonitor.acquire(PERF_MON_VALUE, "steering walk corner");
        PerfMonitorScope const scope(corners);
    }

    Movement::PointsArray result;
    result.reserve(curved.size());
    for (PathVec const& point : curved)
        result.emplace_back(point.X, point.Y, point.Z);
    return result;
}

SteeringRules::GroundAnswer GroundOnWay(Player* bot, G3D::Vector3 const& from, float angle, float yards, float farZ)
{
    SteeringRules::GroundAnswer answer = GroundAt(bot, from, angle, yards);
    if (SteeringRules::Passes(answer, yards))
        return answer;
    G3D::Vector3 const end(from.x + yards * std::cos(angle), from.y + yards * std::sin(angle), farZ);
    SteeringRules::GroundAnswer const back = GroundAt(bot, end, angle + SteeringRules::TWO_PI / 2.0f, yards);
    if (!WayCircleRules::WholeFromBehind(back.status == SteeringRules::Ground::Floor, back.reached, back.endZ, yards,
                                         from.z))
        return answer;
    // The far end's place on the mesh, with its height
    answer = GroundAt(bot, end, angle, 0.0f);
    answer.reached = yards;
    return answer;
}

namespace
{
// The bot for the attention rule: its place, and its velocity toward its spline's next point
SteeringRules::Watcher WatcherOf(Player* bot)
{
    SteeringRules::Watcher watcher;
    watcher.x = bot->GetPositionX();
    watcher.y = bot->GetPositionY();
    watcher.petYards = PetYards(bot);
    Movement::MoveSpline const* spline = bot->movespline;
    if (spline->Finalized())
        return watcher;
    G3D::Vector3 const next = spline->CurrentDestination();
    float const dx = next.x - watcher.x;
    float const dy = next.y - watcher.y;
    float const length = std::sqrt(dx * dx + dy * dy);
    if (length > 0.1f)
    {
        float const speed = AllowedSpeed(bot, true) / length;
        watcher.velocity = {dx * speed, dy * speed};
    }
    return watcher;
}

// The units the walk does not go round (§19.7): the order's target (the quest executor's held target, a gather stop's
// creature) and the creature the bot chose to attack (its selection, the AI's current target)
struct Targets
{
    std::array<std::uint64_t, 5> id{};   // id[4]: the walk's named goal while its stamp holds (AU1)
    SteeringRules::WalkBeside beside{};  // PI1: the creatures named beside that goal, out of a fight
    bool Beside(std::uint64_t unit) const
    {
        return unit && std::find(beside.begin(), beside.end(), unit) != beside.end();
    }
    bool Has(std::uint64_t unit) const
    {
        return unit && (std::find(id.begin(), id.end(), unit) != id.end() || Beside(unit));
    }
};

// AU1's test hook (`playerbots aw steer <bot> goal <entry>|off`): names the nearest creature of an entry as the
// bot's walk goal, renewing the stamp as a caller would; the lapse rules are the production ones. The count keeps the
// bots without a hook at one relaxed load
std::mutex goalHooksLock;
std::unordered_map<std::uint64_t, std::uint32_t> goalHooks;
std::atomic<std::uint32_t> goalHookCount{0};

void RenewTestGoal(PlayerbotAI* botAI, Player* bot, Store& store)
{
    std::uint32_t entry = 0;
    {
        std::lock_guard<std::mutex> guard(goalHooksLock);
        auto const found = goalHooks.find(bot->GetGUID().GetRawValue());
        if (found != goalHooks.end())
            entry = found->second;
    }
    if (!entry || store.fightArmed)
        return;
    Unit const* held = store.walkGoal.id ? botAI->GetUnit(ObjectGuid(store.walkGoal.id)) : nullptr;
    if (held && held->IsAlive())
    {
        store.walkGoal.atMs = getMSTime();
        return;
    }
    if (Creature const* creature = bot->FindNearestCreature(entry, 250.0f))
        NoteWalkGoal(botAI, creature->GetGUID());
}

Targets TargetsOf(PlayerbotAI* botAI, Player* bot)
{
    Targets targets;
    if (Store* store = botAI->steering.get())
    {
        if (goalHookCount.load(std::memory_order_relaxed))
            RenewTestGoal(botAI, bot, *store);
        if (store->walkGoal.id)
        {
            Unit const* goal = botAI->GetUnit(ObjectGuid(store->walkGoal.id));
            if (SteeringRules::WalkGoalHolds(store->walkGoal, getMSTime(), store->fightArmed, goal && goal->IsAlive()))
                targets.id[4] = store->walkGoal.id;
            else
                store->walkGoal = SteeringRules::WalkGoal{};
        }
        for (std::uint64_t& named : store->walkBeside)
        {
            if (!named)
                continue;
            Unit const* unit = botAI->GetUnit(ObjectGuid(named));
            if (!unit || !unit->IsAlive())
                named = 0;
        }
        if (!store->fightArmed)
            targets.beside = store->walkBeside;
    }
    if (auto const* quest = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data))
        targets.id[0] = quest->held.targetGuid.GetRawValue();
    if (auto const* gather = std::get_if<NewRpgInfo::DoGather>(&botAI->rpgInfo.data))
        targets.id[1] = gather->targetGuid.GetRawValue();
    targets.id[2] = bot->GetTarget().GetRawValue();
    if (Unit* current = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get())
        targets.id[3] = current->GetGUID().GetRawValue();
    return targets;
}

// The creatures with attention as the walk's attack reads them; the judgement comes later. A player the bot keeps away
// from is never wanted, whoever has it selected
std::size_t MetOf(Store const& store, SteeringRules::AttentionList const& attention, Targets const& targets,
                  std::array<SteeringRules::Met, SteeringRules::UNITS_MAX>& met)
{
    std::size_t const count = std::min(attention.count, met.size());
    for (std::size_t i = 0; i < count; ++i)
    {
        met[i] = SteeringRules::Met{};
        met[i].unit = store.units[attention.unit[i]];
        met[i].wanted = !SteeringRules::IsThreat(met[i].unit) && targets.Has(met[i].unit.id);
    }
    return count;
}

// What the awareness picture says of a creature (AS.51): whether the bot takes it (a unit the picture lacks is
// unknown). A creature the combat engine dropped or the bot left as out of reach is left while its mark holds (AS18c
// fix round 2): the attack door refuses it, and no pull of it is asked about. Another one that is left may be one to
// pull (AV.53), or that is still to be asked
enum class PullSaid : std::uint8_t
{
    No,
    Asks,
    Yes
};
PullSaid Judge(PlayerbotAI* botAI, SteeringRules::Met& met)
{
    // The unit is looked up for a running mark alone
    Unit* const unit =
        botAI->EngineDropMarks().Holds(met.unit.id, static_cast<std::uint64_t>(GameTime::GetGameTimeMS().count()))
            ? ObjectAccessor::GetUnit(*botAI->GetBot(), ObjectGuid(met.unit.id))
            : nullptr;
    bool const refused = unit && CombatTarget::Marked(botAI, unit);
    AwarenessRules::TargetAnswer const answer =
        Awareness::JudgeTarget(botAI, met.unit.id, refused ? Awareness::PullAsk::None : Awareness::PullAsk::Kept);
    met.judged = answer.take && !refused                                  ? SteeringRules::Judged::Take
                 : answer.reason == AwarenessRules::TargetReason::Unknown ? SteeringRules::Judged::Unknown
                                                                          : SteeringRules::Judged::Leave;
    return answer.asks ? PullSaid::Asks : !answer.take && answer.planned && answer.pull ? PullSaid::Yes : PullSaid::No;
}

// The walk's row (AS18b): kind walk, the choice or `back`, its reason, ref the creature's entry. AT2a: a creature's row
// also says which spawn (`guid`, its counter), `nosight` with the seconds since the bot last saw it, and `dz` with the
// height difference when past the creature's band (the two tests of SteeringRules::InBandAndSight)
void WalkRow(Player* bot, Store const& store, char const* choice, char const* reason, float value, std::uint64_t unit)
{
    WorldLogFormat::Alternatives alternatives;
    if (unit)
    {
        alternatives.Add({"guid", static_cast<float>(ObjectGuid(unit).GetCounter())});
        for (std::size_t i = 0; i < store.unitCount; ++i)
        {
            SteeringRules::Unit const& seen = store.units[i];
            if (seen.id != unit)
                continue;
            if (!seen.inSight)
                alternatives.Add({"nosight", seen.unseenSeconds});
            if (seen.heightToBot > seen.bandYards)
                alternatives.Add({"dz", seen.heightToBot});
            // WP67a: a player's reach says whether the bot's own flag was up
            if (SteeringRules::IsThreat(seen))
                alternatives.Add({"reach", seen.aggroReach});
            break;
        }
    }
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Walk, choice, reason, value, alternatives,
                       unit ? ObjectGuid(unit).GetEntry() : 0);
}

// WP67a: a player holds the bot up now, on its walk or its rest. The row `walk pass threat` with the seconds it was
// held up when that was long enough: from the next near picture on it goes past
void HeldUp(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t now)
{
    if (SteeringRules::HoldsUp(store.threatStop, bot->IsPvP(), now,
                               TestConstraints::GiveUpShortened(botAI->testConstraints),
                               WorldPvp::ContestsPlace(botAI)))
        WalkRow(bot, store, "pass", WalkChoiceRules::WordOf(WalkChoiceRules::Why::Threat),
                static_cast<float>(getMSTimeDiff(store.threatStop.sinceMs, now)) / 1000.0f, 0);
}

// AT62 (§3.13 rule 4): the chosen creature counts as wanted while its mark holds (SteeringRules::KeepChosen): the
// fight, its death or another's tap, off the way, no longer taken, or its bound end it. Read only for that creature
void KeepChosenMark(PlayerbotAI* botAI, Player* bot, Store& store, SteeringRules::Way const& way,
                    std::span<SteeringRules::Met> met, std::uint32_t now)
{
    SteeringRules::ChosenFacts facts;
    facts.fighting = bot->IsInCombat();
    Unit const* unit = botAI->GetUnit(ObjectGuid(store.chosen.id));
    Creature const* creature = unit ? unit->ToCreature() : nullptr;
    facts.gone = !unit || !unit->IsAlive() || (creature && creature->hasLootRecipient() && !creature->isTappedBy(bot));
    auto const own = std::find_if(met.begin(), met.end(),
                                  [&store](SteeringRules::Met const& one) { return one.unit.id == store.chosen.id; });
    facts.onWay = own != met.end() && SteeringRules::OnWay(own->unit, PetYards(bot), way);
    facts.takes = own != met.end() && SteeringRules::Takeable(*own);
    if (SteeringRules::KeepChosen(store.chosen, facts, now) != SteeringRules::ChosenEnd::Kept)
    {
        store.chosen = SteeringRules::WalkChosen{};
        return;
    }
    own->wanted = true;
}

// The alternatives of `back clear` (awareness-8 BA10): the creature the walk went round last, `edge` from the rest of
// the route to its circle (none left: it gives no circle now), the bot's and its pet's yards to it, whom it fights
WorldLogFormat::Alternatives ClearedOf(Player* bot, Store const& store, WayStore const& way,
                                       WayRoundRules::Input const& in)
{
    WorldLogFormat::Alternatives alternatives;
    ObjectGuid const guid(store.walkCreature);
    if (!guid)
        return alternatives;
    alternatives.Add({"guid", static_cast<float>(guid.GetCounter())});
    for (std::size_t c = 0; c < way.circleCount; ++c)
        if (way.circles[c].id == store.walkCreature)
            alternatives.Add({"edge", std::min(WayRoundRules::LeastEdge(in, way.circles[c]), 999.0f)});
    Creature const* const creature = ObjectAccessor::GetCreature(*bot, guid);
    if (!creature)
        return alternatives;
    alternatives.Add({"yards", creature->GetExactDist2d(bot)});
    Unit const* const pet = bot->GetPet();
    if (pet)
        alternatives.Add({"pet", creature->GetExactDist2d(pet)});
    if (Unit const* const victim = creature->GetVictim())
        alternatives.Add({"fights", victim == bot ? 1.0f : victim == pet ? 2.0f : 3.0f});
    return alternatives;
}

// The walk source withdraws (AS18b, AS18c): a `back` row with its cause and the time it steered; false when the list
// emptied and the layer handed the bot back
bool Withdraw(PlayerbotAI* botAI, Player* bot, Store& store, char const* why, std::uint32_t now,
              WorldLogFormat::Alternatives const& alternatives = {})
{
    SteeringRules::Clear(store.list, SourceValue(Source::Walk));
    store.hold = SteeringRules::WalkHold::None;
    store.walkWord = nullptr;
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Walk, "back", why,
                       static_cast<float>(getMSTimeDiff(store.walkBeginMs, now)), alternatives, 0);
    store.threatLed = false;
    if (SteeringRules::Active(store.list))
        return true;
    store.cleared = true;
    End(botAI, bot, store, EndWhy::Cleared);
    return false;
}

// AT62 (§3.13 rule 4): the creature stays chosen; its row `walk chosen <why>` once per creature, reason and minute, so
// a creature chosen `far` that is then out of sight writes `no_sight` too
void NoteChosen(Player* bot, Store& store, Unit const* unit, char const* why, std::uint32_t now)
{
    std::uint64_t const guid = unit->GetGUID().GetRawValue();
    SteeringRules::MarkChosen(store.chosen, guid, now);
    if (SteeringRules::TakeRefusedRow(store.walkRefused, guid, why, now))
        WalkRow(bot, store, "chosen", why, bot->GetExactDist2d(unit), guid);
}

// The walk's attack (AS18c, AS.33, WQ.45; AT62, §3.13 rule 4): one path from the answer to the fight, whoever picked
// the creature (the walk, the bot's selection, the AI's current target, an order or a gather stop). The fight opens
// within SteeringRules::OPEN_YARDS and in sight; a creature out of either stays chosen and the bot keeps to its way.
// The order's held target of a kill is its executor's own engagement, run at once; the held target of other work is
// never attacked; every other creature goes through the attack door, which reads it from AttackOnWay. One the bot
// attacks already is left. AV4a: a creature the way leads to (`chosen` false) needs no mark. The walk source lets the
// bot go for the attack, which moves it; true: attacked
bool AttackWalk(PlayerbotAI* botAI, Player* bot, Store& store, std::uint64_t lead, char const* why, bool chosen,
                std::uint32_t now)
{
    if (Unit const* victim = bot->GetVictim(); victim && victim->GetGUID().GetRawValue() == lead)
        return false;
    Unit const* unit = botAI->GetUnit(ObjectGuid(lead));
    if (!unit)
        return false;
    Targets const targets = TargetsOf(botAI, bot);
    bool const held = targets.id[0] == lead;
    bool const goal = targets.id[4] == lead || targets.Beside(lead);
    float const yards = bot->GetDistance(unit);
    bool const reach = yards <= SteeringRules::OPEN_YARDS;
    bool const sight = reach && SeesToAct(bot, unit);
    SteeringRules::Opener const opener = SteeringRules::OpenerOf(SteeringRules::Opens(yards, sight), held,
                                                                 held && NewRpgDoQuestAction::KillsHeld(botAI), goal);
    if (opener == SteeringRules::Opener::Leave)
        return false;
    if (opener == SteeringRules::Opener::Chosen)
    {
        if (chosen)
            NoteChosen(bot, store, unit, reach ? "no_sight" : "far", now);
        return false;
    }
    SteeringRules::Clear(store.list, SourceValue(Source::Walk));
    bool const executor = opener == SteeringRules::Opener::Executor;
    auto const open = [botAI, &store, lead, executor]()
    {
        // The walk judged others since: the hold this take counts on is the last answer's again (awareness-5 AX7d2)
        Awareness::JudgeTarget(botAI, lead, Awareness::PullAsk::Kept);
        // The walk's attack, the executor's too, names the joiners it foresees, as the pick does (AU5a)
        Awareness::NoteNamed(botAI, lead);
        if (executor)
            return NewRpgDoQuestAction::EngageOnWay(botAI);
        store.walkAttack = lead;
        bool const attacked = botAI->DoSpecificAction("new rpg attack quest target", Event(), true);
        store.walkAttack = 0;
        return attacked;
    };
    bool attacked = open();
    // The executor's engagement may also pass the creature over (its own rows): only an attack is the walk's
    if (executor)
    {
        Unit const* victim = bot->GetVictim();
        attacked = attacked && victim && victim->GetGUID().GetRawValue() == lead;
    }
    if (!attacked)
        return false;
    store.chosen = SteeringRules::WalkChosen{};
    ++store.walkAttacks;
    // The hand-over's row (fix round 2): the attack took the creature, the fight is the combat engine's now
    WalkRow(bot, store, "engaged", why, bot->GetExactDist2d(unit), lead);
    return true;
}

// Planner PQ9: the walk to `end` attacked for its way (WayHeldOf)
void NoteFought(Store& store, WayRoundRules::Spot const& end, std::uint32_t now)
{
    store.foughtMs = std::max<std::uint32_t>(now, 1);
    store.foughtEnd = end;
}

// The unit a bot under the core's follow or chase generator walks to, 0: none
std::uint64_t FollowedBy(Player* bot)
{
    MovementGenerator* const top = bot->GetMotionMaster()->empty() ? nullptr : bot->GetMotionMaster()->top();
    Unit const* unit = nullptr;
    if (top && top->GetMovementGeneratorType() == FOLLOW_MOTION_TYPE)
        unit = static_cast<FollowMovementGenerator<Player> const*>(top)->GetTarget();
    else if (top && top->GetMovementGeneratorType() == CHASE_MOTION_TYPE)
        unit = static_cast<ChaseMovementGenerator<Player> const*>(top)->GetTarget();
    return unit ? unit->GetGUID().GetRawValue() : 0;
}

// The bot's live spline as the route of its walk, on to the end its order walks to (OrderEndOf)
WayRouteRules::Route RouteNow(PlayerbotAI* botAI, Player* bot)
{
    std::array<WayRoundRules::Spot, WayRoundRules::ROUTE_MAX> path{};
    std::size_t count = 0;
    bool whole = true;
    WayRoundRules::Spot const here{bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    Movement::MoveSpline const* spline = bot->movespline;
    if (!spline->Finalized())
    {
        auto const& curve = spline->_Spline();
        for (int i = spline->_currentSplineIdx() + 1; i <= curve.last() && whole; ++i)
        {
            G3D::Vector3 const& point = curve.getPoint(i);
            whole = count < path.size();
            if (whole)
                path[count++] = {point.x, point.y, point.z};
        }
    }
    MotionMaster* const master = bot->GetMotionMaster();
    auto const* const order = count && master && !master->empty()
                                  ? dynamic_cast<PointMovementGenerator<Player> const*>(master->top())
                                  : nullptr;
    WayRoundRules::Spot end;
    bool const ordered = order && !spline->onTransport && order->GetDestination(end.x, end.y, end.z);
    SteeringRules::WalkEnd noted;
    bool walks = false;
    if (ordered)
    {
        noted = botAI->steering ? botAI->steering->walkEnd : SteeringRules::WalkEnd{};
        SteeringRules::Point const own = SteeringRules::OrderEndOf({end.x, end.y}, noted);
        walks = noted.noted && own.x == noted.end.x && own.y == noted.end.y;
        end = {own.x, own.y, walks ? noted.endZ : end.z};
    }
    WayRouteRules::Route route = WayRouteRules::RouteOf(here, path.data(), count, whole, ordered ? &end : nullptr);
    route.noted = walks;
    if (walks)
        route.place = {noted.place.x, noted.place.y, noted.placeZ};
    route.unit = FollowedBy(bot);
    return route;
}

SteeringRules::Way LineOf(WayRouteRules::Route const& route)
{
    SteeringRules::Way way;
    for (std::size_t i = 0; i < std::min(route.count, way.points.size()); ++i)
        way.points[way.count++] = {route.points[i].x, route.points[i].y};
    return way;
}

// The creatures the walk makes no circle for: the order's targets, the named ones and the chosen one
using WantedIds = std::array<std::uint64_t, std::tuple_size_v<decltype(Targets::id)> +
                                                std::tuple_size_v<SteeringRules::WalkBeside> + 1>;
WantedIds WantedOf(Store const& store, Targets const& targets)
{
    WantedIds wanted{};
    auto const beside = std::copy(targets.id.begin(), targets.id.end(), wanted.begin());
    std::copy(targets.beside.begin(), targets.beside.end(), beside);
    wanted.back() = store.chosen.id;
    return wanted;
}

// The nearest wanted creature with attention that the bot takes is attacked as before the way round (AT62); with none,
// the pull of the nearest one that can be pulled begins (AV7c). True: the fight or the pull began. `pullNext`: the
// nearest of them whose pull is still to be asked about (AV.53)
bool AttackWanted(PlayerbotAI* botAI, Player* bot, Store& store, SteeringRules::AttentionList const& attention,
                  Targets const& targets, WayRouteRules::Route const& route, std::uint64_t& pullNext, std::uint32_t now)
{
    if (!attention.count)
    {
        store.chosen = SteeringRules::WalkChosen{};
        return false;
    }
    std::array<SteeringRules::Met, SteeringRules::UNITS_MAX> met{};
    std::size_t const metCount = MetOf(store, attention, targets, met);
    std::array<PullBudgetRules::Wish, SteeringRules::UNITS_MAX> wishes;
    std::size_t wishCount = 0;
    std::array<bool, SteeringRules::UNITS_MAX> pulls{};
    for (std::size_t i = 0; i < metCount; ++i)
    {
        if (!met[i].wanted && met[i].unit.id != store.chosen.id)
            continue;
        PullSaid const said = Judge(botAI, met[i]);
        pulls[i] = said == PullSaid::Yes;
        if (said == PullSaid::Asks)
            wishes[wishCount++] = {met[i].unit.id, bot->GetExactDist2d(met[i].unit.x, met[i].unit.y)};
    }
    pullNext = PullBudgetRules::Next(std::span(wishes).first(wishCount));
    if (store.chosen.id)
        KeepChosenMark(botAI, bot, store, LineOf(route), std::span(met).first(metCount), now);
    float const pet = PetYards(bot);
    auto const nearest = [&](auto const& takes)
    {
        std::uint64_t lead = 0;
        float least = 0.0f;
        for (std::size_t i = 0; i < metCount; ++i)
        {
            float const yards = bot->GetExactDist2d(met[i].unit.x, met[i].unit.y);
            // WP67a: none in the reach of a player the bot keeps away from
            if (!met[i].wanted || !takes(i) || (lead && yards >= least) ||
                SteeringRules::InThreatReach({met[i].unit.x, met[i].unit.y}, store.units.data(), store.unitCount, pet))
                continue;
            lead = met[i].unit.id;
            least = yards;
        }
        return lead;
    };
    if (std::uint64_t const lead = nearest([&](std::size_t i) { return SteeringRules::Takeable(met[i]); }))
        return AttackWalk(botAI, bot, store, lead, "wanted", true, now);
    std::uint64_t const pull = nearest([&](std::size_t i) { return pulls[i]; });
    return pull && BeginPull(botAI, pull);
}

// `<answer> <why>` when the walk's answer changes (AV4a): value the yards to the creature; the cost left in yards, the
// fight's price and the wait at this place in seconds, the answers struck, and what a search cut short had used; for
// `run_past` the health its forecast leaves, for `give_up` the condition that refused one (AV6b) and `shuts`, the
// circles that shut the route and 100 for each note on it (awareness-8 BA8). A row has room for five: `give_up struck`
// has the last strike's numbers in the place of `shuts`, the price, the wait and the answers struck; the wait comes
// last, where a full row drops it. A player's reach (WP67a) says whether the bot's own flag was up
void AnswerRow(Player* bot, Store const& store, WalkChoiceRules::WalkOut const& out, WayRoundRules::Input const& in,
               std::uint64_t creature)
{
    WayStore const& way = *store.way;
    bool const struck = out.why == WalkChoiceRules::Why::Struck;
    bool const past = out.answer == WalkChoiceRules::Answer::RunPast;
    WorldLogFormat::Alternatives alternatives;
    if (out.why == WalkChoiceRules::Why::CutShort)
    {
        alternatives.Add({"searches", static_cast<float>(way.state.found.searches)});
        alternatives.Add({"ground", static_cast<float>(way.state.found.questions)});
    }
    float yards = 0.0f;
    for (std::size_t c = 0; c < way.circleCount; ++c)
    {
        WayRoundRules::Circle const& circle = way.circles[c];
        if (circle.id != creature)
            continue;
        yards = bot->GetExactDist2d(circle.at.x, circle.at.y);
        alternatives.Add({"guid", static_cast<float>(ObjectGuid(creature).GetCounter())});
        if (way.players >> c & 1u)
            alternatives.Add({"reach", circle.radius - PetYards(bot)});
        if (past)
            alternatives.Add({"health", way.pastHealth * 100.0f});
        if (circle.entry == WayRoundRules::Entry::Fight && !struck)
            alternatives.Add({"price", circle.fightSeconds});
    }
    if (out.answer == WalkChoiceRules::Answer::GiveUp)
    {
        alternatives.Add({"no_past", static_cast<float>(out.noPast)});
        std::uint32_t notes = 0;
        for (std::size_t c = 0; c < way.circleCount; ++c)
            if ((way.noted >> c & 1u) &&
                WayRoundRules::Meets(in, WayRoundRules::CELL_MARGIN_YARDS, in.numbers.sightYards, 1u << c))
                ++notes;
        if (!struck)
            alternatives.Add({"shuts", static_cast<float>(std::popcount(way.state.found.shuts) + 100 * notes)});
    }
    // The search's way, which a run past does not take
    if (std::isfinite(out.cost) && !past)
        alternatives.Add({"cost", out.cost});
    if (out.struck && !struck)
        alternatives.Add({"struck", static_cast<float>(out.struck)});
    if (out.waitAllMs && !struck)
        alternatives.Add({"waited", static_cast<float>(out.waitAllMs) / 1000.0f});
    if (struck)
    {
        alternatives.Add({"least", out.strikeLeast});
        alternatives.Add({"walked", out.strikeWalked});
    }
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Walk, WalkChoiceRules::WordOf(out.answer),
                       WalkChoiceRules::WordOf(out.why), yards, alternatives,
                       creature ? ObjectGuid(creature).GetEntry() : 0);
}

// The walk source takes the bot over: its route from here is kept, and which wanted creature its end goes along with
void KeepRoute(PlayerbotAI* botAI, Player* bot, Store& store, WayRouteRules::Route const& route, Targets const& targets)
{
    WayStore& way = *store.way;
    way.route = route;
    way.endUnit = 0;
    store.keptHeights = HeightsNow(bot);
    store.kept = SteeringRules::Way{};
    std::array<std::uint64_t, 3> const orders{targets.id[0], targets.id[1], targets.id[4]};
    // A follower's end goes along with its unit from any distance
    auto const at = [&](std::uint64_t id)
    {
        Unit const* unit = id && !way.endUnit ? botAI->GetUnit(ObjectGuid(id)) : nullptr;
        if (!unit ||
            (id != route.unit && unit->GetExactDist2d(route.goal.x, route.goal.y) > WayRouteRules::END_AT_UNIT_YARDS))
            return;
        way.endUnit = id;
        way.endOff = {route.goal.x - unit->GetPositionX(), route.goal.y - unit->GetPositionY(),
                      route.goal.z - unit->GetPositionZ()};
    };
    at(route.unit);
    if (route.unit)
        return;
    std::for_each(orders.begin(), orders.end(), at);
    std::for_each(targets.beside.begin(), targets.beside.end(), at);
}

// WP67a: the waypoints after the walk's own end, of a bot on a trip; none for any other walk
std::span<TravelRoute::Point const> TripOn(PlayerbotAI* botAI, WayRouteRules::Route const& route,
                                           std::array<TravelRoute::Point, SteeringRules::THREAT_ONWARD_MAX>& points)
{
    return std::span(points).first(NewRpgTravelAction::WayOn(botAI, route.goal.x, route.goal.y, points));
}

// WP67a: the way the bot walks when a way round a player begins, on to its trip's next waypoints (GoneRound)
SteeringRules::Way LongWay(PlayerbotAI* botAI, WayRouteRules::Route const& route)
{
    std::array<TravelRoute::Point, SteeringRules::THREAT_ONWARD_MAX> trip;
    std::array<SteeringRules::Point, SteeringRules::THREAT_ONWARD_MAX> onward{};
    std::size_t count = 0;
    // A route cut short does not reach the walk's end
    if (route.final)
        for (TravelRoute::Point const& at : TripOn(botAI, route, trip))
            onward[count++] = {at.x, at.y};
    return SteeringRules::WayOn(LineOf(route), onward.data(), count);
}

// WP67a: whether the end the bot walks to, its trip's where it is near, lies in the circle of a player it keeps away
// from
bool EndCovered(PlayerbotAI* botAI, WayStore const& way, WayRouteRules::Route const& route)
{
    if (!way.players)
        return false;
    std::array<TravelRoute::Point, SteeringRules::THREAT_ONWARD_MAX> points;
    std::span<TravelRoute::Point const> const trip = TripOn(botAI, route, points);
    if (trip.size() == points.size())
        return false;  // the trip goes on
    WayRoundRules::Spot const end =
        trip.empty() ? route.goal : WayRoundRules::Spot{trip.back().x, trip.back().y, trip.back().z};
    for (std::size_t c = 0; c < way.circleCount; ++c)
        if ((way.players >> c & 1u) && WayRoundRules::EdgeAt(way.circles[c], end, 0.0f) < 0.0f)
            return true;
    return false;
}

// The walk source's entries: the way's next point with the margins the way keeps to the creatures the bot knows, or
// the bot's own spot while it waits; no keep-out of a wanted creature nor of the one to fight or to run past. WP67a: a
// player the bot keeps away from keeps its keep-out, whoever has it selected; a wait for one stands where it began, or
// beside the way of one that comes on (SteeringRules::WaitSpot)
void SetWalk(PlayerbotAI* botAI, Player* bot, Store& store, WalkChoiceRules::WalkOut const& out,
             WantedIds const& wanted, std::uint32_t now)
{
    WayStore const& way = *store.way;
    bool const walks = store.hold == SteeringRules::WalkHold::None;
    bool const enters = out.answer == WalkChoiceRules::Answer::Fight || out.answer == WalkChoiceRules::Answer::RunPast;
    std::uint64_t const entered = enters ? out.creature : 0;
    std::array<Entry, SteeringRules::UNITS_MAX> drops{};
    std::size_t dropCount = 0;
    for (std::size_t i = 0; i < store.unitCount && dropCount < SteeringRules::LIST_MAX / 2; ++i)
    {
        std::uint64_t const id = store.units[i].id;
        if (!id || SteeringRules::IsThreat(store.units[i]) ||
            (id != entered && std::find(wanted.begin(), wanted.end(), id) == wanted.end()))
            continue;
        Entry& drop = drops[dropCount++];
        drop.anchor = SteeringRules::Anchor::Unit;
        drop.unitId = id;
        drop.kind = SteeringRules::Kind::DefaultDrop;
        drop.rank = RankValue(Rank::Walk);
    }
    std::array<Entry, SteeringRules::LIST_MAX> entries{};
    std::size_t count = 0;
    if (walks)
    {
        WayRoundRules::Spot const here{bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
        auto const circles = std::span(way.circles).first(way.circleCount);
        auto const known = way.state.known.begin() + static_cast<std::ptrdiff_t>(way.state.knownCount);
        std::array<SteeringRules::WayEdge, WayRoundRules::CIRCLES_MAX> edges{};
        std::size_t edgeCount = 0;
        for (std::size_t i = 0; i < way.edgeCount; ++i)
        {
            if (std::find(way.state.known.begin(), known, way.edges[i].id) == known)
                continue;
            SteeringRules::WayEdge& edge = edges[edgeCount++] = way.edges[i];
            // The creature's present place, not the question's
            auto const circle = std::ranges::find(circles, edge.id, &WayRoundRules::Circle::id);
            edge.passed = way.floor && circle != circles.end() &&
                          WayRoundRules::PassedAtHeight(*circle, *way.floor, here, out.aim);
        }
        count = SteeringRules::WayEntries({out.aim.x, out.aim.y}, edges.data(), edgeCount, RankValue(Rank::Walk),
                                          entries.data(), entries.size() - dropCount);
    }
    else
    {
        SteeringRules::Point const here{bot->GetPositionX(), bot->GetPositionY()};
        SteeringRules::Point const at =
            store.threatLed
                ? SteeringRules::WaitSpot(store.holdAt, here, store.units.data(), store.unitCount, PetYards(bot))
                : here;
        count = SteeringRules::WalkEntries(at, nullptr, 0, RankValue(Rank::Walk), entries.data(), entries.size());
    }
    std::copy_n(drops.begin(), dropCount, entries.begin() + static_cast<std::ptrdiff_t>(count));
    count += dropCount;
    if (SteeringRules::Holds(store.list, SourceValue(Source::Walk)))
        SteeringRules::Replace(store.list, SourceValue(Source::Walk), entries.data(), count, now, RENEW_LAPSE_MS);
    else
        Set(botAI, Source::Walk, entries.data(), count, RENEW_LAPSE_MS);
}

// The walk's state while the bot fights or rests: the clocks stand and the creatures it knows stay known. A fight under
// a run past strikes it
void StepBusy(PlayerbotAI* botAI, Player* bot, Store& store, WalkChoiceRules::Busy busy, std::uint32_t now)
{
    WayStore& way = *store.way;
    WalkChoiceRules::WalkIn in;
    in.nowMs = now;
    in.way.bot = {bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    in.way.goal = way.state.goal;
    // A run past is measured by the route's yards left
    WayRouteRules::Route const rest = WayRouteRules::Rest(way.route, in.way.bot);
    in.way.route = rest.points.data();
    in.way.routeCount = rest.count;
    in.unit = way.state.unit;
    ReadCircles(botAI, bot, store, WantedOf(store, TargetsOf(botAI, bot)), way, in.way, now);
    in.players = way.players;
    in.passes = store.threatStop.passes;
    in.way.circles = way.circles.data();
    in.way.circleCount = way.circleCount;
    in.hidden = way.hidden;
    in.busy = busy;
    way.calledMs = now;
    StepWay(botAI, bot, way, in);
}

// A fight took the bot from the walk source, the walk's own or another's. False: the list emptied and the layer handed
// the bot back
bool LeaveForFight(PlayerbotAI* botAI, Player* bot, Store& store, bool held, std::uint32_t now)
{
    if (held && store.way && store.way->state.answer == WalkChoiceRules::Answer::RunPast)
        StepBusy(botAI, bot, store, WalkChoiceRules::Busy::Fights, now);
    store.walkWord = nullptr;
    return !held || Withdraw(botAI, bot, store, "fight", now);
}

// AY5 (AY.6): the give-up of a walk without a record ends at once; one whose owner did not ask in the AI's turn, after
// it
bool Forget(PlayerbotAI* botAI, Player* bot, Store& store, bool held, std::uint32_t now)
{
    store.way.reset();
    char const* const why = store.blockedReader == SteeringRules::GiveUpReader::Missed ? "unread" : "taken";
    // The walk's own order still runs, also under a hold the layer has not stepped yet: left running, it walks at the
    // creature until the next look gives up a second time (EndTakenWalk)
    if (!Carried(bot))
    {
        NoteLayerStop(botAI, bot, store);
        bot->StopMoving();
        ++store.stops;
    }
    if (held)
        return Withdraw(botAI, bot, store, why, now);
    store.hold = SteeringRules::WalkHold::None;
    store.walkWord = nullptr;
    WalkRow(bot, store, "back", why, 0.0f, 0);
    botAI->GetAiObjectContext()->GetValue<LastMovement&>("last movement")->Get().clear();
    WakeAI(botAI, store);
    return true;
}

// Whether the walk is a dive (water-movement WM15b): the bot swims, and it is under the surface or the route goes there
bool Dives(Player const* bot, WayRouteRules::Route const& route)
{
    if (!bot->IsInWater())
        return false;
    float const bottom = bot->GetLiquidData().Level - WayRouteRules::FLOOR_YARDS;
    auto const under = [bottom](WayRoundRules::Spot const& spot) { return spot.z < bottom; };
    return UnderSurface(bot) || under(route.goal) ||
           std::any_of(route.points.begin(), route.points.begin() + static_cast<std::ptrdiff_t>(route.count), under);
}

// Whether the bot swims with its party through an instance (water-movement WM17b): where it goes is its leader's to
// say, and what shuts its way on the plane mostly stands on a walkway over the water, where the party neither fights it
// nor waits for it. Members stood below one for up to 82 s while their leader waited for them.
bool SwimsWithParty(Player const* bot) { return bot->IsInWater() && bot->GetGroup() && bot->GetMap()->IsDungeon(); }

// Whether the way round keeps out of the water (water-movement WM17b): a party member's in an instance whose own route
// does. Members led round a creature on a walkway fell off its side, had to swim back to its start, and fell again at
// the same place, lap after lap, until the driver teleported them
bool WalksDry(Player const* bot, WayRouteRules::Route const& route)
{
    if (!bot->GetGroup() || !bot->GetMap()->IsDungeon())
        return false;
    auto const swims = [bot](WayRoundRules::Spot const& spot) { return SwimsAt(bot, spot.x, spot.y, spot.z); };
    return !swims(route.goal) &&
           std::none_of(route.points.begin(), route.points.begin() + static_cast<std::ptrdiff_t>(route.count), swims);
}

WalkRules::Order LastOrder(PlayerbotAI const* botAI)
{
    return botAI->motion ? WalkRules::LastOrder(botAI->motion->record) : WalkRules::Order{};
}

// One question and one act for a bot that walks `route` (AV4a; awareness-supervised INTERFACE.md §1, §2), at each step
// of the watch and, while the walk source holds the bot, of the layer. `look`: a wanted creature and the one to fight
// are attacked at WATCH_MS. A bot in the air is asked nothing (AV5c): no creature on the ground notices it, and the
// flight looks at its landing itself (LandingCircles). Nor is one that dives: the way round is a question of the floor
// and its next point one of the plane, so a bot over its goal would stay at its depth. Nor one that swims with its
// party in an instance. What notices it there it fights.
// False: the layer handed the bot back
bool StepWalk(PlayerbotAI* botAI, Player* bot, Store& store, WayRouteRules::Route const& route,
              SteeringRules::AttentionList const& attention, bool look, std::uint32_t now)
{
    using WalkChoiceRules::Answer;
    PerfMonitorScope const scope(Row(ROW_WALK_CHOICE));
    bool const held = SteeringRules::Holds(store.list, SourceValue(Source::Walk));
    if (InTheAir(bot))
    {
        store.way.reset();
        return !held || Withdraw(botAI, bot, store, "air", now);
    }
    // BA15: a hold to come owns the walk (HoldFirst): the walk attacks nothing and orders no way while it is pending
    if (Awareness::HoldPending(botAI))
        return !held || Withdraw(botAI, bot, store, "hold", now);
    Targets const targets = TargetsOf(botAI, bot);
    std::uint64_t pullNext = 0;
    if (look && AttackWanted(botAI, bot, store, attention, targets, route, pullNext, now))
        return PullRuns(store) || LeaveForFight(botAI, bot, store, held, now);
    // An attack under way is the fight's, also before the first blow
    Unit const* const victim = bot->GetVictim();
    std::uint64_t const attacks = victim ? victim->GetGUID().GetRawValue() : 0;
    bool const fights = bot->IsInCombat() || targets.Has(attacks);
    if (held && fights)
        return LeaveForFight(botAI, bot, store, held, now);
    if (SwimsWithParty(bot) || Dives(bot, route))
    {
        store.way.reset();
        return !held || Withdraw(botAI, bot, store, "dive", now);
    }

    if (!store.way)
        store.way = std::make_unique<WayStore>();
    WayStore& way = *store.way;
    if (!held)
    {
        way.told = Answer::Nothing;
        store.walkOrder = LastOrder(botAI);
    }
    WantedIds const wanted = WantedOf(store, targets);
    WalkChoiceRules::WalkIn in;
    in.nowMs = now;
    in.way.bot = {bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    in.way.speed = std::max(bot->GetSpeed(MOVE_RUN), 1.0f);
    in.way.goal = route.goal;
    in.way.route = route.points.data();
    in.way.routeCount = route.count;
    in.way.final = route.final;
    ReadCircles(botAI, bot, store, wanted, way, in.way, now);
    in.players = way.players;
    in.passes = store.threatStop.passes;
    in.way.circles = way.circles.data();
    in.way.circleCount = way.circleCount;
    // The walk itself goes the last yards, else the layer would keep the bot at its end. A bot that looks for a pull
    // stands first
    std::uint64_t pullOpen = fights ? 0 : StandsForPull(botAI);
    if (!pullOpen && WayRouteRules::Over(route, way.circles.data(), way.circleCount, held))
    {
        store.way.reset();
        return !held || Withdraw(botAI, bot, store, "arrived", now);
    }
    // No call for a second (a fight, a mount's cast, a flight) is no walking time
    bool const gap = way.state.begun && getMSTimeDiff(way.calledMs, now) > 1000 &&
                     WalkChoiceRules::SameWalk(way.state, route.goal, route.unit);
    AwarenessRules::RecoverFacts recover;
    bool const rests = Awareness::RecoverFactsOf(botAI, recover) && recover.resting;
    in.busy = fights         ? WalkChoiceRules::Busy::Fights
              : rests || gap ? WalkChoiceRules::Busy::Eats
                             : WalkChoiceRules::Busy::No;
    // Its clocks stand too: it did not choose this wait
    if (pullOpen && in.busy == WalkChoiceRules::Busy::No)
        in.busy = WalkChoiceRules::Busy::Eats;
    in.attacker = attacks;
    in.unit = route.unit;
    if (in.busy == WalkChoiceRules::Busy::No && (way.state.on || WayMeets(in.way)))
        MarkCircles(botAI, bot, store, way, in.way, now);
    else
        way.pullNext = 0;
    in.hidden = way.hidden;
    in.moves = way.moves;
    if (held)
    {
        std::uint32_t const heldMs = getMSTimeDiff(way.calledMs, now);
        store.walkHeldMs += heldMs;
        walkHeldAll.fetch_add(heldMs, std::memory_order_relaxed);
    }
    way.calledMs = now;
    WalkChoiceRules::WalkOut out = StepWay(botAI, bot, way, in);
    if (!pullNext)
        pullNext = way.pullNext;
    if (out.asked)
        NoteWayAsked(store);
    else if (pullNext && in.busy == WalkChoiceRules::Busy::No && out.why != WalkChoiceRules::Why::Threat)
    {
        Awareness::JudgeTarget(botAI, pullNext, Awareness::PullAsk::Now);
        // It is marked anew with the answer
        if (auto const mark = std::ranges::find(way.marks, pullNext, &WayMark::id); mark != way.marks.end())
            mark->id = 0;
        pullOpen = StandsForPull(botAI);
    }
    // The way leads to a creature that is pulled: its own way replaces the search's
    if (out.answer == Answer::Fight && in.busy == WalkChoiceRules::Busy::No && !pullOpen)
        if (auto const mark = std::ranges::find(way.marks, out.creature, &WayMark::id);
            mark != way.marks.end() && mark->pull)
        {
            if (BeginPull(botAI, out.creature))
            {
                NoteFought(store, in.way.goal, now);
                return true;
            }
            // Its plan no longer holds: it is judged anew at the next step, and the bot stands till then
            mark->id = 0;
            pullOpen = out.creature;
        }
    if (pullOpen && !rests)
    {
        out = WalkChoiceRules::WalkOut{};
        out.answer = Answer::Wait;
        out.why = WalkChoiceRules::Why::Pull;
        out.creature = pullOpen;
        out.aim = in.way.bot;
    }
    // WP67a: a player leads the walk: the bot's patience with it runs. Past it, with no way that leads on: straight on
    // from the next step
    bool const waitsForThreat = store.threatLed && store.hold == SteeringRules::WalkHold::Wait;
    store.threatLed = out.why == WalkChoiceRules::Why::Threat;
    if (look && !in.passes && EndCovered(botAI, way, route))
        WorldPvp::NoteEndCovered(botAI);
    if (store.threatLed)
        HeldUp(botAI, bot, store, now);
    if (out.straight)
        store.threatStop.straight = true;
    if (out.asked)
    {
        ++store.walkChoices;
        walkAsksAll.fetch_add(1, std::memory_order_relaxed);
    }
    if (out.asked && !out.kept)
    {
        way.edgeCount = way.circleCount;
        for (std::size_t c = 0; c < way.circleCount; ++c)
            way.edges[c] = {way.circles[c].id, way.state.found.leastEdge[c]};
    }
    WorldLogFormat::Alternatives cleared;
    if (!way.state.on)
    {
        if (held && out.answer == Answer::Nothing && out.why == WalkChoiceRules::Why::Clear)
            cleared = ClearedOf(bot, store, way, in.way);
        FreeWay(way);
    }
    bool const waits = out.answer == Answer::Wait || out.answer == Answer::GiveUp;
    if (!waits && out.answer != Answer::Round && out.answer != Answer::RunPast &&
        (out.answer != Answer::Fight || in.busy != WalkChoiceRules::Busy::No))
        return !held || Withdraw(botAI, bot, store, WalkChoiceRules::WordOf(out.why), now, cleared);
    // The next step has the answer without the players; what the walk source held till now lasts until then
    if (out.straight && waits)
        return true;

    bool const changed = out.answer != way.told;
    if (changed || out.why != way.toldWhy || out.creature != way.toldCreature)
    {
        // Another player leads the same answer: no new row
        bool const row =
            changed || out.why != way.toldWhy || !store.threatLed || out.answer == WalkChoiceRules::Answer::Fight;
        way.told = out.answer;
        way.toldWhy = out.why;
        way.toldCreature = out.creature;
        store.walkCreature = WalkChoiceRules::RowCreature(out, in.way, way.state.found.shuts);
        if (row)
            AnswerRow(bot, store, out, in.way, store.walkCreature);
    }
    store.walkWord = WalkChoiceRules::WordOf(out.answer);
    if (!held)
    {
        store.walkBeginMs = now;
        KeepRoute(botAI, bot, store, route, targets);
    }
    if (!held || out.asked)
        store.walkDry = WalksDry(bot, route);
    if (store.threatLed && out.answer == Answer::Round)
    {
        if (!store.kept.count)
            store.kept = LongWay(botAI, route);
        store.roundMs = std::max<std::uint32_t>(now, 1);
    }
    if (!waitsForThreat)
        store.holdAt = {bot->GetPositionX(), bot->GetPositionY()};
    store.hold = out.answer == Answer::Wait     ? SteeringRules::WalkHold::Wait
                 : out.answer == Answer::GiveUp ? SteeringRules::WalkHold::Blocked
                                                : SteeringRules::WalkHold::None;
    if (changed && out.answer == Answer::Round)
        ++store.walkRounds;
    if (changed && out.answer == Answer::Wait)
        ++store.walkWaits;
    if (out.answer != Answer::GiveUp)
        store.blockedMs = 0;
    else if (changed)
    {
        ++store.walkBlocked;
        bool const heard = WalkRules::IsOf(store.walkOrder, store.heardOrder);
        store.blockedReader = heard ? SteeringRules::GiveUpReader::Awaited : SteeringRules::GiveUpReader::None;
        // A follower's give-up is nobody's (AV.32), unless it follows the goal of its own walk
        store.blockedMs = in.unit && !heard ? 0 : std::max<std::uint32_t>(now, 1);
        // The creatures that shut the route, for WalkBlocked. A note is not handed on: its ten minutes are not renewed.
        // Nor is a player: it moves on
        store.walkShutCount = 0;
        for (std::size_t c = 0; c < way.circleCount && store.walkShutCount < store.walkShut.size(); ++c)
            if ((way.state.found.shuts & ~(way.noted | way.players)) >> c & 1u)
            {
                WayRoundRules::Circle const& circle = way.circles[c];
                store.walkShut[store.walkShutCount++] = {circle.id,   bot->GetMapId(), circle.at.x,     circle.at.y,
                                                         circle.at.z, circle.radius,   circle.bandYards};
            }
        // AY5: the walk's owner asks at once
        if (store.blockedMs)
            WakeAI(botAI, store);
    }
    if (out.answer == Answer::GiveUp &&
        SteeringRules::LetsGo(store.blockedReader == SteeringRules::GiveUpReader::Awaited,
                              {{in.way.goal.x, in.way.goal.y}, store.walkCreature}, now, store.forgotten))
        return Forget(botAI, bot, store, held, now);
    if (look && out.answer == Answer::Fight &&
        AttackWalk(botAI, bot, store, out.creature, WalkChoiceRules::WordOf(out.why), false, now))
    {
        NoteFought(store, in.way.goal, now);
        return LeaveForFight(botAI, bot, store, held, now);
    }
    SetWalk(botAI, bot, store, out, wanted, now);
    return true;
}

// The walk source's entries while a pull runs: the place the bot goes to, and no keep-out of the creature
void SetPull(PlayerbotAI* botAI, Store& store, WayRoundRules::Spot const& aim, std::uint64_t creature,
             std::uint32_t now)
{
    std::array<Entry, 2> entries{};
    std::size_t count = SteeringRules::WayEntries({aim.x, aim.y}, nullptr, 0, RankValue(Rank::Walk), entries.data(), 1);
    Entry& drop = entries[count++];
    drop.anchor = SteeringRules::Anchor::Unit;
    drop.unitId = creature;
    drop.kind = SteeringRules::Kind::DefaultDrop;
    drop.rank = RankValue(Rank::Walk);
    if (SteeringRules::Holds(store.list, SourceValue(Source::Walk)))
        SteeringRules::Replace(store.list, SourceValue(Source::Walk), entries.data(), count, now, RENEW_LAPSE_MS);
    else
        Set(botAI, Source::Walk, entries.data(), count, RENEW_LAPSE_MS);
}

// One step of the pull that runs (AV7c; PullActRules.h). False: it is over and the layer handed the bot back
bool KeepPull(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t now)
{
    std::uint64_t const creature = store.pull->act.id;
    PullActRules::Result const result = StepAct(botAI, bot, store);
    if (result.end != PullActRules::End::None)
        return Withdraw(botAI, bot, store, "pull", now);
    SetPull(botAI, store, result.aim, creature, now);
    Unit const* const victim = bot->GetVictim();
    if (result.strikes && (!victim || victim->GetGUID().GetRawValue() != creature))
    {
        // From afar, or nobody noticed the bot: it attacks, and the creature that comes is led back all the same. An
        // attack would send a melee bot to the creature: it only shoots
        Awareness::NoteNamed(botAI, creature);
        if (ShootsToDraw(botAI, bot, store))
            return true;
        store.walkAttack = creature;
        botAI->DoSpecificAction("new rpg attack quest target", Event(), true);
        store.walkAttack = 0;
    }
    return true;
}

// The combat engine has the fight of the creature the bot drew: the way back is the shift's lead from here on
void HandPullOver(Player* bot, Store& store, std::uint32_t now)
{
    PullRules::Plan plan;
    std::uint64_t creature = 0;
    // The attack moves the bot from here on, not the pull
    SteeringRules::Clear(store.list, SourceValue(Source::Walk));
    PullActRules::End const end = HandOverAct(bot, store, plan, creature);
    if (end == PullActRules::End::None)
        return;
    // A bot that attacks from its stand point has no way back
    WayRoundRules::Spot const here{bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    if (end == PullActRules::End::Fight &&
        (plan.comesSeconds > 0.0f || WayRoundRules::Yards(here, plan.stand) > PullActRules::THERE_YARDS))
    {
        FightShiftRules::GivePull(store.shift->state, creature, {here.x, here.y}, {plan.stand.x, plan.stand.y},
                                  bot->GetSpeed(MOVE_RUN), PullActRules::ComesMs(plan), now);
        ++store.shiftLeads;
        ShiftRow(bot, store, store.shift->state.lead, FightShiftRules::End::None, now);
    }
    store.walkWord = nullptr;
    WalkRow(bot, store, "back", "pull", static_cast<float>(getMSTimeDiff(store.walkBeginMs, now)), 0);
}

// The walk source at each step of the layer while it holds the bot: the rest of its route, whose end goes along with
// the creature it was set at; or the pull that runs. False: the layer handed the bot back
bool KeepWay(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t now)
{
    if (PullRuns(store) && SteeringRules::Holds(store.list, SourceValue(Source::Walk)))
        return KeepPull(botAI, bot, store, now);
    if (!SteeringRules::Holds(store.list, SourceValue(Source::Walk)) || !store.way)
    {
        store.hold = SteeringRules::WalkHold::None;
        return true;
    }
    WayStore& way = *store.way;
    Unit const* const end = way.endUnit ? botAI->GetUnit(ObjectGuid(way.endUnit)) : nullptr;
    if (end && end->IsAlive())
        WayRouteRules::MoveEnd(way.route, {end->GetPositionX() + way.endOff.x, end->GetPositionY() + way.endOff.y,
                                           end->GetPositionZ() + way.endOff.z});
    WayRouteRules::Route const rest =
        WayRouteRules::Rest(way.route, {bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()});
    // A bot that flees attacks nobody on its way
    bool const look = !HoldsFlight(store.list) && getMSTimeDiff(store.holdLookMs, now) >= WalkChoiceRules::WATCH_MS;
    SteeringRules::AttentionList attention;
    if (look)
    {
        store.holdLookMs = now;
        attention =
            SteeringRules::Attend(SteeringRules::AlongWay(WatcherOf(bot), LineOf(rest), AllowedSpeed(bot, true)),
                                  store.units.data(), store.unitCount);
    }
    return StepWalk(botAI, bot, store, rest, attention, look, now);
}

// The watch disarms: a bot that stands at its walk's end has ended the walk; else its state stays (a fight disarms the
// watch too)
void LeaveWay(Player* bot, Store& store)
{
    if (!store.way)
        return;
    WayRoundRules::Spot const here{bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    if (!bot->IsInCombat() && store.way->state.begun && WayRouteRules::At(here, store.way->state.goal))
        store.way.reset();
    else
        FreeWay(*store.way);
}

// A bot that recovers on its walk
void RestOnWay(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t now)
{
    store.walkShutCount = 0;
    if (!store.way || !store.way->state.begun)
        return;
    StepBusy(botAI, bot, store, WalkChoiceRules::Busy::Eats, now);
}

// AZ20b: whether the watch may lead the bot off when it only stands: not one that a person, a match, a run, a named
// place or a transport keeps where it is, nor one no creature attacks (its own capital, a test's hold). In the air the
// layer has no ground to step on
bool Guarded(PlayerbotAI* botAI, Player* bot)
{
    Store const* const store = botAI->steering.get();
    if (store && (store->fightArmed || store->place || HoldsFlight(store->list)))
        return false;
    return !bot->IsImmuneToNPC() && !bot->HasRestFlag(REST_FLAG_IN_CITY) && !bot->GetMap()->Instanceable() &&
           TestConstraints::ActsOnItsOwn(botAI->testConstraints) && !botAI->HasGameClientMaster() &&
           !SidePlans::InMatch(bot) && !Awareness::Fleeing(botAI) && !NewRpgTravelAction::AtTransport(botAI) &&
           !InTheAir(bot);
}

// What arms the watch and keeps it armed (SteeringRules::Watches): the bot moves (a raw move about to be given, or a
// spline under way), outside a fight, alive, on no transport, vehicle or flight path; AS15 (AS.56): or it recovers
// (Awareness::RecoverFactsOf: its recovery runs, or it is sick); AZ20b: or it only stands (Guarded)
SteeringRules::WatchIn WatchOf(PlayerbotAI* botAI, Player* bot, bool moves)
{
    SteeringRules::WatchIn in;
    in.moves = moves;
    in.inFight = bot->IsInCombat();
    in.ghost = !bot->IsAlive();
    in.aboard = bot->GetTransport() || bot->GetVehicle();
    in.inFlight = bot->IsInFlight();
    AwarenessRules::RecoverFacts recover;
    if (Awareness::RecoverFactsOf(botAI, recover))
    {
        in.resting = recover.resting;
        in.sick = recover.sick;
    }
    in.guarded = !in.inFight && !in.ghost && !in.aboard && !in.inFlight && Guarded(botAI, bot);
    return in;
}

// AS15 (AS.56, AS.57): the watch asks recovery's near test, not the walk's choice, while the recovery runs, and for a
// sick bot past it that stands outside a fight (one that walks its goal has the walk's choice)
bool RecoveryWatch(SteeringRules::WatchIn const& in) { return in.resting || (in.sick && !in.moves && !in.inFight); }

// The recovery's stay (AS15, AS.56): one entry of the source Recover, within RECOVER_SPOT_YARDS of where the bot
// rested when a creature came near; a new stay stands the bot first, so the layer's first order never finds it
// sitting (the layer may step before the AI's tick). The layer's step renews it (KeepRecover). WP67a: beside it while a
// player comes on (SteeringRules::WaitSpot). AZ20b: `cause`, the creature a new stay leads a bot off that only stood
void Stay(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t now, std::uint64_t cause = 0)
{
    std::uint8_t const recover = SourceValue(Source::Recover);
    bool const holds = SteeringRules::Holds(store.list, recover);
    if (!holds)
    {
        if (bot->getStandState() != UNIT_STAND_STATE_STAND)
            bot->SetStandState(UNIT_STAND_STATE_STAND);
        store.recoverX = bot->GetPositionX();
        store.recoverY = bot->GetPositionY();
        ++store.recoverSets;
        store.standCause = cause;
        store.standAside = false;
    }
    SteeringRules::Entry entry;
    entry.anchor = SteeringRules::Anchor::Point;
    SteeringRules::Point const here{bot->GetPositionX(), bot->GetPositionY()};
    SteeringRules::Point const at =
        store.standCause && store.standAside
            ? SteeringRules::StrongSpot(here, store.units.data(), store.unitCount, store.standCause, PetYards(bot))
            : SteeringRules::WaitSpot({store.recoverX, store.recoverY}, here, store.units.data(), store.unitCount,
                                      PetYards(bot));
    entry.x = at.x;
    entry.y = at.y;
    entry.kind = SteeringRules::Kind::Within;
    entry.range = RECOVER_SPOT_YARDS;
    entry.rank = RankValue(Rank::Recover);
    if (holds)
        SteeringRules::Replace(store.list, recover, &entry, 1, now, RENEW_LAPSE_MS);
    else
        Set(botAI, Source::Recover, &entry, 1, RENEW_LAPSE_MS);
}

// AZ20b: SteeringRules::StrongNear on the near picture, with the target judgement's word. The creature the bot is led
// off already is not judged again at every step
std::uint64_t StrongNow(PlayerbotAI* botAI, Player* bot, Store const& store, bool led)
{
    return SteeringRules::StrongNear(
        WatcherOf(bot), store.units.data(), store.unitCount, store.standCause, led, led && store.standAside,
        [&](SteeringRules::Unit const& unit)
        {
            if (led && unit.id == store.standCause)
                return true;
            AwarenessRules::TargetAnswer const answer = Awareness::JudgeTarget(botAI, unit.id);
            if (answer.take || answer.reason != AwarenessRules::TargetReason::Strong)
                return false;
            // The near read asks no sight of one outside its band: the awareness
            // picture has it. The one that led the bot off is known behind a hill too
            AwarenessRules::Picture const* const picture = FreshPicture(botAI, bot, getMSTime());
            std::int16_t const slot =
                picture ? AwarenessRules::SlotOf(*picture, unit.id) : AwarenessRules::NOT_IN_PICTURE;
            return unit.id == store.standCause || slot < 0 || picture->units[slot].inSight;
        });
}

// The stay at each step while it holds (AS15, AS.56): renewed while the bot recovers and a creature is near (the
// picture FillNear just read), else withdrawn; a fight ends the recovery and so withdraws it. False: the withdraw
// emptied the list and the layer handed the bot back (its `recover` action sits it again). WP67a: a rest to full
// (GuardRest) is moved by a player, and ends its stay when it is held up too long (HeldUp). AZ20b: a bot that only
// stands, a rest too, is led on while a creature too strong for it is near
bool KeepRecover(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t now)
{
    std::uint8_t const recover = SourceValue(Source::Recover);
    if (!SteeringRules::Holds(store.list, recover))
        return true;
    SteeringRules::WatchIn const in = WatchOf(botAI, bot, false);
    bool const recovers = RecoveryWatch(in);
    bool const rests = !in.inFight && botAI->awareness && botAI->awareness->restingToFull;
    if (recovers)
        store.standCause = 0;
    bool const held = (recovers || rests) &&
                      SteeringRules::AnyRestNear(WatcherOf(bot), store.units.data(), store.unitCount, recovers, true);
    std::uint64_t const strong =
        !held && SteeringRules::Stands(in) ? StrongNow(botAI, bot, store, store.standCause != 0) : 0;
    if (!in.ghost && (held || strong))
    {
        if (strong && store.standCause)
        {
            store.standCause = strong;
            store.standAside = store.standAside || store.last.report.state == SteeringRules::State::Blocked ||
                               store.last.report.state == SteeringRules::State::NoProgress;
            SteeringRules::LeadOffStrong(store.units.data(), store.unitCount, strong, store.standAside);
        }
        if (held && store.threatMs)
            HeldUp(botAI, bot, store, now);
        Stay(botAI, bot, store, now);
        return true;
    }
    SteeringRules::Clear(store.list, recover);
    if (SteeringRules::Active(store.list))
        return true;
    store.cleared = true;
    End(botAI, bot, store, EndWhy::Cleared);
    return false;
}

// The fight's role, read once at its start
FightPlaceRules::Role RoleOf(Player* bot)
{
    if (PlayerbotAI::IsTank(bot))
        return FightPlaceRules::Role::Tank;
    if (PlayerbotAI::IsHeal(bot))
        return FightPlaceRules::Role::Healer;
    if (PlayerbotAI::IsRanged(bot))
        return FightPlaceRules::Role::Ranged;
    return FightPlaceRules::Role::Melee;
}

// The role's reach before an action latched its own (FightAllow): a melee bot's where the engine's chase ends at the
// target, the spell or heal distance of the others, between the bodies as an action's own (without a target, none is
// known)
float DefaultReach(Player const* bot, FightPlaceRules::Role role, SteeringRules::Unit const* target)
{
    auto const flat = [bot, target](float distance)
    {
        if (!target)
            return distance;
        float const dz = MeasuresInSpace(bot, target->z) ? 0.0f : bot->GetPositionZ() - target->z;
        return FightPlaceRules::FlatReach(distance, target->closesTo - CONTACT_DISTANCE, dz,
                                          sPlayerbotAIConfig.ContactDistance);
    };
    switch (role)
    {
        case FightPlaceRules::Role::Ranged:
            return flat(sPlayerbotAIConfig.SpellDistance);
        case FightPlaceRules::Role::Healer:
            return flat(sPlayerbotAIConfig.HealDistance);
        default:
            return target ? target->closesTo : 0.0f;
    }
}

// The reach region's yards now: the latched ones, else the role's
float ReachNow(Player const* bot, Store const& store, SteeringRules::Unit const* anchor)
{
    return (store.fightAllow & FIGHT_LATCHED) && store.fightReach > 0.0f ? store.fightReach
                                                                         : DefaultReach(bot, store.fightRole, anchor);
}

// A flight from a lost fight or from enemy players runs
bool Flees(PlayerbotAI* botAI, Store const& store) { return Awareness::Fleeing(botAI) || HoldsFlight(store.list); }

// FP4: the layer orders nothing here
bool CannotOrder(Player* bot)
{
    return bot->GetVehicle() || bot->GetTransport() || bot->IsInFlight() || UnderUncharted(bot);
}

// FP5's FightHold, read from the spell itself: the bot's own spell prepares with a cast time that a move breaks, or a
// channel that a move breaks runs
bool CastingNow(Player* bot)
{
    Spell const* cast = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
    if (cast && cast->getState() == SPELL_STATE_PREPARING && MoveBreaks(cast->GetSpellInfo(), cast->GetCastTime()))
        return true;
    Spell const* channel = bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
    return channel && channel->getState() == SPELL_STATE_CASTING && MoveBreaks(channel->GetSpellInfo(), 0);
}

// AU60c: how long the cast CastingNow sees takes: a channel's duration, else the cast time
std::uint32_t CastLength(Player* bot)
{
    Spell const* channel = bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
    if (channel && channel->getState() == SPELL_STATE_CASTING)
        return static_cast<std::uint32_t>(std::max(0, channel->GetSpellInfo()->GetDuration()));
    Spell const* cast = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
    return cast ? static_cast<std::uint32_t>(std::max(0, cast->GetCastTime())) : 0;
}

// What is left of the cast or channel CastingNow sees
std::uint32_t CastLeft(Player* bot)
{
    Spell* spell = bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
    if (!spell || spell->getState() != SPELL_STATE_CASTING)
        spell = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
    return spell ? static_cast<std::uint32_t>(std::max(0, spell->GetCastTimeRemaining())) : 0;
}

// AU60c: whether the unit is held by a root or stun and every one on it ends by itself
bool HoldEnds(Unit const* unit)
{
    bool held = false;
    for (AuraType const type : {SPELL_AURA_MOD_ROOT, SPELL_AURA_MOD_STUN})
        for (AuraEffect const* effect : unit->GetAuraEffectsByType(type))
        {
            if (effect->GetBase()->IsPermanent())
                return false;
            held = true;
        }
    return held;
}

// What is left of the bot's global cooldown in seconds. The core keeps one a category, and every class spell that has
// one shares Frostbolt's
float GlobalLeft(Player const* bot)
{
    constexpr std::uint32_t FROSTBOLT = 116;
    SpellInfo const* const info = sSpellMgr->GetSpellInfo(FROSTBOLT);
    return info ? static_cast<float>(bot->GetSpellHistory()->GetRemainingGlobalCooldown(info)) / 1000.0f : 0.0f;
}

// AU60c: how the enemy moves, for FightBack's step. Of its slows only the strongest counts (Unit::UpdateSpeed)
void FillEnemyPace(FightPlaceRules::Facts& f, Unit const* enemy)
{
    f.enemyMoves = CanMove(enemy);
    f.enemySpeed = RunSpeed(enemy);
    f.enemyFreeSpeed = f.enemySpeed;
    f.enemyHoldEnds = !f.enemyMoves && HoldEnds(enemy);
    std::int32_t slow = 0;
    std::int32_t leftMs = 0;  // -1: for good
    for (AuraEffect const* effect : enemy->GetAuraEffectsByType(SPELL_AURA_MOD_DECREASE_SPEED))
    {
        std::int32_t const amount = effect->GetAmount();
        std::int32_t const ms = effect->GetBase()->IsPermanent() ? -1 : effect->GetBase()->GetDuration();
        if (amount < slow)
            leftMs = ms;
        else if (amount == slow && slow && leftMs >= 0)
            leftMs = ms < 0 ? -1 : std::max(leftMs, ms);
        slow = std::min(slow, amount);
    }
    if (slow > -100)
        f.enemyFreeSpeed = f.enemySpeed / (1.0f + static_cast<float>(slow) / 100.0f);
    if (slow && leftMs >= 0)
        f.slowLeftSeconds = static_cast<float>(leftMs) / 1000.0f;
}

// AX20: a slow of the bot's still in flight lasts at least as long as the one it brings
void FillSlowInFlight(FightPlaceRules::Facts& f, Player const* bot, Unit const* enemy, Store const& store)
{
    FightPlaceRules::SlowFlight const& flight = store.slowFlight;
    if (!flight.spell || flight.target != enemy->GetGUID().GetRawValue())
        return;
    Aura const* const aura = enemy->GetAura(flight.spell, bot->GetGUID());
    f.slowLeftSeconds =
        FightPlaceRules::SlowLeftSeconds(f.slowLeftSeconds, flight, flight.target, aura ? aura->GetDuration() : 0,
                                         getMSTimeDiff(flight.atMs, getMSTime()));
}

// VP4: how the unit fights, as a player sees it: a player by its class and form, a creature by the engine's range mode,
// a player's pet by its power (one with mana may fight either way)
FightPlaceRules::Style StyleOf(Unit const* unit)
{
    using FightPlaceRules::Style;
    if (Player const* const player = unit->ToPlayer())
    {
        switch (player->getClass())
        {
            case CLASS_WARRIOR:
            case CLASS_ROGUE:
            case CLASS_DEATH_KNIGHT:
                return Style::Melee;
            case CLASS_DRUID:
                switch (player->GetShapeshiftForm())
                {
                    case FORM_CAT:
                    case FORM_BEAR:
                    case FORM_DIREBEAR:
                        return Style::Melee;
                    case FORM_MOONKIN:
                    case FORM_TREE:
                        return Style::Range;
                    default:
                        return Style::Close;
                }
            case CLASS_PALADIN:
            case CLASS_SHAMAN:
                return Style::Close;
            default:
                return Style::Range;
        }
    }
    if (unit->IsControlledByPlayer())
        return unit->GetMaxPower(POWER_MANA) > 0 ? Style::Close : Style::Melee;
    return Awareness::CastingOf(unit->ToCreature()).casts ? Style::Range : Style::Melee;
}

// VP4: the enemy FightBack keeps out of and whether an enemy player that can hurt the bot is in the fight, asked at
// most once a step (STEP_MS), or when the selected target changed or the enemy named is gone, dead or hidden. It costs
// the bot's attackers and its combat references with players; both live lists, so it does not need the near picture,
// which a step without a row does not read
Store::BackAnswer const& BackNow(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t now)
{
    Store::BackAnswer& answer = store.fightBack;
    Unit* const selected = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
    std::uint64_t const selectedId = selected ? selected->GetGUID().GetRawValue() : 0;
    auto const counts = [bot](Unit const* unit)
    { return unit && unit->IsInWorld() && unit->IsAlive() && unit->GetMap() == bot->GetMap() && !unit->IsTotem(); };
    if (answer.asked && answer.selected == selectedId && getMSTimeDiff(answer.atMs, now) < STEP_MS)
    {
        Unit const* const enemy = answer.enemy ? ObjectAccessor::GetUnit(*bot, ObjectGuid(answer.enemy)) : nullptr;
        if (!answer.enemy || (counts(enemy) && !IsHiddenEnemyPlayer(bot, enemy)))
            return answer;
    }
    FightPlaceRules::BackPick pick;
    pick.role = store.fightArmed ? store.fightRole : RoleOf(bot);
    pick.selected = counts(selected) && !IsHiddenEnemyPlayer(bot, selected) ? selectedId : 0;
    pick.last = answer.enemy;
    pick.stepFrom = store.fightMemory.back.yards > 0.0f ? store.fightMemory.back.enemyId : 0;
    bool playerCanHurt = false;
    int const greyLevel = Acore::XP::GetGrayLevel(bot->GetLevel());
    Swum const swum = SwumOf(bot);
    // A unit offered twice changes nothing
    auto const offer = [&](Unit const* unit)
    {
        float const yards = !counts(unit)                              ? NEAR_YARDS
                            : InSpace(bot, swum, unit->GetPositionZ()) ? unit->GetExactDist(bot)
                                                                       : unit->GetExactDist2d(bot);
        if (yards >= NEAR_YARDS || bot->IsFriendlyTo(unit))
            return;
        bool const perceived = !IsHiddenEnemyPlayer(bot, unit);
        if (unit->IsControlledByPlayer() && !playerCanHurt)
            playerCanHurt =
                FightPlaceRules::PlayerCanHurt(perceived, unit->IsValidAttackTarget(bot), unit->GetLevel(), greyLevel);
        if (perceived)
            pick.Offer(
                {unit->GetGUID().GetRawValue(), yards, unit->GetMeleeRange(bot), AfterBot(bot, unit), StyleOf(unit)});
    };
    offer(selected);
    for (Unit const* const attacker : bot->getAttackers())
        offer(attacker);
    for (auto const& [guid, ref] : bot->GetCombatManager().GetPvPCombatRefs())
        offer(ref ? ref->GetOther(bot) : nullptr);
    answer.asked = true;
    answer.atMs = now;
    answer.selected = selectedId;
    answer.enemy = pick.Enemy();
    answer.playerCanHurt = playerCanHurt;
    return answer;
}

// FP4's sight of the anchor, asked of the engine at most every SIGHT_RECHECK_MS (the near fill's pace): CF.330's sight
// of a point (SeesFromPoint) where the bot stands, eye to eye, with the arrival check's flags (ActsByCast).
// IsWithinLOS(x, y, z + height) adds a second height and saw a heal draw's patient the pick could not. An anchor not
// in the world keeps the default sight
bool AnchorInSight(Player* bot, Store& store, SteeringRules::Unit const& anchor, std::uint32_t now)
{
    if (store.fightSightId == anchor.id && getMSTimeDiff(store.fightSightMs, now) < SteeringRules::SIGHT_RECHECK_MS)
        return store.fightSight;
    store.fightSightId = anchor.id;
    store.fightSightMs = now;
    Unit const* unit = ObjectAccessor::GetUnit(*bot, ObjectGuid(anchor.id));
    store.fightSight = !unit || SeesFromPoint(bot, bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), unit,
                                              ActsByCast(bot, unit));
    sightRaysAll.fetch_add(1, std::memory_order_relaxed);
    return store.fightSight;
}

// Fight's say is its rows (hold, reach, place, back, danger): its drops and re-ranks only qualify the layer's default
// for them, so with no row Fight holds no entries and the layer steers nothing for it (CF13c: a fight whose rows are
// all off, as every one before an action switches reach on, keeps today's movement)
bool HasFightRow(Entry const* entries, std::size_t count)
{
    for (std::size_t i = 0; i < count; ++i)
        if (entries[i].kind != SteeringRules::Kind::DefaultDrop && entries[i].kind != SteeringRules::Kind::DefaultRank)
            return true;
    return false;
}

// AX16: the place and the back row among a step's entries, as their bits
std::uint8_t HeldRows(Entry const* entries, std::size_t count)
{
    std::uint8_t rows = 0;
    for (std::size_t i = 0; i < count; ++i)
        if (entries[i].kind == SteeringRules::Kind::Within && entries[i].rank == RankValue(Rank::FightPlace))
            rows = static_cast<std::uint8_t>(rows | FightBit(FightRow::Place));
        else if (entries[i].kind == SteeringRules::Kind::FartherThan && entries[i].rank == RankValue(Rank::FightBack))
            rows = static_cast<std::uint8_t>(rows | FightBit(FightRow::Back));
    return rows;
}

// AX16: a path to the place's or the back row's point runs, and one of the two is still on
bool RowPathRuns(Store const& store)
{
    return store.moves.path && store.fightRowPath &&
           (store.fightAllow & (FightBit(FightRow::Place) | FightBit(FightRow::Back)));
}

// AX16: the last step stood with Fight's entry of this rank and kind broken, without progress for NO_PROGRESS_MS
// (`unit` 0: whatever its anchor)
bool RowClosed(Store const& store, Rank rank, SteeringRules::Kind kind, std::uint64_t unit)
{
    SteeringRules::Output const& last = store.last;
    if (!store.fightArmed || !SteeringRules::Holds(store.list, SourceValue(Source::Fight)) ||
        last.report.state != SteeringRules::State::NoProgress || SteeringRules::Moves(last.decision.move))
        return false;
    for (std::size_t e = 0; e < last.prepared.listCount; ++e)
        if (last.prepared.entries[e].kind == kind && last.prepared.entries[e].rank == RankValue(rank) &&
            (!unit || last.prepared.entries[e].unitId == unit) &&
            last.report.entries[e].state == SteeringRules::EntryState::Broken)
            return true;
    return false;
}

// Fight's entries went. CF.117: an escape under way ends with them (1: its areas went, 2: Fight's rule stopped for
// another reason); so does a stretch of danger rows out of reach
void FightLeft(Player* bot, Store& store)
{
    DangerEndRow(bot, store, FactAreas(store) ? 2 : 1, getMSTime());
    DangerWaitRow(bot, store, false, 0);
}

// How long ago other code last moved or stopped the bot (CN.30)
std::uint32_t SincePause(Store const& store, std::uint32_t now)
{
    return store.moves.pauseMs ? getMSTimeDiff(store.moves.pauseMs, now) : FightPlaceRules::NEVER_MS;
}

// Another move or stop has the bot (FP3, AU12a), and the shift yields to it: a movement that is not the layer's, the
// path the action ordered for Fight, a spell's movement, or a move or stop of the AI for FOREIGN_STOP_MS
bool ForeignHas(Player* bot, Store const& store, std::uint32_t now)
{
    return store.moves.other || store.moves.path || CarriedOff(bot, store) ||
           SincePause(store, now) < FightPlaceRules::FOREIGN_STOP_MS;
}

// The fight's own sources held entries before this step (`fight`, `other`: Shift or Stand) and hold none after it, for
// a reason that ends their move (the fight, a flight, "stay", a veto, the cast's end, a lead's end), not for another
// order or a path: the layer's order under way stops when no other source holds entries
void StopLeft(Player* bot, Store& store, bool fight, bool other, FightPlaceRules::Why why, std::uint32_t now)
{
    using FightPlaceRules::Why;
    if ((!fight && !other) || SteeringRules::Active(store.list) || why == Why::Path || why == Why::ForeignMove ||
        why == Why::ForeignStop || why == Why::CannotOrder || (!fight && ForeignHas(bot, store, now)))
        return;
    if (PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot); BotMotion::LayerMoves(botAI) && !Carried(bot))
    {
        NoteLayerStop(botAI, bot, store);
        bot->StopMoving();
        ++store.stops;
    }
}

// The living members of the group the bot may read here, or its healers alone
std::size_t MatesOf(Player* bot, std::array<FightStandRules::Mate, MAXRAIDSIZE>& mates, bool healers = false)
{
    std::size_t count = 0;
    Group* const group = bot->GetGroup();
    for (GroupReference* ref = group ? group->GetFirstMember() : nullptr; ref && count < mates.size();
         ref = ref->next())
    {
        Player const* const member = ref->GetSource();
        if (!member || member == bot || !ReachRule::InReach(bot, member) || !member->IsAlive() ||
            !bot->IsFriendlyTo(member) || (healers && !PlayerbotAI::IsHeal(ref->GetSource())))
            continue;
        mates[count++] = {member->GetGUID().GetRawValue(), member->GetExactDist2d(bot), member->GetHealthPct()};
    }
    return count;
}

SteeringRules::Point PointOf(WorldObject const* object) { return {object->GetPositionX(), object->GetPositionY()}; }

// What of the stance is switched on for the bot (positioning INTERFACE.md §1.13). The one place that reads it: VT5b's
// keys near_heal, near_ranged, healer_cost, hide_heal and hide_ranged replace it, and the four tactic ids go with that
FightStandRules::Keys StandKeys(PlayerbotAI const* botAI)
{
    // The arena's base tactics cannot be left out by name, so a test switches them off together
    bool const cover = Tune::Value(botAI, Tune::Key::Cover, true);
    return {cover && botAI->TacticEnabledHere(TacticId::Stand), botAI->TacticEnabledHere(TacticId::StandRanged),
            botAI->TacticEnabledHere(TacticId::HealReach),      cover && botAI->TacticEnabledHere(TacticId::Hide),
            botAI->TacticEnabledHere(TacticId::Far14),          botAI->TacticEnabledHere(TacticId::Far20),
            botAI->TacticEnabledHere(TacticId::NoChase),        cover && botAI->TacticEnabledHere(TacticId::Far28),
            botAI->TacticEnabledHere(TacticId::Wide),           botAI->TacticEnabledHere(TacticId::Circle),
            botAI->TacticEnabledHere(TacticId::CircleAll),      cover && botAI->TacticEnabledHere(TacticId::KeepOff),
            botAI->TacticEnabledHere(TacticId::KeepOffRanged),  botAI->TacticEnabledHere(TacticId::StepOut),
            botAI->TacticEnabledHere(TacticId::KeepOffIdle)};
}

// The own healer (positioning INTERFACE.md §1.10), picked anew at most every CHECK_MS; nullptr: none
Player const* OwnHealerNow(Player* bot, Store& store, std::uint32_t now)
{
    if (!store.ownHealerMs || getMSTimeDiff(store.ownHealerMs, now) >= FightCoverRules::CHECK_MS)
    {
        std::array<FightStandRules::Mate, MAXRAIDSIZE> healers{};
        std::size_t const count = MatesOf(bot, healers, true);
        store.ownHealer = FightStandRules::OwnHealer({healers.data(), count}, store.ownHealer);
        store.ownHealerMs = std::max<std::uint32_t>(now, 1);
    }
    Player const* const healer =
        store.ownHealer ? ObjectAccessor::GetPlayer(*bot, ObjectGuid(store.ownHealer)) : nullptr;
    return healer && healer->IsAlive() ? healer : nullptr;
}

// VP16: against an enemy player a melee bot does not go behind its target where its healer would lose it
bool LosesHealer(PlayerbotAI* botAI, Player* bot, Store& store, FightPlaceRules::Facts const& f,
                 SteeringRules::Unit const* anchor, std::uint32_t now)
{
    if (!anchor || f.role != FightPlaceRules::Role::Melee || !StandKeys(botAI).healer)
        return false;
    Unit const* const target = ObjectAccessor::GetUnit(*bot, ObjectGuid(anchor->id));
    Player const* const healer = target && target->IsPlayer() ? OwnHealerNow(bot, store, now) : nullptr;
    if (!healer)
        return false;
    struct Asks
    {
        Player* bot;
        Unit const* target;
        Player const* healer;

        bool Sees(float x, float y, float z) const
        {
            sightRaysAll.fetch_add(1, std::memory_order_relaxed);
            return SeesFromPoint(bot, x, y, z, healer, true);
        }
        bool SeesPlace(SteeringRules::Point at) const { return Sees(at.x, at.y, target->GetPositionZ()); }
        bool SeesBot() const { return Sees(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()); }
    };
    FightPlaceRules::HealerLook const before = store.placeHealer;
    if (!FightPlaceRules::PlaceLosesHealer(f, *anchor, store.placeHealer, Asks{bot, target, healer}))
        return false;
    // One use for a place left alone, not one a step
    if (!before.loses || before.targetId != anchor->id)
        botAI->GetTactics().NoteTacticUse(TacticId::HealReach);
    return true;
}

// Outside a fight a chase or a follow that nobody has ordered since stays on the stack for as long as its target is on
// the map (an enemy that vanished, the carrier the bot went with): beside a named place (VP16b) it would count as
// another's move for good
void DropLeftMove(Player* bot, Store& store)
{
    MotionMaster* const motion = bot->GetMotionMaster();
    MovementGeneratorType const generator = motion->GetCurrentMovementGeneratorType();
    if ((generator != CHASE_MOTION_TYPE && generator != FOLLOW_MOTION_TYPE) || Carried(bot) || CannotOrder(bot) ||
        (store.stand && (store.stand->orders.fresh || store.stand->orders.runs)))
        return;
    NoteLayerStop(GET_PLAYERBOT_AI(bot), bot, store);
    motion->Clear();
    bot->StopMoving();
    ++store.stops;
}

// FP3: what moves the bot, by the door's record: Fight's path, another's move and since when, and whether other code
// moved or stopped the bot since the last look (BotMotionRules::TakeMoves)
void WatchMoves(PlayerbotAI* botAI, Store& store, std::uint32_t now)
{
    BotMotionRules::TakeMoves(store.moves, BotMotion::Read(botAI), now);
}

// AZ9: the step's areas, those on the ground and the harms around enemies that the bot's role keeps out of
void WeighHarms(Player* bot, Store& store, FightPlaceRules::Facts const& f, SteeringRules::Unit const* target,
                bool vetoed)
{
    using FightPlaceRules::AreaSource;
    store.factCount = 0;
    AreaSource stays = AreaSource::Ground;
    if (!vetoed && (store.areaCount || store.harms.count))
    {
        EnemyHarmRules::Stepper me;
        me.nowMs = f.nowMs;
        me.at = {f.x, f.y};
        me.speed = f.speed;
        me.health = f.health;
        me.role = f.role;
        me.targetId = f.targetId;
        me.reach = f.reach;
        me.targetSeen = target != nullptr;
        if (target)
            me.target = {target->x, target->y};
        EnemyHarmRules::Weighed const weighed =
            EnemyHarmRules::Weigh(me, store.harms, store.areas.data(), store.areaCount, store.harmMemory);
        store.factCount = EnemyHarmRules::Join(me.at, store.areas.data(), store.areaCount, weighed, store.facts.data());
        stays = weighed.stays;
    }
    DangerStayRow(bot, store, stays);
}

// The fight's step (CF13c, PHASES-D-E.md FP1): Fight's entries anew from the facts, under the source Fight. The near
// picture is read only when one of Fight's rows can be on (its own cast, a row an action switched on, a refused row's
// hold); otherwise the step costs a few reads. `filled`: the near picture was read here. Returns why there are no
// entries, or Entries
FightPlaceRules::Why KeepFight(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t now, bool& filled)
{
    std::uint8_t const fight = SourceValue(Source::Fight);
    if (botAI->GetState() != BOT_STATE_COMBAT || !bot->IsAlive())
    {
        DangerEndRow(bot, store, 2, now);
        ForgetFight(bot, store);
        store.cleared = !SteeringRules::Active(store.list);
        return FightPlaceRules::Why::Ended;
    }
    // FP2's latch: the rows an action switched on end with the selected target, their anchor and reach with them
    std::uint64_t const selected = bot->GetTarget().GetRawValue();
    FightPlaceRules::Latch latch = LatchOf(store);
    FightPlaceRules::Select(latch, selected);
    SetLatch(store, latch);
    WatchMoves(botAI, store, now);
    bool const foreign = store.moves.other;
    MovementGeneratorType const generator = static_cast<MovementGeneratorType>(store.moves.otherGenerator);
    bool const casting = CastingNow(bot);
    store.fightCastEnded = FightPlaceRules::CastEnded(store.fightSawCast, casting);
    store.fightSawCast = casting;
    if (casting)
    {
        store.fightCastWait = FightPlaceRules::CastWait{};
        store.fightCastMs = CastLength(bot);
    }
    bool const refused =
        store.fightRefused && getMSTimeDiff(store.fightRefusedMs, now) < FightPlaceRules::REFUSED_HOLD_MS;
    // FP6 (CF.116): whether the bot's health fell since the step before (sticky until the next search) and its own
    // ground aura, read each step; the areas near it searched at most once a second while it is harmed
    std::uint32_t const health = bot->GetHealth();
    store.areaHarmed = store.areaHarmed || health < store.areaHealth;
    store.areaHealth = health;
    bool const inAura = botAI->GetAiObjectContext()->GetValue<Aura*>("area debuff")->Get() != nullptr;
    std::uint32_t const sinceSearch =
        store.areaSearchMs ? getMSTimeDiff(store.areaSearchMs, now) : FightPlaceRules::NEVER_MS;
    if (FightAreaRules::SearchDue(sinceSearch, store.areaHarmed, inAura, store.areaCount > 0))
    {
        PerfMonitorScope const scope(Row(ROW_DANGER_SEARCH));
        std::array<FightAreaRules::Hit, FightAreaRules::HITS_MAX> hits{};
        std::size_t const found = FightAreas::FindAreas(botAI, bot, hits.data(), hits.size());
        store.areaCount =
            FightAreaRules::Merge(SteeringRules::Point{bot->GetPositionX(), bot->GetPositionY()}, hits.data(), found,
                                  sPlayerbotAIConfig.MaxAoeAvoidRadius, store.areas.data());
        store.areaSearchMs = std::max<std::uint32_t>(now, 1);
        store.areaHarmed = false;
    }
    // AZ9: the enemies that harm those around them, before any harm is done
    std::uint32_t const sinceHarms =
        store.harmSearchMs ? getMSTimeDiff(store.harmSearchMs, now) : FightPlaceRules::NEVER_MS;
    if (bool const due = EnemyHarmRules::SearchDue(sinceHarms); due || store.harms.count)
    {
        PerfMonitorScope const scope(Row(ROW_HARM_SEARCH));
        if (due)
        {
            EnemyHarms::Find(botAI, bot, store.harms);
            store.harmSearchMs = std::max<std::uint32_t>(now, 1);
        }
        EnemyHarms::Refresh(botAI, store.harms);
    }
    // CF.115: while areas or such enemies are near, the combat engine's multipliers are asked about "avoid aoe" at
    // every step; a veto leaves them out of this step's facts, nothing kept
    bool vetoed = false;
    std::size_t const dangers = store.areaCount + store.harms.count;
    if (dangers)
    {
        Multiplier* by = nullptr;
        vetoed = !FightAreas::DangerAllowed(botAI, &by);
        if (vetoed && !store.areaVetoed)
            DangerVetoRow(bot, store, by);
    }
    // awareness-8 BA5: the veto's end; id the areas and harms left (0: they went first)
    if (store.areaVetoed && !vetoed && EventLog::Wanted(EventLog::EventType::Steer))
        EventLog::Emit(bot, EventLog::EventType::Steer, "danger allowed", static_cast<std::uint32_t>(dangers), 0);
    store.areaVetoed = vetoed;
    if (!FightAreaRules::FightRuns(casting, refused, (store.fightAllow & FIGHT_LATCHED) != 0, vetoed ? 0 : dangers))
    {
        store.factCount = 0;
        DangerStayRow(bot, store, FightPlaceRules::AreaSource::Ground);
        store.fightWhyAnchor = 0;
        store.fightWalkFirst = false;
        store.fightPathYields = false;
        store.fightMemory.walk = FightPlaceRules::Walk{};
        SteeringRules::Clear(store.list, fight);
        FightLeft(bot, store);
        return FightPlaceRules::Why::Entries;
    }
    if (!filled)
    {
        FillNear(botAI, bot, store, ROW_NEAR);
        filled = true;
    }
    PerfMonitorScope const scope(Row(ROW_FIGHT));
    SteeringRules::Bot const me = BotOf(bot);
    FightPlaceRules::Facts f;
    f.nowMs = now;
    f.inFight = true;
    f.flees = Flees(botAI, store);
    f.stays = botAI->HasStrategy("stay", BOT_STATE_COMBAT);
    f.cannotOrder = CannotOrder(bot);
    f.x = me.x;
    f.y = me.y;
    f.z = me.z;
    f.speed = me.speed;
    f.health = static_cast<float>(bot->GetHealth());
    f.petYards = me.petYards;
    f.role = store.fightRole;
    f.targetId = FightAnchor(bot, store);
    f.units = store.units.data();
    f.unitCount = store.unitCount;
    f.fightsUs = store.fightsUs.data();
    SteeringRules::Unit const* anchor = FightPlaceRules::Find(f, f.targetId);
    bool const latched = (store.fightAllow & FIGHT_LATCHED) != 0;
    Swum const swum = SwumOf(bot);
    f.inSpace = InSpace(bot, swum, anchor ? anchor->z : f.z);
    f.reach = ReachNow(bot, store, anchor);
    f.reachMelee = latched && store.fightReach > 0.0f ? store.fightMelee
                                                      : store.fightRole == FightPlaceRules::Role::Melee ||
                                                            store.fightRole == FightPlaceRules::Role::Tank;
    // FP4's facts, asked only while a row that moves the bot is on: the anchor's height, its sight within FAR_YARDS,
    // and the floor of the straight line to the reach's edge
    if (anchor && latched)
    {
        float const dx = anchor->x - f.x;
        float const dy = anchor->y - f.y;
        float const yards = FightPlaceRules::YardsTo(f, *anchor);
        f.heightOutOfReach = !f.inSpace && std::fabs(bot->GetPositionZ() - anchor->z) > f.reach;
        if (yards <= FightPlaceRules::FAR_YARDS && !f.heightOutOfReach)
        {
            f.targetInSight = AnchorInSight(bot, store, *anchor, now);
            if (f.targetInSight && yards > f.reach)
            {
                G3D::Vector3 const from(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
                if (f.inSpace)
                {
                    // Under water the line to the reach's edge is open water or none
                    SteeringRules::Point3 const at{from.x, from.y, from.z};
                    SteeringRules::Point3 const apart = SteeringRules::Sub({anchor->x, anchor->y, anchor->z}, at);
                    float const length = SteeringRules::Length(apart);
                    SteeringRules::Point3 edge =
                        SteeringRules::Add(at, SteeringRules::Scale(apart, (length - f.reach) / length));
                    edge.z = std::min(edge.z, swum.ceiling);
                    f.straightHasNoFloor = WaterAt(swum, at, edge).reached <= 0.0f;
                }
                else
                {
                    SteeringRules::GroundAnswer const ground = GroundAt(bot, from, std::atan2(dy, dx), yards - f.reach);
                    f.straightHasNoFloor = !SteeringRules::Passes(ground, yards - f.reach);
                }
            }
        }
    }
    f.rowPath = RowPathRuns(store);
    WeighHarms(bot, store, f, anchor, vetoed);
    f.areas = store.facts.data();
    f.areaCount = FactAreas(store);
    if (f.areaCount && store.moves.path)
        f.wayCount = PathAhead(bot, f.way);
    f.casting = casting;
    f.sinceMoveRefusedMs = store.fightRefused ? getMSTimeDiff(store.fightRefusedMs, now) : FightPlaceRules::NEVER_MS;
    f.refusedServes = store.fightRefusedServes;
    f.allowDanger = (store.fightAllow & FightBit(FightRow::Danger)) != 0;
    f.allowReach = (store.fightAllow & FightBit(FightRow::Reach)) != 0;
    f.allowPlace = (store.fightAllow & FightBit(FightRow::Place)) != 0;
    f.allowBack = (store.fightAllow & FightBit(FightRow::Back)) != 0;
    // FightPlace's and FightBack's facts, read only while their row is on: today's conditions of set behind and tank
    // face; the enemy whose strike reach a ranged bot or a healer keeps out of
    if (f.allowPlace)
        f.placeWanted =
            PlaceWantedNow(bot, f.role, f.targetId, f.groupAngle) && !LosesHealer(botAI, bot, store, f, anchor, now);
    if (std::uint64_t const enemyId = f.allowBack ? BackNow(botAI, bot, store, now).enemy : 0)
        if (Unit* enemy = ObjectAccessor::GetUnit(*bot, ObjectGuid(enemyId)))
        {
            f.enemyId = enemyId;
            f.enemyReach = enemy->GetMeleeRange(bot);
            f.enemyCasts = EnemyCasts(enemy);
            f.enemyIsPlayers = enemy->IsControlledByPlayer();
            FillEnemyPace(f, enemy);
            FillSlowInFlight(f, bot, enemy, store);
            if (store.fightCastMs)
                f.nextCastSeconds = static_cast<float>(store.fightCastMs) / 1000.0f;
            f.globalSeconds = GlobalLeft(bot);
            AwarenessRules::FightAnswer const* const judged = Awareness::FightJudgement(botAI);
            f.hardFight = FightPlaceRules::HardFight(judged && judged->scope == AwarenessRules::FightScope::Judged,
                                                     judged ? judged->stayEnd : 1.0f, store.fightBack.playerCanHurt);
        }
    f.needsDistance = f.allowBack && store.fightTooClose &&
                      getMSTimeDiff(store.fightTooCloseMs, now) <= FightPlaceRules::TOO_CLOSE_MS;
    // VP17: behind cover, and round an obstacle, no other move and no stop has the bot; Stand's own entry was cleared
    // before this step
    bool const behind = store.stand && FightStandRules::HoldsBot(store.stand->state.stance);
    f.standHolds = store.stand && store.stand->holds;
    f.standYields = f.standHolds && store.stand->state.stance == FightStandRules::Stance::StepOut;
    f.otherSource = !OnlyFightSources(store.list) || behind;
    f.foreignMoves = foreign;
    f.foreignEnds = generator != CHASE_MOTION_TYPE && generator != FOLLOW_MOTION_TYPE;
    f.foreignMs = foreign ? getMSTimeDiff(store.moves.otherSinceMs, now) : 0;
    f.sinceForeignStopMs = SincePause(store, now);

    std::array<Entry, SteeringRules::LIST_MAX> entries{};
    FightPlaceRules::Result const result =
        FightPlaceRules::Entries(f, store.fightMemory, entries.data(), entries.size());
    PlaceRestRow(bot, store.fightMemory, result.memory);
    KiteRows(bot, store, f, result.memory.back, now);
    store.fightMemory = result.memory;
    store.fightPathYields = result.pathYields;
    if (result.pathYields && store.moves.path)
        BreakPath(botAI, bot, store, result.memory.edge.waits);
    // CF.122: the cast gate reads the step's walk first; the bound's end writes its row
    store.fightWalkFirst = result.walkFirst;
    if (result.walkGaveUp && EventLog::Wanted(EventLog::EventType::Steer))
        EventLog::Emit(bot, EventLog::EventType::Steer, "walk first gave up", 0, 0);
    // CF.114: other code's point move ended the place row; only its action's grant switches it on again
    if (result.placeYields)
    {
        store.fightAllow = static_cast<std::uint8_t>(store.fightAllow & ~FightBit(FightRow::Place));
        PlaceYieldRow(bot, store.moves.otherGenerator, f.foreignMs);
    }
    ++store.fightSteps;
    store.fightWhy = result.why;
    // While a row's path runs the approach is not the reach action's, and the rows are judged anew after it
    store.fightWhyAnchor = f.allowReach && !f.rowPath ? f.targetId : 0;
    store.fightStepped = f.rowPath ? 0 : store.fightAllow;
    store.fightHeld = HeldRows(entries.data(), result.count);
    DangerWaitRow(bot, store, result.dangerRows > 0 && f.targetId && !result.inReach, now);
    if (HasFightRow(entries.data(), result.count))
    {
        SteeringRules::Replace(store.list, fight, entries.data(), result.count, now, RENEW_LAPSE_MS);
        return result.why;
    }
    SteeringRules::Clear(store.list, fight);
    DangerCutRow(botAI, bot, store, result.why, now);
    FightLeft(bot, store);
    // AX5: an action's row is on and the step holds nothing for it; the action was told "granted", so the row says why
    if ((store.fightAllow & FIGHT_LATCHED) && store.fightToldWhy != result.why &&
        EventLog::Wanted(EventLog::EventType::Steer))
    {
        store.fightToldWhy = result.why;
        EventLog::Emit(bot, EventLog::EventType::Steer, FightPlaceRules::WhyRowSource(result.why), store.fightAllow, 0);
    }
    return result.why;
}

// The exit budget of the bot's role (positioning INTERFACE.md §1.13): 0 is no stance near cover
float NearBudget(PlayerbotAI const* botAI, FightPlaceRules::Role role)
{
    return FightStandRules::BudgetOf(role, StandKeys(botAI));
}

// The ground a stand and its way keep out of (positioning INTERFACE.md §1.4, *Shut ground*): the harmful areas, the
// default keep-outs, and round the enemy FightBack names what the bot can keep (EnemyShut)
void EnemyShut(Player* bot, Store const& store, float speed, Unit const* enemy,
               std::vector<FightCoverRules::Circle>& shut)
{
    FightPlaceRules::Facts pace;
    pace.speed = speed;
    pace.enemyReach = enemy->GetMeleeRange(bot);
    FillEnemyPace(pace, enemy);
    FillSlowInFlight(pace, bot, enemy, store);
    if (store.fightCastMs)
        pace.nextCastSeconds = static_cast<float>(store.fightCastMs) / 1000.0f;
    if (auto const ground = FightCoverRules::EnemyGround(pace, PointOf(enemy), AfterBot(bot, enemy)))
        shut.push_back(*ground);
}

std::vector<FightCoverRules::Circle> StandShut(PlayerbotAI* botAI, Player* bot, Store& store,
                                               SteeringRules::Bot const& me, std::uint32_t now)
{
    std::vector<FightCoverRules::Circle> shut;
    for (std::size_t i = 0; i < FactAreas(store); ++i)
        shut.push_back(
            {{store.facts[i].x, store.facts[i].y}, store.facts[i].radius + FightPlaceRules::DANGER_MARGIN_YARDS});
    for (std::size_t i = 0; i < store.unitCount; ++i)
    {
        FightCoverRules::Circle circle;
        if (SteeringRules::KeepOutOf(store.units[i], me.petYards, circle.at, circle.radius))
            shut.push_back(circle);
    }
    std::uint64_t const id = BackNow(botAI, bot, store, now).enemy;
    if (Unit const* const enemy = id ? ObjectAccessor::GetUnit(*bot, ObjectGuid(id)) : nullptr)
        EnemyShut(bot, store, me.speed, enemy, shut);
    return shut;
}

// An enemy player the bot may read: alive, here and perceived
bool ReadsFoe(Player const* bot, Player const* foe)
{
    return foe && foe->IsInWorld() && foe->IsAlive() && foe->GetMap() == bot->GetMap() && !bot->IsFriendlyTo(foe) &&
           !IsHiddenEnemyPlayer(bot, foe);
}

// What a long walk keeps out of besides `shut`: the ground of every enemy player of the fight, not only of the one
// FightBack names, for the bot meets them on the way or at its end
std::vector<FightCoverRules::Circle> FoesShut(Player* bot, Store const& store, float speed)
{
    std::vector<FightCoverRules::Circle> foes;
    for (auto const& [guid, ref] : bot->GetCombatManager().GetPvPCombatRefs())
    {
        Unit const* const other = ref ? ref->GetOther(bot) : nullptr;
        if (Player const* const foe = other ? other->ToPlayer() : nullptr; ReadsFoe(bot, foe))
            EnemyShut(bot, store, speed, foe, foes);
    }
    return foes;
}

// The cast or channel of an enemy player as its bar shows it, if it goes at one unit it harms: false for a heal, a
// summons or an area on the ground, which the bar's name tells a player too
bool BarOf(Player const* foe, FightStandRules::Cast& cast)
{
    Spell* spell = foe->GetCurrentSpell(CURRENT_GENERIC_SPELL);
    cast.channel = !spell || spell->getState() != SPELL_STATE_PREPARING || spell->GetCastTime() <= 0;
    if (cast.channel)
        spell = foe->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
    if (!spell || (cast.channel && spell->getState() != SPELL_STATE_CASTING))
        return false;
    SpellInfo const* const info = spell->GetSpellInfo();
    if (info->IsPositive() || !(info->GetExplicitTargetMask() & TARGET_FLAG_UNIT_MASK))
        return false;
    cast.caster = foe->GetGUID().GetRawValue();
    cast.spell = info->Id;
    std::int32_t const total = cast.channel ? info->GetDuration() : spell->GetCastTime();
    cast.totalMs = static_cast<std::uint32_t>(std::max(0, total));
    cast.leftMs = std::min(cast.totalMs, static_cast<std::uint32_t>(std::max(0, spell->GetCastTimeRemaining())));
    CcKind kind = CcKind::Snare;
    std::uint32_t const auras =
        GetDiminishingReturnsGroupForSpell(info, false) == DIMINISHING_CYCLONE ? CC_AURA_CYCLONE : 0;
    cast.control = CcKindOfAura(info->GetAllEffectsMechanicMask(), auras, kind) && kind != CcKind::Snare;
    // Spell::CheckCast asks no sight of the target for either
    cast.needsSight = !info->HasAttribute(SPELL_ATTR2_IGNORE_LINE_OF_SIGHT) &&
                      !info->HasAttribute(SPELL_ATTR5_ALWAYS_AOE_LINE_OF_SIGHT);
    return true;
}

// How long this bot takes from seeing a bar to answering it: the reaction every interrupt counts with (skill VS8
// retired the notice delay beside it)
std::uint32_t NoticeMs(PlayerbotAI* botAI)
{
    BotSkill const& skill = botAI->GetBotSkill();
    if (skill.Full())
        return 0;
    ReactionParams const& reaction = REACTION_PARAMS;
    return ExpectedReactionMs(skill.GetReactionState(), skill.GetReactionTypes(), ReactionEase::Common,
                              reaction.PingMs + reaction.DisplayMs, reaction.MinMs);
}

// The bars of the step (positioning INTERFACE.md §1.5): of the enemy players in the bot's fight, and of those in the
// near picture that have it selected, for a fight's first cast at the bot comes before the engine calls it one.
// Returns the rays
std::size_t ReadCasts(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t now, FightStandRules::Facts& f)
{
    StandStore& stand = *store.stand;
    std::array<FightStandRules::Bar, FightStandRules::BARS_MAX> bars{};
    std::size_t count = 0;
    auto const offer = [&](Player const* foe)
    {
        FightStandRules::Bar bar;
        if (count == bars.size() || !ReadsFoe(bot, foe) || !BarOf(foe, bar.cast) ||
            std::any_of(bars.begin(), bars.begin() + count,
                        [&bar](FightStandRules::Bar const& one) { return one.cast.caster == bar.cast.caster; }))
            return;
        bar.atBot = AfterBot(bot, foe);
        bars[count++] = bar;
    };
    for (auto const& [guid, ref] : bot->GetCombatManager().GetPvPCombatRefs())
        if (Unit const* const other = ref ? ref->GetOther(bot) : nullptr)
            offer(other->ToPlayer());
    for (std::size_t u = 0; u < store.unitCount; ++u)
        if (ObjectGuid const guid(store.units[u].id);
            guid.IsPlayer() && store.units[u].side == SteeringRules::Side::Enemy)
            offer(ObjectAccessor::GetPlayer(*bot, guid));
    std::size_t const rays =
        FightStandRules::Read(stand.watches, stand.state, {bars.data(), count}, NoticeMs(botAI), now,
                              [bot](std::uint64_t id)
                              {
                                  Unit const* const caster = ObjectAccessor::GetUnit(*bot, ObjectGuid(id));
                                  return caster && SeesFromPoint(bot, bot->GetPositionX(), bot->GetPositionY(),
                                                                 bot->GetPositionZ(), caster, true);
                              });
    f.cast = FightStandRules::CastNow(stand.watches, stand.state, now);
    f.castEnded = stand.state.stance == FightStandRules::Stance::Behind && FightStandRules::HiddenOver(stand.state);
    return rays;
}

// The enemy players in the bot's fight that it perceives
std::size_t FoesNow(Player* bot, std::array<FightStandRules::Foe, FightStandRules::FOES_MAX>& foes)
{
    std::size_t count = 0;
    for (auto const& [guid, ref] : bot->GetCombatManager().GetPvPCombatRefs())
    {
        Unit const* const other = ref ? ref->GetOther(bot) : nullptr;
        Player const* const foe = other ? other->ToPlayer() : nullptr;
        if (count == foes.size() || !ReadsFoe(bot, foe))
            continue;
        foes[count++] = {
            foe->GetGUID().GetRawValue(), foe->GetExactDist2d(bot), StyleOf(foe), AfterBot(bot, foe), PointOf(foe),
            foe->GetMeleeRange(bot)};
    }
    return count;
}

// The schools a spec does its damage with (positioning INTERFACE.md §1.21): with all of them locked it has none worth
// standing for. 0: no interrupt locks it
std::uint8_t DamageSchools(Player* bot)
{
    std::uint8_t const tab = AiFactory::GetPlayerSpecTab(bot);
    switch (bot->getClass())
    {
        case CLASS_MAGE:
            return tab == MAGE_TAB_ARCANE ? SPELL_SCHOOL_MASK_ARCANE
                   : tab == MAGE_TAB_FIRE ? SPELL_SCHOOL_MASK_FIRE
                                          : SPELL_SCHOOL_MASK_FROST;
        case CLASS_WARLOCK:
            return tab == WARLOCK_TAB_DESTRUCTION ? SPELL_SCHOOL_MASK_FIRE : SPELL_SCHOOL_MASK_SHADOW;
        case CLASS_PRIEST:
            return SPELL_SCHOOL_MASK_SHADOW;
        case CLASS_SHAMAN:
            return SPELL_SCHOOL_MASK_NATURE;
        case CLASS_DRUID:
            return SPELL_SCHOOL_MASK_NATURE | SPELL_SCHOOL_MASK_ARCANE;
        default:
            return 0;
    }
}

constexpr std::uint32_t IDLE_LONG_MS = 10000;  // an aura without an end counts as this long

std::uint32_t LeftOf(std::int32_t durationMs)
{
    return durationMs < 0 ? IDLE_LONG_MS : static_cast<std::uint32_t>(durationMs);
}

// How long the bot's damage is locked or silenced, by its own auras and the clock of its own interrupted cast. A
// hunter's shots are neither
std::uint32_t OwnLockedMs(Player* bot)
{
    if (bot->getClass() == CLASS_HUNTER)
        return 0;
    std::uint32_t left = 0;
    for (AuraType const type : {SPELL_AURA_MOD_SILENCE, SPELL_AURA_MOD_PACIFY_SILENCE})
        for (AuraEffect const* const effect : bot->GetAuraEffectsByType(type))
            left = std::max(left, LeftOf(effect->GetBase()->GetDuration()));
    if (bot->GetSpellHistory()->IsSchoolLocked(SPELL_SCHOOL_MASK_MAGIC))
        left = std::max(left, EnemyPicture::OwnLockMs(bot, DamageSchools(bot)));
    return left;
}

// How long an enemy the bot perceives cannot be hit, by the auras it shows: immune to the bot's kind of damage, or in a
// control that damage breaks and that the bot's own target choice refuses. 0: it can be hit
std::uint32_t FoeBarredMs(PlayerbotAI* botAI, Player const* bot, Player* foe)
{
    std::uint32_t left = 0;
    std::uint32_t const schools = bot->getClass() == CLASS_HUNTER ? SPELL_SCHOOL_MASK_NORMAL : SPELL_SCHOOL_MASK_MAGIC;
    for (AuraType const type : {SPELL_AURA_SCHOOL_IMMUNITY, SPELL_AURA_DAMAGE_IMMUNITY})
        for (AuraEffect const* const effect : foe->GetAuraEffectsByType(type))
            if ((static_cast<std::uint32_t>(effect->GetMiscValue()) & schools) == schools &&
                !effect->GetBase()->IsPassive())
                left = std::max(left, LeftOf(effect->GetBase()->GetDuration()));
    if (CombatTarget::BreakableAura(foe))
        if (CombatTarget::ControlOn const on = CombatTarget::ReadControl(foe);
            on.present && LeftOf(on.leftMs) > left && CombatTarget::RefusedForControl(botAI, foe))
            left = LeftOf(on.leftMs);
    return left;
}

// Whether the AI's own scan holds an enemy player that can be hit: one the bot perceives and nobody has fought with it
// yet is in no combat reference. The scan runs at most once a second, for all its readers
bool AnotherToHit(PlayerbotAI* botAI, Player* bot)
{
    GuidVector const attackers = botAI->GetAiObjectContext()->GetValue<GuidVector>("attackers")->Get();
    return std::any_of(attackers.begin(), attackers.end(),
                       [botAI, bot](ObjectGuid const guid)
                       {
                           Player* const foe = guid.IsPlayer() ? ObjectAccessor::GetPlayer(*bot, guid) : nullptr;
                           return ReadsFoe(bot, foe) && !FoeBarredMs(botAI, bot, foe);
                       });
}

// Why a ranged bot can do no damage now, but for a cast at it, which only the step's bars tell. The scan of the
// enemies ends at the first that can be hit: in most steps the first of all
FightStandRules::Idle IdleNow(PlayerbotAI* botAI, Player* bot)
{
    FightStandRules::Idle idle;
    idle.lockedMs = OwnLockedMs(bot);
    std::array<std::uint32_t, FightStandRules::FOES_MAX> barred{};
    std::size_t count = 0;
    for (auto const& [guid, ref] : bot->GetCombatManager().GetPvPCombatRefs())
    {
        Unit* const other = ref ? ref->GetOther(bot) : nullptr;
        Player* const foe = other ? other->ToPlayer() : nullptr;
        if (!ReadsFoe(bot, foe))
            continue;
        if (count == barred.size())
            return idle;
        barred[count] = FoeBarredMs(botAI, bot, foe);
        if (!barred[count++])
            return idle;
    }
    if (count && !AnotherToHit(botAI, bot))
        idle.barredMs = FightStandRules::BarredMs({barred.data(), count});
    return idle;
}

// Whom a ranged damage dealer watches (positioning INTERFACE.md §1.6): the fight's target, or the AI's own while the
// selection is a friend's. Only an enemy the bot perceives; nullptr: none
Unit const* StandTarget(PlayerbotAI* botAI, Player* bot, Store const& store)
{
    Unit const* const current = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
    for (Unit const* const unit : {ObjectAccessor::GetUnit(*bot, ObjectGuid(FightAnchor(bot, store))),
                                   current ? ObjectAccessor::GetUnit(*bot, current->GetGUID()) : nullptr})
        if (unit && unit != bot && unit->IsAlive() && !bot->IsFriendlyTo(unit) && !IsHiddenEnemyPlayer(bot, unit))
            return unit;
    return nullptr;
}

// Under this many yards from the target a hunter's shots are refused, by the cast check's own rule (Spell::CheckRange);
// 0 for everyone else
float LeastRange(Player const* bot, Unit const* target)
{
    constexpr std::uint32_t SPELL_AUTO_SHOT = 75;
    SpellInfo const* const shot = bot->getClass() == CLASS_HUNTER ? sSpellMgr->GetSpellInfo(SPELL_AUTO_SHOT) : nullptr;
    return shot ? bot->GetSpellMinRangeForTarget(target, shot) + bot->GetMeleeRange(target) : 0.0f;
}

// Whether the bot sees its anchor from where it stands: Fight's answer where Fight asks about it, else one of its own
// at the same pace
bool StandSees(Player* bot, Store& store, Unit const* anchor, std::uint32_t now, std::size_t& rays)
{
    StandStore& stand = *store.stand;
    std::uint64_t const id = anchor->GetGUID().GetRawValue();
    if (store.fightSightId == id && getMSTimeDiff(store.fightSightMs, now) < SteeringRules::SIGHT_RECHECK_MS)
        return store.fightSight;
    if (stand.sightId != id || getMSTimeDiff(stand.sightMs, now) >= SteeringRules::SIGHT_RECHECK_MS)
    {
        ++rays;
        stand.sightId = id;
        stand.sightMs = now;
        stand.sight = SeesFromPoint(bot, bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), anchor,
                                    ActsByCast(bot, anchor));
    }
    return stand.sight;
}

// A step back from an enemy is under way, or its row is broken
bool StepsBack(Store const& store, SteeringRules::Point at)
{
    if (store.fightMemory.back.yards > 0.0f)
        return true;
    for (std::size_t e = 0; e < store.list.count; ++e)
    {
        Entry const& entry = store.list.entries[e];
        if (entry.rank != RankValue(Rank::FightBack) || entry.kind != SteeringRules::Kind::FartherThan)
            continue;
        for (std::size_t u = 0; u < store.unitCount; ++u)
            if (store.units[u].id == entry.unitId &&
                FightStandRules::Yards(at, {store.units[u].x, store.units[u].y}) + SteeringRules::KEPT_YARDS <
                    entry.range)
                return true;
    }
    return false;
}

// The held place of a hide: shut in every step, seen by a ray each CHECK_MS; and whether the bot was in sight when the
// cast ended. The first step that finds it bad has the caster swept anew. Returns the rays
std::size_t HidePlace(Player* bot, StandStore& stand, std::span<FightCoverRules::Circle const> shut, std::uint32_t now,
                      FightStandRules::Facts& f, FightCover::Wants& wants)
{
    Unit const* const unit = ObjectAccessor::GetUnit(*bot, ObjectGuid(stand.state.hidesFrom));
    Unit const* const caster = unit && !IsHiddenEnemyPlayer(bot, unit) ? unit : nullptr;
    if (f.castEnded)
    {
        // One that died or vanished landed nothing
        f.sawBot = caster && caster->IsAlive() &&
                   SeesFromPoint(bot, bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), caster, true);
        return caster && caster->IsAlive() ? 1 : 0;
    }
    std::size_t rays = 0;
    FightCoverRules::Place const& held = stand.state.place;
    f.heldShut = stand.noWay || FightCoverRules::Shut(held.at, shut);
    if (caster && getMSTimeDiff(stand.lookedMs, now) >= FightCoverRules::CHECK_MS)
    {
        ++rays;
        stand.lookedMs = now;
        stand.placeSeen = SeesFromPoint(bot, held.at.x, held.at.y, held.z, caster, true);
    }
    f.placeSeen = stand.placeSeen;
    bool const bad = f.heldShut || f.placeSeen || (stand.state.wasCarried && !f.carried);
    wants.casterAgain = bad && !stand.placeBad;
    wants.exitHeld = !bad;
    stand.placeBad = bad;
    return rays;
}

FightCoverRules::Cell CellAt(WorldObject const* object)
{
    return {object->GetPositionX(), object->GetPositionY(), object->GetPositionZ()};
}

// Whether the bot sees the named place from where it stands, asked at the pace of an anchor's sight
bool SpotSeen(Player* bot, StandStore& stand, NamedPlaceRules::Named const& named, std::uint32_t now, std::size_t& rays)
{
    if (!stand.sightMs || stand.sightId || getMSTimeDiff(stand.sightMs, now) >= SteeringRules::SIGHT_RECHECK_MS)
    {
        ++rays;
        stand.sightId = 0;
        stand.sightMs = FightStandRules::Stamp(now);
        stand.sight = FightCover::SeesPlace(bot, CellAt(bot), named.spot);
    }
    return stand.sight;
}

// Whether a point another stance leads to keeps the named place in reach and in sight; the answer is kept while the
// point stays
bool KeepsSpot(Player* bot, StandStore::Kept& kept, NamedPlaceRules::Named const& named,
               FightCoverRules::Place const& to, std::size_t& rays)
{
    FightCoverRules::Cell const at{to.at.x, to.at.y, to.z};
    if (NamedPlaceRules::Yards(at, named.spot) > named.radius)
        return false;
    if (!kept.known || FightCoverRules::Apart(kept.at, at) > FightStandRules::SAME_PLACE_YARDS)
    {
        ++rays;
        kept = {at, true, FightCover::SeesPlace(bot, at, named.spot)};
    }
    return kept.yes;
}

// The facts of the places: the held one looked at each CHECK_MS, the search with the rays that leaves; `rays` of the
// step are asked already. `healer`: the own one if its sight counts, else nullptr. `threats`: the enemies it keeps off.
// `named`: the place an owner named, which is the anchor then, and its approach stands for the healer; else nullptr
void StandPlaces(Player* bot, Store& store, std::span<FightCoverRules::Circle const> shut, FightStandRules::Range range,
                 Player const* healer, std::span<FightCoverRules::Threat const> threats,
                 NamedPlaceRules::Named const* named, std::uint32_t now, std::size_t rays, FightStandRules::Facts& f)
{
    StandStore& stand = *store.stand;
    Unit const* const anchor = f.anchorId ? ObjectAccessor::GetUnit(*bot, ObjectGuid(f.anchorId)) : nullptr;
    bool const seen =
        named ? SpotSeen(bot, stand, *named, now, rays) : anchor && StandSees(bot, store, anchor, now, rays);
    stand.anchorSeen = seen;
    FightCoverRules::Wish wish;
    f.keepsOff = !threats.empty();
    FightStandRules::Bound(range, wish,
                           named        ? FightStandRules::NAMED_SPARE_YARDS
                           : f.keepsOff ? FightStandRules::OFF_SPARE_YARDS
                                        : FightStandRules::REACH_SPARE_YARDS);
    wish.threats = threats;
    wish.budget = f.budget;
    bool const cover = FightStandRules::AsksCover(f.budget);
    bool const watches = named && named->hasWatch;
    if (watches)
    {
        wish.hasHealer = true;
        wish.healer = FightCoverRules::Flat(named->watch);
        wish.healerMost = FightCoverRules::NO_WAY;
        wish.healerCost = FightStandRules::WATCH_COST_YARDS;
    }
    else if (healer)
    {
        wish.hasHealer = true;
        wish.healer = PointOf(healer);
        wish.healerMost = sPlayerbotAIConfig.HealDistance - FightStandRules::REACH_SPARE_YARDS;
        wish.healerCost = f.idle ? FightStandRules::IDLE_HEALER_COST_YARDS : FightStandRules::HEALER_COST_YARDS;
    }
    if (named)
        wish.anchor = FightCoverRules::Flat(named->spot);
    else if (anchor)
        wish.anchor = PointOf(anchor);
    f.hereServes = seen && FightCoverRules::InReach(f.at, wish);
    wish.walk = FightStandRules::WalkNow(f.walk, f.lowestPct, stand.state.farRestMs != 0);
    if (f.idle)
        wish.walk = std::min(wish.walk, f.idleWalk);
    wish.longest = f.walk;
    wish.sideCost = FightStandRules::SideCostOf(f.role, StandKeys(GET_PLAYERBOT_AI(bot)));
    bool const farWay = FightStandRules::OnFarWay(stand.state, f.walk);
    std::vector<FightCoverRules::Circle> beside;
    if (FightCoverRules::Far(f.walk))
    {
        beside = FoesShut(bot, store, f.speed);
        f.heldEnemy = farWay && FightCoverRules::Shut(stand.state.place.at, beside);
        beside.insert(beside.end(), shut.begin(), shut.end());
    }
    FightStandRules::Left const left = FightStandRules::LastLeft(stand.state, now);
    wish.hasLeft = left.atMs != 0;
    wish.left = left.at;

    if (stand.state.stance == FightStandRules::Stance::Near)
    {
        FightCoverRules::Place const& held = stand.state.place;
        // From a named place the bot may be far, and the way back is asked for again
        f.heldShut = (stand.noWay && !named) || FightCoverRules::Shut(held.at, shut);
        // A solve that waits needs a whole step's rays: the look comes one step later. One over several steps goes
        // first only once
        bool const solves = stand.cover && stand.cover->bestDue && stand.cover->main.live &&
                            stand.cover->main.sweep.done && !stand.cover->solve.steps;
        if ((anchor || named) && stand.cover && !solves &&
            getMSTimeDiff(stand.lookedMs, now) >= FightCoverRules::CHECK_MS)
        {
            stand.lookedMs = now;
            // On the place Fight's own answer counts, else the two would disagree
            bool sees = seen;
            float const yards = FightStandRules::Yards(f.at, held.at);
            if (yards > FightStandRules::NEAR_RADIUS)
            {
                ++rays;
                sees = named ? FightCover::SeesPlace(bot, {held.at.x, held.at.y, held.z}, named->spot)
                             : SeesFromPoint(bot, held.at.x, held.at.y, held.z, anchor, ActsByCast(bot, anchor));
            }
            f.heldFails = !sees || FightStandRules::OutOfRange(FightStandRules::Yards(held.at, wish.anchor), range);
            FightCoverRules::Sweep const& sweep = stand.cover->main.sweep;
            bool const swept = stand.cover->main.live && sweep.halved && sweep.enemy == f.mainEnemy;
            // Its worth is known only with a sweep: without one no other place is better, unless distances alone count
            bool const known = swept || (f.keepsOff && !(cover && f.mainEnemy));
            f.heldAsked = f.heldFails || known;
            if (known)
            {
                bool healerSees = true;
                if (watches && !f.heldFails)
                {
                    ++rays;
                    healerSees = FightCover::SeesSpot(bot, {held.at.x, held.at.y, held.z}, named->watch);
                }
                if (healer && !f.heldFails && FightCoverRules::HealerReaches(held.at, wish))
                {
                    ++rays;
                    healerSees = SeesFromPoint(bot, held.at.x, held.at.y, held.z, healer, true);
                }
                // An idle bot's place is none without its healer
                f.heldFails = f.heldFails || (f.idle && !(healerSees && FightCoverRules::HealerReaches(held.at, wish)));
                FightCoverRules::Cell const at{held.at.x, held.at.y, held.z};
                std::size_t const unseen =
                    wish.sideCost > 0.0f && !f.heldFails ? FightCover::Unseen(bot, at, anchor, rays) : 0;
                f.held = FightCoverRules::Judge(stand.cover->floor, f.heldFails || !swept ? nullptr : &sweep, at,
                                                healerSees, wish, shut, unseen);
            }
            f.held.cost += FightCoverRules::WALK_WEIGHT * yards;
            // On a long way the sweep grows old: the exit the place was chosen for is looked at itself
            Unit const* const enemy = farWay && stand.exitKnown && !f.heldFails && f.mainEnemy
                                          ? ObjectAccessor::GetUnit(*bot, ObjectGuid(f.mainEnemy))
                                          : nullptr;
            if (enemy && !IsHiddenEnemyPlayer(bot, enemy))
            {
                ++rays;
                f.exitAsked = true;
                f.exitBare = SeesFromPoint(bot, stand.exit.x, stand.exit.y, stand.exit.z, enemy, true);
            }
        }
    }

    FightCover::Wants wants;
    if (stand.state.stance == FightStandRules::Stance::Behind)
        rays += HidePlace(bot, stand, shut, now, f, wants);
    if (f.cast.caster && FightStandRules::WorthHiding(f.cast))
        wants.caster = f.cast.caster;
    // A bot that only hides looks for no place near cover, but keeps its main enemy swept too: a sweep takes a second,
    // too long to begin with a cast of 1.5 s
    // ... and one that only keeps off its enemies needs no sweep: distances and its anchor's sight say it all
    wants.mainEnemy = cover || f.mayHide ? f.mainEnemy : 0;
    // ... nor does a named place. From afar the bot goes to the place itself first
    wants.stand = named ? FightStandRules::Yards(f.at, wish.anchor) <= range.reach + FightStandRules::NAMED_WALK_YARDS
                        : anchor && ((cover && f.mainEnemy) || f.keepsOff);
    if (named)
        wants.spotZ = named->spot.z;
    wants.watches = watches;
    if (watches)
        wants.watch = named->watch;
    wants.anchor = f.anchorId;
    wants.healer = healer ? healer->GetGUID().GetRawValue() : 0;
    wants.standAgain = stand.again;
    wants.walk = f.walk;
    wants.underway = farWay && stand.state.pulled;
    wants.beside = beside;
    if ((wants.mainEnemy || wants.caster || wants.stand) && !stand.cover)
        stand.cover = std::make_unique<FightCover::Store>();
    // Without an enemy to leave it only drops its old answers
    if (stand.cover)
    {
        rays += FightCover::Step(bot, *stand.cover, wants, wish, shut, seen,
                                 FightCoverRules::RAYS_STEP - std::min(rays, FightCoverRules::RAYS_STEP), now);
        f.searched = wants.stand && stand.cover->searched;
        f.here = stand.cover->here;
        f.best = stand.cover->best;
        // `hereServes` is of where the bot stands now, so what it would stay at is that place, not the one last judged
        if (named)
        {
            f.here.place.at = f.at;
            f.here.place.z = bot->GetPositionZ();
        }
        if (f.keepsOff)
        {
            FightCoverRules::KeepOffAnew(f.here, threats);
            FightCoverRules::KeepOffAnew(f.best, threats);
        }
        // The ground may have been shut since the search
        f.here.place.found = f.here.place.found && !FightCoverRules::Shut(f.here.place.at, shut);
        f.best.place.found = f.best.place.found && !FightCoverRules::Shut(f.best.place.at, shut);
        f.exitKnown = wants.caster && stand.cover->exitKnown && stand.cover->exitFrom == wants.caster;
        if (f.exitKnown)
            f.exit = stand.cover->exit;
        f.exit.found = f.exit.found && !FightCoverRules::Shut(f.exit.at, shut);
        f.exitKeeps = !named || !f.exit.found || KeepsSpot(bot, stand.exitKept, *named, f.exit, rays);
    }
    ++store.standAsked;
    store.standRays += static_cast<std::uint32_t>(rays);
    store.standRaysMost = std::max(store.standRaysMost, static_cast<std::uint32_t>(rays));
    if (rays)
        sightRaysAll.fetch_add(rays, std::memory_order_relaxed);
}

// The facts of the melee limit (positioning INTERFACE.md §1.10): what the bot sees of its target, and the place its
// healer last saw it at. The bot perceives the target (StandTarget), so it knows how far off it is behind a wall too
void ChaseFacts(PlayerbotAI* botAI, Player* bot, Store& store, std::span<FightCoverRules::Circle const> shut,
                std::uint32_t now, FightStandRules::Facts& f)
{
    struct Asks
    {
        Player* bot;
        StandStore& stand;
        Player const* healer;
        std::span<FightCoverRules::Circle const> shut;
        std::uint32_t now;

        bool Serves(FightCoverRules::Cell at) const
        {
            return FightCoverRules::Apart(FightCoverRules::Flat(at), PointOf(healer)) <=
                       sPlayerbotAIConfig.HealDistance &&
                   SeesFromPoint(bot, at.x, at.y, at.z, healer, true);
        }
        FightCoverRules::Place Way(FightCoverRules::Cell at) const
        {
            if (!stand.cover)
                stand.cover = std::make_unique<FightCover::Store>();
            return FightCover::WayTo(bot, *stand.cover, at, shut, now);
        }
    };
    StandStore& stand = *store.stand;
    std::size_t rays = 0;
    FightStandRules::Chased chased;
    if (Unit const* const target = StandTarget(botAI, bot, store))
    {
        chased.id = target->GetGUID().GetRawValue();
        chased.player = target->IsPlayer();
        chased.ordered =
            botAI->GetAiObjectContext()->GetValue<ObjectGuid>("ordered target")->Get() == target->GetGUID();
        chased.inSight = StandSees(bot, store, target, now, rays);
        chased.yards = target->GetExactDist2d(bot);
        chased.at = PointOf(target);
    }
    Player const* const healer = OwnHealerNow(bot, store, now);
    f.watched = healer ? FightStandRules::Watched::Healer : FightStandRules::Watched::None;
    f.anchorId = healer ? healer->GetGUID().GetRawValue() : 0;
    if (FightStandRules::Circling(stand.state))
        f.heldShut = stand.noWay || FightCoverRules::Shut(stand.state.place.at, shut);
    FightCoverRules::Cell const at{bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    rays += FightStandRules::Track(stand.chase, stand.state, chased, f.anchorId, at, f,
                                   Asks{bot, stand, healer, shut, now});
    ++store.standAsked;
    store.standRays += static_cast<std::uint32_t>(rays);
    store.standRaysMost = std::max(store.standRaysMost, static_cast<std::uint32_t>(rays));
    if (rays)
        sightRaysAll.fetch_add(rays, std::memory_order_relaxed);
}

// How long the bot has to stand for a cast or a channel
std::uint32_t CastLength(Player* bot, SpellInfo const* info)
{
    return static_cast<std::uint32_t>(
        std::max<std::int32_t>(0, info->IsChanneled() ? info->GetDuration() : info->CalcCastTime(bot)));
}

constexpr float RING_HEIGHT_YARDS = 3.0f;  // an obstacle whose edge lies higher or lower is another floor's

// The obstacles of the bot's map; false: none, or they are still searched
bool RingsNow(Player* bot, StandStore& stand)
{
    if (stand.ringsMap != bot->GetMapId())
    {
        stand.rings = nullptr;
        stand.ringsMap = bot->GetMapId();
    }
    if (!stand.rings)
        stand.rings = FightCircles::Of(bot);
    return stand.rings && !stand.rings->empty();
}

// The length of the cast the bot stands for, because the gate refused it a moment ago; 0: none
std::uint32_t CastWanted(StandStore const& stand, std::uint32_t now)
{
    constexpr std::uint32_t WANTED_MS = 1000;
    return stand.castWantedMs && getMSTimeDiff(stand.castWantedMs, now) <= WANTED_MS ? stand.castLengthMs : 0;
}

// Circling's facts (positioning INTERFACE.md §1.18, VP21): the enemy melee player after the bot, and the obstacle. Its
// place is read only in the step a ray sees it; what the rule does with one out of sight is its own guess. Returns the
// rays, at most one of the bot's own; the arena's obstacles, searched once a map, ask theirs beside it
std::size_t CircleFacts(PlayerbotAI* botAI, Player* bot, Store& store, SteeringRules::Bot const& me,
                        std::span<FightCoverRules::Circle const> shut, std::uint32_t now, FightStandRules::Facts& f)
{
    constexpr float SLOWER = 0.95f;  // of the bot's speed: under it a chaser is slowed ...
    constexpr float FASTER = 1.1f;   // ... over it no lead lasts
    StandStore& stand = *store.stand;
    bool const circles = stand.state.stance == FightStandRules::Stance::Circle;
    if (!RingsNow(bot, stand))
        return 0;

    // The held chaser stays while it is there; else the first that has the bot selected
    Player const* chaser = nullptr;
    std::size_t after = 0;
    bool heldAfter = false;
    for (auto const& [guid, ref] : bot->GetCombatManager().GetPvPCombatRefs())
    {
        Unit const* const other = ref ? ref->GetOther(bot) : nullptr;
        Player const* const foe = other ? other->ToPlayer() : nullptr;
        if (!ReadsFoe(bot, foe) || StyleOf(foe) != FightPlaceRules::Style::Melee)
            continue;
        bool const held = foe->GetGUID().GetRawValue() == stand.chaser;
        bool const has = AfterBot(bot, foe);
        after += has;
        if (held)
            heldAfter = has;
        if ((held && (circles || has)) || (has && !chaser))
            chaser = foe;
    }
    std::uint64_t const id = chaser ? chaser->GetGUID().GetRawValue() : 0;
    // A held one that is gone ends the circle before another is looked at
    if (circles && id != stand.chaser)
        return 0;
    if (id != stand.chaser)
    {
        stand.chaser = id;
        stand.chaserMs = now;
        heldAfter = true;
    }
    if (!chaser)
        return 0;

    FightPlaceRules::Facts pace;
    FillEnemyPace(pace, chaser);
    f.chaser.id = id;
    f.chaser.speed = pace.enemyMoves ? pace.enemySpeed : 0.0f;
    f.chaser.reach = chaser->GetMeleeRange(bot);
    // Before the first step a person has to notice it
    f.chaser.after = heldAfter && (circles || getMSTimeDiff(stand.chaserMs, now) >= NoticeMs(botAI));
    f.chaser.slowed = pace.enemySpeed < SLOWER * me.speed;
    f.chaser.faster = pace.enemySpeed > FASTER * me.speed;
    f.chaser.alone = after <= (heldAfter ? 1u : 0u);
    // A solve needs a whole step's rays, so one that waits has every second step to itself
    bool const skips = !circles && !stand.chaserSkipped && stand.cover && stand.cover->SolveWaits();
    stand.chaserSkipped = skips;
    f.chaser.looked = !skips;
    std::size_t const rays = skips ? 0 : 1;
    f.chaser.inSight =
        !skips && SeesFromPoint(bot, bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), chaser, false);
    if (f.chaser.inSight)
    {
        f.chaser.at = PointOf(chaser);
        f.chaser.yards = FightStandRules::Yards(f.at, f.chaser.at);
    }

    f.ownPct = bot->GetHealthPct();
    f.castWantedMs = CastWanted(stand, now);
    if (circles)
    {
        f.ring = &(*stand.rings)[stand.ring];
        f.ringShut = FightCoverRules::Shut(stand.state.place.at, shut);
        return rays;
    }
    float least = FightStandRules::ENTER_YARDS;
    FightCoverRules::Cell entry;
    for (std::size_t i = 0; i < stand.rings->size(); ++i)
    {
        FightCircleRules::Ring const& ring = (*stand.rings)[i];
        FightCoverRules::Cell const& at = ring.at[ring.Nearest(f.at)];
        float const yards = FightStandRules::Yards(f.at, FightCoverRules::Flat(at));
        if (yards >= least || std::fabs(at.z - bot->GetPositionZ()) > RING_HEIGHT_YARDS)
            continue;
        least = yards;
        entry = at;
        stand.ring = i;
        f.ring = &ring;
    }
    if (!f.ring)
        return rays;
    f.ringShut = FightCoverRules::Shut(FightCoverRules::Flat(entry), shut);
    constexpr float ON_IT_YARDS = 0.5f;
    f.ringClear = least <= ON_IT_YARDS ||
                  SteeringRules::Passes(GroundAt(bot, {bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()},
                                                 std::atan2(entry.y - f.at.y, entry.x - f.at.x), least - ON_IT_YARDS),
                                        least - ON_IT_YARDS);
    return rays;
}

// What the walk on free feet keeps while a step runs: the facts hold views of it
struct FeetSeen
{
    std::array<FightStandRules::Foe, FightStandRules::FOES_MAX> foes{};
    std::size_t foeCount = 0;
    std::array<FreeFeetRules::Enemy, FightStandRules::FOES_MAX> enemies{};
    std::array<FreeFeetRules::Way, FreeFeetRules::WAYS_MAX> ways{};
    std::array<float, FreeFeetRules::WAYS_MAX> heights{};
    std::size_t count = 0;
    Player const* patient = nullptr;  // whom the walk keeps in reach and sight: the patient, or the own healer
    Unit const* target = nullptr;     // ... and for a damage dealer what it fights
};

// Whether the bot thinks of walking under this attack: one draw for each thought of it (FreeFeetRules::Note), by its
// Foresight (pvp-2 VZ4a) [E]
bool ThinksOfWalk(PlayerbotAI* botAI, Player* bot, std::uint32_t thoughtMs)
{
    constexpr std::uint8_t AT_SKILL_1 = 40;
    constexpr std::uint8_t AT_SKILL_99 = 98;
    constexpr char const* KEY = "walks on free feet";
    BotSkill const& skill = botAI->GetBotSkill();
    std::uint8_t const chance = SkillUseChance(AT_SKILL_1, AT_SKILL_99, skill.GetAttribute(BotAttribute::Foresight),
                                               sPlayerbotAIConfig.SkillGate.CurveExponent);
    return SkillAnswer(skill.Full(), true, chance, bot->GetGUID().GetCounter(), ChoiceKey(KEY), SplitMix64(thoughtMs));
}

// The next point round the nearest obstacle, away from the nearest enemy that is at the bot
FreeFeetRules::Edge EdgeNear(Player* bot, StandStore& stand, FightStandRules::Facts const& f)
{
    FreeFeetRules::Enemy const* nearest = nullptr;
    for (FreeFeetRules::Enemy const& enemy : f.feet.enemies)
        if ((enemy.attacks || FreeFeetRules::InReach(enemy, f.at)) &&
            (!nearest || FreeFeetRules::Yards(enemy.at, f.at) < FreeFeetRules::Yards(nearest->at, f.at)))
            nearest = &enemy;
    if (!nearest || !RingsNow(bot, stand))
        return {};
    FightCircleRules::Ring const* ring = nullptr;
    float least = FreeFeetRules::EDGE_NEAR_YARDS;
    for (FightCircleRules::Ring const& one : *stand.rings)
    {
        FightCoverRules::Cell const& at = one.at[one.Nearest(f.at)];
        float const yards = FightStandRules::Yards(f.at, FightCoverRules::Flat(at));
        if (yards > least || std::fabs(at.z - bot->GetPositionZ()) > RING_HEIGHT_YARDS)
            continue;
        least = yards;
        ring = &one;
    }
    return ring ? FreeFeetRules::RoundEdge(*ring, f.at, nearest->at) : FreeFeetRules::Edge{};
}

// The places ahead with what the map says of them, as far as the choice asks (FreeFeetRules::Ahead). Asks nothing of
// the bot's feet, so a held bot gets its answer too (FreeFeetRules::Choose). Counts its rays
void FeetWays(Player* bot, Store& store, FeetSeen& seen, std::span<FightCoverRules::Circle const> shut,
              std::uint32_t now, std::size_t& rays, FightStandRules::Facts& f)
{
    StandStore& stand = *store.stand;
    Player const* const patient = seen.patient;
    Unit const* const target = seen.target;
    for (SteeringRules::Point const to : FreeFeetRules::Fan(f.at))
        seen.ways[seen.count++].to = to;
    if (FreeFeetRules::Edge const edge = EdgeNear(bot, stand, f); edge.found)
    {
        seen.ways[seen.count].edge = true;
        seen.ways[seen.count++].to = edge.to;
    }
    std::span<FreeFeetRules::Way> const ways{seen.ways.data(), seen.count};
    for (FreeFeetRules::Way& way : ways)
        way.shut = FightCoverRules::ShutAhead(way.to, f.at, shut) || !FightCoverRules::PieceFree(f.at, way.to, shut);
    std::size_t const shooters = static_cast<std::size_t>(std::count_if(f.feet.enemies.begin(), f.feet.enemies.end(),
                                                                        [](FreeFeetRules::Enemy const& enemy)
                                                                        { return enemy.attacks && !enemy.melee; }));
    G3D::Vector3 const from(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
    FreeFeetRules::Ahead(
        f.feet, ways, FightStandRules::FeetMemory(f, stand.state), f.at, now,
        [&](FreeFeetRules::Way& way)
        {
            if (rays + 1 + (target ? 1 : 0) + shooters > FightCoverRules::RAYS_STEP)
                return false;
            float const yards = FreeFeetRules::Yards(f.at, way.to);
            SteeringRules::GroundAnswer const ground =
                GroundAt(bot, from, std::atan2(way.to.y - from.y, way.to.x - from.x), yards);
            way.floor = SteeringRules::Passes(ground, yards);
            if (!way.floor)
                return true;
            seen.heights[static_cast<std::size_t>(&way - ways.data())] = ground.endZ;
            if (patient)
            {
                ++rays;
                way.patientSees = SeesFromPoint(bot, way.to.x, way.to.y, ground.endZ, patient, true);
            }
            if (target && way.patientSees)
            {
                ++rays;
                way.targetSees = SeesFromPoint(bot, way.to.x, way.to.y, ground.endZ, target, true);
            }
            for (std::size_t i = 0; way.patientSees && way.targetSees && i < seen.foeCount; ++i)
            {
                FreeFeetRules::Enemy const& enemy = f.feet.enemies[i];
                if (!enemy.attacks || enemy.melee)
                    continue;
                Player const* const shooter = ObjectAccessor::GetPlayer(*bot, ObjectGuid(seen.foes[i].id));
                ++rays;
                way.shooters += shooter && SeesFromPoint(bot, way.to.x, way.to.y, ground.endZ, shooter, true);
            }
            return true;
        });
    stand.waysMs = now;
}

// The facts of the walk on free feet (pvp-2 3.2, VZ4a, VZ4b). Places are asked for only when the walk begins, or the
// last one is reached or lost. `reach`: of the bot's own role. `used`: the rays of this step so far. Returns its own
std::size_t FeetFacts(PlayerbotAI* botAI, Player* bot, Store& store, float reach, FeetSeen& seen,
                      std::span<FightCoverRules::Circle const> shut, std::size_t used, std::uint32_t now,
                      FightStandRules::Facts& f)
{
    StandStore& stand = *store.stand;
    bool const walking = stand.state.stance == FightStandRules::Stance::Feet;
    std::size_t rays = used;
    f.feet.enemies = {seen.enemies.data(),
                      FightStandRules::EnemiesOf(std::span<FightStandRules::Foe const>{seen.foes.data(), seen.foeCount},
                                                 seen.enemies)};
    // A healer keeps its patient. A damage dealer keeps within its own healer's reach and sight, if it has one, and
    // within its own of its target
    bool const heals = f.role == FightPlaceRules::Role::Healer;
    Player const* const patient = !heals          ? OwnHealerNow(bot, store, now)
                                  : stand.patient ? ObjectAccessor::GetPlayer(*bot, ObjectGuid(stand.patient))
                                                  : nullptr;
    Unit const* const target = !heals && f.watched == FightStandRules::Watched::Target
                                   ? ObjectAccessor::GetUnit(*bot, ObjectGuid(f.anchorId))
                                   : nullptr;
    seen.patient = patient;
    seen.target = target;
    if (patient)
        f.feet.patient = {true, PointOf(patient), heals ? reach : sPlayerbotAIConfig.HealDistance};
    if (target)
        f.feet.target = {true, PointOf(target), reach};
    f.feet.needsBar = stand.needsBar = f.needed && f.lowestPct < FreeFeetRules::DYING_PCT;
    if (f.casting)
    {
        stand.barMs = FightStandRules::Stamp(now);
        stand.castWantedMs = 0;  // the cast that was wanted runs
    }
    f.castWantedMs = CastWanted(stand, now);
    if (FreeFeetRules::Note(stand.attack, FreeFeetRules::Attacked(f.feet, f.at), now))
        stand.attackIgnored = !ThinksOfWalk(botAI, bot, stand.attack.thoughtMs);
    f.mayWalk =
        walking ||
        (!stand.attackIgnored &&
         FreeFeetRules::Ready(
             stand.attack, stand.barMs, NoticeMs(botAI),
             botAI->GetBotSkill().Full() ? 0 : botAI->GetBotSkill().GetAttribute(BotAttribute::Foresight), now));
    if (walking)
    {
        SteeringRules::Point const to = stand.state.place.at;
        if ((patient || target) && getMSTimeDiff(stand.walkSeesMs, now) >= FightCoverRules::CHECK_MS)
        {
            stand.walkSeesMs = now;
            stand.walkSees = true;
            if (patient)
            {
                ++rays;
                stand.walkSees = SeesFromPoint(bot, to.x, to.y, stand.walkZ, patient, true);
            }
            if (target && stand.walkSees)
            {
                ++rays;
                stand.walkSees = SeesFromPoint(bot, to.x, to.y, stand.walkZ, target, true);
            }
        }
        f.feet.held.floor = true;
        f.feet.held.patientSees = f.feet.held.targetSees = (!patient && !target) || stand.walkSees;
        f.feet.held.shut = FightCoverRules::ShutAhead(to, f.at, shut);
    }
    if (FightStandRules::AsksWays(f, stand.state) &&
        (walking || getMSTimeDiff(stand.waysMs, now) >= FightCoverRules::CHECK_MS))
        FeetWays(bot, store, seen, shut, now, rays, f);
    return rays - used;
}

// Where a healer holds the enemy healer of a set-up from (pvp-2 VZ18a): on the straight line to him, within `most` and
// in his sight, farther in where a pillar is between, with the navmesh's way there. Its corners count as the walk
FightCoverRules::Place HoldPlace(Player* bot, Player const* target, float most, bool byCast,
                                 std::span<FightCoverRules::Circle const> shut, std::size_t& asked)
{
    constexpr std::array<float, 3> SHARES{1.0f, 0.6f, 0.2f};
    SteeringRules::Point const from = PointOf(bot);
    SteeringRules::Point const to = PointOf(target);
    float const yards = std::max(FightStandRules::Yards(from, to), 0.01f);
    for (float const share : SHARES)
    {
        float const left = std::min(most * share, yards) / yards;
        FightCoverRules::Place place;
        place.at = {to.x + (from.x - to.x) * left, to.y + (from.y - to.y) * left};
        place.z = target->GetPositionZ() + (bot->GetPositionZ() - target->GetPositionZ()) * left;
        bot->UpdateAllowedPositionZ(place.at.x, place.at.y, place.z);
        if (FightCoverRules::Shut(place.at, shut))
            continue;
        ++asked;
        bool cut = false;
        if (!SeesFromPoint(bot, place.at.x, place.at.y, place.z, target, byCast) ||
            !FightCover::PathTo(bot, place, cut) || cut)
            continue;
        SteeringRules::Point last = place.from;
        for (std::size_t i = 0; i < place.cornerCount; ++i)
        {
            place.walk += FightStandRules::Yards(last, place.corners[i]);
            last = place.corners[i];
        }
        place.found = true;
        return place;
    }
    return {};
}

// The facts of a step out for a control (positioning INTERFACE.md §1.20, VP18b): the wish of the control rules, whose
// enemy the bot knows as it knows its main enemy (ReadsFoe) and only while it or its patient sees that one, and the
// point to cast from. Before it begins it is looked for each CHECK_MS. The hold of a set-up (`keys.holds`) goes before
// the key's own wish. Returns the rays
std::size_t OutFacts(PlayerbotAI* botAI, Player* bot, Store& store, std::span<FightCoverRules::Circle const> shut,
                     FightStandRules::Keys keys, float healReach, std::size_t rays, std::uint32_t now,
                     FightStandRules::Facts& f)
{
    StandStore& stand = *store.stand;
    FightStandRules::State const& state = stand.state;
    bool const out = state.stance == FightStandRules::Stance::StepOut;
    CcWished const hold = keys.holds ? CcHoldNow(botAI) : CcWished{};
    f.outHolds = out ? state.outHolds : hold.SpellId != 0;
    f.mayStepOut = f.outHolds || keys.stepOut;
    std::uint32_t const casts = botAI->GetTactics().GetCcState().Casts;
    bool const due = getMSTimeDiff(stand.outLookedMs, now) >= FightCoverRules::CHECK_MS;
    if (out)
    {
        f.heldShut = state.home.found && FightCoverRules::Shut(state.home.at, shut);
        f.out.cast = casts != stand.outCasts;
        if (f.out.cast)
            return 0;
    }
    else
    {
        stand.outCasts = casts;
        stand.outThere = false;
        if (!due || !FightStandRules::MayStepOut(f, state))
            return 0;
    }
    if (f.outHolds)
    {
        stand.wish = hold;
        stand.wishMs = 0;
    }
    else if (!stand.wishMs || getMSTimeDiff(stand.wishMs, now) >= CC_READY_REFRESH_MS)
    {
        stand.wish = CcWish(botAI, FightStandRules::OUT_WALK_YARDS, out);
        stand.wishMs = FightStandRules::Stamp(now);
    }
    if (due)
        stand.outLookedMs = now;
    Player const* const target = stand.wish.SpellId ? ObjectAccessor::GetPlayer(*bot, stand.wish.Target) : nullptr;
    if (!ReadsFoe(bot, target))
        return 0;

    std::uint64_t const id = target->GetGUID().GetRawValue();
    Unit const* const patient = f.anchorId ? ObjectAccessor::GetUnit(*bot, ObjectGuid(f.anchorId)) : nullptr;
    bool const byCast = ActsByCast(bot, target);
    bool const sees = SeesFromPoint(bot, bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), target, byCast);
    std::size_t asked = 1;
    bool known = sees;
    if (!sees && patient)
    {
        ++asked;
        known = SeesFromPoint(bot, patient->GetPositionX(), patient->GetPositionY(), patient->GetPositionZ(), target,
                              false);
    }
    if (known)
    {
        stand.wishSeen = id;
        stand.wishSeenMs = now;
    }
    else if (stand.wishSeen != id || getMSTimeDiff(stand.wishSeenMs, now) > FightStandRules::OUT_KNOWN_MS)
        return asked;

    float const reach = stand.wish.ReachYards;
    f.out.target = id;
    f.out.spell = stand.wish.SpellId;
    f.out.inReach = bot->GetExactDist(target) <= reach - FightStandRules::OUT_THERE_YARDS;
    f.out.there = sees && f.out.inReach;
    if (out)
    {
        FightCoverRules::Place const& held = state.place;
        f.out.shut = FightCoverRules::Shut(held.at, shut);
        if (f.out.there || (!due && !stand.noWay))
            return asked;
        f.out.fails = stand.noWay ||
                      target->GetExactDist(held.at.x, held.at.y, held.z) > reach - FightStandRules::OUT_THERE_YARDS;
        if (!f.out.fails)
        {
            ++asked;
            f.out.fails = !SeesFromPoint(bot, held.at.x, held.at.y, held.z, target, byCast);
        }
        if (!f.out.fails)
            return asked;
    }
    else if (f.out.there)
        return asked;

    FightCoverRules::Toward wish;
    wish.target = PointOf(target);
    wish.most = reach - FightStandRules::OUT_SPARE_YARDS;
    wish.walk = FightStandRules::OUT_WALK_YARDS;
    wish.from = out ? stand.outFrom : f.at;
    if (f.outHolds)
    {
        if (FightStandRules::Yards(f.at, wish.target) <= wish.most + FightStandRules::HOLD_WALK_YARDS)
            f.out.place = HoldPlace(bot, target, wish.most, byCast, shut, asked);
        return asked;
    }
    // Too far for any point: no floor and no walk is asked
    if (FightStandRules::Yards(f.at, wish.target) > wish.most + wish.walk)
        return asked;
    if (patient)
    {
        wish.hasMate = true;
        wish.mate = PointOf(patient);
        wish.mateMost = healReach - FightStandRules::REACH_SPARE_YARDS;
    }
    if (!stand.cover)
        stand.cover = std::make_unique<FightCover::Store>();
    std::vector<FightCoverRules::Circle> closed = FoesShut(bot, store, f.speed);
    closed.insert(closed.end(), shut.begin(), shut.end());
    std::size_t const used = std::min(rays + asked, FightCoverRules::RAYS_STEP);
    f.out.place = FightCover::TowardEnemy(bot, *stand.cover, wish, target, patient, stand.refused, closed,
                                          FightCoverRules::RAYS_STEP - used, asked, now);
    return asked;
}

// The rows of a step (`Stand`): an end, then what follows it. An open stance also tells each of its whys once, so a
// bot that finds no cover says so
void StandRows(Player* bot, StandStore& stand, FightStandRules::State const& was, FightStandRules::Facts const& f,
               FightStandRules::Result const& r, std::uint32_t now)
{
    using namespace FightStandRules;
    State const& s = r.state;
    if (r.stays != Stay::None && EventLog::Wanted(EventLog::EventType::Stand))
        EventLog::Emit(bot, EventLog::EventType::Stand, (std::string("stay ") + WordOf(r.stays)).c_str(), f.cast.spell,
                       f.cast.leftMs);
    if (s.stance == Stance::Open)
    {
        std::uint32_t const bit = 1u << static_cast<unsigned>(s.why);
        bool const known = s.why != Why::NoEnemy && (s.why != Why::NoCover || f.searched);
        if (!r.changed && (!known || (stand.toldOpen & bit)))
            return;
        stand.toldOpen |= bit;
    }
    else if (!r.changed || (s.stance == Stance::Feet && was.stance == Stance::Feet))
        return;  // the walk goes on from place to place
    else
        stand.toldOpen = 0;
    if (r.ended != End::None)
        StandEndRow(bot, stand, was, r.ended, now);
    if (!EventLog::Wanted(EventLog::EventType::Stand))
        return;
    std::string const text = std::string(WordOf(s.stance)) + " " + WordOf(s.why);
    if (s.stance == Stance::Open)
    {
        EventLog::Emit(bot, EventLog::EventType::Stand, text.c_str(), static_cast<std::uint32_t>(was.stance),
                       getMSTimeDiff(was.sinceMs, now));
        return;
    }
    bool const here = s.why == Why::Here || (s.why == Why::Named && Yards(s.place.at, f.here.place.at) <= 0.0f);
    float const exitYards = here ? f.here.exitYards : f.best.exitYards;
    WorldLogFormat::Place const place{bot->GetMapId(), bot->GetZoneId(), bot->GetAreaId(), s.place.at.x, s.place.at.y};
    if (s.stance == Stance::Behind)
    {
        EventLog::EmitAt(bot->GetGUID().GetCounter(), place, EventLog::EventType::Stand, text.c_str(), s.cast.spell,
                         f.cast.leftMs);
        return;
    }
    if (s.stance == Stance::Circle)
    {
        EventLog::EmitAt(bot->GetGUID().GetCounter(), place, EventLog::EventType::Stand, text.c_str(),
                         f.ring ? static_cast<std::uint32_t>(std::lround(f.ring->edge)) : 0,
                         std::lround(r.lead * 10.0f));
        return;
    }
    if (s.stance == Stance::StepOut)
    {
        EventLog::EmitAt(bot->GetGUID().GetCounter(), place, EventLog::EventType::Stand, text.c_str(), s.outSpell,
                         std::lround(s.place.walk * 10.0f));
        return;
    }
    if (s.stance == Stance::Feet)
    {
        EventLog::EmitAt(bot->GetGUID().GetCounter(), place, EventLog::EventType::Stand, text.c_str(), 0,
                         std::lround(s.place.walk * 10.0f));
        return;
    }
    float const yards = s.why == Why::Back || s.why == Why::Returns ? Yards(f.at, s.place.at) : exitYards;
    EventLog::EmitAt(bot->GetGUID().GetCounter(), place, EventLog::EventType::Stand, text.c_str(),
                     static_cast<std::uint32_t>(f.watched), std::lround(yards * 10.0f));
}

// What the owner of the place in force is told
NamedPlaceRules::Holding HeldNow(Player* bot, Store const& store, std::uint32_t now)
{
    StandStore const* const stand = store.stand.get();
    return NamedPlaceRules::HoldingOf(store.place->place, CellAt(bot), stand && !stand->sightId && stand->sight,
                                      (stand && stand->wayless) || NamedPlaceRules::Late(store.place->comingMs, now));
}

// Outside a fight a bot at the stand of its named place has nothing to ask and nowhere to go: no entry, so that it
// eats, drinks and is watched over as anywhere. One held off it by something in its way has arrived too.
// Never while its owner is told otherwise, nor before a look at a place that moved
bool RestsAtPlace(Player* bot, Store const& store, std::uint32_t now)
{
    if (store.fightArmed || !store.stand)
        return false;
    StandStore const& stand = *store.stand;
    if (stand.state.stance != FightStandRules::Stance::Near || stand.state.why != FightStandRules::Why::Named ||
        !stand.state.there || stand.orders.fresh || stand.orders.runs || !stand.sightMs ||
        HeldNow(bot, store, now) != NamedPlaceRules::Holding::There)
        return false;
    float const yards = FightStandRules::Yards(PointOf(bot), stand.state.place.at);
    return yards <= FightStandRules::NEAR_RADIUS ||
           (yards <= FightStandRules::NEAR_RADIUS + FightCoverRules::CELL_YARDS &&
            !SteeringRules::Moves(store.last.decision.move));
}

// The stand's step (positioning INTERFACE.md §1): FightStandRules::Step on what the bot knows, under the source Stand.
// After KeepFight, whose foreign moves, path and rows it reads; the caller cleared the entry of the step before. A bot
// without an enemy player in its fight, or whose role has no budget, pays the first test alone. A named place (VP16b)
// takes the anchor's part, in a fight and without one
void KeepStand(PlayerbotAI* botAI, Player* bot, Store& store, FightPlaceRules::Why why, std::uint32_t now, bool& filled)
{
    using FightPlaceRules::Why;
    NamedPlaceRules::Named const* const named = store.place ? &store.place->place : nullptr;
    if (named && RestsAtPlace(bot, store, now))
    {
        store.place->comingMs = 0;
        return;
    }
    FightStandRules::Keys keys = StandKeys(botAI);
    keys.holds = !named && Tune::Value(botAI, Tune::Key::SetupWalk, bot->InArena());
    float budget = named ? FightStandRules::NEAR_BUDGET_YARDS : FightStandRules::BudgetOf(store.fightRole, keys);
    bool const hides = FightStandRules::HidesHere(store.fightRole, keys);
    bool const limits = !named && FightStandRules::LimitsHere(store.fightRole, keys);
    bool const circles = !named && FightStandRules::CirclesHere(store.fightRole, keys) && bot->InArena();
    bool const stepsOut = FightStandRules::StepsOutHere(store.fightRole, keys);
    // pvp-2 VZ4a, VZ4b: an attacked healer or ranged damage dealer walks on free feet
    bool const walks = FightStandRules::FeetHere(store.fightRole, named != nullptr,
                                                 Tune::Value(botAI, Tune::Key::Feet, bot->InArena()),
                                                 Tune::Value(botAI, Tune::Key::FeetRanged, bot->InArena()));
    bool const pvpFight = !bot->GetCombatManager().GetPvPCombatRefs().empty();
    bool acts = hides || limits || circles || stepsOut || walks;
    // §1.21: the key alone asks for a step only while the bot can do no damage, or may not for a cast at it
    bool const mayIdle = !named && pvpFight && FightStandRules::IdlesHere(store.fightRole, keys);
    bool const low = mayIdle && bot->GetHealthPct() < FightStandRules::IDLE_LOW_PCT;
    FightStandRules::Idle idle;
    if (mayIdle)
    {
        idle = IdleNow(botAI, bot);
        if (!acts && budget <= 0.0f && !low && !idle.Any() && store.stand &&
            store.stand->state.stance == FightStandRules::Stance::Open)
        {
            store.stand->cover.reset();
            store.stand->orders.Take(store.moves.other);  // an order of now is none for a later lock
            return;
        }
        acts = acts || low || idle.Any();
    }
    if (!FightStandRules::Runs(store.stand != nullptr || named, pvpFight, budget, acts))
        return;
    PerfMonitorScope const scope(Row(ROW_STAND));
    if (!store.stand)
    {
        store.stand = std::make_unique<StandStore>();
        store.stand->state.sinceMs = store.stand->steppedMs = now;
    }
    StandStore& stand = *store.stand;
    SteeringRules::Bot const me = BotOf(bot);
    FightStandRules::Facts f;
    f.nowMs = now;
    // A test's passive bot does nothing of its own, and its entries own the bot (as KeepShift). A bot that walks up to
    // begin its chosen fight (AX.4) takes no stance and no lead before it
    f.steers = !Flees(botAI, store) && !CannotOrder(bot) && !botAI->ChosenNotBegun() &&
               TestConstraints::ActsOnItsOwn(botAI->testConstraints) &&
               !SteeringRules::Holds(store.list, SourceValue(Source::Test));
    f.enemyPlayer = store.fightArmed && BackNow(botAI, bot, store, now).playerCanHurt;
    // A detour of the AI's walk is the layer's own order, but the walk's
    bool const detour = named && SteeringRules::Holds(store.list, SourceValue(Source::Walk));
    f.ordered = stand.orders.Take(store.moves.other || detour);
    if (!f.ordered && botAI->HasStrategy("stay", store.fightArmed ? BOT_STATE_COMBAT : BOT_STATE_NON_COMBAT))
    {
        f.ordered = true;
        stand.orderName = "stay";
    }
    f.walksElse = ForeignHas(bot, store, now) || why == Why::Path || why == Why::ForeignMove ||
                  why == Why::ForeignStop || store.fightPathYields || store.fightMemory.edge.waits || detour;
    f.at = {me.x, me.y};
    f.backSteps = StepsBack(store, f.at);
    f.canMove = CanMove(bot);
    f.carried = CarriedOff(bot, store);
    f.role = store.fightRole;
    f.speed = me.speed;
    f.casting = store.fightArmed ? store.fightSawCast : CastingNow(bot);
    f.budget = budget;
    f.walk = named ? FightStandRules::NAMED_WALK_YARDS : FightStandRules::WalkOf(f.role, keys);
    if (named)
    {
        float const yards = NamedPlaceRules::Yards(CellAt(bot), named->spot);
        f.watched = FightStandRules::Watched::Spot;
        f.inRange = yards <= named->radius;
        f.busy = yards > NamedPlaceRules::BACK_YARDS || (!store.fightArmed && (f.casting || bot->IsSitState()));
        bool const waits = store.fightArmed || f.busy || HeldNow(bot, store, now) == NamedPlaceRules::Holding::There;
        store.place->comingMs = NamedPlaceRules::ComingSince(store.place->comingMs, waits, now);
    }
    f.mayHide = hides;
    f.mayCircle = circles;
    f.circlesAll = keys.circleAll;
    f.mayStepOut = stepsOut;
    if (f.casting)
        f.ownLeftMs = CastLeft(bot);
    if (!f.enemyPlayer && !named)
        stand.cover.reset();
    stand.walks = walks;
    stand.needsBar = false;
    std::vector<FightCoverRules::Circle> shut;
    FeetSeen seen;
    bool healerCounts = false;
    if (f.steers && (f.enemyPlayer || named) && !f.ordered)
    {
        if (!filled)
        {
            FillNear(botAI, bot, store, ROW_NEAR);
            filled = true;
        }
        std::size_t rays = 0;
        if (hides || low || stand.state.stance == FightStandRules::Stance::Behind)
            rays = ReadCasts(botAI, bot, store, now, f);
        if (low)
            idle.dangerMs = FightStandRules::DangerMs(stand.watches, bot->GetHealthPct(), now);
        // Read for the danger alone it is no cast to hide from
        if (!hides && stand.state.stance != FightStandRules::Stance::Behind)
            f.cast = {};
        f.idle = mayIdle && FightStandRules::Idles(idle, stand.state, f.at, stand.idleMs, now);
        if (f.idle)
        {
            keys.keepOffRanged = true;
            f.budget = budget = FightStandRules::BudgetOf(f.role, keys);
            f.walk = std::min(FightStandRules::WalkOf(f.role, keys), FightStandRules::OFF_WALK_YARDS);
            f.idleWalk = FightStandRules::IdleWalk(idle, f.speed);
        }
        FightStandRules::Range range{ReachNow(bot, store, nullptr), 0.0f};
        float const healReach = range.reach;
        Player const* healer = nullptr;
        bool const chases = limits || FightStandRules::Circling(stand.state);
        if (f.role == FightPlaceRules::Role::Healer)
        {
            std::array<FightStandRules::Mate, MAXRAIDSIZE> mates{};
            std::size_t const count = MatesOf(bot, mates);
            std::uint32_t const mana = bot->GetMaxPower(POWER_MANA);
            FightStandRules::Hurt const hurt = FightStandRules::HurtOf(
                {mates.data(), count}, range.reach,
                mana ? 100.0f * static_cast<float>(bot->GetPower(POWER_MANA)) / static_cast<float>(mana) : 0.0f);
            f.needed = hurt.needed;
            f.healsFirst = hurt.healsFirst;
            f.lowestPct = hurt.lowest;
            f.servedPct = FightStandRules::ServedPct({mates.data(), count}, range.reach, bot->GetHealthPct());
            stand.patient = FightStandRules::Patient(
                {mates.data(), count}, (store.fightAllow & FIGHT_LATCHED) ? store.fightAnchor : 0, stand.patient);
            f.watched = stand.patient ? FightStandRules::Watched::Patient : FightStandRules::Watched::None;
            f.anchorId = stand.patient;
        }
        else if (Unit const* const target = chases || named ? nullptr : StandTarget(botAI, bot, store))
        {
            f.watched = FightStandRules::Watched::Target;
            f.anchorId = target->GetGUID().GetRawValue();
            range.least = LeastRange(bot, target);
            if (f.idle || FightStandRules::HealerCostOf(f.role, keys) > 0.0f)
                healer = OwnHealerNow(bot, store, now);
        }
        // With every enemy barred the AI may have no target: then the place is one near the own healer
        else if (Player const* const mate = f.idle ? OwnHealerNow(bot, store, now) : nullptr)
        {
            f.watched = FightStandRules::Watched::Healer;
            f.anchorId = mate->GetGUID().GetRawValue();
        }
        if (named)
        {
            f.watched = FightStandRules::Watched::Spot;
            f.anchorId = 0;
            range = {named->radius, 0.0f};
        }
        std::array<FightStandRules::Foe, FightStandRules::FOES_MAX>& foes = seen.foes;
        std::size_t const foeCount = seen.foeCount = FoesNow(bot, foes);
        f.mainEnemy = stand.mainEnemy = FightStandRules::MainEnemy({foes.data(), foeCount}, stand.mainEnemy);
        std::array<FightCoverRules::Threat, FightStandRules::FOES_MAX> threats{};
        // An idle bot does nothing to its target either: it keeps off that one too, within its reach
        std::size_t const threatCount =
            !named && FightStandRules::KeepsOffHere(f.role, keys)
                ? FightStandRules::ThreatsOf({foes.data(), foeCount}, f.idle ? 0 : f.anchorId, threats)
                : 0;
        // The whole of the decision to give the own cast up: what comes takes control, and nobody needs the bot (§1.5)
        f.mayBreakOwn = f.cast.control && !f.needed;
        shut = StandShut(botAI, bot, store, me, now);
        if (circles || stand.state.stance == FightStandRules::Stance::Circle)
            rays += CircleFacts(botAI, bot, store, me, shut, now, f);
        if (stepsOut)
        {
            std::size_t const asked = OutFacts(botAI, bot, store, shut, keys, healReach, rays, now, f);
            rays += asked;
            f.out.keeps = !named || !f.out.place.found || KeepsSpot(bot, stand.outKept, *named, f.out.place, rays);
        }
        // Before the search for a stand, which takes the rays that are left
        if (walks)
            rays += FeetFacts(botAI, bot, store, healReach, seen, shut, rays, now, f);
        if (named)
        {
            f.spot.at = FightCoverRules::Flat(named->spot);
            f.spot.z = named->spot.z;
            f.spot.from = f.at;
            f.spot.walk = FightStandRules::Yards(f.at, f.spot.at);
            f.spot.found = !FightCoverRules::Shut(f.spot.at, shut);
        }
        if (chases && !named)
        {
            if (limits)
                ChaseFacts(botAI, bot, store, shut, now, f);
        }
        // Round an obstacle the bot looks for no place
        else if (stand.state.stance != FightStandRules::Stance::Circle && (budget > 0.0f || hides || stand.cover))
            StandPlaces(bot, store, shut, range, healer, {threats.data(), threatCount}, named, now, rays, f);
        healerCounts = healer && FightStandRules::HealerCostOf(f.role, keys) > 0.0f;
    }
    using FightStandRules::End;
    using FightStandRules::Stance;
    FightStandRules::State const was = stand.state;
    FightStandRules::Result const r = FightStandRules::Step(f, was);
    stand.state = r.state;
    stand.again = r.ended == End::Failed || r.ended == End::Shut || r.ended == End::Moved || r.ended == End::Kites;
    StandRows(bot, stand, was, f, r, now);
    bool const onFeet = r.state.stance == Stance::Feet;
    if (was.stance == Stance::Feet && !onFeet)
        FeetRow(bot, stand, was, r.ended, now);
    if (onFeet && was.stance != Stance::Feet)
        FeetRow(bot, r.state.why);
    if (onFeet && r.changed)
    {
        // The look at the places has just seen the patient from there
        stand.walkSees = true;
        stand.walkSeesMs = now;
        for (std::size_t i = 0; i < seen.count; ++i)
            if (FreeFeetRules::Yards(seen.ways[i].to, r.state.place.at) <= 0.0f)
                stand.walkZ = seen.heights[i];
    }
    if (r.arrived)
    {
        if (EventLog::Wanted(EventLog::EventType::Stand))
            EventLog::Emit(bot, EventLog::EventType::Stand, "there named", static_cast<std::uint32_t>(f.watched),
                           getMSTimeDiff(r.state.placedMs, now));
        if (!store.fightArmed)
        {
            // The walk is over: no wait for a move from before it, and the owner may act
            botAI->GetAiObjectContext()->GetValue<LastMovement&>("last movement")->Get().clear();
            WakeAI(botAI, store);
        }
    }
    if (store.fightArmed)
        FightStandRules::Count(stand.tally, was, f, r, stand.anchorSeen, getMSTimeDiff(stand.steppedMs, now));
    stand.steppedMs = now;
    stand.castsUntilMs = r.castsUntilMs;
    // Behind cover a way that is not found stays so until there is another place
    bool const steps = r.state.stance == Stance::StepOut;
    stand.noWay = stand.noWay && !r.changed && (r.state.stance == Stance::Behind || steps);
    bool const behind = r.state.stance == Stance::Behind;
    bool const round = r.state.stance == Stance::Circle;
    stand.circleCastMs = r.castMs;
    if (behind != (was.stance == Stance::Behind) || r.stopsReach != stand.holds)
    {
        // The rows of the fight are still those of the step before, and the AI has other things to do now (§1.9)
        store.due = true;
        store.memory.lastDirection = SteeringRules::NO_DIRECTION;
        WakeAI(botAI, store);
    }
    stand.holds = r.stopsReach;
    if (behind && was.stance != Stance::Behind)
    {
        // Another walk under way ends; "last movement" goes with it, or its wait would hold the path back afterwards
        BreakPath(botAI, bot, store, store.moves.path || store.moves.other);
        store.moves.other = false;
        ++store.standHides;
        botAI->GetTactics().NoteTacticUse(TacticId::Hide);
    }
    if (round && was.stance != Stance::Circle)
    {
        BreakPath(botAI, bot, store, store.moves.path || store.moves.other);
        store.moves.other = false;
        botAI->GetTactics().NoteTacticUse(r.state.why == FightStandRules::Why::Reach || !StandKeys(botAI).circle
                                              ? TacticId::CircleAll
                                              : TacticId::Circle);
    }
    if (steps && was.stance != Stance::StepOut)
    {
        BreakPath(botAI, bot, store, store.moves.path || store.moves.other);
        store.moves.other = false;
        stand.outFrom = f.at;
        if (!r.state.outHolds)
            botAI->GetTactics().NoteTacticUse(TacticId::StepOut);
    }
    if (steps && (r.changed || FightStandRules::Yards(stand.way.at, r.state.place.at) > 0.0f))
    {
        stand.way = r.state.place;
        stand.noWay = false;
    }
    // "team cc" can go out from here: the AI looks at once
    if (steps && f.out.there && !stand.outThere)
        WakeAI(botAI, store);
    stand.outThere = steps && f.out.there;
    bool const circling = FightStandRules::Circling(r.state);
    if (circling && !FightStandRules::Circling(was))
    {
        // The walk after the target ends, as for a hide
        BreakPath(botAI, bot, store, store.moves.path || store.moves.other);
        store.moves.other = false;
    }
    if (r.stopOwnCast)
        CombatRecord::StopOwnCasts(bot, CastBreak::Reason::Hide);
    if (behind && r.changed)
    {
        stand.way = r.state.place;
        stand.placeSeen = stand.placeBad = false;
        stand.lookedMs = now;  // a ray has just answered it
    }
    if (r.changed && r.state.why == FightStandRules::Why::Back)
    {
        // The way it had was drawn from elsewhere
        stand.way = r.state.place;
        stand.way.cornerCount = 0;
        stand.watched = f.watched;
        stand.exitKnown = false;
    }
    else if (r.changed && r.state.stance == Stance::Near)
    {
        stand.way = r.state.place;
        stand.watched = f.watched;
        FightCoverRules::Stand const& taken = r.state.why == FightStandRules::Why::Here ? f.here : f.best;
        stand.exitKnown = taken.exitKnown && !named;
        stand.exit = taken.exit;
        stand.wayCut = stand.wayless = false;
        if (FightStandRules::OnFarWay(r.state, f.walk) && (keys.far14 || keys.far20 || keys.far28))
            botAI->GetTactics().NoteTacticUse(f.walk > FightStandRules::FARTHER_YARDS ? TacticId::Far28
                                              : f.walk > FightStandRules::FAR_YARDS   ? TacticId::Far20
                                                                                      : TacticId::Far14);
        if (!circling && !named && FightStandRules::SideCostOf(f.role, StandKeys(botAI)) > 0.0f)
            botAI->GetTactics().NoteTacticUse(TacticId::Wide);
        ++store.standTaken;
        // By the key that chose it: the distance from the enemies, or cover
        bool const healing = f.role == FightPlaceRules::Role::Healer;
        bool const apart = r.state.why == FightStandRules::Why::Apart || !FightStandRules::AsksCover(f.budget);
        if (!named)
            botAI->GetTactics().NoteTacticUse(circling           ? TacticId::NoChase
                                              : apart && healing ? TacticId::KeepOff
                                              : apart && f.idle  ? TacticId::KeepOffIdle
                                              : apart            ? TacticId::KeepOffRanged
                                              : healing          ? TacticId::Stand
                                                                 : TacticId::StandRanged);
        if (healerCounts)
            botAI->GetTactics().NoteTacticUse(TacticId::HealReach);
    }
    if (!r.hasEntry)
        return;
    Entry entry = r.entry;
    entry.rank = RankValue(behind || round || steps ? Rank::StandHide : Rank::StandNear);
    // Off its place the bot is sent along the way (§1.4, *The way*); with none it stands until the next look. The walk
    // on free feet goes straight, over ground that was asked about
    if (!round && !onFeet && FightStandRules::Yards(f.at, {entry.x, entry.y}) > entry.range)
    {
        FightCoverRules::Aimed aimed = FightCover::AimOn(bot, stand.way, r.entry.range);
        // Only a try that found none waits: a cast is over before CHECK_MS are. A new place's way is asked for at once
        // The navmesh's way back to a named place is asked for piece by piece
        bool const back = named && r.state.stance == Stance::Near;
        bool const meshed = back || (steps && r.state.outHolds);
        bool const spent = back && stand.wayCut && aimed.straight && aimed.last &&
                           FightStandRules::Yards(f.at, aimed.at) <= FightCoverRules::LEFT_YARDS;
        if ((!aimed.straight || spent) && (stand.cover || meshed) &&
            (r.changed || getMSTimeDiff(stand.drawnMs, now) >= FightCoverRules::CHECK_MS))
        {
            // A long way goes round every enemy player, as its solve did; none such: round the one the bot is shut from
            auto const draws = [&](std::span<FightCoverRules::Circle const> closed)
            { return FightCover::DrawAgain(bot, *stand.cover, stand.way, closed, circling || meshed); };
            bool drawn = false;
            if (stand.cover && FightStandRules::OnFarWay(r.state, f.walk))
            {
                std::vector<FightCoverRules::Circle> beside = FoesShut(bot, store, f.speed);
                beside.insert(beside.end(), shut.begin(), shut.end());
                drawn = draws(beside);
            }
            stand.noWay = !drawn && !(stand.cover && draws(shut));
            stand.wayCut = stand.wayCut && stand.noWay;
            if (stand.noWay && meshed)
                stand.noWay = !FightCover::PathTo(bot, stand.way, stand.wayCut);
            if (stand.noWay)
                stand.drawnMs = now;
            else
                aimed = FightCover::AimOn(bot, stand.way, r.entry.range);
            if (back && !aimed.straight)
                stand.drawnMs = now;
        }
        if (back)
            stand.wayless = !aimed.straight;
        entry.x = aimed.straight ? aimed.at.x : f.at.x;
        entry.y = aimed.straight ? aimed.at.y : f.at.y;
        entry.range = aimed.range;
    }
    if (SteeringRules::Replace(store.list, SourceValue(Source::Stand), &entry, 1, now, RENEW_LAPSE_MS))
        ++store.standSteps;
}

// What only the engine answers for the shift's rule (FightShiftRules.h, Asks)
struct ShiftAsks
{
    PlayerbotAI* botAI;
    Player* bot;
    Store& store;
    SteeringRules::Unit const* anchor;
    std::uint32_t now;

    Creature* CreatureOf(std::uint64_t id) const { return ObjectAccessor::GetCreature(*bot, ObjectGuid(id)); }

    AwarenessRules::WalkAnswer Ground(SteeringRules::Point to) const
    {
        G3D::Vector3 const from(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
        float const yards = std::hypot(to.x - from.x, to.y - from.y);
        SteeringRules::GroundAnswer const ground = GroundAt(bot, from, std::atan2(to.y - from.y, to.x - from.x), yards);
        bool const passes = SteeringRules::Passes(ground, yards);
        return {passes ? AwarenessRules::Walk::Yes : AwarenessRules::Walk::No, true, ground.endZ};
    }
    bool SeesGround(SteeringRules::Point to, float z) const { return SeesPoint(bot, to.x, to.y, z); }
    bool Answers(std::uint64_t enemy, std::uint64_t creature) const
    {
        return Awareness::Answers(bot, CreatureOf(enemy), CreatureOf(creature));
    }
    // From the enemy's place, at the bot's eye height for want of the enemy's
    bool Sees(SteeringRules::Point place, float z, std::uint64_t creature) const
    {
        Creature const* const callee = CreatureOf(creature);
        return callee && SeesFromPoint(bot, place.x, place.y, z, callee, false);
    }
    bool Died(std::uint64_t enemy) const
    {
        Unit const* const unit = ObjectAccessor::GetUnit(*bot, ObjectGuid(enemy));
        return !unit || !unit->IsAlive();
    }
    AwarenessRules::Picture const* Look() const { return &Awareness::Look(botAI); }
    bool SeesTarget() const { return anchor && AnchorInSight(bot, store, *anchor, now); }
};

// The shift's step (AU12a, awareness-4 INTERFACE.md §1): FightShiftRules::Step on the near picture, under the source
// Shift. After KeepFight, which reads the foreign moves and holds the fight's rows; the caller cleared the entries of
// the step before. The near picture is read here only when Fight did not and a unit could matter (Idle)
void KeepShift(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t now, bool& filled)
{
    FightShiftRules::State& state = store.shift->state;
    SteeringRules::Bot const me = BotOf(bot);
    FightShiftRules::Facts f;
    f.nowMs = now;
    f.inFight = true;
    f.flees = Flees(botAI, store);
    // A test's passive bot does nothing of its own, so no lead moves it either
    f.canOrder = !CannotOrder(bot) && !botAI->ChosenNotBegun() && TestConstraints::ActsOnItsOwn(botAI->testConstraints);
    f.foreignHas = ForeignHas(bot, store, now);
    f.casting = CastingNow(bot);
    f.castEnded = store.fightCastEnded;
    f.hasFightRow = SteeringRules::Holds(store.list, SourceValue(Source::Fight));
    f.ranged = store.fightRole == FightPlaceRules::Role::Ranged || store.fightRole == FightPlaceRules::Role::Healer;
    f.x = me.x;
    f.y = me.y;
    f.z = bot->GetPositionZ();
    f.speed = me.speed;
    f.petYards = me.petYards;
    if (FightShiftRules::Idle(f, state))
    {
        FightShiftRules::NoteHeld(state, FightShiftRules::IdleHeld(f, state), now);
        return;
    }
    if (!filled)
    {
        FillNear(botAI, bot, store, ROW_SHIFT_NEAR);
        filled = true;
    }
    PerfMonitorScope const scope(Row(ROW_SHIFT));
    f.canOrder = f.canOrder && !botAI->HasStrategy("stay", BOT_STATE_COMBAT);
    f.attackId = store.fightRole == FightPlaceRules::Role::Healer ? 0 : bot->GetTarget().GetRawValue();
    f.targetId = FightAnchor(bot, store);
    f.callRadius = sWorld->getFloatConfig(CONFIG_CREATURE_FAMILY_ASSISTANCE_RADIUS);
    f.units = store.units.data();
    f.more = store.shift->more.data();
    f.unitCount = store.unitCount;
    std::size_t const target = FightShiftRules::Find(f, f.targetId);
    SteeringRules::Unit const* const anchor = target < f.unitCount ? &f.units[target] : nullptr;
    f.reach = ReachNow(bot, store, anchor);
    f.trail = botAI->awareness ? &botAI->awareness->trail : nullptr;
    f.mapId = bot->GetMapId();

    std::array<Entry, FightShiftRules::ROWS_MAX> rows{};
    FightShiftRules::Result const result =
        FightShiftRules::Step(f, state, ShiftAsks{botAI, bot, store, anchor, now}, rows.data(), rows.size());
    state = result.state;
    if (result.tests)
    {
        shiftAsksAll.fetch_add(result.tests, std::memory_order_relaxed);
        std::uint32_t most = shiftAsksMost.load(std::memory_order_relaxed);
        while (result.tests > most &&
               !shiftAsksMost.compare_exchange_weak(most, result.tests, std::memory_order_relaxed))
        {
        }
    }
    if (result.ended != FightShiftRules::End::None)
        ShiftRow(bot, store, result.lead, result.ended, now);
    if (result.began)
    {
        // The bot turns back now: the heading it kept towards its target would hold it for up to a second
        store.memory.lastDirection = SteeringRules::NO_DIRECTION;
        ++store.shiftLeads;
        ShiftRow(bot, store, result.lead, FightShiftRules::End::None, now);
    }
    if (!result.count)
        return;
    ++store.shiftSteps;
    std::size_t const room = SteeringRules::LIST_MAX - store.list.count;
    if (SteeringRules::Replace(store.list, SourceValue(Source::Shift), rows.data(), result.count, now,
                               RENEW_LAPSE_MS) ||
        store.shift->lostTold)
        return;
    // The fight's rows go first; `shift lost` once a fight: id the entries without room, amount the shift's
    store.shift->lostTold = true;
    if (EventLog::Wanted(EventLog::EventType::Steer))
        EventLog::Emit(bot, EventLog::EventType::Steer, "shift lost", static_cast<std::uint32_t>(result.count - room),
                       static_cast<std::int64_t>(result.count));
}

// WP63: the flight's way round, before each step of its entries: the points passed go, and the entries lead to the next
// one. The AI is woken where the way ends or the bot lost it, and looks anew; until then the bot runs on. A bot held
// where it stands loses no way
void KeepFlightWay(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t now)
{
    FlightWay& way = store.flightWay;
    if (!way.count)
        return;
    if (!CanMove(bot))
    {
        way.gainMs = 0;
        return;
    }
    SteeringRules::Point const at{bot->GetPositionX(), bot->GetPositionY()};
    if (way.Runs())
    {
        G3D::Vector3 const from(at.x, at.y, bot->GetPositionZ());
        if (!FollowWay(way, at, now,
                       [bot, &from](float angle, float yards) { return GroundAt(bot, from, angle, yards); }))
            WakeAI(botAI, store);
    }
    StateLeg(store.list.entries.data(), store.list.count, at, LegEnd(way, at));
}

// The hide's entry from where the bot is now, along its way (awareness-8 BA3b), as KeepStand does for a place behind
// cover. Off the way it is drawn anew; with none the bot stands until the next look
void KeepHide(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t now)
{
    std::uint8_t const hide = SourceValue(Source::Hide);
    if (!store.hidden || !SteeringRules::Holds(store.list, hide))
        return;
    HiddenStore& hidden = *store.hidden;
    FightCoverRules::Point const at{bot->GetPositionX(), bot->GetPositionY()};
    FightCoverRules::Aimed aimed{hidden.hide.at, FightStandRules::HIDE_RADIUS, true, true};
    if (FightStandRules::Yards(at, hidden.hide.at) > FightStandRules::HIDE_RADIUS)
    {
        aimed = FightCover::AimOn(bot, hidden.hide, FightStandRules::HIDE_RADIUS);
        if (!aimed.straight && hidden.query.search.hasFloor &&
            getMSTimeDiff(hidden.drawnMs, now) >= FightCoverRules::CHECK_MS)
        {
            hidden.drawnMs = now;
            if (FightCover::DrawAgain(bot, hidden.query.search, hidden.hide,
                                      StandShut(botAI, bot, store, BotOf(bot), now), false))
                aimed = FightCover::AimOn(bot, hidden.hide, FightStandRules::HIDE_RADIUS);
        }
        if (!aimed.straight)
            aimed.at = at;
    }
    for (std::size_t i = 0; i < store.list.count; ++i)
        if (Entry& entry = store.list.entries[i]; entry.source == hide)
        {
            entry.x = aimed.at.x;
            entry.y = aimed.at.y;
            entry.range = aimed.range;
        }
}

void Step(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t now)
{
    store.due = false;
    store.nextStepMs = now + STEP_MS;
    if (store.testRenew && store.testCount && TestConstraints::Steers(botAI->testConstraints))
        SteeringRules::Replace(store.list, SourceValue(Source::Test), store.testEntries.data(), store.testCount, now,
                               RENEW_LAPSE_MS);
    SteeringRules::Lapse(store.list, now);
    // CF13c (FP1): an armed fight steps with no entries; it stays armed, so no end and begin rows come between. So does
    // a named place (VP16b), whose stand needs no fight
    bool filled = false;
    if (store.fightArmed && PullRuns(store))
        HandPullOver(bot, store, now);
    if (store.fightArmed || store.place)
    {
        bool const fight = SteeringRules::Holds(store.list, SourceValue(Source::Fight));
        bool const other = SteeringRules::Holds(store.list, SourceValue(Source::Shift)) ||
                           SteeringRules::Holds(store.list, SourceValue(Source::Stand));
        // The entries of the other two of the step before make room for the fight's, which go first
        SteeringRules::Clear(store.list, SourceValue(Source::Shift));
        SteeringRules::Clear(store.list, SourceValue(Source::Stand));
        FightPlaceRules::Why why = FightPlaceRules::Why::Ended;
        if (store.fightArmed)
            why = KeepFight(botAI, bot, store, now, filled);
        else
        {
            DropLeftMove(bot, store);
            WatchMoves(botAI, store, now);
        }
        if (store.fightArmed || store.place)
        {
            KeepStand(botAI, bot, store, why, now, filled);
            if (store.fightArmed)
                KeepShift(botAI, bot, store, now, filled);
            StopLeft(bot, store, fight, other, why, now);
        }
    }
    if (!SteeringRules::Active(store.list))
    {
        if (!store.fightArmed && !store.place)
            End(botAI, bot, store, store.cleared ? EndWhy::Cleared : EndWhy::Lapsed);
        return;
    }
    if (!store.running)
    {
        store.running = true;
        store.beginMs = now;
        store.quick = SteeringRules::QuickTurns{};
        store.testBrokenMs = {};
        BeginRow(bot, store);
    }
    ++store.steps;
    if (store.steps > 1)
    {
        store.walkedYards += bot->GetExactDist2d(store.lastX, store.lastY);
        if (!bot->movespline->Finalized())
            store.movingMs += getMSTimeDiff(store.lastStepMs, now);
        if (store.testCount)
            for (std::size_t e = 0; e < store.last.prepared.listCount; ++e)
                if (store.last.prepared.entries[e].kind == SteeringRules::Kind::Within &&
                    store.last.prepared.entries[e].source == SourceValue(Source::Test) &&
                    store.last.report.entries[e].state == SteeringRules::EntryState::Broken)
                    store.testBrokenMs[store.last.prepared.entries[e].rank] += getMSTimeDiff(store.lastStepMs, now);
    }
    store.lastX = bot->GetPositionX();
    store.lastY = bot->GetPositionY();
    store.lastStepMs = now;
    stepsAll.fetch_add(1, std::memory_order_relaxed);
    if (!filled)
        FillNear(botAI, bot, store, ROW_NEAR);
    bool const fleesPlayers = SteeringRules::Holds(store.list, SourceValue(Source::PvpFlight));
    if (fleesPlayers)
        KeepFlightWay(botAI, bot, store, now);
    if (!KeepWay(botAI, bot, store, now) || !KeepRecover(botAI, bot, store, now))
        return;
    KeepHide(botAI, bot, store, now);
    // Air from where the bot is now (WM11b)
    Swum const swum = SwumOf(bot);
    bool const wantsAir = SteeringRules::Holds(store.list, SourceValue(Source::Breath));
    if (wantsAir)
        if (std::optional<AirWay> const air = AirFrom(bot, swum))
            StateAir(store.list, AirEntry(*air, swum), air->way.straight);

    SteeringRules::Input in;
    in.bot = BotOf(bot);
    in.units = store.units.data();
    // A bot that waits stands farther off than one that walks by (WalkChoiceRules::WAIT_KEEP_YARDS)
    std::array<SteeringRules::Unit, SteeringRules::UNITS_MAX> farther;
    if (store.hold != SteeringRules::WalkHold::None)
    {
        std::copy_n(store.units.begin(), store.unitCount, farther.begin());
        for (std::size_t i = 0; i < store.unitCount; ++i)
            if (farther[i].aggroReach > 0.0f)
                farther[i].aggroReach += WalkChoiceRules::WAIT_KEEP_YARDS - SteeringRules::AGGRO_MARGIN_YARDS;
        in.units = farther.data();
    }
    in.unitCount = store.unitCount;
    in.chased = store.chased.id ? &store.chased : nullptr;
    in.entries = store.list.entries.data();
    in.entryCount = store.list.count;
    in.defaultRank = RankValue(Rank::DefaultKeepOut);
    in.dangerRank = RankValue(Rank::FightDanger);
    in.commitMs = store.commitMs ? *store.commitMs : KeepsMs(botAI);
    in.memory = store.memory;
    in.nowMs = now;
    in.jumps = JumpsOffered(bot);

    // Which rule decides (WM11). A bot that does not swim pays the one question. One that wants air is the water rule's
    // until its head is out: small bodies are still under at the height where the land rule would stand them
    in.ceiling = swum.ceiling;
    bool const inWater = SteeringRules::WaterDecides(in, swum.water != nullptr, swum.inBox) ||
                         (wantsAir && swum.inBox && UnderSurface(bot));
    if (in.memory.started && in.memory.water != inWater)
        ++store.waterChanges;
    if (in.memory.water && !in.bot.carried)
    {
        store.waterLeft += swum.water && !swum.inBox ? 1 : 0;
        store.waterRaw += store.heldAlone && !OnlyFightSources(store.list) && !bot->movespline->Finalized() &&
                          !BotMotion::LayerMoves(botAI);
    }
    store.heldAlone = !OnlyFightSources(store.list);
    std::array<Entry, SteeringRules::LIST_MAX> onLand;
    if (!inWater)
    {
        in.memory = SteeringRules::MemoryForLand(in.memory);
        if (wantsAir)
        {
            in.entryCount = WithoutLevels(store.list, onLand.data());
            in.entries = onLand.data();
        }
    }
    else
    {
        ++store.waterSteps;
        // What moves straight up or down stands for every reader on the map
        auto const rises = [](SteeringRules::Unit const& unit) { return !unit.moving && unit.movePitch != 0.0f; };
        if (std::any_of(in.units, in.units + in.unitCount, rises))
        {
            if (in.units != farther.data())
                std::copy_n(store.units.begin(), store.unitCount, farther.begin());
            in.units = farther.data();
            for (std::size_t i = 0; i < in.unitCount; ++i)
                farther[i].moving = farther[i].moving || rises(farther[i]);
        }
    }

    G3D::Vector3 const from(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
    // The ground's refusals, for the wobble row: the directions that did not pass, with the yards the floor reached
    store.refusedNow = {};
    // A step under a way takes the test the way's question took: else the bot stands at a corner of the mesh
    bool const way = std::any_of(in.entries, in.entries + in.entryCount, [](Entry const& e) { return e.way; });
    // The commitment and a fleeing bot's look ask farther than the order's stretch: their answers refuse no direction
    float const stretch = in.bot.speed * SteeringRules::ORDER_SECONDS;
    // WM13: a flight from creatures that follow into the water ends at its edge as at a wall, the order's rounded turn
    // too. One that swims already goes on. WM17b: so does a party member's way round in an instance (WalksDry)
    bool const dry =
        !bot->IsInWater() && ((store.keepsDry && SteeringRules::Holds(store.list, SourceValue(Source::Flight))) ||
                              (store.walkDry && SteeringRules::Holds(store.list, SourceValue(Source::Walk))));
    auto const ask = [bot, way, dry](G3D::Vector3 const& at, float angle, float yards)
    {
        SteeringRules::GroundAnswer answer =
            way ? GroundOnWay(bot, at, angle, yards, at.z) : GroundAt(bot, at, angle, yards);
        // The middle too: a step does not lead through a hollow
        if (dry && SteeringRules::Passes(answer, yards) &&
            (SwimsAt(bot, answer.endX, answer.endY, answer.endZ) ||
             SwimsAt(bot, (at.x + answer.endX) / 2.0f, (at.y + answer.endY) / 2.0f, (at.z + answer.endZ) / 2.0f)))
            answer.reached = 0.0f;
        return answer;
    };
    auto ground = [&ask, &from, &store, stretch](float angle, float yards)
    {
        SteeringRules::GroundAnswer const answer = ask(from, angle, yards);
        if (yards <= stretch && !SteeringRules::Passes(answer, yards))
        {
            std::size_t const k = SteeringRules::NearestDirection(angle);
            store.refusedNow.Add(k);
            store.reached[k] = answer.reached;
        }
        return answer;
    };
    StepArcs arcs(bot, in.bot.speed);
    SteeringRules::State const before = store.last.report.state;
    std::optional<SteeringRules::OutputAt<SteeringRules::Point3>> space;
    if (inWater)
    {
        {
            PerfMonitorScope const scope(Row(way ? ROW_DECIDE_WAY : ROW_DECIDE));
            space = SteeringRules::Decide(in,
                                          [&swum](SteeringRules::Point3 const& at, SteeringRules::Point3 const& to)
                                          {
                                              PerfMonitorScope const scope(Row(ROW_WATER));
                                              return WaterAt(swum, at, to);
                                          });
        }
        store.refusedNow = space->closed;
        FillReached(swum, *space, store);
        KeepSwum(store, *space);
    }
    else
    {
        PerfMonitorScope const scope(Row(way ? ROW_DECIDE_WAY : ROW_DECIDE));
        store.last = SteeringRules::Decide(
            in, ground,
            [&arcs, bot, dry](SteeringRules::ArcAsk const& ask)
            {
                SteeringRules::ArcAnswer const arc = arcs.Ask(ask);
                return dry && arc.lands && SwimsAt(bot, arc.x, arc.y, arc.z) ? SteeringRules::ArcAnswer{} : arc;
            });
    }
    store.stepped = true;
    store.memory = store.last.memory;
    store.groundTests += store.last.groundTests;
    groundAll.fetch_add(store.last.groundTests, std::memory_order_relaxed);
    if (store.last.flown)
    {
        store.arcDirections += store.last.arcs;
        store.arcs += store.last.flown;
        arcsAll.fetch_add(store.last.flown, std::memory_order_relaxed);
    }
    // AT.8: a carried bot's decision is no move (SteeringRules::State::Carried), so Order gives no order and no stop
    if (store.last.report.state == SteeringRules::State::Carried)
    {
        PerfMonitorScope const scope(Row(ROW_CARRIED));
        ++store.carried;
        carriedAll.fetch_add(1, std::memory_order_relaxed);
    }
    // CF.117: the escape out of harmful ground (the highest broken entry is FightDanger's); the core moves no casting
    // bot by a walk order, so a cast of its own that the move breaks stops first, with its own reason
    std::uint8_t const brokenHigh = HighestBroken(store.last);
    bool const danger = store.fightArmed && brokenHigh == RankValue(Rank::FightDanger);
    if (danger && SteeringRules::Moves(store.last.decision.move) && CastingNow(bot))
        CombatRecord::StopOwnCasts(bot, CastBreak::Reason::AreaDanger);
    DangerRows(bot, store, danger, now);
    if (store.last.decision.move != SteeringRules::Move::Jump)
        Order(botAI, bot, store, store.last.decision, !inWater, ask);
    else if (!OrderJump(botAI, bot, store, store.last.decision, arcs))
    {
        // The rule took the jump as had: one that never left uses up neither the flight's one jump against its filter
        // nor a jump back, and has led nowhere
        store.memory.leapt = in.memory.leapt;
        store.memory.jumped = in.memory.jumped;
        store.memory.fled = in.memory.fled;
    }
    // The wake (§9): a change of the state, or a rank at or above the mark that breaks where none that high was broken
    if (store.last.report.state != before || brokenHigh < store.brokenHigh)
        WakeAI(botAI, store);
    store.brokenHigh = brokenHigh;
    if (store.last.report.state != before)
        StateRow(bot, store, now);
    // The wobble (AS.23): the moves went A, B, then back to A, and the ground did not force it. A carried step is no
    // move of the layer (AT.8): the moves stay as they were before it
    if (store.last.report.state == SteeringRules::State::Carried)
        return;
    std::uint8_t const move = SteeringRules::MoveOf(store.last.decision);
    if (SteeringRules::Wobbles(store.moveA, store.moveB, move, store.refusedBefore, store.refusedNow))
    {
        if (space)
            WobbleRow(bot, store, space->prepared, move, now);
        else
            WobbleRow(bot, store, store.last.prepared, move, now);
    }
    if (space)
        store.quick.Add<SteeringRules::Point3>(move, now);
    else
        store.quick.Add(move, now);
    store.moveA = store.moveB;
    store.moveB = move;
    store.refusedBefore = store.refusedNow;
}

// The watch's arming (AS16, AS.49): its first step at the next update; a re-order while armed brings nothing forward.
// A store armed without entries takes the bot's map, so the update's map test does not end it
void ArmStore(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t now)
{
    store.watching = true;
    store.nextWatchMs = now;
    store.lastWatchMs = now;
    store.mapId = bot->GetMapId();
    store.instanceId = bot->GetInstanceId();
    store.sightCount = 0;
    ++store.watchArms;
    botAI->AddWork(BotWork::Steer);
}

void Arm(PlayerbotAI* botAI, Raw raw)
{
    if (botAI->steering && botAI->steering->watching)
    {
        // AZ20b: a bot that stood is looked at more seldom; its walk's first look comes at once
        if (Store& store = *botAI->steering; store.standLooks && IsWalk(raw))
        {
            store.standLooks = false;
            store.nextWatchMs = getMSTime();
        }
        return;
    }
    Player* bot = botAI->GetBot();
    if (!SteeringRules::Watches(WatchOf(botAI, bot, IsWalk(raw) || !bot->movespline->Finalized())))
        return;
    ArmStore(botAI, bot, StoreOf(botAI), getMSTime());
}

// The watch's step for a bot that only stands (AZ20b), at most every STAND_WATCH_MS however often a walk that does not
// start brings it forward: a creature too strong for it that comes within reach sets the stay, which the layer renews
// (KeepRecover) until that is out of reach. What a walk left ends as when the watch disarmed
void WatchStanding(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t now)
{
    if (!std::exchange(store.standLooks, true))
    {
        LeaveWay(bot, store);
        store.attention = SteeringRules::AttentionList{};
        store.chosen = SteeringRules::WalkChosen{};
    }
    store.lastWatchMs = now;
    if (store.standLookMs && getMSTimeDiff(store.standLookMs, now) < SteeringRules::STAND_WATCH_MS)
    {
        store.nextWatchMs = store.standLookMs + SteeringRules::STAND_WATCH_MS;
        return;
    }
    store.standLookMs = std::max<std::uint32_t>(now, 1);
    store.nextWatchMs = now + SteeringRules::STAND_WATCH_MS;
    // This look has no players: the readers of the near picture keep the one they had
    auto const units = store.units;
    std::size_t const unitCount = store.unitCount;
    std::uint32_t const nearMs = store.nearMs;
    FillNear(botAI, bot, store, ROW_STAND_LOOK, false);
    std::uint64_t const cause = StrongNow(botAI, bot, store, false);
    if (SteeringRules::StayBegins(cause, [botAI, bot]() { return NewRpgInternal::FollowNearsEdge(botAI, bot); }))
        return Stay(botAI, bot, store, now, cause);
    store.units = units;
    store.unitCount = unitCount;
    store.nearMs = nearMs;
}

// The watch's step (AS16, §19.6): every WATCH_MS while armed and no source has entries, the near picture and the
// attention rule, nothing else; a creature newly with attention wakes the AI. It disarms once the bot stands or fights
// with no walk's order left, dies, boards or flies. An order that waits for the end of a cast (a mount's) has no spline
// yet and brings no new arm when it starts: the watch stays armed with it and looks once the bot moves. Its whole step
// goes to a row by the units seen
void Watch(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t now)
{
    store.nextWatchMs = now + SteeringRules::WATCH_MS;
    SteeringRules::WatchIn in = WatchOf(botAI, bot, !bot->movespline->Finalized());
    // The one order the core walks on after a stop (PointMovementGenerator::DoUpdate), also under a fear or a knockback
    in.ordered = bot->GetMotionMaster()->GetMotionSlotType(MOTION_SLOT_ACTIVE) == POINT_MOTION_TYPE;
    if (!SteeringRules::Watches(in))
    {
        LeaveWay(bot, store);
        Disarm(store);
        return;
    }
    if (SteeringRules::Stands(in))
        return WatchStanding(botAI, bot, store, now);
    store.standLooks = false;
    if (!SteeringRules::Looks(in))
    {
        if (in.inFight)
        {
            store.attention = SteeringRules::AttentionList{};
            store.chosen = SteeringRules::WalkChosen{};
            if (store.way)
                FreeWay(*store.way);
        }
        return;
    }
    std::uint32_t const armedMs = getMSTimeDiff(store.lastWatchMs, now);
    store.watchMs += armedMs;
    store.lastWatchMs = now;
    ++store.watchSteps;
    watchStepsAll.fetch_add(1, std::memory_order_relaxed);
    watchMsAll.fetch_add(armedMs, std::memory_order_relaxed);
    bool const timed = PerfMonitor::IsEnabled();
    auto const started = timed ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    FillNear(botAI, bot, store, ROW_WATCH_READ);

    SteeringRules::Watcher const watcher = WatcherOf(bot);
    SteeringRules::AttentionList attention;
    // AS15 (AS.56): a recovering bot's watch asks only whether a creature is near; the stay it then sets is the
    // layer's (KeepRecover renews and withdraws it)
    bool const recovering = RecoveryWatch(in);
    bool creatureNear = false;
    {
        PerfMonitorScope const scope(Row(ROW_WATCH_RULE));
        if (recovering)
            creatureNear = SteeringRules::AnyRestNear(watcher, store.units.data(), store.unitCount, true, false);
        else
            attention = SteeringRules::Attend(watcher, store.units.data(), store.unitCount);
    }
    if (timed)
    {
        RowOf const row = store.unitCount == 0 ? ROW_WATCH_NONE : store.unitCount <= 8 ? ROW_WATCH_FEW : ROW_WATCH_MANY;
        if (PerformanceData* data = Row(row))
            data->Record(static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started)
                    .count()));
    }
    if (recovering)
    {
        store.attention = SteeringRules::AttentionList{};
        RestOnWay(botAI, bot, store, now);
        if (creatureNear)
            Stay(botAI, bot, store, now);
        return;
    }
    bool const wake = SteeringRules::AnyNew(store.attention, attention);
    store.attention = attention;
    if (wake)
    {
        botAI->Notify(BotEvents::Steer);
        ++store.watchWakes;
        watchWakesAll.fetch_add(1, std::memory_order_relaxed);
    }
    StepWalk(botAI, bot, store, RouteNow(botAI, bot), attention, true, now);
}

// The test source takes its posts: a set waits for its constraint (posted with it), a clear never does
void TakePosts(PlayerbotAI* botAI, Player* bot, std::uint32_t now)
{
    std::vector<Post> taken;
    {
        std::lock_guard<std::mutex> guard(postsLock);
        auto const found = posts.find(bot->GetGUID().GetRawValue());
        if (found == posts.end())
            return;
        std::vector<Post>& waiting = found->second;
        bool const steers = TestConstraints::Steers(botAI->testConstraints);
        std::vector<Post> left;
        for (Post& post : waiting)
        {
            if (post.clear || post.leaves || post.named || steers)
                taken.push_back(std::move(post));
            else if (getMSTimeDiff(post.postedMs, now) < POST_TTL_MS)
                left.push_back(std::move(post));
        }
        waiting = std::move(left);
        if (waiting.empty())
        {
            posts.erase(found);
            postCount.store(static_cast<std::uint32_t>(posts.size()), std::memory_order_relaxed);
        }
    }
    for (Post const& post : taken)
    {
        if (post.leaves || post.named)
        {
            bool const holds = post.named && HoldPlace(botAI, NamedBy::Task, *post.named);
            if (post.leaves)
                LeavePlace(botAI, NamedBy::Task);
            LOG_INFO("playerbots", "[AW] {} steer: named place {}", bot->GetName(),
                     post.leaves ? "taken back"
                     : holds     ? "handed in"
                                 : "not handed in");
            continue;
        }
        if (post.clear)
        {
            if (botAI->steering)
            {
                botAI->steering->testCount = 0;
                botAI->steering->testRenew = false;
                botAI->steering->commitMs.reset();
                Clear(botAI, Source::Test);
            }
            continue;
        }
        std::array<Entry, SteeringRules::LIST_MAX> entries{};
        std::size_t count = 0;
        for (Item const& item : post.items)
        {
            if (count == entries.size())
                break;
            Entry entry;
            entry.kind = SteeringRules::Kind::Within;
            switch (item.what)
            {
                case Item::What::Place:
                    entry.x = item.a;
                    entry.y = item.b;
                    entry.range = item.c;
                    entry.rank = RankValue(Rank::TestPlace);
                    break;
                case Item::What::Away:
                {
                    float const angle = item.a * DEGREE;
                    entry.x = bot->GetPositionX() + std::cos(angle) * item.b;
                    entry.y = bot->GetPositionY() + std::sin(angle) * item.b;
                    entry.range = item.c;
                    entry.rank = RankValue(Rank::TestPlace);
                    break;
                }
                case Item::What::Hold:
                    entry.x = bot->GetPositionX();
                    entry.y = bot->GetPositionY();
                    entry.range = HOLD_STILL_YARDS;
                    entry.rank = RankValue(Rank::TestHoldStill);
                    break;
                case Item::What::Farther:
                case Item::What::Within:
                case Item::What::Flee:
                {
                    Creature* creature = bot->FindNearestCreature(item.entry, NEAR_YARDS);
                    if (!creature)
                    {
                        LOG_INFO("playerbots", "[AW] {} steer: no creature {} within {} yd", bot->GetName(), item.entry,
                                 NEAR_YARDS);
                        continue;
                    }
                    entry.anchor = SteeringRules::Anchor::Unit;
                    entry.unitId = creature->GetGUID().GetRawValue();
                    entry.kind = item.what == Item::What::Farther ? SteeringRules::Kind::FartherThan
                                 : item.what == Item::What::Flee  ? SteeringRules::Kind::AwayFrom
                                                                  : SteeringRules::Kind::Within;
                    entry.range = item.a;
                    entry.rank = RankValue(item.rank);
                    break;
                }
            }
            entries[count++] = entry;
        }
        if (!count)
            continue;
        Set(botAI, Source::Test, entries.data(), count, post.once ? post.lapseMs : RENEW_LAPSE_MS);
        Store& store = *botAI->steering;
        store.commitMs = post.commitMs;
        std::copy_n(entries.begin(), count, store.testEntries.begin());
        store.testCount = post.once ? 0 : count;
        store.testRenew = !post.once;
        LOG_INFO("playerbots", "[AW] {} steer: {} entries taken{}", bot->GetName(), count,
                 post.once ? " with one lifetime" : ", renewed");
    }
}

bool PostWaits(std::uint64_t guid)
{
    std::lock_guard<std::mutex> guard(postsLock);
    return posts.count(guid) != 0;
}

char const* StateName(SteeringRules::State state)
{
    switch (state)
    {
        case SteeringRules::State::Inactive:
            return "inactive";
        case SteeringRules::State::Held:
            return "held";
        case SteeringRules::State::Pressed:
            return "pressed";
        case SteeringRules::State::Blocked:
            return "blocked";
        case SteeringRules::State::NoProgress:
            return "no progress";
        case SteeringRules::State::CannotMove:
            return "cannot move";
        case SteeringRules::State::NoGround:
            return "no ground";
        case SteeringRules::State::NoWay:
            return "no way";
        case SteeringRules::State::Carried:
            return "carried";
    }
    return "?";
}

char const* RankName(std::uint8_t rank)
{
    switch (static_cast<Rank>(rank))
    {
        case Rank::TestKeepOut:
            return "TestKeepOut";
        case Rank::TestHoldStill:
            return "TestHoldStill";
        case Rank::FightDanger:
            return "FightDanger";
        case Rank::Breath:
            return "Breath";
        case Rank::FightHold:
            return "FightHold";
        case Rank::DefaultKeepOut:
            return "DefaultKeepOut";
        case Rank::FightShift:
            return "FightShift";
        case Rank::StandHide:
            return "stand-hide";
        case Rank::FightReach:
            return "FightReach";
        case Rank::FightKeepLow:
            return "FightKeepLow";
        case Rank::FightPlace:
            return "FightPlace";
        case Rank::FightBack:
            return "FightBack";
        case Rank::StandNear:
            return "stand-near";
        case Rank::TestBand:
            return "TestBand";
        case Rank::TestPlace:
            return "TestPlace";
        case Rank::Walk:
            return "Walk";
        default:
            return "?";
    }
}

std::string EntryText(Entry const& entry, SteeringRules::EntryReport const& report)
{
    std::string text = RankName(entry.rank);
    text += entry.source == SteeringRules::DEFAULT_SOURCE ? " (default)" : "";
    if (entry.anchor == SteeringRules::Anchor::Point && entry.span == SteeringRules::Span::Height)
        text += Acore::StringFormat(" level {:.1f}", entry.z);
    else if (entry.anchor == SteeringRules::Anchor::Point && entry.span == SteeringRules::Span::Space)
        text += Acore::StringFormat(" point {:.1f} {:.1f} {:.1f}", entry.x, entry.y, entry.z);
    else if (entry.anchor == SteeringRules::Anchor::Point)
        text += Acore::StringFormat(" point {:.1f} {:.1f}", entry.x, entry.y);
    else
        text += Acore::StringFormat(" unit {}", ObjectGuid(entry.unitId).ToString());
    switch (entry.kind)
    {
        case SteeringRules::Kind::FartherThan:
            text += Acore::StringFormat(" farther than {:.1f}", entry.range);
            break;
        case SteeringRules::Kind::Within:
            text += Acore::StringFormat(" within {:.1f}", entry.range);
            break;
        case SteeringRules::Kind::AwayFrom:
            text += " away from it";
            break;
        default:
            text += " override";
            break;
    }
    switch (report.state)
    {
        case SteeringRules::EntryState::Holds:
            return text + ": holds";
        case SteeringRules::EntryState::BreaksIn:
            return text + Acore::StringFormat(": breaks in {:.1f} s", report.seconds);
        case SteeringRules::EntryState::Broken:
            return text + Acore::StringFormat(": broken by {:.1f} yd, {}", report.yards,
                                              report.closing ? "closing" : "opening");
        case SteeringRules::EntryState::NoAnchor:
            return text + ": no anchor";
        case SteeringRules::EntryState::Override:
            return text + ": override";
    }
    return text;
}

std::vector<std::string> PrintLines(PlayerbotAI* botAI, Player* bot, std::string_view tag)
{
    std::vector<std::string> lines;
    std::string const name = tag.empty() ? bot->GetName() : bot->GetName() + " " + std::string(tag);
    std::string const all = Acore::StringFormat(
        "server: steps {} orders {} ground tests {} raw orders denied {} carried {}", stepsAll.load(), ordersAll.load(),
        groundAll.load(), refusedRawAll.load(), carriedAll.load());
    Store const* store = botAI->steering.get();
    if (!store)
    {
        lines.push_back(Acore::StringFormat("[AW] {} steer: no store (never steered); {}", name, all));
        return lines;
    }
    SteeringRules::Output const& last = store->last;
    SteeringRules::Decision const& decision = last.decision;
    char const* move = decision.move == SteeringRules::Move::Go      ? "go"
                       : decision.move == SteeringRules::Move::Jump  ? "jump"
                       : decision.move == SteeringRules::Move::Stand ? "stand"
                                                                     : "none";
    lines.push_back(Acore::StringFormat(
        "[AW] {} steer: active {} state {} at {:.1f} {:.1f} moving {} list {} units {} decision {} {:.0f} deg "
        "{:.1f} yd quiet {} ms stuck {} ms; steps {} orders {} curves {} stops {} carried {} ground tests {} launches "
        "lost {} walked {:.1f} yd moving {} ms raw held {} wakes {} woken checks {} wobbles {} rows {}; {}",
        name, SteeringRules::Active(store->list) ? "true" : "false", StateName(last.report.state), bot->GetPositionX(),
        bot->GetPositionY(), bot->movespline->Finalized() ? "no" : "yes", store->list.count, store->unitCount, move,
        decision.angle / DEGREE, decision.yards, last.report.quietMs, last.report.stuckMs, store->steps, store->orders,
        store->curves, store->stops, store->carried, store->groundTests, store->refusedLaunches, store->walkedYards,
        store->movingMs, store->refusedRaw, store->wakes, store->wokenChecks, store->wobbles, store->wobbleRows, all));
    lines.push_back(
        Acore::StringFormat("[AW] {} steer jumps: launched {} directions asked {} arcs {}; server: launched {} arcs {}",
                            name, store->jumps, store->arcDirections, store->arcs, jumpsAll.load(), arcsAll.load()));
    // The directions the last step's ground fell short on (degrees:yards reached; not "refused": scenario.js reads
    // that word in a reply as a failed command) and the pet the default keep-outs make room for
    std::string shortOn;
    for (std::size_t k = 0; k < SteeringRules::DIRECTIONS_IN_SPACE; ++k)
        if (store->refusedNow.Has(k))
        {
            std::array<char, 8> direction{};
            SteeringRules::MoveName(direction.data(), direction.size(), static_cast<std::uint8_t>(k));
            shortOn += Acore::StringFormat(" {}:{:.1f}", direction.data(), store->reached[k]);
        }
    Pet const* pet = bot->GetPet();
    std::string const petText = pet && pet->IsInWorld() ? Acore::StringFormat("pet at {:.1f} yd, margin plus {:.1f} yd",
                                                                              bot->GetExactDist2d(pet), PetYards(bot))
                                                        : std::string("pet none");
    lines.push_back(Acore::StringFormat("[AW] {} steer last step: ground short{}; {}", bot->GetName(),
                                        shortOn.empty() ? std::string(" on none") : shortOn, petText));
    // Water (WM11): the rule of the last step, the bot's height and the room over it, the counters. A count that must
    // stay 0 makes the line an error to scenario.js
    if (store->waterSteps)
    {
        Swum const swum = SwumOf(bot);
        lines.push_back(Acore::StringFormat(
            "[AW] {} steer water: rule {} height {:.1f} room {:.1f} order's end {:.1f} steps {} changes {}; "
            "{} left the boxes {} raw moves {}",
            name, store->memory.water ? "water" : "land", bot->GetPositionZ(),
            swum.water ? swum.ceiling - bot->GetPositionZ() : 0.0f, decision.endZ, store->waterSteps,
            store->waterChanges, store->waterLeft || store->waterRaw ? "error," : "ok,", store->waterLeft,
            store->waterRaw));
    }
    // The commitment (AV.13): the bot's time, its quick back and forth since `begin`, and how long the test source's
    // withins were broken, by rank
    std::string brokenBy;
    for (std::size_t rank = 0; rank < store->testBrokenMs.size(); ++rank)
        if (store->testBrokenMs[rank])
            brokenBy +=
                Acore::StringFormat(" {}:{}", RankName(static_cast<std::uint8_t>(rank)), store->testBrokenMs[rank]);
    lines.push_back(Acore::StringFormat("[AW] {} steer keep: {} ms, quick {} in {} ms, broken ms{}", name,
                                        store->commitMs ? *store->commitMs : KeepsMs(botAI), store->quick.count,
                                        getMSTimeDiff(store->beginMs, store->lastStepMs),
                                        brokenBy.empty() ? std::string(" none") : brokenBy));
    // The watch (AS16): armed or not, the creatures with attention at its last step, its counters; the server's
    lines.push_back(Acore::StringFormat(
        "[AW] {} steer watch: armed {} attention {} arms {} steps {} armed {} ms wakes {}; server: watch steps {} "
        "armed {} ms wakes {} sights from picture {} rays {}",
        bot->GetName(), store->watching ? "yes" : "no", store->attention.count, store->watchArms, store->watchSteps,
        store->watchMs, store->watchWakes, watchStepsAll.load(), watchMsAll.load(), watchWakesAll.load(),
        sightPictureAll.load(), sightRaysAll.load()));
    // The walk source (AV4a): whether it holds, its answer, its questions, how often each answer began, the attacks
    // it opened and the time it held the bot; the server's
    lines.push_back(Acore::StringFormat(
        "[AW] {} steer walk: holds {} answer {} questions {} round {} attack {} wait {} give_up {} held {} ms; server: "
        "questions {} held {} ms",
        bot->GetName(), Walks(botAI) ? "yes" : "no", store->walkWord ? store->walkWord : "none", store->walkChoices,
        store->walkRounds, store->walkAttacks, store->walkWaits, store->walkBlocked, store->walkHeldMs,
        walkAsksAll.load(), walkHeldAll.load()));
    // WP67a: the players it keeps away from: near now, whether the walk's act is about them, since when they hold it
    // up, whether it goes past them, and straight on
    SteeringRules::ThreatStop const& stop = store->threatStop;
    lines.push_back(Acore::StringFormat("[AW] {} steer threats: near {} led {} held up {} ms past {} straight {}",
                                        bot->GetName(), store->threatMs ? "yes" : "no", store->threatLed ? "yes" : "no",
                                        stop.on ? getMSTimeDiff(stop.sinceMs, getMSTime()) : 0,
                                        stop.passes ? "yes" : "no", stop.straight ? "yes" : "no"));
    // The fight source (CF13c): armed, whether it holds entries, its rows' bits, the anchor and reach latched, fights
    // armed and steps that ran the rule
    lines.push_back(Acore::StringFormat(
        "[AW] {} steer fight: armed {} holds {} rows {} anchor {} reach {:.1f} fights {} steps {}", bot->GetName(),
        store->fightArmed ? "yes" : "no", SteeringRules::Holds(store->list, SourceValue(Source::Fight)) ? "yes" : "no",
        static_cast<unsigned>(store->fightAllow), store->fightAnchor, store->fightReach, store->fightsArmed,
        store->fightSteps));
    // The shift source (AU12a): whether it holds, its leads and steps with an entry; the server's asks
    lines.push_back(Acore::StringFormat(
        "[AW] {} steer shift: holds {} lead {} leads {} steps {}; server: asks {} most in a step {}", bot->GetName(),
        SteeringRules::Holds(store->list, SourceValue(Source::Shift)) ? "yes" : "no",
        store->shift && store->shift->state.lead.runs ? "yes" : "no", store->shiftLeads, store->shiftSteps,
        shiftAsksAll.load(), shiftAsksMost.load()));
    // The stand source (positioning VP14a): whether it holds, its stance and why, its place, the counters
    FightStandRules::State const stand = store->stand ? store->stand->state : FightStandRules::State{};
    lines.push_back(Acore::StringFormat(
        "[AW] {} steer stand: holds {} stance {} why {} place {:.1f} {:.1f} budget {:.1f} taken {} steps {} asked {} "
        "rays {} most in a step {} hides {}",
        bot->GetName(), SteeringRules::Holds(store->list, SourceValue(Source::Stand)) ? "yes" : "no",
        FightStandRules::WordOf(stand.stance), FightStandRules::WordOf(stand.why), stand.place.at.x, stand.place.at.y,
        NearBudget(botAI, store->fightRole), store->standTaken, store->standSteps, store->standAsked, store->standRays,
        store->standRaysMost, store->standHides));
    if (store->place)
    {
        static constexpr std::array<char const*, 4> WORDS{"none", "away", "coming", "there"};
        NamedPlaceRules::Named const& named = store->place->place;
        auto const held = PlaceHeld(botAI, static_cast<NamedBy>(store->place->owner));
        lines.push_back(Acore::StringFormat(
            "[AW] {} steer named: spot {:.1f} {:.1f} radius {:.1f} watch {} bot {} at {:.1f} yd", bot->GetName(),
            named.spot.x, named.spot.y, named.radius, named.hasWatch ? "yes" : "no",
            WORDS[static_cast<std::size_t>(held)], NamedPlaceRules::Yards(CellAt(bot), named.spot)));
    }
    if (!SteeringRules::Active(store->list))
        return lines;
    SteeringRules::Prepared const& prepared = last.prepared;
    for (std::size_t i = 0; i < prepared.entryCount; ++i)
        lines.push_back(Acore::StringFormat("[AW] {} steer entry {}: {}", bot->GetName(), i,
                                            EntryText(prepared.entries[i], last.report.entries[i])));
    return lines;
}

bool ParseFloat(std::vector<std::string_view> const& words, std::size_t& at, float& value)
{
    if (at >= words.size())
        return false;
    std::string const word(words[at++]);
    char* end = nullptr;
    value = std::strtof(word.c_str(), &end);
    return end && !*end;
}

bool ParseItems(std::vector<std::string_view> const& words, std::size_t at, Post& post)
{
    if (at < words.size() && words[at] == "free")
    {
        post.withAi = true;
        ++at;
    }
    if (at < words.size() && words[at] == "once")
    {
        float ms = 0.0f;
        ++at;
        if (!ParseFloat(words, at, ms) || ms <= 0.0f)
            return false;
        post.once = true;
        post.lapseMs = static_cast<std::uint32_t>(ms);
    }
    if (at < words.size() && words[at] == "keep")
    {
        float ms = 0.0f;
        ++at;
        if (!ParseFloat(words, at, ms) || ms < 0.0f)
            return false;
        post.commitMs = static_cast<std::uint32_t>(ms);
    }
    while (at < words.size())
    {
        Item item;
        std::string_view const what = words[at++];
        if (what == "place" || what == "away")
        {
            item.what = what == "place" ? Item::What::Place : Item::What::Away;
            if (!ParseFloat(words, at, item.a) || !ParseFloat(words, at, item.b) || !ParseFloat(words, at, item.c))
                return false;
        }
        else if (what == "farther" || what == "within" || what == "reach" || what == "beside" || what == "back")
        {
            item.what = what == "farther" || what == "back" ? Item::What::Farther : Item::What::Within;
            item.rank = what == "farther"  ? Rank::TestKeepOut
                        : what == "within" ? Rank::TestBand
                        : what == "reach"  ? Rank::FightReach
                        : what == "beside" ? Rank::FightPlace
                                           : Rank::FightBack;
            float entry = 0.0f;
            if (!ParseFloat(words, at, entry) || entry <= 0.0f || !ParseFloat(words, at, item.a))
                return false;
            item.entry = static_cast<std::uint32_t>(entry);
        }
        else if (what == "flee")
        {
            item.what = Item::What::Flee;
            item.rank = Rank::FlightHome;
            float entry = 0.0f;
            if (!ParseFloat(words, at, entry) || entry <= 0.0f)
                return false;
            item.entry = static_cast<std::uint32_t>(entry);
        }
        else if (what == "hold")
            item.what = Item::What::Hold;
        else
            return false;
        post.items.push_back(item);
    }
    return !post.items.empty() && post.items.size() <= SteeringRules::LIST_MAX;
}

// named <x> <y> <z> <radius> [<watch x> <y> <z>]: what a task's owner would hand in
bool ParseNamed(std::vector<std::string_view> const& words, std::size_t at, Post& post)
{
    std::array<float, 7> values{};
    std::size_t const count = words.size() - at;
    if (count != 4 && count != 7)
        return false;
    for (std::size_t i = 0; i < count; ++i)
        if (!ParseFloat(words, at, values[i]))
            return false;
    NamedPlace place;
    place.spot.Relocate(values[0], values[1], values[2]);
    place.radius = values[3];
    place.hasWatch = count == 7;
    place.watch.Relocate(values[4], values[5], values[6]);
    post.named = place;
    return true;
}
}  // namespace

void Recover(PlayerbotAI* botAI)
{
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot || !SteeringRules::Watches(WatchOf(botAI, bot, false)))
        return;
    Store& store = StoreOf(botAI);
    std::uint32_t const now = getMSTime();
    if (!store.watching)
        ArmStore(botAI, bot, store, now);
    if (SteeringRules::Holds(store.list, SourceValue(Source::Recover)))
        return;
    FillNear(botAI, bot, store, ROW_WATCH_READ);
    if (SteeringRules::AnyRestNear(WatcherOf(bot), store.units.data(), store.unitCount, true, false))
        Stay(botAI, bot, store, now);
}

void GuardRest(PlayerbotAI* botAI)
{
    Player* const bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot || !bot->IsAlive() || bot->IsInCombat() || Active(botAI) || !WorldPvp::LookForThreats(botAI).count)
        return;
    Store& store = StoreOf(botAI);
    FillNear(botAI, bot, store, ROW_WATCH_READ);
    if (SteeringRules::AnyRestNear(WatcherOf(bot), store.units.data(), store.unitCount, false, false))
        Stay(botAI, bot, store, getMSTime());
}

void WatchStand(PlayerbotAI* botAI)
{
    Store const* const store = botAI->steering.get();
    if (store && (store->watching || SteeringRules::Active(store->list)))
        return;
    Player* const bot = botAI->GetBot();
    if (SteeringRules::Stands(WatchOf(botAI, bot, !bot->movespline->Finalized())))
        ArmStore(botAI, bot, StoreOf(botAI), getMSTime());
}

Store* StoreForPull(PlayerbotAI* botAI, Player* bot)
{
    Store& store = StoreOf(botAI);
    if (!SteeringRules::Active(store.list) && !store.watching && !store.fightArmed && !store.place && !store.pull)
    {
        // Nothing of another map is left in it
        store.mapId = bot->GetMapId();
        store.instanceId = bot->GetInstanceId();
    }
    else if (store.mapId != bot->GetMapId() || store.instanceId != bot->GetInstanceId())
        return nullptr;
    if (!store.nearMs || getMSTimeDiff(store.nearMs, getMSTime()) > WalkChoiceRules::WATCH_MS)
        FillNear(botAI, bot, store, ROW_WATCH_READ);
    return &store;
}

bool HeldByThreat(PlayerbotAI* botAI, bool waits)
{
    Player* const bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot || (!waits && !botAI->steering))
        return false;
    Store& store = StoreOf(botAI);
    std::uint32_t const now = getMSTime();
    if (!SteeringRules::GoesPast(store.threatStop, bot->IsPvP(), true, now) && waits)
        HeldUp(botAI, bot, store, now);
    return store.threatStop.passes;
}

float KeepOutYards(Player const* bot) { return SteeringRules::AGGRO_MARGIN_YARDS + PetYards(bot); }

void Set(PlayerbotAI* botAI, Source source, Entry const* entries, std::size_t count, std::uint32_t lapseMs)
{
    Store& store = StoreOf(botAI);
    // An empty list takes the bot's map now: a store kept since entries on another map or instance must not empty the
    // new ones at the next update
    if (!SteeringRules::Active(store.list))
    {
        Player* bot = botAI->GetBot();
        store.mapId = bot->GetMapId();
        store.instanceId = bot->GetInstanceId();
    }
    SteeringRules::Replace(store.list, SourceValue(source), entries, count, getMSTime(), lapseMs);
    store.cleared = false;
    store.due = true;
    botAI->AddWork(BotWork::Steer);
}

void Clear(PlayerbotAI* botAI, Source source)
{
    if (!botAI->steering)
        return;
    SteeringRules::Clear(botAI->steering->list, SourceValue(source));
    if (source == Source::PvpFlight)
        botAI->steering->flightWay = FlightWay{};
    botAI->steering->cleared = !SteeringRules::Active(botAI->steering->list);
    botAI->steering->due = true;
}

void BeginFight(PlayerbotAI* botAI)
{
    Store& store = StoreOf(botAI);
    Player* bot = botAI->GetBot();
    if (!SteeringRules::Active(store.list))
    {
        store.mapId = bot->GetMapId();
        store.instanceId = bot->GetInstanceId();
    }
    ForgetFight(bot, store);
    if (!store.shift)
        store.shift = std::make_unique<ShiftStore>();
    store.walkGoal = SteeringRules::WalkGoal{};  // AU1: a fight's begin ends the named goal
    store.fightArmed = true;
    store.fightAllow = FightBit(FightRow::Danger);
    store.fightRole = RoleOf(bot);
    ++store.fightsArmed;
    store.due = true;
    botAI->AddWork(BotWork::Steer);
}

void EndFight(PlayerbotAI* botAI)
{
    Store* store = botAI->steering.get();
    if (!store || !store->fightArmed)
        return;
    DangerEndRow(botAI->GetBot(), *store, 2, getMSTime());
    ForgetFight(botAI->GetBot(), *store);
    store->cleared = !SteeringRules::Active(store->list);
    store->due = true;
    botAI->AddWork(BotWork::Steer);
}

bool FightAllow(PlayerbotAI* botAI, FightRow row, bool on, std::uint64_t anchorId, float reach, bool melee, bool beyond)
{
    Store* store = botAI->steering.get();
    if (!store || !store->fightArmed)
        return false;
    std::uint8_t const bit = FightBit(row);
    std::uint8_t const before = store->fightAllow;
    // AX16: a row that goes on, or goes to another target, waits for a step of its own
    if (!on || !(before & bit) || store->fightLatchTarget != botAI->GetBot()->GetTarget().GetRawValue())
        store->fightStepped = static_cast<std::uint8_t>(store->fightStepped & ~bit);
    if (!on)
        store->fightAllow = static_cast<std::uint8_t>(store->fightAllow & ~bit);
    else
    {
        // A latched row belongs to the target selected when it went on: rows of another target go first, with
        // their anchor and reach
        std::uint64_t const selected = botAI->GetBot()->GetTarget().GetRawValue();
        if (bit & FIGHT_LATCHED)
        {
            // I-FP7: a reach of the other kind on another anchor is refused; the action orders its own path
            FightPlaceRules::Latch latch = LatchOf(*store);
            if (!FightPlaceRules::Allow(latch, bit, selected, anchorId, reach, melee))
                return false;
            SetLatch(*store, latch);
        }
        else
            store->fightAllow = static_cast<std::uint8_t>(store->fightAllow | bit);
    }
    // CF.122: the grant of a melee reach the bot stands beyond refuses the casts a move breaks at once, so the pass
    // that decides the walk starts none (the step keeps it; a walk the bound ended stays ended)
    if (row == FightRow::Reach)
        store->fightWalkFirst = on && melee && beyond && !WalkGivenUpFor(*store, anchorId, reach);
    if (store->fightAllow == before)
        return true;
    store->due = true;
    botAI->AddWork(BotWork::Steer);
    return true;
}

FightPlaceRules::Mover FightMover(PlayerbotAI* botAI, FightRow row, std::uint64_t anchorId)
{
    Store const* store = botAI->steering.get();
    if (!store || !store->fightArmed ||
        (RowPathRuns(*store) && BotMotionRules::PathMoves(store->moves, BotMotion::Read(botAI))))
        return FightPlaceRules::Mover::Layer;
    bool const approach = row == FightRow::Reach;
    bool const back = row == FightRow::Back;
    FightPlaceRules::RowStep step;
    step.ran = approach ? anchorId && store->fightWhyAnchor == anchorId : (store->fightStepped & FightBit(row)) != 0;
    step.why = store->fightWhy;
    step.held = (store->fightHeld & FightBit(row)) != 0;
    step.closed = step.held && RowClosed(*store, back ? Rank::FightBack : Rank::FightPlace,
                                         back ? SteeringRules::Kind::FartherThan : SteeringRules::Kind::Within, 0);
    step.casting = store->fightSawCast;
    return FightPlaceRules::MoverOf(approach, step);
}

bool FightWantsPath(PlayerbotAI* botAI, std::uint64_t anchorId)
{
    return FightMover(botAI, FightRow::Reach, anchorId) == FightPlaceRules::Mover::Path;
}

bool FightRowPoint(PlayerbotAI* botAI, FightRow row,
                   std::function<bool(SteeringRules::Point3 at, std::uint64_t target)> const& reachable)
{
    Player* const bot = botAI->GetBot();
    Store& store = StoreOf(botAI);
    std::uint32_t const now = getMSTime();
    if (store.fightRowWayMs && getMSTimeDiff(store.fightRowWayMs, now) < FightPlaceRules::ROW_WAY_MS)
        return false;
    store.fightRowWayMs = std::max<std::uint32_t>(now, 1);
    FightPlaceRules::Facts f;
    f.role = store.fightRole;
    f.targetId = FightAnchor(bot, store);
    f.units = store.units.data();
    f.unitCount = store.unitCount;
    SteeringRules::Unit const* const target = FightPlaceRules::Find(f, f.targetId);
    if (!target)
        return false;
    f.reach = ReachNow(bot, store, target);
    f.inSpace = MeasuresInSpace(bot, target->z);
    float const z = bot->GetPositionZ();
    if (row == FightRow::Place)
    {
        if (!PlaceWantedNow(bot, f.role, f.targetId, f.groupAngle))
            return false;
        float radius = 0.0f;
        SteeringRules::Point const place = FightPlaceRules::PlaceCentre(f, *target, radius);
        return reachable({place.x, place.y, f.inSpace ? target->z : z}, 0);
    }
    Unit const* const enemy = BackEnemy(botAI);
    if (!enemy)
        return false;
    // The ring lies at the bot's height: a reach in space leaves this much of it there
    float const reach = f.inSpace ? FightPlaceRules::FlatReach(f.reach, 0.0f, z - target->z, 0.0f) : f.reach;
    SteeringRules::Point out;
    return FightPlaceRules::RingPick(
        {bot->GetPositionX(), bot->GetPositionY()}, {enemy->GetPositionX(), enemy->GetPositionY()},
        enemy->GetMeleeRange(bot), {target->x, target->y}, reach,
        [&](SteeringRules::Point at) { return reachable({at.x, at.y, z}, f.targetId); }, out);
}

bool FightWayWakes(PlayerbotAI* botAI, Movement::PointsArray const& path)
{
    Player* const bot = botAI->GetBot();
    Store const& store = StoreOf(botAI);
    FightPlaceRules::Facts f;
    f.petYards = BotOf(bot).petYards;
    f.targetId = FightAnchor(bot, store);
    if (Unit const* const enemy = BackEnemy(botAI))
        f.enemyId = enemy->GetGUID().GetRawValue();
    f.units = store.units.data();
    f.unitCount = store.unitCount;
    f.fightsUs = store.fightsUs.data();
    std::vector<SteeringRules::Point> way;
    way.reserve(path.size());
    for (G3D::Vector3 const& point : path)
        way.push_back({point.x, point.y});
    return FightPlaceRules::WayWakes(f, way.data(), way.size());
}

void FightPathMoving(PlayerbotAI* botAI, bool on, bool moved, bool forRow)
{
    Store* store = botAI->steering.get();
    if (!store || !store->fightArmed)
        return;
    store->fightPathing = on;
    BotMotionRules::Moves const now = BotMotion::Read(botAI);
    // An order from before the path's stays another's
    if (on)
        return BotMotionRules::TakeLaunch(store->moves, now);
    if (!moved)
        return;
    std::uint32_t const before = store->moves.pathLaunch;
    BotMotionRules::TakePath(store->moves, now);
    if (store->moves.pathLaunch == before)
        return;
    store->fightRowPath = forRow;
    // The layer's last stop is older than this path: a decision to stand stops the bot again
    store->stopped = false;
    // VP2: a path that starts into a harmful area waits before its first yard
    std::size_t const areas = FactAreas(*store);
    if (!areas || !(store->fightAllow & FightBit(FightRow::Danger)))
        return;
    std::array<SteeringRules::Point, FightPlaceRules::WAY_MAX> way{};
    std::size_t const count = PathAhead(botAI->GetBot(), way);
    SteeringRules::Unit const* target = nullptr;
    for (std::size_t i = 0; i < store->unitCount && !target; ++i)
        if (store->units[i].id == store->fightMemory.targetId)
            target = &store->units[i];
    if (!FightPlaceRules::PathWaits(store->fightMemory, store->facts.data(), areas, way.data(), count, target,
                                    getMSTime()))
        return;
    BreakPath(botAI, botAI->GetBot(), *store, true);
    store->fightWhy = FightPlaceRules::Why::Entries;
    store->due = true;
    botAI->AddWork(BotWork::Steer);
}

bool Sees(PlayerbotAI* botAI, Unit* unit)
{
    Store* store = botAI && unit ? botAI->steering.get() : nullptr;
    if (!store)
        return true;
    std::uint64_t const id = unit->GetGUID().GetRawValue();
    std::uint32_t const now = getMSTime();
    Store::Seen* memo = &store->seen[store->seen[1].id == id ? 1 : 0];
    if (memo->id == id && getMSTimeDiff(memo->ms, now) < SteeringRules::SIGHT_RECHECK_MS)
        return memo->yes;
    // a unit not among the last two takes the place of the one asked longer ago
    if (memo->id != id)
        memo = &store->seen[getMSTimeDiff(store->seen[0].ms, now) >= getMSTimeDiff(store->seen[1].ms, now) ? 0 : 1];
    memo->id = id;
    memo->ms = now;
    memo->yes = SeesToAct(botAI->GetBot(), unit);
    sightRaysAll.fetch_add(1, std::memory_order_relaxed);
    return memo->yes;
}

SteeringRules::GroundAnswer GroundFrom(Player* bot, float x, float y, float z, float angle, float yards)
{
    auto const ask = [bot](float x, float y, float z, float angle, float yards)
    {
        PathGenerator::StraightLine const line = PathGenerator::StraightStep(bot, G3D::Vector3(x, y, z), angle, yards);
        SteeringRules::GroundAnswer answer;
        if (line.ground == Acore::Straight::Ground::FLOOR)
            answer.status = SteeringRules::Ground::Floor;
        else if (line.ground == Acore::Straight::Ground::NO_FLOOR)
            answer.status = SteeringRules::Ground::NoFloor;
        answer.reached = line.yards;
        answer.endX = line.end.x;
        answer.endY = line.end.y;
        answer.endZ = line.end.z;
        return answer;
    };
    return SteeringRules::GroundAgain(x, y, z, angle, yards, ask);
}

bool ActsByCast(Player* bot, Unit const* unit) { return PlayerbotAI::IsRanged(bot) || bot->IsFriendlyTo(unit); }

bool SeesToAct(Player* bot, Unit const* unit)
{
    return bot->IsWithinLOSInMap(unit,
                                 ActsByCast(bot, unit) ? VMAP::ModelIgnoreFlags::M2 : VMAP::ModelIgnoreFlags::Nothing);
}

bool SeesFromPoint(Player* bot, float x, float y, float z, WorldObject const* target, bool castSight)
{
    return bot->GetMap()->isInLineOfSight(x, y, z + bot->GetCollisionHeight(), target->GetPositionX(),
                                          target->GetPositionY(), target->GetPositionZ() + target->GetCollisionHeight(),
                                          bot->GetPhaseMask(), LINEOFSIGHT_ALL_CHECKS,
                                          castSight ? VMAP::ModelIgnoreFlags::M2 : VMAP::ModelIgnoreFlags::Nothing);
}

bool SeesPoint(Player* bot, float x, float y, float z)
{
    float const eye = bot->GetCollisionHeight();
    return bot->GetMap()->isInLineOfSight(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ() + eye, x, y,
                                          z + eye, bot->GetPhaseMask(), LINEOFSIGHT_ALL_CHECKS,
                                          VMAP::ModelIgnoreFlags::Nothing);
}

Unit* BackEnemy(PlayerbotAI* botAI)
{
    Player* const bot = botAI->GetBot();
    std::uint64_t const enemy = BackNow(botAI, bot, StoreOf(botAI), getMSTime()).enemy;
    return enemy ? ObjectAccessor::GetUnit(*bot, ObjectGuid(enemy)) : nullptr;
}

bool LeapServes(Player* bot, Unit const* target, float x, float y)
{
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI || bot->HasUnitState(UNIT_STATE_CONTROLLED | UNIT_STATE_ROOT))
        return true;
    Store const& store = StoreOf(botAI);
    Unit const* const enemy = Flees(botAI, store) ? nullptr : BackEnemy(botAI);
    return !enemy || enemy == target ||
           FightPlaceRules::LeapServes(enemy->GetExactDist2d(x, y), enemy->GetMeleeRange(bot),
                                       target->GetExactDist2d(bot), target->GetExactDist2d(x, y),
                                       ReachNow(bot, store, nullptr));
}

bool EnemyCasts(Unit const* unit) { return unit->IsNonMeleeSpellCast(false, false, true); }

bool HeldNear(Player* bot, Unit* enemy)
{
    return enemy && enemy->IsPlayer() && (enemy->isFrozen() || enemy->HasRootAura()) &&
           bot->GetExactDist2d(enemy) < FightPlaceRules::HELD_YARDS;
}

void NoteTooClose(PlayerbotAI* botAI)
{
    Store& store = StoreOf(botAI);
    store.fightTooClose = true;
    store.fightTooCloseMs = getMSTime();
}

// AX20: the cast that slows its target is off, the slow not yet on it
void NoteSlowFlight(Player* caster, Spell* spell)
{
    SpellInfo const* const info = spell->GetSpellInfo();
    if (info->IsChanneled() || !info->HasAura(SPELL_AURA_MOD_DECREASE_SPEED) || info->GetDuration() <= 0)
        return;
    Unit const* const target = spell->m_targets.GetUnitTarget();
    PlayerbotAI* const botAI = target && target != caster ? GET_PLAYERBOT_AI(caster) : nullptr;
    Store* const store = botAI ? botAI->steering.get() : nullptr;
    if (!store)
        return;
    Aura const* const aura = target->GetAura(info->Id, caster->GetGUID());
    store->slowFlight = {target->GetGUID().GetRawValue(), info->Id, info->GetDuration(), aura ? aura->GetDuration() : 0,
                         getMSTime()};
}

void NoteCastDone(Player* caster, Spell* spell)
{
    NoteSlowFlight(caster, spell);
    bool const channel = spell->GetSpellInfo()->IsChanneled();
    if (!channel && spell->GetCastTime() <= 0)
        return;
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(caster);
    Store* const store = botAI ? botAI->steering.get() : nullptr;
    if (!store || !store->kiteEnemy || store->kiteWalks)
        return;
    if (channel)
    {
        store->kiteChannel = true;
        return;
    }
    Unit const* const enemy = ObjectAccessor::GetUnit(*caster, ObjectGuid(store->kiteEnemy));
    float const apart = enemy ? enemy->GetExactDist2d(caster) : 0.0f;
    KiteEndRow(
        caster, *store,
        FightPlaceRules::KiteEnds(false, enemy != nullptr, enemy && apart <= enemy->GetMeleeRange(caster), true, 0),
        apart);
}

bool NeedsDistance(PlayerbotAI* botAI, std::uint32_t nowMs)
{
    Store const* store = botAI->steering.get();
    return store && store->fightTooClose &&
           getMSTimeDiff(store->fightTooCloseMs, nowMs) <= FightPlaceRules::TOO_CLOSE_MS;
}

void FightRoleReach(PlayerbotAI* botAI, std::uint32_t node)
{
    Store* store = botAI->steering.get();
    if (!store || !store->fightArmed)
        return;
    FightPlaceRules::Latch latch = LatchOf(*store);
    FightPlaceRules::RoleReach(latch);
    SetLatch(*store, latch);
    if (EventLog::Wanted(EventLog::EventType::Steer))
        EventLog::Emit(botAI->GetBot(), EventLog::EventType::Steer, "reach role", node, 0);
    store->due = true;
    botAI->AddWork(BotWork::Steer);
}

void FightRowVetoed(PlayerbotAI* botAI, FightRow row, Multiplier* by)
{
    Store const* store = botAI->steering.get();
    if (!store || !store->fightArmed || !EventLog::Wanted(EventLog::EventType::Steer))
        return;
    std::string const text = "row veto " + (by ? by->getName() : std::string("unknown"));
    EventLog::Emit(botAI->GetBot(), EventLog::EventType::Steer, text.c_str(), static_cast<std::uint32_t>(row), 0);
}

bool FightRowOn(PlayerbotAI* botAI, FightRow row)
{
    Store const* store = botAI->steering.get();
    return store && store->fightArmed && (store->fightAllow & FightBit(row));
}

bool FightWalkFirst(PlayerbotAI* botAI)
{
    Store const* store = botAI->steering.get();
    return store && store->fightArmed && store->fightWalkFirst;
}

bool MoveBreaks(SpellInfo const* info, std::int32_t castMs)
{
    return (castMs > 0 && (info->InterruptFlags & SPELL_INTERRUPT_FLAG_MOVEMENT)) ||
           (info->IsChanneled() && (info->ChannelInterruptFlags & AURA_INTERRUPT_FLAG_MOVE));
}

void FightMoveRefused(PlayerbotAI* botAI, SpellInfo const* info)
{
    Store* store = botAI->steering.get();
    if (!store || !store->fightArmed)
        return;
    // VP17: a hold would rank above the hide and keep the bot in the cast
    std::uint32_t const now = getMSTime();
    // VP21: round an obstacle the bot stops for it once the chaser is far enough
    // ... and the walk on free feet ends for it at once (pvp-2 VZ4a)
    bool const walks =
        store->stand && store->stand->walks && store->stand->state.stance == FightStandRules::Stance::Feet;
    if (walks)
    {
        store->due = true;
        botAI->AddWork(BotWork::Steer);
    }
    if (store->stand && (store->stand->walks || store->stand->state.stance == FightStandRules::Stance::Circle))
    {
        store->stand->castWantedMs = FightStandRules::Stamp(now);
        store->stand->castLengthMs = CastLength(botAI->GetBot(), info);
        store->stand->castWantedId = info->Id;
    }
    if ((store->stand && FightStandRules::LeavesNoHold(store->stand->state.stance, store->stand->holds,
                                                       store->stand->castsUntilMs != 0)) ||
        LeadDue(botAI, info))
        return;
    // That walk is no step between two casts: the bot is held, else the fight's reach or a step back takes its feet
    if (!walks && SteeringRules::Active(store->list) &&
        FightPlaceRules::StepGoesFirst(store->fightCastWait, store->last.decision.move, store->memory.broken,
                                       store->memory.worstRank, now))
        return;
    store->fightRefused = true;
    store->fightRefusedServes = false;
    store->fightRefusedMs = now;
    store->due = true;
    botAI->AddWork(BotWork::Steer);
}

bool WalkEndsForControl(PlayerbotAI* botAI)
{
    Store const* const store = botAI->steering.get();
    return store && store->fightArmed && store->stand &&
           FightStandRules::EndsForControl(store->stand->state, store->stand->walks,
                                           Tune::Value(botAI, Tune::Key::FeetBar, botAI->GetBot()->InArena()));
}

bool CastsOnceItStands(PlayerbotAI* botAI, std::uint32_t spellId, Unit* target)
{
    Store* const store = botAI->steering.get();
    Player* const bot = botAI->GetBot();
    SpellInfo const* const info = spellId && target ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
    if (!store || !store->stand || !info || !MoveBreaks(info, info->CalcCastTime(bot)))
        return false;
    // The cast check lets one out of range through, for a walk into it
    float const range = info->GetMaxRange(info->IsPositive(), bot);
    if (target != bot && range > 0.0f && !bot->IsWithinCombatRange(target, range))
        return false;
    CombatTally::CastRefusal const refusal = botAI->castRefusal;
    store->stand->asksStanding = true;
    bool const casts = botAI->CanCastSpell(spellId, target);
    store->stand->asksStanding = false;
    botAI->castRefusal = refusal;
    return casts;
}

void CastWishRefused(PlayerbotAI* botAI, Action* action)
{
    constexpr float STOP_SECONDS = 0.15f;  // the bot runs on through the global cooldown and stops just before its end
    Store* const store = botAI->steering.get();
    if (!store || !store->fightArmed || !store->stand || !store->stand->walks ||
        store->stand->state.stance != FightStandRules::Stance::Feet || CastWanted(*store->stand, getMSTime()))
        return;
    Player* const bot = botAI->GetBot();
    if (!bot->isMoving() || GlobalLeft(bot) > STOP_SECONDS)
        return;
    std::uint32_t spellId = CombatTrace::SpellOf(botAI, action);
    if (!spellId && WalkEndsForControl(botAI))
        if (TeamCcAction const* const control = dynamic_cast<TeamCcAction*>(action))
            spellId = control->SpellId();
    if (!spellId || !CastsOnceItStands(botAI, spellId, action->GetTarget()))
        return;
    FightMoveRefused(botAI, sSpellMgr->GetSpellInfo(spellId));
    store->fightRefusedServes = true;
}

bool WalkHasPlace(PlayerbotAI* botAI)
{
    Store* const store = botAI->steering.get();
    if (!store || !store->fightArmed || !store->stand || !store->stand->walks || store->stand->attackIgnored ||
        store->stand->needsBar)
        return false;
    StandStore& stand = *store->stand;
    Player* const bot = botAI->GetBot();
    std::uint32_t const now = getMSTime();
    FeetSeen seen;
    seen.foeCount = FoesNow(bot, seen.foes);
    SteeringRules::Bot const me = BotOf(bot);
    FightStandRules::Facts f;
    f.nowMs = now;
    f.at = {me.x, me.y};
    f.role = store->fightRole;
    f.feet.enemies = {seen.enemies.data(),
                      FightStandRules::EnemiesOf(std::span<FightStandRules::Foe const>{seen.foes.data(), seen.foeCount},
                                                 seen.enemies)};
    // first what costs nothing: who attacks, and whether any of them can follow
    bool attacked = false;
    for (std::size_t i = 0; i < f.feet.enemies.size(); ++i)
    {
        FreeFeetRules::Enemy const& enemy = f.feet.enemies[i];
        if (!enemy.melee || !enemy.attacks)
            continue;
        Player const* const attacker = ObjectAccessor::GetPlayer(*bot, ObjectGuid(seen.foes[i].id));
        if (!attacker || (FreeFeetRules::InReach(enemy, f.at) && CanMove(attacker) &&
                          !attacker->HasAuraType(SPELL_AURA_MOD_DECREASE_SPEED)))
            return false;
        attacked = true;
    }
    if (!attacked)
        return false;
    bool const heals = f.role == FightPlaceRules::Role::Healer;
    float const reach = ReachNow(bot, *store, nullptr);
    seen.patient = !heals          ? OwnHealerNow(bot, *store, now)
                   : stand.patient ? ObjectAccessor::GetPlayer(*bot, ObjectGuid(stand.patient))
                                   : nullptr;
    seen.target = heals ? nullptr : StandTarget(botAI, bot, *store);
    if (seen.patient)
        f.feet.patient = {true, PointOf(seen.patient), heals ? reach : sPlayerbotAIConfig.HealDistance};
    if (seen.target)
        f.feet.target = {true, PointOf(seen.target), reach};
    std::vector<FightCoverRules::Circle> const shut = StandShut(botAI, bot, *store, me, now);
    // the step's own look is not put off by this one
    std::uint32_t const waysMs = stand.waysMs;
    std::size_t rays = 0;
    FeetWays(bot, *store, seen, shut, now, rays, f);
    stand.waysMs = waysMs;
    return FreeFeetRules::Choose(f.feet, FightStandRules::FeetMemory(f, stand.state), f.at, now) != nullptr;
}

bool AsksAsStanding(PlayerbotAI const* botAI)
{
    Store const* const store = botAI->steering.get();
    return store && store->stand && store->stand->asksStanding;
}

bool StopsForCast(PlayerbotAI const* botAI)
{
    Store const* const store = botAI->steering.get();
    if (!store || !store->stand || !store->stand->walks)
        return false;
    StandStore const& stand = *store->stand;
    std::uint32_t const now = getMSTime();
    return FightStandRules::KeepsCastsBack(
        stand.state, CastWanted(stand, now) != 0,
        stand.castTurnsMs ? getMSTimeDiff(stand.castTurnsMs, now) : FightPlaceRules::NEVER_MS,
        sPlayerbotAIConfig.NaturalFacing.CastRetryMs);
}

void NoteCastTurns(PlayerbotAI* botAI)
{
    Store* const store = botAI->steering.get();
    if (store && store->stand && store->stand->walks)
        store->stand->castTurnsMs = FightStandRules::Stamp(getMSTime());
}

bool LeadDue(PlayerbotAI* botAI, SpellInfo const* info)
{
    Store const* const store = botAI ? botAI->steering.get() : nullptr;
    return store && store->fightArmed && store->shift && store->fightRole != FightPlaceRules::Role::Ranged &&
           store->fightRole != FightPlaceRules::Role::Healer && !info->IsPositive() &&
           FightShiftRules::LeadDue(store->shift->state, getMSTime());
}

bool StepsBetweenCasts(PlayerbotAI* botAI)
{
    Store const* store = botAI->steering.get();
    return store && FightMoves(botAI) &&
           FightPlaceRules::StepsBetweenCasts(store->last.decision.move, store->memory.broken, store->memory.worstRank);
}

bool FightMoves(PlayerbotAI* botAI)
{
    Store const* store = botAI->steering.get();
    return store &&
           (SteeringRules::Holds(store->list, SourceValue(Source::Fight)) ||
            SteeringRules::Holds(store->list, SourceValue(Source::Shift)) ||
            SteeringRules::Holds(store->list, SourceValue(Source::Stand))) &&
           BotMotion::LayerMoves(botAI);
}

bool InKnownArea(PlayerbotAI const* botAI, float x, float y)
{
    Store const* store = botAI ? botAI->steering.get() : nullptr;
    if (!store)
        return false;

    for (std::size_t i = 0; i < FactAreas(*store); ++i)
    {
        float const dx = x - store->facts[i].x;
        float const dy = y - store->facts[i].y;
        float const reach = store->facts[i].radius + FightPlaceRules::DANGER_MARGIN_YARDS;
        if (dx * dx + dy * dy <= reach * reach)
            return true;
    }
    return false;
}

void SetFlightWay(PlayerbotAI* botAI, FlightWay const& way) { StoreOf(botAI).flightWay = way; }

bool RunsFlightWay(PlayerbotAI const* botAI) { return botAI && botAI->steering && botAI->steering->flightWay.Runs(); }

bool FleesPlayers(PlayerbotAI const* botAI)
{
    return botAI && botAI->steering && SteeringRules::Holds(botAI->steering->list, SourceValue(Source::PvpFlight));
}

SteeringRules::Report const* Read(PlayerbotAI const* botAI)
{
    return botAI->steering ? &botAI->steering->last.report : nullptr;
}

bool Active(PlayerbotAI const* botAI) { return botAI->steering && SteeringRules::Active(botAI->steering->list); }

// Unit::IsUnderWater answers yes under lava and slime too; only water and ocean set a player's IsInWater
bool UnderSurface(Player const* bot) { return bot->IsInWater() && bot->IsUnderWater(); }

bool MeasuresInSpace(Player const* bot, float unitZ) { return InSpace(bot, SwumOf(bot), unitZ); }

bool UnderUncharted(Player const* bot)
{
    if (!UnderSurface(bot))
        return false;
    Acore::WaterBoxes::Water const* const water = bot->GetMap()->GetMapCollisionData().GetWater();
    return !water || !InBoxes(*water, {bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()}, true);
}

std::optional<AirYards> YardsToAir(Player* bot)
{
    std::optional<AirWay> const air = AirFrom(bot, SwumOf(bot));
    return air ? std::optional(air->way) : std::nullopt;
}

bool WishAir(PlayerbotAI* botAI)
{
    Player* const bot = botAI->GetBot();
    Swum const swum = SwumOf(bot);
    std::optional<AirWay> const air = CannotOrder(bot) ? std::nullopt : AirFrom(bot, swum);
    if (!air)
    {
        DropAir(botAI);
        return false;
    }
    Entry const entry = AirEntry(*air, swum);
    // A wish that goes on is only renewed: a step out of turn at every tick of the AI would be one step a tick
    if (botAI->steering && SteeringRules::Holds(botAI->steering->list, SourceValue(Source::Breath)))
        SteeringRules::Replace(botAI->steering->list, SourceValue(Source::Breath), &entry, 1, getMSTime(),
                               SteeringRules::LAPSE_CAP_MS);
    else
        Set(botAI, Source::Breath, &entry, 1, SteeringRules::LAPSE_CAP_MS);
    return true;
}

void DropAir(PlayerbotAI* botAI)
{
    if (botAI->steering && SteeringRules::Holds(botAI->steering->list, SourceValue(Source::Breath)))
        Clear(botAI, Source::Breath);
}

bool HeldByFlight(PlayerbotAI const* botAI) { return botAI->steering && HoldsFlight(botAI->steering->list); }

std::string Sources(PlayerbotAI const* botAI)
{
    return Active(botAI) ? SourceWords(botAI->steering->list).substr(1) : std::string();
}

char const* LayerState(PlayerbotAI const* botAI)
{
    return Active(botAI) ? StateWord(botAI->steering->last.report.state) : nullptr;
}

LastStep LastStepOf(PlayerbotAI const* botAI)
{
    Store const* store = botAI ? botAI->steering.get() : nullptr;
    if (!store || !store->lastStepMs)
        return {};
    return {StateWord(store->last.report.state), store->lastStepMs, store->hold, store->walkBeginMs};
}

bool Walks(PlayerbotAI const* botAI)
{
    return botAI && botAI->steering && SteeringRules::Holds(botAI->steering->list, SourceValue(Source::Walk));
}

std::uint64_t RunsPast(PlayerbotAI* botAI, std::vector<WayRoundRules::Spot>& ahead)
{
    if (!Walks(botAI) || !botAI->steering->way)
        return 0;
    WayStore const& way = *botAI->steering->way;
    if (way.state.answer != WalkChoiceRules::Answer::RunPast)
        return 0;
    Player const* const bot = botAI->GetBot();
    WayRouteRules::Route const rest =
        WayRouteRules::Rest(way.route, {bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()});
    ahead.assign(rest.points.begin(), rest.points.begin() + static_cast<std::ptrdiff_t>(rest.count));
    return way.state.creature;
}

bool Pulls(PlayerbotAI const* botAI) { return botAI && botAI->steering && PullRuns(*botAI->steering); }

bool WayClosed(PlayerbotAI const* botAI, std::uint64_t unit)
{
    return botAI && botAI->steering && unit &&
           RowClosed(*botAI->steering, Rank::FightReach, SteeringRules::Kind::Within, unit);
}

std::vector<TravelLegs::LandingCircle> LandingCircles(PlayerbotAI* botAI)
{
    std::vector<TravelLegs::LandingCircle> found;
    Player* const bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot || !bot->IsInWorld())
        return found;
    Store& store = StoreOf(botAI);
    FillNear(botAI, bot, store, ROW_WATCH_READ);
    Awareness::LookNow(botAI);
    std::uint32_t const now = getMSTime();
    WayStore around;
    WayRoundRules::Input in;
    in.bot = {bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    in.goal = in.bot;
    in.speed = std::max(bot->GetSpeed(MOVE_RUN), 1.0f);
    ReadCircles(botAI, bot, store, WantedOf(store, TargetsOf(botAI, bot)), around, in, now);
    in.circles = around.circles.data();
    in.circleCount = around.circleCount;
    MarkCircles(botAI, bot, store, around, in, now);
    for (std::size_t c = 0; c < around.circleCount; ++c)
    {
        WayRoundRules::Circle const& circle = around.circles[c];
        if (circle.entry == WayRoundRules::Entry::Fight || ((around.noted | around.players) >> c & 1u))
            continue;
        found.push_back({circle.at.x, circle.at.y, circle.at.z, circle.radius, circle.bandYards});
    }
    return found;
}

bool BeginPull(PlayerbotAI* botAI, std::uint64_t target)
{
    Store* const store = botAI ? botAI->steering.get() : nullptr;
    Player* const bot = botAI ? botAI->GetBot() : nullptr;
    if (!store || !store->pull || !bot)
        return false;
    if (PullRuns(*store))
        return store->pull->act.id == target;
    if (!StoreForPull(botAI, bot) || !BeginAct(botAI, bot, *store, target))
        return false;
    std::uint32_t const now = getMSTime();
    if (!SteeringRules::Holds(store->list, SourceValue(Source::Walk)))
        store->walkBeginMs = now;
    store->hold = SteeringRules::WalkHold::None;
    store->blockedMs = 0;
    store->threatLed = false;
    store->walkWord = "pull";
    store->walkCreature = target;
    // The first step of the layer has the way
    SetPull(botAI, *store, {bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()}, target, now);
    store->due = true;
    botAI->AddWork(BotWork::Steer);
    return true;
}

std::uint64_t AttackOnWay(PlayerbotAI const* botAI)
{
    return botAI && botAI->steering ? botAI->steering->walkAttack : 0;
}

void NoteWalkEnd(PlayerbotAI* botAI, float orderX, float orderY, float endX, float endY, float endZ,
                 Position const& place)
{
    StoreOf(botAI).walkEnd = {
        {orderX, orderY}, {endX, endY}, true, endZ, {place.GetPositionX(), place.GetPositionY()}, place.GetPositionZ()};
}

void WalkGoesTo(PlayerbotAI* botAI, Position const& place)
{
    Store* const store = botAI ? botAI->steering.get() : nullptr;
    if (!store || !store->way || !store->way->route.noted || PullRuns(*store) ||
        !SteeringRules::Holds(store->list, SourceValue(Source::Walk)))
        return;
    Unit const* const unit = store->way->endUnit ? botAI->GetUnit(ObjectGuid(store->way->endUnit)) : nullptr;
    WayRoundRules::Spot at;
    if (unit)
        at = {unit->GetPositionX(), unit->GetPositionY(), unit->GetPositionZ()};
    if (WayRouteRules::SameEnd(store->way->route.place,
                               {place.GetPositionX(), place.GetPositionY(), place.GetPositionZ()},
                               unit ? &at : nullptr))
        return;
    store->way.reset();
    store->blockedMs = 0;
    // At once: an end at the next update would clear "last movement" under the caller's new order
    Withdraw(botAI, botAI->GetBot(), *store, "other_end", getMSTime());
}

bool GoneRound(PlayerbotAI* botAI, float x, float y)
{
    Store const* const store = botAI ? botAI->steering.get() : nullptr;
    if (!store || (!store->roundMs && !store->threatMs))
        return false;
    Player* const bot = botAI->GetBot();
    std::uint32_t const now = getMSTime();
    SteeringRules::Point const at{x, y};
    if (store->roundMs && getMSTimeDiff(store->roundMs, now) < SteeringRules::THREAT_FREE_MS &&
        SteeringRules::LeftBehind(store->kept, {bot->GetPositionX(), bot->GetPositionY()}, at))
        return true;
    if (!store->threatMs || getMSTimeDiff(store->threatMs, now) > THREATS_READ_MS)
        return false;
    float const pet = PetYards(bot);
    return std::any_of(store->units.begin(), store->units.begin() + store->unitCount,
                       [&](SteeringRules::Unit const& unit) { return SteeringRules::Covers(unit, at, pet); });
}

void NoteWalkGoal(PlayerbotAI* botAI, ObjectGuid goal)
{
    if (!botAI || !goal)
        return;
    StoreOf(botAI).walkGoal = {goal.GetRawValue(), getMSTime()};
}

void NoteWalkBeside(PlayerbotAI* botAI, ObjectGuid unit)
{
    if (botAI && unit)
        SteeringRules::NameBeside(StoreOf(botAI).walkBeside, unit.GetRawValue());
}

void ForgetWalkBeside(PlayerbotAI* botAI)
{
    if (Store* const store = botAI ? botAI->steering.get() : nullptr)
        store->walkBeside = {};
}

void NoteRefusedAttack(PlayerbotAI* botAI, Unit const* target, char const* why)
{
    Store* store = botAI ? botAI->steering.get() : nullptr;
    if (!store || !target)
        return;
    Player* bot = botAI->GetBot();
    // AT62: one out of sight stays chosen (the walk asked the sight first; the door's may differ by then)
    if (std::string_view const word(why); word == "los" || word == "sight")
    {
        NoteChosen(bot, *store, target, "no_sight", getMSTime());
        return;
    }
    std::uint64_t const guid = target->GetGUID().GetRawValue();
    if (!SteeringRules::TakeRefusedRow(store->walkRefused, guid, why, getMSTime()))
        return;
    WalkRow(bot, *store, "refused", why, bot->GetExactDist2d(target), guid);
}

// The caller of the walk the layer holds ends it: the bot stops and is the AI's again
static void EndTakenWalk(PlayerbotAI* botAI, Store& store, std::uint32_t now)
{
    WalkRow(botAI->GetBot(), store, "back", "taken", static_cast<float>(getMSTimeDiff(store.walkBeginMs, now)), 0);
    // The walk's own order still runs when the caller takes the give-up before the layer's first step under the hold
    // stopped it: left running, it walks at the creature until the next look gives up a second time (AV.38)
    if (Player* bot = botAI->GetBot(); !Carried(bot))
    {
        NoteLayerStop(botAI, bot, store);
        bot->StopMoving();
        ++store.stops;
    }
    store.hold = SteeringRules::WalkHold::None;
    store.walkWord = nullptr;
    Clear(botAI, Source::Walk);
}

// The give-up is taken by the owner of its walk. False: it was too old
static bool TakeGiveUp(PlayerbotAI* botAI, Store* store, std::uint32_t now)
{
    bool const fresh = getMSTimeDiff(store->blockedMs, now) <= SteeringRules::BLOCKED_HOLD_MS;
    store->blockedMs = 0;
    // The walk ends here. A stamp nobody took in time, as before a fight, ends nothing: the walk's state goes on
    if (fresh || store->hold == SteeringRules::WalkHold::Blocked)
        store->way.reset();
    if (store->hold == SteeringRules::WalkHold::Blocked && SteeringRules::Holds(store->list, SourceValue(Source::Walk)))
        EndTakenWalk(botAI, *store, now);
    return fresh;
}

std::uint32_t HearsBlocked(PlayerbotAI* botAI, std::uint64_t goal)
{
    if (!botAI)
        return 0;
    Store& store = StoreOf(botAI);
    store.heardOrder = {LastOrder(botAI).launch, goal};
    return store.heardOrder.launch;
}

// AY5: the give-up wakes the bot, so the walk's owner asks at once
bool WalkBlocked(PlayerbotAI* botAI, std::uint32_t launch, std::uint64_t goal, std::vector<BlockedWay::Spot>* shut)
{
    Store* const store = botAI ? botAI->steering.get() : nullptr;
    if (!store || !store->blockedMs || !WalkRules::IsOf(store->walkOrder, {launch, goal}) ||
        !TakeGiveUp(botAI, store, getMSTime()))
        return false;
    if (shut)
        shut->assign(store->walkShut.begin(), store->walkShut.begin() + store->walkShutCount);
    return true;
}

bool AttackBlocked(PlayerbotAI const* botAI, std::uint64_t unit)
{
    Store const* const store = botAI ? botAI->steering.get() : nullptr;
    // A fight ends the hold but leaves the stamp
    return store && unit && store->hold == SteeringRules::WalkHold::Blocked && store->blockedMs &&
           store->blockedReader != SteeringRules::GiveUpReader::None && store->heardOrder.goal == unit;
}

std::uint32_t AwaitedGiveUp(PlayerbotAI const* botAI)
{
    Store const* const store = botAI->steering.get();
    return store && store->hold == SteeringRules::WalkHold::Blocked ? store->walkBlocked : 0;
}

void EndTurn(PlayerbotAI* botAI, std::uint32_t asked)
{
    if (asked && botAI->steering)
        SteeringRules::EndTurn(botAI->steering->blockedReader, asked, AwaitedGiveUp(botAI));
}

std::uint64_t WalkCreature(PlayerbotAI const* botAI)
{
    return botAI && botAI->steering ? botAI->steering->walkCreature : 0;
}

WayHeld WayHeldOf(PlayerbotAI const* botAI, Position const& end, std::uint32_t sinceMs)
{
    Store const* const store = botAI ? botAI->steering.get() : nullptr;
    // A pull it began for the way runs on to its fight
    if (!store || PullRuns(*store))
        return {};
    WayRoundRules::Spot const place{end.GetPositionX(), end.GetPositionY(), end.GetPositionZ()};
    WayHeld held;
    held.waits = store->hold == SteeringRules::WalkHold::Wait && store->way && Walks(botAI) &&
                 WayRouteRules::SameEnd(store->way->route.goal, place, nullptr);
    held.searching = held.waits && store->way->toldWhy == WalkChoiceRules::Why::CutShort;
    held.fought = store->foughtMs && getMSTimeDiff(sinceMs, store->foughtMs) <= getMSTimeDiff(sinceMs, getMSTime()) &&
                  WayRouteRules::SameEnd(store->foughtEnd, place, nullptr);
    return held;
}

void LeaveWalk(PlayerbotAI* botAI, Position const& end)
{
    Store* const store = botAI ? botAI->steering.get() : nullptr;
    if (!store || !store->way || !Walks(botAI) ||
        !WayRouteRules::EndsAt(store->way->route, {end.GetPositionX(), end.GetPositionY(), end.GetPositionZ()}))
        return;
    store->way.reset();
    EndTakenWalk(botAI, *store, getMSTime());
}

SteeringRules::AttentionList const* Attention(PlayerbotAI const* botAI)
{
    Store const* store = botAI->steering.get();
    return store && store->watching && !SteeringRules::Active(store->list) ? &store->attention : nullptr;
}

bool Refuses(PlayerbotAI* botAI, Raw raw, std::string_view name)
{
    if (RefusesOrder(botAI, raw, name))
        return true;
    // FP3: the AI's move or stop goes through, and the door records none of this kind
    Store* const store = botAI ? botAI->steering.get() : nullptr;
    if (store && (store->fightArmed || store->place) && IsWalk(raw) && !store->fightPathing)
    {
        if (store->dangerFromMs)
            BotMotion::NoteStopper(botAI, *botAI->GetBot());
        BotMotionRules::TakeAsked(store->moves, BotMotion::Walks(*botAI->GetBot()), getMSTime());
    }
    return false;
}

bool RefusesOrder(PlayerbotAI* botAI, Raw raw, std::string_view name)
{
    if (!botAI)
        return false;
    Store* store = botAI->steering.get();
    // AZ20b: a bot led off that only stood goes where its walk leads; the walk's own watch reads the way
    if (store && EndsStandStay(store->list, store->standCause != 0, raw))
    {
        SteeringRules::Clear(store->list, SourceValue(Source::Recover));
        store->cleared = true;
        End(botAI, botAI->GetBot(), *store, EndWhy::Cleared);
    }
    bool const hides =
        store && store->stand && FightStandRules::HoldsBot(store->stand->state.stance) && store->stand->holds;
    if (!store || !RefusesRaw(store->list, store->watching, raw, hides))
    {
        if (store && store->stand && raw == Raw::Order)
            NoteOrder(botAI, name);
        else if (store && store->stand && raw == Raw::Own)
            store->stand->orders.Own();
        Arm(botAI, raw);
        return false;
    }
    if (raw == Raw::Turn && botAI->GetBot()->movespline->Finalized())
        return false;
    ++botAI->steering->refusedRaw;
    refusedRawAll.fetch_add(1, std::memory_order_relaxed);
    return true;
}

bool Refuses(Player* bot, Raw raw) { return bot && Refuses(GET_PLAYERBOT_AI(bot), raw); }

void NoteOrder(PlayerbotAI* botAI, std::string_view name)
{
    Store* const store = botAI ? botAI->steering.get() : nullptr;
    if (!store || !store->stand)
        return;
    store->stand->orders.Note();
    store->stand->orderName = name;
    if (store->stand->state.stance != FightStandRules::Stance::Open)
        store->due = true;
}

bool HoldPlace(PlayerbotAI* botAI, NamedBy owner, NamedPlace const& place)
{
    Player* const bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot || !bot->IsInWorld() || !bot->IsAlive() || bot->IsBeingTeleported())
        return false;
    Store& store = StoreOf(botAI);
    if (store.place && NamedPlaceRules::Over(*store.place, true, bot->GetMapId(), bot->GetInstanceId()))
        ForgetPlace(bot, store);
    if (!NamedPlaceRules::MayName(store.place.get(), static_cast<std::uint8_t>(owner)))
        return false;
    auto const cell = [](Position const& at)
    { return FightCoverRules::Cell{at.GetPositionX(), at.GetPositionY(), at.GetPositionZ()}; };
    NamedPlaceRules::Named const named =
        NamedPlaceRules::Tidy({cell(place.spot), place.radius, place.hasWatch, cell(place.watch)});
    if (store.place && NamedPlaceRules::Same(store.place->place, named))
        return true;
    // Moved a little: no stop and no new search, the next step judges the stand by the new one
    if (store.place && NamedPlaceRules::Slides(store.place->place, named))
    {
        store.place->place = named;
        if (store.stand)
        {
            store.stand->sightMs = 0;
            store.stand->exitKept = store.stand->outKept = {};
        }
        return true;
    }
    if (!store.fightArmed && !store.place)
        BotMotionRules::Begin(store.moves, BotMotion::Read(botAI));
    ForgetPlace(bot, store);
    // What the bot did before, a hide too, was for another task
    if (store.stand)
        store.stand->orderName = "place";
    ForgetStand(bot, store, FightStandRules::End::Order);
    if (!SteeringRules::Active(store.list))
    {
        store.mapId = bot->GetMapId();
        store.instanceId = bot->GetInstanceId();
    }
    store.place = std::make_unique<NamedPlaceRules::Hold>(
        NamedPlaceRules::Hold{named, static_cast<std::uint8_t>(owner), bot->GetMapId(), bot->GetInstanceId()});
    if (!store.fightArmed)
        store.fightRole = RoleOf(bot);
    store.due = true;
    botAI->AddWork(BotWork::Steer);
    return true;
}

void LeavePlace(PlayerbotAI* botAI, NamedBy owner)
{
    Store* const store = botAI ? botAI->steering.get() : nullptr;
    if (!store || !NamedPlaceRules::MayEnd(store->place.get(), static_cast<std::uint8_t>(owner)))
        return;
    ForgetPlace(botAI->GetBot(), *store);
    botAI->AddWork(BotWork::Steer);
}

NamedPlaceRules::Holding PlaceHeld(PlayerbotAI* botAI, NamedBy owner)
{
    Store const* const store = botAI ? botAI->steering.get() : nullptr;
    if (!store || !store->place || store->place->owner != static_cast<std::uint8_t>(owner))
        return NamedPlaceRules::Holding::None;
    Player* const bot = botAI->GetBot();
    if (NamedPlaceRules::Over(*store->place, bot->IsAlive(), bot->GetMapId(), bot->GetInstanceId()))
        return NamedPlaceRules::Holding::None;
    return HeldNow(bot, *store, getMSTime());
}

bool StandHolds(PlayerbotAI* botAI)
{
    Store const* const store = botAI ? botAI->steering.get() : nullptr;
    return store && store->stand && store->stand->holds;
}

bool CannotReach(PlayerbotAI* botAI, ObjectGuid target)
{
    Store const* const store = botAI ? botAI->steering.get() : nullptr;
    return store && store->stand &&
           FightStandRules::LetGo(store->stand->state, store->stand->chase, target.GetRawValue(), getMSTime());
}

bool StandWaits(PlayerbotAI* botAI, SpellInfo const* info)
{
    Store const* const store = botAI ? botAI->steering.get() : nullptr;
    if (!store || !store->stand)
        return false;
    StandStore const& stand = *store->stand;
    Player* const bot = botAI->GetBot();
    if (stand.state.stance == FightStandRules::Stance::Behind)
        return FightStandRules::Yards({bot->GetPositionX(), bot->GetPositionY()}, stand.state.place.at) >
               FightStandRules::HIDE_RADIUS + SteeringRules::KEPT_YARDS;
    std::uint32_t const castMs = CastLength(bot, info);
    if (stand.state.stance == FightStandRules::Stance::Circle)
        return castMs > stand.circleCastMs;
    return stand.castsUntilMs && SteeringRules::Ended(stand.castsUntilMs, getMSTime() + castMs);
}

namespace
{
// Whether the enemy is a healer as a player sees it: one of the four classes, in no damage form, seen healing (a bar
// now or before, from its last casts) or in the form only healers have. No talent is read
bool ReadsHealer(PlayerbotAI* botAI, HiddenStore& hidden, Player* foe)
{
    if (!InterruptHealerClass(foe->getClass()))
        return false;
    ShapeshiftForm const form = foe->GetShapeshiftForm();
    std::uint64_t const id = foe->GetGUID().GetRawValue();
    if (SeenHealing(botAI, foe))
        hidden.healers.Add(id);
    return FightCoverRules::ShownHealer(
        true, StyleOf(foe) == FightPlaceRules::Style::Melee || form == FORM_MOONKIN || form == FORM_SHADOW,
        form == FORM_TREE, hidden.healers.Has(id));
}

// Whom a hidden place is hidden from now: the units the wish names, else the enemy players near
std::size_t HidesFrom(PlayerbotAI* botAI, Player* bot, HiddenStore& hidden, HiddenWish const& wish,
                      std::array<std::uint64_t, FightCover::HIDDEN_ENEMIES>& ids)
{
    if (wish.from[0])
    {
        ids = wish.from;
        return static_cast<std::size_t>(std::ranges::find(ids, 0u) - ids.begin());
    }
    bool const healers = wish.healers;
    std::vector<Player*> players;
    Acore::AnyPlayerInObjectRangeCheck check(bot, FightCover::HIDDEN_YARDS);
    Acore::PlayerListSearcher<Acore::AnyPlayerInObjectRangeCheck> searcher(bot, players, check);
    Cell::VisitObjects(bot, searcher, FightCover::HIDDEN_YARDS);
    std::vector<FightCoverRules::Foe> foes;
    for (Player* const player : players)
        if (player != bot && ReadsFoe(bot, player))
            foes.push_back({player->GetExactDist2d(bot), player->GetGUID().GetRawValue(),
                            !healers && ReadsHealer(botAI, hidden, player)});
    return FightCoverRules::HidesFrom(foes, healers, ids);
}

// Of the map the bot is on: its floor and the healers seen there
HiddenStore& HiddenOf(Player const* bot, Store& store)
{
    if (!store.hidden || store.hidden->mapId != bot->GetMapId() || store.hidden->instanceId != bot->GetInstanceId())
    {
        store.hidden = std::make_unique<HiddenStore>();
        store.hidden->mapId = bot->GetMapId();
        store.hidden->instanceId = bot->GetInstanceId();
    }
    return *store.hidden;
}
}  // namespace

Asked HiddenPlace(PlayerbotAI* botAI, Position& place, HiddenWish const& wish)
{
    Player* const bot = botAI->GetBot();
    Store& store = StoreOf(botAI);
    std::uint32_t const now = getMSTime();
    HiddenStore& hidden = HiddenOf(bot, store);
    FightCover::Query& query = hidden.query;
    if (FightCover::Over(bot, query, wish.walk, wish.healers, now) || hidden.askedWish != wish)
    {
        hidden.askedWish = wish;
        std::array<std::uint64_t, FightCover::HIDDEN_ENEMIES> nearest{};
        std::size_t const count = HidesFrom(botAI, bot, hidden, wish, nearest);
        // Outside a fight nobody fills the near picture, whose creatures' reach is shut ground
        FillNear(botAI, bot, store, ROW_NEAR);
        FightCover::Begin(bot, query, {nearest.data(), count}, wish.walk, wish.healers, !wish.from[0], now);
    }
    std::vector<FightCoverRules::Circle> const shut = StandShut(botAI, bot, store, BotOf(bot), now);
    FightCoverRules::Place& found = hidden.found;
    found = {};
    std::size_t rays = 0;
    FightCover::Answer const answer = FightCover::Ask(bot, query, HiddenMemory::Read(botAI), shut, found, rays, now);
    if (rays)
        sightRaysAll.fetch_add(rays, std::memory_order_relaxed);
    if (answer == FightCover::Answer::Pending)
        return Asked::Pending;
    if (answer == FightCover::Answer::None)
        return Asked::None;
    place.Relocate(found.at.x, found.at.y, found.z);
    return Asked::Found;
}

FightCoverRules::Held HiddenHolds(PlayerbotAI* botAI, Position const& place, HiddenWish const& wish)
{
    Player* const bot = botAI->GetBot();
    Store& store = StoreOf(botAI);
    std::uint32_t const now = getMSTime();
    HiddenStore& hidden = HiddenOf(bot, store);
    FightCoverRules::Cell const at{place.GetPositionX(), place.GetPositionY(), place.GetPositionZ()};
    if (hidden.heldMs && getMSTimeDiff(hidden.heldMs, now) < FightCoverRules::CHECK_MS && hidden.heldWish == wish &&
        FightCoverRules::Apart(hidden.heldAt, at) < 0.5f * FightCoverRules::CELL_YARDS)
        return hidden.held;
    std::array<std::uint64_t, FightCover::HIDDEN_ENEMIES> nearest{};
    std::size_t const count = HidesFrom(botAI, bot, hidden, wish, nearest);
    FillNear(botAI, bot, store, ROW_NEAR);
    std::size_t rays = 0;
    hidden.held = FightCover::Holds(bot, at, {nearest.data(), count}, HiddenMemory::Read(botAI),
                                    StandShut(botAI, bot, store, BotOf(bot), now), rays);
    hidden.heldAt = at;
    hidden.heldWish = wish;
    hidden.heldMs = std::max<std::uint32_t>(now, 1);
    if (rays)
        sightRaysAll.fetch_add(rays, std::memory_order_relaxed);
    return hidden.held;
}

bool Hides(PlayerbotAI const* botAI)
{
    return botAI && botAI->steering && botAI->steering->hidden &&
           SteeringRules::Holds(botAI->steering->list, SourceValue(Source::Hide));
}

bool GoHide(PlayerbotAI* botAI, HiddenWish const& wish)
{
    Store* const store = botAI ? botAI->steering.get() : nullptr;
    if (!store || !store->hidden || !store->hidden->found.found || store->hidden->askedWish != wish)
        return false;
    HiddenStore& hidden = *store->hidden;
    hidden.hide = hidden.found;
    hidden.hideWish = wish;
    hidden.drawnMs = 0;
    hidden.query.search.searchYards = FightCoverRules::SearchYards(FightCoverRules::HiddenStandWalk(wish.walk));
    Entry entry;
    entry.anchor = SteeringRules::Anchor::Point;
    entry.x = hidden.hide.at.x;
    entry.y = hidden.hide.at.y;
    entry.kind = SteeringRules::Kind::Within;
    entry.range = FightStandRules::HIDE_RADIUS;
    entry.rank = RankValue(Rank::StandHide);
    entry.close = true;
    Set(botAI, Source::Hide, &entry, 1, HIDE_LAPSE_MS);
    return true;
}

bool StaysHidden(PlayerbotAI* botAI)
{
    if (!Hides(botAI))
        return false;
    std::uint8_t const hide = SourceValue(Source::Hide);
    Store& store = *botAI->steering;
    for (std::size_t i = 0; i < store.list.count; ++i)
        if (store.list.entries[i].source == hide)
            store.list.entries[i].endsAtMs = getMSTime() + HIDE_LAPSE_MS;
    FightCoverRules::Place const& hidden = store.hidden->hide;
    return HiddenHolds(botAI, Position(hidden.at.x, hidden.at.y, hidden.z), store.hidden->hideWish) ==
           FightCoverRules::Held::Holds;
}

bool AtHide(PlayerbotAI* botAI)
{
    if (!Hides(botAI))
        return false;
    Player const* const bot = botAI->GetBot();
    return FightStandRules::Yards({bot->GetPositionX(), bot->GetPositionY()}, botAI->steering->hidden->hide.at) <=
           FightCoverRules::CELL_YARDS;
}

void LeaveHide(PlayerbotAI* botAI)
{
    if (Hides(botAI))
        Clear(botAI, Source::Hide);
}

bool Carried(Player* bot) { return bot->GetMotionMaster()->GetMotionSlot(MOTION_SLOT_CONTROLLED) != nullptr; }

void Update(PlayerbotAI* botAI, Player* bot)
{
    std::uint32_t const now = getMSTime();
    if (postCount.load(std::memory_order_relaxed))
        TakePosts(botAI, bot, now);
    if (Store* store = botAI->steering.get())
    {
        // The checks the layer's wakes brought: the last check's events name it
        bool const woken = (botAI->LastWokenBy() & BotEvents::Steer) != 0;
        if (woken && !store->wakeSeen)
            ++store->wokenChecks;
        store->wakeSeen = woken;
        if (store->place && NamedPlaceRules::Over(*store->place, bot->IsAlive(), bot->GetMapId(), bot->GetInstanceId()))
            ForgetPlace(bot, *store);
        if (!bot->IsAlive() || bot->GetMapId() != store->mapId || bot->GetInstanceId() != store->instanceId)
        {
            End(botAI, bot, *store, bot->IsAlive() ? EndWhy::Moved : EndWhy::Died);
            store->way.reset();
            store->pull.reset();
            store->mapId = bot->GetMapId();
            store->instanceId = bot->GetInstanceId();
        }
        // A store without entries steps only when a source changed them (the end) or while a fight is armed (CF13c)
        // or a place is named (VP16b); the watch steps while armed
        bool const steps = SteeringRules::Active(store->list) || store->fightArmed || store->place;
        // AU12b: the end of the bot's own cast makes the step due, before the engine can begin the next cast
        bool const castEnded = store->fightSawCast && FightPlaceRules::CastEnded(store->fightSawCast, CastingNow(bot));
        if (store->due || castEnded || (steps && SteeringRules::Ended(store->nextStepMs, now)))
            Step(botAI, bot, *store, now);
        if (!SteeringRules::Active(store->list) && store->watching && SteeringRules::Ended(store->nextWatchMs, now))
            Watch(botAI, bot, *store, now);
        // After the walk's look: no call in the update in which that asked its way (AV.53)
        bool const pulls = StepPull(botAI, bot, *store);
        if (SteeringRules::Active(store->list) || store->watching || store->fightArmed || store->place || pulls)
            return;
    }
    botAI->EndWork(BotWork::Steer);
    if (postCount.load(std::memory_order_relaxed) && PostWaits(bot->GetGUID().GetRawValue()))
        botAI->AddWork(BotWork::Steer);
}

void Teleported(PlayerbotAI* botAI)
{
    if (!botAI->steering)
        return;
    End(botAI, botAI->GetBot(), *botAI->steering, EndWhy::Moved);
    botAI->steering->way.reset();
    botAI->steering->pull.reset();
}

bool HandleCommand(ChatHandler* handler, PlayerbotAI* botAI, std::string_view rest)
{
    Player* bot = botAI->GetBot();
    std::vector<std::string_view> words;
    for (std::size_t at = 0; at < rest.size();)
    {
        std::size_t const start = rest.find_first_not_of(' ', at);
        if (start == std::string_view::npos)
            break;
        std::size_t const end = std::min(rest.find(' ', start), rest.size());
        words.push_back(rest.substr(start, end - start));
        at = end;
    }

    // The print reads the store here: console commands and the map updates run in different phases of the tick. Its
    // tag tells two prints of one scenario step apart
    if (words.empty() || words[0] == "print")
    {
        for (std::string const& line : PrintLines(botAI, bot, words.size() > 1 ? words[1] : std::string_view()))
        {
            handler->PSendSysMessage("{}", line);
            LOG_INFO("playerbots", "{}", line);
        }
        return true;
    }

    if (words[0] == "goal" && words.size() == 2)
    {
        // AU1's test hook: the walk names the nearest creature of this entry as its goal until `off`
        std::uint32_t const entry =
            static_cast<std::uint32_t>(std::strtoul(std::string(words[1]).c_str(), nullptr, 10));
        {
            std::lock_guard<std::mutex> guard(goalHooksLock);
            if (words[1] == "off" || !entry)
                goalHooks.erase(bot->GetGUID().GetRawValue());
            else
                goalHooks[bot->GetGUID().GetRawValue()] = entry;
            goalHookCount.store(static_cast<std::uint32_t>(goalHooks.size()), std::memory_order_relaxed);
        }
        handler->PSendSysMessage("AW steer: {} walk goal {}", bot->GetName(), std::string(words[1]));
        return true;
    }

    Post post;
    post.postedMs = getMSTime();
    if (words[0] == "clear")
        post.clear = true;
    else if (words[0] == "named" && words.size() == 2 && words[1] == "off")
        post.leaves = true;
    else if (words[0] == "named" && ParseNamed(words, 1, post))
        ;
    else if (words[0] != "set" || !ParseItems(words, 1, post))
    {
        handler->SendErrorMessage(
            "Usage: .playerbots aw steer <bot> [print [<tag>] | clear | goal <entry>|off | set [free] [once <ms>] "
            "[keep <ms>] <item> ..]; items: "
            "place <x> "
            "<y> <range> | "
            "away <degrees> <yd> <range> | farther <entry> <yd> | within <entry> <yd> | reach|beside|back "
            "<entry> <yd> | flee <entry> | hold; or named <x> <y> <z> <radius> [<watch x> <y> <z>] | named off");
        return false;
    }
    bool const clear = post.clear || post.leaves || post.named;
    bool const withAi = post.withAi;
    {
        std::lock_guard<std::mutex> guard(postsLock);
        posts[bot->GetGUID().GetRawValue()].push_back(std::move(post));
        postCount.store(static_cast<std::uint32_t>(posts.size()), std::memory_order_relaxed);
    }
    botAI->AddWork(BotWork::Steer);
    if (!clear)
    {
        // The constraints with the entries: the post waits for steer; the bot's own AI stays still under passive, or
        // goes on beside the layer with free. No place: a named place makes the order a trip, which would replace the
        // bot's own trip
        TravelOrder order;
        order.on = withAi ? TestConstraints::STEER : TestConstraints::PASSIVE | TestConstraints::STEER;
        order.postedMs = getMSTime();
        TravelOrders::Post(botAI, std::move(order));
    }
    handler->PSendSysMessage("AW steer: {} {} posted; `playerbots aw steer {}` prints the report", bot->GetName(),
                             std::string(rest), bot->GetName());
    return true;
}
}  // namespace Steering
