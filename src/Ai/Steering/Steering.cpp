/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Steering.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "AiObjectContext.h"
#include "Awareness.h"
#include "BotEvents.h"
#include "CastBreakRules.h"
#include "CellImpl.h"
#include "Chat.h"
#include "CombatRecord.h"
#include "Creature.h"
#include "EngineRules.h"
#include "EventLog.h"
#include "EventWanted.h"
#include "FightAreaRules.h"
#include "FightAreas.h"
#include "FightShiftRules.h"
#include "GameTime.h"
#include "GridNotifiers.h"
#include "Group.h"
#include "LastMovementValue.h"
#include "Log.h"
#include "Map.h"
#include "MotionMaster.h"
#include "MoveSpline.h"
#include "MoveSplineInit.h"
#include "MovementGenerator.h"
#include "Multiplier.h"
#include "NewRpgAction.h"
#include "NewRpgInfo.h"
#include "ObjectAccessor.h"
#include "PathGenerator.h"
#include "PerfMonitor.h"
#include "Pet.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PointMovementGenerator.h"
#include "ReachRule.h"
#include "Spell.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "StringFormat.h"
#include "TargetedMovementGenerator.h"
#include "TestConstraints.h"
#include "TestOrders.h"
#include "Timer.h"
#include "WalkWay.h"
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
// "Hold still": within a fraction of a yard of the bot's own point (§4)
constexpr float HOLD_STILL_YARDS = 0.3f;
// The layer's own order is known by its end
constexpr float SAME_END_YARDS = 0.1f;
// FP3 (CF13f): an own move whose spline ended this far short of its end was stopped
constexpr float STOPPED_SHORT_YARDS = 1.0f;
// A test post its constraint never reached is dropped (as TravelOrders drops an order not taken in a minute)
constexpr std::uint32_t POST_TTL_MS = 60 * 1000;
constexpr float DEGREE = SteeringRules::TWO_PI / 360.0f;
// No rank at or above WAKE_RANK is broken (Store::brokenHigh)
constexpr std::uint8_t NO_BREAK = 0xFF;
// At most one `Steer wobble` row per bot in this time (AS5c): one case to draw, not a row per step
constexpr std::uint32_t WOBBLE_ROW_GAP_MS = 10 * 1000;
// The recovery's stay (AS15, AS.30): within about this many yards of where the bot rested
constexpr float RECOVER_SPOT_YARDS = 2.0f;

// Server-wide counters (§13)
std::atomic<std::uint64_t> stepsAll{0};
std::atomic<std::uint64_t> ordersAll{0};
std::atomic<std::uint64_t> groundAll{0};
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
    ROW_SHIFT,          // the shift source's facts and rule at a step (AU12a), its asks in it
    ROW_SHIFT_NEAR,     // the near fill of a step only the shift asked for
    ROWS
};

PerformanceData* Row(RowOf which)
{
    static std::array<PerformanceData*, ROWS> const rows{
        sPerfMonitor.acquire(PERF_MON_VALUE, "steering near"),
        sPerfMonitor.acquire(PERF_MON_VALUE, "steering decide"),
        sPerfMonitor.acquire(PERF_MON_VALUE, "steering decide way"),
        sPerfMonitor.acquire(PERF_MON_VALUE, "steering ground"),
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
        sPerfMonitor.acquire(PERF_MON_VALUE, "steering shift"),
        sPerfMonitor.acquire(PERF_MON_VALUE, "steering shift near")};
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
        Within,   // within <entry> <yards>
        Hold      // hold: still, at the bot's place at the take
    };
    What what = What::Place;
    float a = 0.0f;
    float b = 0.0f;
    float c = 0.0f;
    std::uint32_t entry = 0;
};

struct Post
{
    bool clear = false;
    bool withAi = false;  // the bot's own AI goes on beside the entries (no passive): its raw orders meet the refusal
    bool once = false;
    std::uint32_t lapseMs = 0;
    std::vector<Item> items;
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

// The list and the test source's entries go, with the rule's memory and the last step's state
void Empty(Store& store)
{
    SteeringRules::Empty(store.list);
    store.testCount = 0;
    store.testRenew = false;
    store.memory = SteeringRules::Memory{};
    store.ordered = false;
    // The AI moves the bot from here on: the next decision to stand stops it again
    store.stopped = false;
    store.walkWord = nullptr;
    store.last.report = SteeringRules::Report{};
    store.last.decision = SteeringRules::Decision{};
    store.brokenHigh = NO_BREAK;
    store.cleared = false;
    store.moveA = SteeringRules::NO_MOVE_YET;
    store.moveB = SteeringRules::NO_MOVE_YET;
    store.refusedBefore = 0;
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

// The areas in the fight step's facts (FP6): the last search's, none while a multiplier vetoes "avoid aoe" (CF.115)
std::size_t FactAreas(Store const& store) { return store.areaVetoed ? 0 : store.areaCount; }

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

// `danger` when the step's highest broken entry becomes FightDanger's (CF.117; id the areas in the facts), its end
// when it no longer is; on changes only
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
        EventLog::Emit(bot, EventLog::EventType::Steer, "danger", static_cast<std::uint32_t>(FactAreas(store)), 0);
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
    EventLog::Emit(bot, EventLog::EventType::Steer, text.c_str(), static_cast<std::uint32_t>(store.areaCount), 0);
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
// row in WOBBLE_ROW_GAP_MS
void WobbleRow(Player* bot, Store& store, std::uint8_t move, std::uint32_t now)
{
    ++store.wobbles;
    if (store.wobbleRows && getMSTimeDiff(store.wobbleRowMs, now) < WOBBLE_ROW_GAP_MS)
        return;
    if (!EventLog::Wanted(EventLog::EventType::Steer))
        return;
    std::array<char, SteeringRules::WOBBLE_TEXT_MAX> text{};
    SteeringRules::WobbleCut const made =
        SteeringRules::WobbleText(text.data(), text.size(), store.moveA, store.moveB, move, store.last.prepared,
                                  store.refusedNow, store.reached.data());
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
    in.top = unit->GetSpeed(MOVE_RUN);
    if (unit->IsFlying())
        in.top = std::max(in.top, unit->GetSpeed(MOVE_FLIGHT));
    return SteeringRules::AllowedSpeed(in);
}

bool CastsByClass(std::uint8_t playerClass)
{
    return playerClass == CLASS_HUNTER || playerClass == CLASS_MAGE || playerClass == CLASS_PRIEST ||
           playerClass == CLASS_WARLOCK || playerClass == CLASS_DRUID || playerClass == CLASS_SHAMAN;
}

// One grid visit of the near radius: enemies, and the units an entry names (§3); the nearest UNITS_MAX are kept
struct NearWorker
{
    Player* bot;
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
        if (distance > NEAR_YARDS)
            return;
        bool const isNamed = Named(unit->GetGUID().GetRawValue());
        if (!isNamed && (!Enemy(unit, unit->ToCreature()) || !bot->CanSeeOrDetect(unit)))
            return;
        // A named unit is kept before any other
        float const rank = isNamed ? -1.0f : distance;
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

SteeringRules::Unit Describe(Player* bot, Unit* unit, SteeringRules::WayHeights const& way)
{
    SteeringRules::Unit seen;
    Creature* creature = unit->ToCreature();
    Player* player = unit->ToPlayer();
    bool const pet = !player && unit->IsControlledByPlayer();
    bool const npc = creature && !pet;
    seen.id = unit->GetGUID().GetRawValue();
    seen.side =
        !unit->IsHostileTo(bot) && unit->IsFriendlyTo(bot) ? SteeringRules::Side::Ally : SteeringRules::Side::Enemy;
    seen.x = unit->GetPositionX();
    seen.y = unit->GetPositionY();
    seen.z = unit->GetPositionZ();
    seen.facing = unit->GetOrientation();
    seen.allowedSpeed = AllowedSpeed(unit, true);

    // The direction of the server's current move; a client's player from its movement keys and facing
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
    }

    Unit* victim = unit->GetVictim();
    if (seen.side == SteeringRules::Side::Enemy)
        seen.targetsBot = player ? player->GetTarget() == bot->GetGUID() : victim == bot;
    if (creature && creature->IsInEvadeMode())
        seen.state = SteeringRules::UnitState::RunsHome;
    else if (unit->IsInCombat() && victim)
        seen.state = victim == bot ? SteeringRules::UnitState::FightsBot : SteeringRules::UnitState::FightsOther;

    // The engine's proximity aggro (Creature::CanStartAttack), as the first plan reads it (Awareness.cpp)
    if (npc && !bot->IsImmuneToNPC() && unit->IsHostileTo(bot) && creature->HasReactState(REACT_AGGRESSIVE) &&
        !creature->IsCivilian() && !creature->IsImmuneToPC())
        seen.aggroReach = creature->GetAggroRange(bot) + creature->m_CombatDistance;
    // Where its chase ends (ChaseMovementGenerator: both hitboxes plus contact), inside its strike reach
    seen.closesTo = unit->GetCombatReach() + bot->GetCombatReach() + CONTACT_DISTANCE;
    // AS28 (S1): a creature by the engine's range mode (Awareness::CastingOf), a player by class, a pet by its mana
    seen.attacksFromRange = player ? CastsByClass(player->getClass())
                            : npc  ? Awareness::CastingOf(creature).casts
                                   : unit->GetMaxPower(POWER_MANA) > 0;

    // Home (§4): the idle generator's reset point (a patroller: where it left its path), else the home position
    seen.homeX = seen.x;
    seen.homeY = seen.y;
    if (npc)
    {
        float x = 0.0f, y = 0.0f, z = 0.0f, o = 0.0f;
        MovementGenerator* idle = creature->GetMotionMaster()->GetMotionSlot(MOTION_SLOT_IDLE);
        if (!idle || !idle->GetResetPosition(x, y, z))
            creature->GetHomePosition(x, y, z, o);
        seen.homeX = x;
        seen.homeY = y;
    }
    // AT1b (AT.5): the engine's height band (Creature::CanStartAttack: 3 yd and the combat distance between the two
    // bodies' edges, WorldObject::GetDistanceZ), none for a flyer, and the height to the keep-out's anchor where the
    // bot stands or will within the keep-out's radius (AT2a3)
    if (npc && !creature->CanFly())
        seen.bandYards =
            CREATURE_Z_ATTACK_RANGE + creature->m_CombatDistance + creature->GetObjectSize() + bot->GetObjectSize();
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

void FillNear(PlayerbotAI* botAI, Player* bot, Store& store, RowOf row)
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
    Cell::VisitObjects(bot, worker, NEAR_YARDS);
    // AT1b (AT.5): each unit's sight where it enters the rules (SightMatters): the awareness picture's while that is
    // fresh, the engine's for a unit whose sight decides the step (SightDecides) when no answer of the last
    // SIGHT_RECHECK_MS is held, else what the bot last knew
    std::uint32_t const now = getMSTime();
    AwarenessRules::Picture const* picture = FreshPicture(botAI, bot, now);
    SteeringRules::Watcher const watcher = WatcherOf(bot);
    std::array<SteeringRules::SightMemo, SteeringRules::UNITS_MAX> sight{};
    std::uint32_t pictured = 0;
    std::uint32_t rays = 0;
    SteeringRules::WayHeights const way = !worker.keptCount ? SteeringRules::WayHeights{}
                                          : store.way && SteeringRules::Holds(store.list, SourceValue(Source::Walk))
                                              ? HeightsOfWay(bot, *store.way)
                                              : HeightsNow(bot);
    float const petYards = worker.keptCount ? PetYards(bot) : 0.0f;
    for (std::size_t i = 0; i < worker.keptCount; ++i)
    {
        SteeringRules::Unit& unit = store.units[i] = Describe(bot, worker.kept[i], way);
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
    store.sight = sight;
    store.sightCount = worker.keptCount;
    if (pictured)
        sightPictureAll.fetch_add(pictured, std::memory_order_relaxed);
    if (rays)
        sightRaysAll.fetch_add(rays, std::memory_order_relaxed);
}

bool OwnOrderRuns(Player* bot, Store const& store)
{
    Movement::MoveSpline const* spline = bot->movespline;
    if (!store.ordered || spline->Finalized())
        return false;
    G3D::Vector3 const end = spline->FinalDestination();
    float const dx = end.x - store.orderX;
    float const dy = end.y - store.orderY;
    return dx * dx + dy * dy < SAME_END_YARDS * SAME_END_YARDS;
}

// FP4 (CF13f): the path the action ordered for Fight still runs, known by its end
bool OwnPathRuns(Player* bot, Store const& store)
{
    Movement::MoveSpline const* spline = bot->movespline;
    if (!store.fightPath || spline->Finalized())
        return false;
    G3D::Vector3 const end = spline->FinalDestination();
    float const dx = end.x - store.fightPathX;
    float const dy = end.y - store.fightPathY;
    return dx * dx + dy * dy < SAME_END_YARDS * SAME_END_YARDS;
}

// FP3 (CF13f): the bot stands well short of an own move's end
bool StoppedShort(Player* bot, float x, float y)
{
    float const dx = bot->GetPositionX() - x;
    float const dy = bot->GetPositionY() - y;
    return dx * dx + dy * dy > STOPPED_SHORT_YARDS * STOPPED_SHORT_YARDS;
}

// FP3 (CF13f): what became of the layer's own moves (its order, Fight's path) since the last step. One another spline
// replaced is no longer the layer's; one that ended well short of its end with no stop of the layer's was stopped by
// other code (a direct stop asks nothing), which counts as a foreign stop
void WatchOwnMoves(Player* bot, Store& store, std::uint32_t now)
{
    bool const finalized = bot->movespline->Finalized();
    bool const layerStopped = store.stops != store.fightStopsSeen;
    store.fightStopsSeen = store.stops;
    bool stopped = false;
    if (store.fightPath && !OwnPathRuns(bot, store))
    {
        stopped = finalized && !layerStopped && StoppedShort(bot, store.fightPathX, store.fightPathY);
        store.fightPath = false;
    }
    if (store.ordered && !OwnOrderRuns(bot, store) && (!finalized || StoppedShort(bot, store.orderX, store.orderY)))
    {
        stopped = stopped || (finalized && !layerStopped);
        store.ordered = false;
    }
    if (!stopped)
        return;
    store.fightRaw = true;
    store.fightRawMs = now;
}

// The order (§7): on a change of the decision or when the order under way is nearly used up, a bare straight move to
// the end the ground gave; a decision to stand stops a moving bot once
void Order(Player* bot, Store& store, SteeringRules::Decision const& decision)
{
    PerfMonitorScope const scope(Row(ROW_ORDER));
    if (decision.move == SteeringRules::Move::Stand)
    {
        if (!bot->movespline->Finalized() && !store.stopped)
        {
            bot->StopMoving();
            store.stopped = true;
            ++store.stops;
        }
        store.ordered = false;
        return;
    }
    if (decision.move != SteeringRules::Move::Go)
        return;
    if (OwnOrderRuns(bot, store) && decision.candidate == store.orderedCandidate &&
        bot->movespline->Duration() - bot->movespline->timePassed() > static_cast<std::int32_t>(RENEW_MS))
        return;

    // A generator still on the stack (chase, follow, point) would overwrite the spline at its next update
    MotionMaster* motion = bot->GetMotionMaster();
    if (motion->GetCurrentMovementGeneratorType() != IDLE_MOTION_TYPE)
        motion->Clear();
    // a seated bot stands before it is moved (AT8)
    if (bot->IsSitState())
        bot->SetStandState(UNIT_STAND_STATE_STAND);
    Movement::MoveSplineInit init(bot);
    init.MoveTo(decision.endX, decision.endY, decision.endZ, false, false);
    if (!init.Launch())
    {
        ++store.refusedLaunches;
        store.ordered = false;
        return;
    }
    store.ordered = true;
    store.stopped = false;
    store.orderedCandidate = decision.candidate;
    store.orderX = decision.endX;
    store.orderY = decision.endY;
    store.orderZ = decision.endZ;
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

// The fight source disarms (CF13c): its entries, rows, memory and clocks go, and the shift with it
void ForgetFight(Player* bot, Store& store)
{
    ForgetShift(bot, store, FightShiftRules::End::FightOver);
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
    store.fightRefused = false;
    store.fightSawCast = false;
    store.fightCastEnded = false;
    store.fightCastMs = 0;
    store.fightCastWait = FightPlaceRules::CastWait{};
    store.fightForeign = false;
    store.fightRaw = false;
    store.fightSightId = 0;
    store.fightWhyAnchor = 0;
    store.fightPath = false;
    store.fightPathing = false;
    store.areaSearchMs = 0;
    store.areaHealth = 0;
    store.areaHarmed = false;
    store.areaVetoed = false;
    store.areaCount = 0;
    store.dangerFromMs = 0;
    store.dangerWaitFromMs = 0;
    store.dangerWaitWritten = false;
}

void End(PlayerbotAI* botAI, Player* bot, Store& store, EndWhy why)
{
    if ((why == EndWhy::Cleared || why == EndWhy::Lapsed) && OwnOrderRuns(bot, store) && !Carried(bot))
    {
        bot->StopMoving();
        ++store.stops;
    }
    if (why == EndWhy::Died || why == EndWhy::Moved)
        Disarm(store);
    // A death ends the fight (a teleport leaves it to the fight's next step, which ends it when the engine left combat)
    if (why == EndWhy::Died)
        ForgetFight(bot, store);
    // ... and a move ends a lead: its point lies where the bot no longer is
    else if (why == EndWhy::Moved)
        ForgetShift(bot, store, FightShiftRules::End::Passed);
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
        EventLog::Emit(bot, EventLog::EventType::Steer, text.c_str(), 0, getMSTimeDiff(store.beginMs, getMSTime()));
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

// The bot as the rule reads it
SteeringRules::Bot BotOf(Player* bot)
{
    SteeringRules::Bot me;
    me.x = bot->GetPositionX();
    me.y = bot->GetPositionY();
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

SteeringRules::GroundAnswer GroundAt(Player* bot, G3D::Vector3 const& from, float angle, float yards)
{
    PerfMonitorScope const scope(Row(ROW_GROUND));
    PathGenerator::StraightLine const line = PathGenerator::StraightStep(bot, from, angle, yards);
    SteeringRules::GroundAnswer answer;
    switch (line.ground)
    {
        case Acore::Straight::Ground::FLOOR:
            answer.status = SteeringRules::Ground::Floor;
            break;
        case Acore::Straight::Ground::NO_FLOOR:
            answer.status = SteeringRules::Ground::NoFloor;
            break;
        default:
            answer.status = SteeringRules::Ground::Unknown;
            break;
    }
    answer.reached = line.yards;
    answer.endX = line.end.x;
    answer.endY = line.end.y;
    answer.endZ = line.end.z;
    return answer;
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

// The walk's way (AS18a's WayOf, AS.49): the bot's live spline from where it stands, the points after the one it
// passed; fresh while the spline has run no longer than one watch interval. A bot that stands has a way of one point.
// AT61b: a spline that ends PIECE_END_YARDS or more short of the end its point order walks to (the noted walk's own
// end, else the order's point; SteeringRules::OrderEndOf) is a piece of the way on to that end
[[maybe_unused]] SteeringRules::Way WayNow(PlayerbotAI* botAI, Player* bot)
{
    std::array<SteeringRules::Point, SteeringRules::WAY_POINTS> path{};
    std::size_t count = 0;
    bool fresh = false;
    Movement::MoveSpline const* spline = bot->movespline;
    if (!spline->Finalized())
    {
        auto const& curve = spline->_Spline();
        fresh = SteeringRules::SplineFresh(static_cast<std::uint32_t>(std::max(0, spline->timePassed())));
        for (int i = spline->_currentSplineIdx() + 1; i <= curve.last() && count < path.size(); ++i)
        {
            G3D::Vector3 const& point = curve.getPoint(i);
            path[count++] = {point.x, point.y};
        }
    }
    SteeringRules::Way way =
        SteeringRules::WayOf({bot->GetPositionX(), bot->GetPositionY()}, path.data(), count, fresh);
    MotionMaster* const master = bot->GetMotionMaster();
    auto const* const order = count && master && !master->empty()
                                  ? dynamic_cast<PointMovementGenerator<Player> const*>(master->top())
                                  : nullptr;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    if (order && !spline->onTransport && order->GetDestination(x, y, z))
    {
        G3D::Vector3 const end = spline->FinalDestination();
        Store const* const store = botAI->steering.get();
        SteeringRules::OrderEndOf(way, {end.x, end.y}, {x, y}, store ? store->walkEnd : SteeringRules::WalkEnd{});
    }
    return way;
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
        targets.id[0] = quest->targetGuid.GetRawValue();
    if (auto const* gather = std::get_if<NewRpgInfo::DoGather>(&botAI->rpgInfo.data))
        targets.id[1] = gather->targetGuid.GetRawValue();
    targets.id[2] = bot->GetTarget().GetRawValue();
    if (Unit* current = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get())
        targets.id[3] = current->GetGUID().GetRawValue();
    return targets;
}

// The creatures with attention as the choice and the withdraw read them; the judgement and the wait come later
std::size_t MetOf(Store const& store, SteeringRules::AttentionList const& attention, Targets const& targets,
                  std::array<SteeringRules::Met, SteeringRules::UNITS_MAX>& met)
{
    std::size_t const count = std::min(attention.count, met.size());
    for (std::size_t i = 0; i < count; ++i)
    {
        met[i] = SteeringRules::Met{};
        met[i].unit = store.units[attention.unit[i]];
        met[i].wanted = targets.Has(met[i].unit.id);
    }
    return count;
}

// What the awareness picture says of a creature (AS.51): whether the bot takes it (a unit the picture lacks is
// unknown) and whether it wanders or walks a path. A creature the combat engine dropped is left while its mark lasts
// (AS18c fix round 2): the attack door refuses it, so the walk waits for it or raises danger instead of answering
// "attack" at every look
void Judge(PlayerbotAI* botAI, SteeringRules::Met& met)
{
    AwarenessRules::TargetAnswer const answer = Awareness::JudgeTarget(botAI, met.unit.id);
    EngineRules::DropMarks const& dropped = botAI->EngineDropMarks();
    bool const refused =
        !dropped.Empty() && dropped.Holds(met.unit.id, static_cast<std::uint64_t>(GameTime::GetGameTimeMS().count()));
    met.judged = answer.take && !refused                                  ? SteeringRules::Judged::Take
                 : answer.reason == AwarenessRules::TargetReason::Unknown ? SteeringRules::Judged::Unknown
                                                                          : SteeringRules::Judged::Leave;
    AwarenessRules::Picture const& picture = Awareness::Look(botAI);
    for (std::uint8_t i = 0; i < picture.count; ++i)
    {
        AwarenessRules::Seen const& seen = picture.units[i];
        if (seen.guid != met.unit.id)
            continue;
        met.moves = seen.wanderYards > 0.0f || seen.motion == AwarenessRules::Motion::Wandering ||
                    seen.motion == AwarenessRules::Motion::Path;
        return;
    }
}

// The walk's row (AS18b): kind walk, the choice or `back`, its reason, ref the creature's entry. AT2a: a creature's row
// also says which spawn (`guid`, its counter), `nosight` with the seconds since the bot last saw it, `dz` with the
// height difference when past the creature's band (the two tests of SteeringRules::InBandAndSight), and `waited` the
// seconds of the wait running for it
void WalkRow(Player* bot, Store const& store, char const* choice, char const* reason, float value, std::uint64_t unit,
             float waited = 0.0f, SteeringRules::WalkChoice const* takeable = nullptr, float fight = 0.0f)
{
    WorldLogFormat::Alternatives alternatives;
    // AT61: a creature the bot can take: its way past's extra seconds when one was found and the bot's fight's seconds;
    // a detour round one: its price at the `back`
    if (takeable)
    {
        if (takeable->past.found)
            alternatives.Add({"past", takeable->past.extraSeconds});
        alternatives.Add({"fight", fight});
        // AT61b: why none was found (SteeringRules::NoPast) and, where the ground fell short, the yards it reached
        if (takeable->noPast != SteeringRules::NoPast::None)
            alternatives.Add({"nopast", static_cast<float>(takeable->noPast)});
        if (takeable->past.shortPiece)
            alternatives.Add({"short", takeable->past.shortReached});
    }
    if (!unit && store.past.on)
        alternatives.Add({"price", store.past.seconds});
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
            break;
        }
        if (waited > 0.0f)
            alternatives.Add({"waited", waited});
    }
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Walk, choice, reason, value, alternatives,
                       unit ? ObjectGuid(unit).GetEntry() : 0);
}

// AT62 (§3.13 rule 4): the chosen creature counts as wanted while its mark holds (SteeringRules::KeepChosen): the
// fight, its death or another's tap, off the way, no longer taken, or its bound end it. Read only for that creature
void KeepChosenMark(PlayerbotAI* botAI, Player* bot, Store& store, SteeringRules::WalkIn const& in,
                    std::array<SteeringRules::Met, SteeringRules::UNITS_MAX>& met, std::uint32_t now)
{
    SteeringRules::ChosenFacts facts;
    facts.fighting = bot->IsInCombat();
    Unit const* unit = botAI->GetUnit(ObjectGuid(store.chosen.id));
    Creature const* creature = unit ? unit->ToCreature() : nullptr;
    facts.gone = !unit || !unit->IsAlive() || (creature && creature->hasLootRecipient() && !creature->isTappedBy(bot));
    SteeringRules::Met* own = nullptr;
    for (std::size_t i = 0; i < in.metCount && !own; ++i)
        if (met[i].unit.id == store.chosen.id)
            own = &met[i];
    facts.onWay = own && SteeringRules::OnWay(own->unit, in.bot.petYards, in.way);
    facts.takes = own && SteeringRules::Takeable(*own);
    if (SteeringRules::KeepChosen(store.chosen, facts, now) != SteeringRules::ChosenEnd::Kept)
    {
        store.chosen = SteeringRules::WalkChosen{};
        return;
    }
    own->wanted = true;
}

// The walk's choice (AS18b; the rule AS18a's SteeringRules::Choose, §19.7) at a watch step that found creatures with
// attention, or at a wait's look along the way it kept. The awareness picture is read only for the order's targets and
// the creatures on the way. A row per creature whose answer changed (none for nothing); the act is ActWalk's
SteeringRules::WalkOut ChooseWalk(PlayerbotAI* botAI, Player* bot, Store& store,
                                  SteeringRules::AttentionList const& attention, SteeringRules::Way const& way,
                                  std::array<SteeringRules::Met, SteeringRules::UNITS_MAX>& met, std::uint32_t now)
{
    PerfMonitorScope const scope(Row(ROW_WALK_CHOICE));
    ++store.walkChoices;
    SteeringRules::WalkIn in;
    in.bot = BotOf(bot);
    in.way = way;
    in.units = store.units.data();
    in.unitCount = store.unitCount;
    in.metCount = MetOf(store, attention, TargetsOf(botAI, bot), met);
    in.met = met.data();
    // AT61 (§3.13 rule 2): the fight's time is the bot's own (Awareness::FightSeconds)
    in.fightSeconds = Awareness::FightSeconds(botAI);
    for (std::size_t i = 0; i < in.metCount; ++i)
    {
        for (std::size_t s = 0; s < store.walkSeenCount; ++s)
            if (store.walkSeen[s].id == met[i].unit.id)
                met[i].wait = store.walkSeen[s].wait;
        met[i].wentRound = store.wentRound && met[i].unit.id == store.wentRound;
        if (met[i].wanted || SteeringRules::OnWay(met[i].unit, in.bot.petYards, in.way))
            Judge(botAI, met[i]);
    }
    if (store.chosen.id)
        KeepChosenMark(botAI, bot, store, in, met, now);
    in.defaultRank = RankValue(Rank::DefaultKeepOut);
    in.walkRank = RankValue(Rank::Walk);
    in.walkSource = SourceValue(Source::Walk);
    in.nowMs = now;
    G3D::Vector3 const from(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
    // AT60: a way past asks its second piece from the end of its first (SteeringRules::WayPast)
    auto ground = [bot, &from, &store](SteeringRules::GroundAnswer const* after, float angle, float yards)
    {
        ++store.groundTests;
        return GroundAt(bot, after ? G3D::Vector3(after->endX, after->endY, after->endZ) : from, angle, yards);
    };
    SteeringRules::WalkOut const out = SteeringRules::Choose(in, ground);
    // AT61 (§3.13 rule 3): the creature gone round is gone round again only once it is off the way: its mark ends
    // AT.31: so does the mark of a way past planned again
    bool marked = false;
    bool again = false;
    for (std::size_t i = 0; i < out.count; ++i)
    {
        marked = marked || (out.each[i].id == store.wentRound && out.each[i].onWay);
        again = again || (out.each[i].id == store.pastAgain && out.each[i].onWay);
    }
    if (!marked)
        store.wentRound = 0;
    if (!again)
        store.pastAgain = 0;

    std::array<WalkSeen, SteeringRules::UNITS_MAX> seen{};
    for (std::size_t i = 0; i < out.count; ++i)
    {
        SteeringRules::WalkChoice const& choice = out.each[i];
        SteeringRules::WalkAnswer last = SteeringRules::WalkAnswer::Nothing;
        for (std::size_t s = 0; s < store.walkSeenCount; ++s)
            if (store.walkSeen[s].id == choice.id)
                last = store.walkSeen[s].last;
        seen[i] = {choice.id, SteeringRules::NextWait(met[i].wait, choice.answer, now), choice.answer};
        bool const takeable =
            choice.why == SteeringRules::WalkWhy::Cheaper || choice.why == SteeringRules::WalkWhy::Takes;
        if (choice.answer != SteeringRules::WalkAnswer::Nothing && choice.answer != last)
            WalkRow(bot, store, SteeringRules::WordOf(choice.answer), SteeringRules::WordOf(choice.why),
                    bot->GetExactDist2d(met[i].unit.x, met[i].unit.y), choice.id,
                    met[i].wait.on ? static_cast<float>(now - met[i].wait.sinceMs) / 1000.0f : 0.0f,
                    takeable ? &choice : nullptr, in.fightSeconds);
    }
    store.walkSeen = seen;
    store.walkSeenCount = out.count;
    return out;
}

// The walk source withdraws (AS18b, AS18c): a `back` row with its cause and the time it steered; false when the list
// emptied and the layer handed the bot back
bool Withdraw(PlayerbotAI* botAI, Player* bot, Store& store, char const* why, std::uint32_t now)
{
    SteeringRules::Clear(store.list, SourceValue(Source::Walk));
    store.hold = SteeringRules::WalkHold::None;
    store.walkWord = nullptr;
    WalkRow(bot, store, "back", why, static_cast<float>(getMSTimeDiff(store.walkBeginMs, now)), 0);
    store.past = SteeringRules::WalkPast{};
    if (SteeringRules::Active(store.list))
        return true;
    store.cleared = true;
    End(botAI, bot, store, EndWhy::Cleared);
    return false;
}

// A hold (AS18c): the walk's entry at the bot's spot with the drops of the order's targets, so the default keep-outs
// alone move it; a new hold starts its clocks
void Hold(PlayerbotAI* botAI, Player* bot, Store& store, SteeringRules::WalkHold hold, SteeringRules::Met const* met,
          std::size_t metCount, std::uint32_t now)
{
    std::array<SteeringRules::Entry, SteeringRules::LIST_MAX> entries{};
    std::size_t const count = SteeringRules::WalkEntries({bot->GetPositionX(), bot->GetPositionY()}, met, metCount,
                                                         RankValue(Rank::Walk), entries.data(), entries.size());
    if (store.hold != hold)
    {
        store.walkBeginMs = now;
        store.holdLookMs = now;
    }
    store.hold = hold;
    store.past = SteeringRules::WalkPast{};
    if (SteeringRules::Holds(store.list, SourceValue(Source::Walk)))
        SteeringRules::Replace(store.list, SourceValue(Source::Walk), entries.data(), count, now, RENEW_LAPSE_MS);
    else
        Set(botAI, Source::Walk, entries.data(), count, RENEW_LAPSE_MS);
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
    bool const sight = reach && bot->IsWithinLOSInMap(unit);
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
        if (executor)
            return NewRpgDoQuestAction::EngageOnWay(botAI);
        store.walkAttack = lead;
        // The walk's own attack names the joiners it foresees, as the pick does (AU5a)
        Awareness::NoteNamed(botAI, lead);
        bool const attacked = botAI->DoSpecificAction("new rpg attack quest target", Event(), true);
        store.walkAttack = 0;
        return attacked;
    };
    // A mounted bot's first call only dismounts; the attack follows in the same step, since a bot standing still has
    // no watch step that would make the second call (part 4: the walk into the keep-out was refused meanwhile)
    bool const mounted = bot->IsMounted();
    bool attacked = open();
    if (attacked && mounted && !bot->IsMounted())
        attacked = open();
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

// The bot's one answer (AS18b, AS18c; §19.7). Round: the walk source's entry at the point ahead, the way kept. Wait: a
// hold at the bot's spot, the choice asked again at the executor's look pace. Danger: a hold and the stamp its walk
// takes (TakeBlocked). Attack: AttackWalk. Again: the stale order stops and the AI wakes so the walk orders afresh. A
// hold whose answer is none of round, wait and danger withdraws first. False: the layer handed the bot back
bool ActWalk(PlayerbotAI* botAI, Player* bot, Store& store, SteeringRules::WalkOut const& out,
             SteeringRules::Way const& way, SteeringRules::Met const* met, std::uint32_t now)
{
    using SteeringRules::WalkAnswer;
    bool live = true;
    // AT2a3: a way taken from the watch (no hold yet) is the live spline: its heights are kept with it
    bool const fresh = !SteeringRules::Holds(store.list, SourceValue(Source::Walk));
    if (SteeringRules::Holds(store.list, SourceValue(Source::Walk)) && out.answer != WalkAnswer::Round &&
        out.answer != WalkAnswer::Wait && out.answer != WalkAnswer::Danger)
        live = Withdraw(botAI, bot, store,
                        out.answer == WalkAnswer::Nothing ? "clear" : SteeringRules::WordOf(out.answer), now);
    switch (out.answer)
    {
        case WalkAnswer::Round:
        {
            // AT61 (§3.13 rules 2 and 3): round a creature the bot can take, the detour walks its priced way past on
            // its own time, and the creature is marked gone round
            store.past = SteeringRules::WalkPast{};
            SteeringRules::Point const here{bot->GetPositionX(), bot->GetPositionY()};
            for (std::size_t i = 0; i < out.count; ++i)
            {
                SteeringRules::WalkChoice const& choice = out.each[i];
                if (choice.id != out.lead || choice.why != SteeringRules::WalkWhy::Cheaper)
                    continue;
                store.past.on = true;
                store.past.seconds = choice.past.seconds;
                store.past.from = here;
                store.past.side = choice.past.side;
                store.past.to = choice.past.to;  // AT.27: a point of the way beyond the creature
                store.past.id = choice.id;
                store.past.again = store.pastAgain == choice.id;  // AT.31: planned again once already
                store.wentRound = out.lead;
            }
            store.pastStepMs = now;
            std::array<SteeringRules::Entry, SteeringRules::LIST_MAX> entries{};
            std::size_t const count =
                SteeringRules::WalkEntries(SteeringRules::PastAim(store.past, here, out.point), met, out.count,
                                           RankValue(Rank::Walk), entries.data(), entries.size());
            // AT61b: a detour round a creature the bot can take keeps the way on to the walk's end it was priced on
            store.kept = store.past.on ? SteeringRules::LegWay(way) : way;
            if (fresh)
                store.keptHeights = HeightsNow(bot);
            store.walkBeginMs = now;
            store.hold = SteeringRules::WalkHold::None;
            ++store.walkRounds;
            Set(botAI, Source::Walk, entries.data(), count, RENEW_LAPSE_MS);
            break;
        }
        case WalkAnswer::Wait:
            if (store.hold != SteeringRules::WalkHold::Wait)
            {
                store.kept = way;
                if (fresh)
                    store.keptHeights = HeightsNow(bot);
                ++store.walkWaits;
            }
            Hold(botAI, bot, store, SteeringRules::WalkHold::Wait, met, out.count, now);
            break;
        case WalkAnswer::Danger:
            if (store.hold != SteeringRules::WalkHold::Blocked)
            {
                store.blockedMs = std::max<std::uint32_t>(now, 1);
                ++store.walkBlocked;
            }
            if (fresh)
                store.keptHeights = HeightsNow(bot);
            Hold(botAI, bot, store, SteeringRules::WalkHold::Blocked, met, out.count, now);
            break;
        case WalkAnswer::Attack:
            AttackWalk(botAI, bot, store, out.lead, "takes", true, now);
            break;
        case WalkAnswer::Again:
            // AT.8: no stop while a spell's movement carries the bot; the walk orders afresh once it landed
            if (!Carried(bot))
            {
                bot->StopMoving();
                ++store.stops;
            }
            ++store.walkAgain;
            botAI->GetAiObjectContext()->GetValue<LastMovement&>("last movement")->Get().clear();
            WakeAI(botAI, store);
            break;
        case WalkAnswer::Nothing:
            break;
    }
    return live;
}

// A hold at each step (AS18c; SteeringRules::KeepHold): it ends at a fight or its bound, a wait asks the choice again
// along the way it kept at the executor's look pace (no creature with attention left: the way is clear), and the hold
// renews at the bot's spot. False: the layer handed the bot back
bool KeepHeld(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t now)
{
    SteeringRules::HoldKeep const keep = SteeringRules::KeepHold(
        store.hold, bot->IsInCombat(), getMSTimeDiff(store.walkBeginMs, now), getMSTimeDiff(store.holdLookMs, now));
    if (keep == SteeringRules::HoldKeep::Fight || keep == SteeringRules::HoldKeep::Net)
        return Withdraw(botAI, bot, store, SteeringRules::WordOf(keep), now);
    SteeringRules::Way const rest = SteeringRules::Rest(store.kept, {bot->GetPositionX(), bot->GetPositionY()});
    SteeringRules::AttentionList const attention = SteeringRules::Attend(
        SteeringRules::AlongWay(WatcherOf(bot), rest, AllowedSpeed(bot, true)), store.units.data(), store.unitCount);
    std::array<SteeringRules::Met, SteeringRules::UNITS_MAX> met{};
    if (keep == SteeringRules::HoldKeep::Look)
    {
        store.holdLookMs = now;
        if (!attention.count)
        {
            store.walkSeenCount = 0;
            return Withdraw(botAI, bot, store, "clear", now);
        }
        SteeringRules::WalkOut const out = ChooseWalk(botAI, bot, store, attention, rest, met, now);
        return ActWalk(botAI, bot, store, out, rest, met.data(), now);
    }
    Hold(botAI, bot, store, store.hold, met.data(), MetOf(store, attention, TargetsOf(botAI, bot), met), now);
    return true;
}

// The walk source at each step while it holds (AS18b, AS.49; SteeringRules::KeepWalk): its entry moves to the walk's
// point on the rest of its kept way (SteeringRules::WalkPoint), or it withdraws (the way clear, run dry, a fight, its
// net) with a `back` row and the handback as built; a hold is KeepHeld's. False: the withdraw emptied the list and the
// layer handed the bot back
[[maybe_unused]] bool KeepWalk(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t now)
{
    std::uint8_t const walk = SourceValue(Source::Walk);
    if (!SteeringRules::Holds(store.list, walk))
    {
        store.hold = SteeringRules::WalkHold::None;
        return true;
    }
    if (store.hold != SteeringRules::WalkHold::None)
        return KeepHeld(botAI, bot, store, now);
    float const pet = PetYards(bot);
    SteeringRules::Way const rest = SteeringRules::Rest(store.kept, {bot->GetPositionX(), bot->GetPositionY()});
    // attention as the bot walking its rest has it, not the layer's move round (SteeringRules::AlongWay)
    SteeringRules::AttentionList const attention = SteeringRules::Attend(
        SteeringRules::AlongWay(WatcherOf(bot), rest, AllowedSpeed(bot, true)), store.units.data(), store.unitCount);
    std::array<SteeringRules::Met, SteeringRules::UNITS_MAX> met{};
    std::size_t const metCount = MetOf(store, attention, TargetsOf(botAI, bot), met);
    std::uint32_t const steeredMs = getMSTimeDiff(store.walkBeginMs, now);
    // AT61 (§3.13 rule 3): a detour round a creature the bot can take counts the time it stood blocked or without
    // progress (the last step's report) toward its end
    if (store.past.on)
    {
        SteeringRules::State const state = store.last.report.state;
        bool const still = state == SteeringRules::State::Blocked || state == SteeringRules::State::NoProgress;
        store.past.stillMs = still ? store.past.stillMs + getMSTimeDiff(store.pastStepMs, now) : 0;
        store.pastStepMs = now;
    }
    SteeringRules::WalkKeep const keep = SteeringRules::KeepWalk(
        rest, store.units.data(), store.unitCount, met.data(), metCount, pet, bot->IsInCombat(), steeredMs, store.past);
    if (keep == SteeringRules::WalkKeep::Renew)
    {
        std::array<SteeringRules::Entry, SteeringRules::LIST_MAX> entries{};
        SteeringRules::Point const ahead =
            SteeringRules::WalkPoint(rest, store.units.data(), store.unitCount, met.data(), metCount, pet);
        std::size_t const count = SteeringRules::WalkEntries(
            SteeringRules::PastAim(store.past, {bot->GetPositionX(), bot->GetPositionY()}, ahead), met.data(), metCount,
            RankValue(Rank::Walk), entries.data(), entries.size());
        SteeringRules::Replace(store.list, walk, entries.data(), count, now, RENEW_LAPSE_MS);
        return true;
    }
    ++store.walkBacks[static_cast<std::size_t>(keep)];
    // AT.31 (§3.13 rules 2 and 3): a creature seen on the way closed the way past: the walk's next look judges the
    // creature gone round anew from where the bot stands (round if a way past is still cheaper than the fight, else
    // attack), its row written again; once only (WalkPast::again)
    if (keep == SteeringRules::WalkKeep::Closed)
    {
        store.pastAgain = store.past.id;
        store.wentRound = 0;
        for (std::size_t s = 0; s < store.walkSeenCount; ++s)
            if (store.walkSeen[s].id == store.past.id)
                store.walkSeen[s].last = SteeringRules::WalkAnswer::Nothing;
    }
    return Withdraw(botAI, bot, store, SteeringRules::WordOf(keep), now);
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
        G3D::Vector3 const last = spline->FinalDestination();
        SteeringRules::Way way;
        SteeringRules::OrderEndOf(way, {last.x, last.y}, {end.x, end.y}, noted);
        walks = noted.noted && way.orderEnd.x == noted.end.x && way.orderEnd.y == noted.end.y;
        end = {way.orderEnd.x, way.orderEnd.y, walks ? noted.endZ : end.z};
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

// The nearest wanted creature with attention that the bot takes is attacked as before the way round (AT62); true: the
// fight began
bool AttackWanted(PlayerbotAI* botAI, Player* bot, Store& store, SteeringRules::AttentionList const& attention,
                  Targets const& targets, WayRouteRules::Route const& route, std::uint32_t now)
{
    if (!attention.count)
    {
        store.chosen = SteeringRules::WalkChosen{};
        return false;
    }
    std::array<SteeringRules::Met, SteeringRules::UNITS_MAX> met{};
    SteeringRules::WalkIn in;
    in.bot.petYards = PetYards(bot);
    in.way = LineOf(route);
    in.metCount = MetOf(store, attention, targets, met);
    in.met = met.data();
    for (std::size_t i = 0; i < in.metCount; ++i)
        if (met[i].wanted || met[i].unit.id == store.chosen.id)
            Judge(botAI, met[i]);
    if (store.chosen.id)
        KeepChosenMark(botAI, bot, store, in, met, now);
    std::uint64_t lead = 0;
    float least = 0.0f;
    for (std::size_t i = 0; i < in.metCount; ++i)
    {
        float const yards = bot->GetExactDist2d(met[i].unit.x, met[i].unit.y);
        if (!met[i].wanted || !SteeringRules::Takeable(met[i]) || (lead && yards >= least))
            continue;
        lead = met[i].unit.id;
        least = yards;
    }
    return lead &&
           AttackWalk(botAI, bot, store, lead, SteeringRules::WordOf(SteeringRules::WalkWhy::Wanted), true, now);
}

// The creature a row names: the answer's own, else the nearest one whose circle meets the route
std::uint64_t NamedBy(WalkChoiceRules::WalkOut const& out, WayRoundRules::Input const& in)
{
    if (out.creature)
        return out.creature;
    std::uint64_t named = 0;
    float least = 0.0f;
    for (std::size_t c = 0; c < in.circleCount; ++c)
    {
        float const yards = WayRoundRules::EdgeAt(in.circles[c], in.bot, 0.0f);
        if ((named && yards >= least) ||
            !WayRoundRules::Meets(in, WayRoundRules::MEET_YARDS, in.numbers.sightYards, 1u << c))
            continue;
        named = in.circles[c].id;
        least = yards;
    }
    return named;
}

// `<answer> <why>` when the walk's answer changes (AV4a): value the yards to the creature; the cost left in yards, the
// fight's price and the wait at this place in seconds, the answers struck, and what a search cut short had used
void AnswerRow(Player* bot, Store const& store, WalkChoiceRules::WalkOut const& out, std::uint64_t creature)
{
    WayStore const& way = *store.way;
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
        if (circle.entry == WayRoundRules::Entry::Fight)
            alternatives.Add({"price", circle.fightSeconds});
    }
    if (std::isfinite(out.cost))
        alternatives.Add({"cost", out.cost});
    if (out.waitPlaceMs)
        alternatives.Add({"waited", static_cast<float>(out.waitPlaceMs) / 1000.0f});
    if (out.struck)
        alternatives.Add({"struck", static_cast<float>(out.struck)});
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

// The walk source's entries: the way's next point with the margins the way keeps to the creatures the bot knows, or
// the bot's own spot while it waits; no keep-out of a wanted creature nor of the one to fight
void SetWalk(PlayerbotAI* botAI, Player* bot, Store& store, WalkChoiceRules::WalkOut const& out,
             WantedIds const& wanted, std::uint32_t now)
{
    WayStore const& way = *store.way;
    bool const walks = store.hold == SteeringRules::WalkHold::None;
    std::uint64_t const fights = out.answer == WalkChoiceRules::Answer::Fight ? out.creature : 0;
    std::array<Entry, SteeringRules::UNITS_MAX> drops{};
    std::size_t dropCount = 0;
    for (std::size_t i = 0; i < store.unitCount && dropCount < SteeringRules::LIST_MAX / 2; ++i)
    {
        std::uint64_t const id = store.units[i].id;
        if (!id || (id != fights && std::find(wanted.begin(), wanted.end(), id) == wanted.end()))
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
        count = SteeringRules::WalkEntries({bot->GetPositionX(), bot->GetPositionY()}, nullptr, 0,
                                           RankValue(Rank::Walk), entries.data(), entries.size());
    std::copy_n(drops.begin(), dropCount, entries.begin() + static_cast<std::ptrdiff_t>(count));
    count += dropCount;
    if (SteeringRules::Holds(store.list, SourceValue(Source::Walk)))
        SteeringRules::Replace(store.list, SourceValue(Source::Walk), entries.data(), count, now, RENEW_LAPSE_MS);
    else
        Set(botAI, Source::Walk, entries.data(), count, RENEW_LAPSE_MS);
}

// The attack took the bot from the walk source. False: the list emptied and the layer handed the bot back
bool LeaveForFight(PlayerbotAI* botAI, Player* bot, Store& store, bool held, std::uint32_t now)
{
    store.walkWord = nullptr;
    return !held || Withdraw(botAI, bot, store, "fight", now);
}

// One question and one act for a bot that walks `route` (AV4a; awareness-supervised INTERFACE.md §1, §2), at each step
// of the watch and, while the walk source holds the bot, of the layer. `look`: a wanted creature and the one to fight
// are attacked at WATCH_MS. False: the layer handed the bot back
bool StepWalk(PlayerbotAI* botAI, Player* bot, Store& store, WayRouteRules::Route const& route,
              SteeringRules::AttentionList const& attention, bool look, std::uint32_t now)
{
    using WalkChoiceRules::Answer;
    PerfMonitorScope const scope(Row(ROW_WALK_CHOICE));
    bool const held = SteeringRules::Holds(store.list, SourceValue(Source::Walk));
    Targets const targets = TargetsOf(botAI, bot);
    if (look && AttackWanted(botAI, bot, store, attention, targets, route, now))
        return LeaveForFight(botAI, bot, store, held, now);
    // An attack under way is the fight's, also before the first blow
    Unit const* const victim = bot->GetVictim();
    std::uint64_t const attacks = victim ? victim->GetGUID().GetRawValue() : 0;
    bool const fights = bot->IsInCombat() || targets.Has(attacks);
    if (held && fights)
        return Withdraw(botAI, bot, store, "fight", now);

    if (!store.way)
        store.way = std::make_unique<WayStore>();
    WayStore& way = *store.way;
    if (!held)
        way.told = Answer::Nothing;
    WantedIds const wanted = WantedOf(store, targets);
    ReadCircles(botAI, bot, store, wanted, way, now);
    WalkChoiceRules::WalkIn in;
    in.nowMs = now;
    in.way.bot = {bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    in.way.speed = std::max(bot->GetSpeed(MOVE_RUN), 1.0f);
    in.way.goal = route.goal;
    in.way.route = route.points.data();
    in.way.routeCount = route.count;
    in.way.final = route.final;
    in.way.circles = way.circles.data();
    in.way.circleCount = way.circleCount;
    // The walk itself goes the last yards, else the layer would keep the bot at its end
    if (WayRoundRules::Yards(route.goal, in.way.bot) <= WayRouteRules::ARRIVED_YARDS &&
        !WayRoundRules::Meets(in.way, WayRoundRules::CELL_MARGIN_YARDS, WayRouteRules::ARRIVED_YARDS))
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
    in.attacker = attacks;
    in.unit = route.unit;
    if (in.busy == WalkChoiceRules::Busy::No && (way.state.on || WayMeets(in.way)))
        MarkCircles(botAI, way, now);
    in.hidden = way.hidden;
    in.moves = way.moves;
    if (held)
    {
        std::uint32_t const heldMs = getMSTimeDiff(way.calledMs, now);
        store.walkHeldMs += heldMs;
        walkHeldAll.fetch_add(heldMs, std::memory_order_relaxed);
    }
    way.calledMs = now;
    WalkChoiceRules::WalkOut const out = StepWay(bot, way, in);
    if (out.asked)
    {
        ++store.walkChoices;
        walkAsksAll.fetch_add(1, std::memory_order_relaxed);
        way.edgeCount = way.circleCount;
        for (std::size_t c = 0; c < way.circleCount; ++c)
            way.edges[c] = {way.circles[c].id, way.state.found.leastEdge[c]};
    }
    if (!way.state.on)
        FreeWay(way);
    bool const waits = out.answer == Answer::Wait || out.answer == Answer::GiveUp;
    if (!waits && out.answer != Answer::Round && (out.answer != Answer::Fight || in.busy != WalkChoiceRules::Busy::No))
        return !held || Withdraw(botAI, bot, store, WalkChoiceRules::WordOf(out.why), now);

    bool const changed = out.answer != way.told;
    if (changed || out.why != way.toldWhy || out.creature != way.toldCreature)
    {
        way.told = out.answer;
        way.toldWhy = out.why;
        way.toldCreature = out.creature;
        store.walkCreature = NamedBy(out, in.way);
        AnswerRow(bot, store, out, store.walkCreature);
    }
    store.walkWord = WalkChoiceRules::WordOf(out.answer);
    if (!held)
    {
        store.walkBeginMs = now;
        KeepRoute(botAI, bot, store, route, targets);
    }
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
        // A follower's give-up is no caller's: a stamp would end an order or a status it does not walk for (AV.32)
        store.blockedMs = in.unit ? 0 : std::max<std::uint32_t>(now, 1);
        way.gaveUpMs = now;
        // The creatures that shut the route, for TakeBlocked
        store.walkSeenCount = 0;
        for (std::size_t c = 0; c < way.circleCount && store.walkSeenCount < store.walkSeen.size(); ++c)
            if (way.state.found.shuts >> c & 1u)
                store.walkSeen[store.walkSeenCount++] = {way.circles[c].id, {}, SteeringRules::WalkAnswer::Danger};
    }
    else if (getMSTimeDiff(way.gaveUpMs, now) >= SteeringRules::BLOCKED_HOLD_MS)
    {
        // No walk took the end it was given: it is over all the same
        store.way.reset();
        return Withdraw(botAI, bot, store, "net", now);
    }
    if (look && out.answer == Answer::Fight &&
        AttackWalk(botAI, bot, store, out.creature, WalkChoiceRules::WordOf(out.why), false, now))
        return LeaveForFight(botAI, bot, store, held, now);
    SetWalk(botAI, bot, store, out, wanted, now);
    return true;
}

// The walk source at each step of the layer while it holds the bot: the rest of its route, whose end goes along with
// the creature it was set at. False: the layer handed the bot back
bool KeepWay(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t now)
{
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
    bool const look = getMSTimeDiff(store.holdLookMs, now) >= WalkChoiceRules::WATCH_MS;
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
    if (!bot->IsInCombat() && store.way->state.begun &&
        WayRoundRules::Yards(store.way->state.goal, here) <= WayRouteRules::ARRIVED_YARDS)
        store.way.reset();
    else
        FreeWay(*store.way);
}

// A bot that recovers on its walk: the clocks stand and the creatures it knows stay known
void RestOnWay(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t now)
{
    store.walkSeenCount = 0;
    if (!store.way || !store.way->state.begun)
        return;
    WayStore& way = *store.way;
    ReadCircles(botAI, bot, store, WantedOf(store, TargetsOf(botAI, bot)), way, now);
    WalkChoiceRules::WalkIn in;
    in.nowMs = now;
    in.way.bot = {bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    in.way.goal = way.state.goal;
    in.unit = way.state.unit;
    in.way.circles = way.circles.data();
    in.way.circleCount = way.circleCount;
    in.hidden = way.hidden;
    in.busy = WalkChoiceRules::Busy::Eats;
    way.calledMs = now;
    StepWay(bot, way, in);
}

// What arms the watch and keeps it armed (SteeringRules::Watches): the bot moves (a raw move about to be given, or a
// spline under way), outside a fight, alive, on no transport, vehicle or flight path; AS15 (AS.56): or it recovers
// (Awareness::RecoverFactsOf: its recovery runs, or it is sick)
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
    return in;
}

// AS15 (AS.56, AS.57): the watch asks recovery's near test, not the walk's choice, while the recovery runs, and for a
// sick bot past it that stands outside a fight (one that walks its goal has the walk's choice)
bool RecoveryWatch(SteeringRules::WatchIn const& in) { return in.resting || (in.sick && !in.moves && !in.inFight); }

// The recovery's stay (AS15, AS.56): one entry of the source Recover, within RECOVER_SPOT_YARDS of where the bot
// rested when a creature came near; a new stay stands the bot first, so the layer's first order never finds it
// sitting (the layer may step before the AI's tick). The layer's step renews it (KeepRecover)
void Stay(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t now)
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
    }
    SteeringRules::Entry entry;
    entry.anchor = SteeringRules::Anchor::Point;
    entry.x = store.recoverX;
    entry.y = store.recoverY;
    entry.kind = SteeringRules::Kind::Within;
    entry.range = RECOVER_SPOT_YARDS;
    entry.rank = RankValue(Rank::Recover);
    if (holds)
        SteeringRules::Replace(store.list, recover, &entry, 1, now, RENEW_LAPSE_MS);
    else
        Set(botAI, Source::Recover, &entry, 1, RENEW_LAPSE_MS);
}

// The stay at each step while it holds (AS15, AS.56): renewed while the bot recovers and a creature is near (the
// picture FillNear just read), else withdrawn; a fight ends the recovery and so withdraws it. False: the withdraw
// emptied the list and the layer handed the bot back (its `recover` action sits it again)
bool KeepRecover(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t now)
{
    std::uint8_t const recover = SourceValue(Source::Recover);
    if (!SteeringRules::Holds(store.list, recover))
        return true;
    SteeringRules::WatchIn const in = WatchOf(botAI, bot, false);
    if (!in.ghost && RecoveryWatch(in) &&
        SteeringRules::AnyRecoveryNear(WatcherOf(bot), store.units.data(), store.unitCount))
    {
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
// target, the spell or heal distance of the others. Read only for the hold after a refused row and the height test
float DefaultReach(FightPlaceRules::Role role, SteeringRules::Unit const* target)
{
    switch (role)
    {
        case FightPlaceRules::Role::Ranged:
            return sPlayerbotAIConfig.SpellDistance;
        case FightPlaceRules::Role::Healer:
            return sPlayerbotAIConfig.HealDistance;
        default:
            return target ? target->closesTo : 0.0f;
    }
}

// The reach region's yards now: the latched ones, else the role's
float ReachNow(Store const& store, SteeringRules::Unit const* anchor)
{
    return (store.fightAllow & FIGHT_LATCHED) && store.fightReach > 0.0f ? store.fightReach
                                                                         : DefaultReach(store.fightRole, anchor);
}

// A flight from a lost fight runs
bool Flees(PlayerbotAI* botAI, Store const& store)
{
    return Awareness::Fleeing(botAI) || SteeringRules::Holds(store.list, SourceValue(Source::Flight));
}

// FP4: the layer orders nothing here
bool CannotOrder(Player* bot)
{
    return bot->GetVehicle() || bot->GetTransport() || bot->IsInFlight() || bot->IsInWater();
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

// AU60c: how the enemy moves, for FightBack's step. Of its slows only the strongest counts (Unit::UpdateSpeed)
void FillEnemyPace(FightPlaceRules::Facts& f, Unit const* enemy)
{
    f.enemyMoves = CanMove(enemy);
    f.enemySpeed = enemy->GetSpeed(MOVE_RUN);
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

// FP4's sight of the anchor, asked of the engine at most every SIGHT_RECHECK_MS (the near fill's pace): CF.330's sight
// of a point (SeesFromPoint) where the bot stands, eye to eye, with the arrival check's flags (a friend's the cast's).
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
                                              bot->IsFriendlyTo(unit));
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

// Fight's entries went. CF.117: an escape under way ends with them (1: its areas went, 2: Fight's rule stopped for
// another reason); so does a stretch of danger rows out of reach
void FightLeft(Player* bot, Store& store)
{
    DangerEndRow(bot, store, FactAreas(store) ? 2 : 1, getMSTime());
    DangerWaitRow(bot, store, false, 0);
}

// Another move or stop has the bot (FP3, AU12a), and the shift yields to it: a movement that is not the layer's, the
// path the action ordered for Fight, a spell's movement, or a stop of the AI for FOREIGN_STOP_MS
bool ForeignHas(Player* bot, Store const& store, std::uint32_t now)
{
    return store.fightForeign || store.fightPath || Carried(bot) ||
           (store.fightRaw && getMSTimeDiff(store.fightRawMs, now) < FightPlaceRules::FOREIGN_STOP_MS);
}

// The fight's own sources held entries before this step (`fight`, `shift`) and hold none after it, for a reason that
// ends their move (the fight, a flight, "stay", a veto, the cast's end, a lead's end), not for another order or a path:
// the layer's order under way stops when no other source holds entries
void StopLeft(Player* bot, Store& store, bool fight, bool shift, FightPlaceRules::Why why, std::uint32_t now)
{
    using FightPlaceRules::Why;
    if ((!fight && !shift) || SteeringRules::Active(store.list) || why == Why::Path || why == Why::ForeignMove ||
        why == Why::ForeignStop || why == Why::CannotOrder || (!fight && ForeignHas(bot, store, now)))
        return;
    if (OwnOrderRuns(bot, store) && !Carried(bot))
    {
        bot->StopMoving();
        ++store.stops;
    }
    store.ordered = false;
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
    // FP3: a movement that is not the layer's own (a generator on the stack, or a spline the layer did not give;
    // Fight's path is its own while it runs), and since when it has the bot: a new generator starts its own clock
    // (CF13f: a chase given over a point move gets its 5 s)
    WatchOwnMoves(bot, store, now);
    MovementGeneratorType const generator = bot->GetMotionMaster()->GetCurrentMovementGeneratorType();
    bool const foreign = !store.fightPath && (generator != IDLE_MOTION_TYPE ||
                                              (!bot->movespline->Finalized() && !OwnOrderRuns(bot, store)));
    if (foreign && (!store.fightForeign || static_cast<std::uint8_t>(generator) != store.fightForeignType))
        store.fightForeignMs = now;
    store.fightForeign = foreign;
    store.fightForeignType = static_cast<std::uint8_t>(generator);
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
    // CF.115: while areas are near, the combat engine's multipliers are asked about "avoid aoe" at every step; a veto
    // leaves them out of this step's facts, nothing kept
    bool vetoed = false;
    if (store.areaCount)
    {
        Multiplier* by = nullptr;
        vetoed = !FightAreas::DangerAllowed(botAI, &by);
        if (vetoed && !store.areaVetoed)
            DangerVetoRow(bot, store, by);
    }
    store.areaVetoed = vetoed;
    if (!FightAreaRules::FightRuns(casting, refused, (store.fightAllow & FIGHT_LATCHED) != 0, FactAreas(store)))
    {
        store.fightWhyAnchor = 0;
        store.fightWalkFirst = false;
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
    f.reach = ReachNow(store, anchor);
    f.reachMelee = latched && store.fightReach > 0.0f ? store.fightMelee
                                                      : store.fightRole == FightPlaceRules::Role::Melee ||
                                                            store.fightRole == FightPlaceRules::Role::Tank;
    // FP4's facts, asked only while a row that moves the bot is on: the anchor's height, its sight within FAR_YARDS,
    // and the floor of the straight line to the reach's edge
    if (anchor && latched)
    {
        float const dx = anchor->x - f.x;
        float const dy = anchor->y - f.y;
        float const yards = std::sqrt(dx * dx + dy * dy);
        f.heightOutOfReach = std::fabs(bot->GetPositionZ() - anchor->z) > f.reach;
        if (yards <= FightPlaceRules::FAR_YARDS && !f.heightOutOfReach)
        {
            f.targetInSight = AnchorInSight(bot, store, *anchor, now);
            if (f.targetInSight && yards > f.reach)
            {
                G3D::Vector3 const from(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
                SteeringRules::GroundAnswer const ground = GroundAt(bot, from, std::atan2(dy, dx), yards - f.reach);
                f.straightHasNoFloor = !SteeringRules::Passes(ground, yards - f.reach);
            }
        }
    }
    f.casting = casting;
    f.sinceMoveRefusedMs = store.fightRefused ? getMSTimeDiff(store.fightRefusedMs, now) : FightPlaceRules::NEVER_MS;
    f.allowDanger = (store.fightAllow & FightBit(FightRow::Danger)) != 0;
    f.areas = store.areas.data();
    f.areaCount = FactAreas(store);
    f.allowReach = (store.fightAllow & FightBit(FightRow::Reach)) != 0;
    f.allowPlace = (store.fightAllow & FightBit(FightRow::Place)) != 0;
    f.allowBack = (store.fightAllow & FightBit(FightRow::Back)) != 0;
    // FightPlace's and FightBack's facts, read only while their row is on: today's conditions of set behind and tank
    // face; the enemy whose strike reach a ranged bot or a healer keeps out of
    if (f.allowPlace)
        f.placeWanted = PlaceWantedNow(bot, f.role, f.targetId, f.groupAngle);
    if (std::uint64_t const enemyId = f.allowBack ? FightPlaceRules::BackEnemy(f, selected) : 0)
        if (Unit* enemy = ObjectAccessor::GetUnit(*bot, ObjectGuid(enemyId)))
        {
            f.enemyId = enemyId;
            f.enemyReach = enemy->GetMeleeRange(bot);
            f.enemyCasts = EnemyCasts(enemy);
            FillEnemyPace(f, enemy);
            if (store.fightCastMs)
                f.nextCastSeconds = static_cast<float>(store.fightCastMs) / 1000.0f;
            // Only a judged fight's forecast says how it ends
            AwarenessRules::FightAnswer const* const judged = Awareness::FightJudgement(botAI);
            f.hardFight = judged && judged->scope == AwarenessRules::FightScope::Judged &&
                          judged->stayEnd < FightPlaceRules::HARD_FIGHT_SHARE;
        }
    f.needsDistance = f.allowBack && store.fightTooClose &&
                      getMSTimeDiff(store.fightTooCloseMs, now) <= FightPlaceRules::TOO_CLOSE_MS;
    f.otherSource = !OnlyFightSources(store.list);
    f.foreignMoves = foreign;
    f.foreignEnds = generator != CHASE_MOTION_TYPE && generator != FOLLOW_MOTION_TYPE;
    f.foreignMs = foreign ? getMSTimeDiff(store.fightForeignMs, now) : 0;
    f.sinceForeignStopMs = store.fightRaw ? getMSTimeDiff(store.fightRawMs, now) : FightPlaceRules::NEVER_MS;

    std::array<Entry, SteeringRules::LIST_MAX> entries{};
    FightPlaceRules::Result const result =
        FightPlaceRules::Entries(f, store.fightMemory, entries.data(), entries.size());
    PlaceRestRow(bot, store.fightMemory, result.memory);
    KiteRows(bot, store, f, result.memory.back, now);
    store.fightMemory = result.memory;
    // CF.122: the cast gate reads the step's walk first; the bound's end writes its row
    store.fightWalkFirst = result.walkFirst;
    if (result.walkGaveUp && EventLog::Wanted(EventLog::EventType::Steer))
        EventLog::Emit(bot, EventLog::EventType::Steer, "walk first gave up", 0, 0);
    // CF.114: other code's point move ended the place row; only its action's grant switches it on again
    if (result.placeYields)
    {
        store.fightAllow = static_cast<std::uint8_t>(store.fightAllow & ~FightBit(FightRow::Place));
        PlaceYieldRow(bot, store.fightForeignType, f.foreignMs);
    }
    ++store.fightSteps;
    store.fightWhy = result.why;
    store.fightWhyAnchor = f.allowReach ? f.targetId : 0;
    DangerWaitRow(bot, store, result.dangerRows > 0 && f.targetId && !result.inReach, now);
    if (HasFightRow(entries.data(), result.count))
    {
        SteeringRules::Replace(store.list, fight, entries.data(), result.count, now, RENEW_LAPSE_MS);
        return result.why;
    }
    SteeringRules::Clear(store.list, fight);
    FightLeft(bot, store);
    return result.why;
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
    f.canOrder = !CannotOrder(bot) && TestConstraints::ActsOnItsOwn(botAI->testConstraints);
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
        return;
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
    f.reach = ReachNow(store, anchor);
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

void Step(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t now)
{
    store.due = false;
    store.nextStepMs = now + STEP_MS;
    if (store.testRenew && store.testCount && TestConstraints::Steers(botAI->testConstraints))
        SteeringRules::Replace(store.list, SourceValue(Source::Test), store.testEntries.data(), store.testCount, now,
                               RENEW_LAPSE_MS);
    SteeringRules::Lapse(store.list, now);
    // CF13c (FP1): an armed fight steps with no entries; it stays armed, so no end and begin rows come between
    bool filled = false;
    if (store.fightArmed)
    {
        bool const fight = SteeringRules::Holds(store.list, SourceValue(Source::Fight));
        bool const shift = SteeringRules::Holds(store.list, SourceValue(Source::Shift));
        // The shift's entries of the step before make room for the fight's, which go first
        SteeringRules::Clear(store.list, SourceValue(Source::Shift));
        FightPlaceRules::Why const why = KeepFight(botAI, bot, store, now, filled);
        if (store.fightArmed)
        {
            KeepShift(botAI, bot, store, now, filled);
            StopLeft(bot, store, fight, shift, why, now);
        }
    }
    if (!SteeringRules::Active(store.list))
    {
        if (!store.fightArmed)
            End(botAI, bot, store, store.cleared ? EndWhy::Cleared : EndWhy::Lapsed);
        return;
    }
    if (!store.running)
    {
        store.running = true;
        store.beginMs = now;
        BeginRow(bot, store);
    }
    ++store.steps;
    if (store.steps > 1)
    {
        store.walkedYards += bot->GetExactDist2d(store.lastX, store.lastY);
        if (!bot->movespline->Finalized())
            store.movingMs += getMSTimeDiff(store.lastStepMs, now);
    }
    store.lastX = bot->GetPositionX();
    store.lastY = bot->GetPositionY();
    store.lastStepMs = now;
    stepsAll.fetch_add(1, std::memory_order_relaxed);
    if (!filled)
        FillNear(botAI, bot, store, ROW_NEAR);
    if (!KeepWay(botAI, bot, store, now) || !KeepRecover(botAI, bot, store, now))
        return;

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
    in.entries = store.list.entries.data();
    in.entryCount = store.list.count;
    in.defaultRank = RankValue(Rank::DefaultKeepOut);
    in.memory = store.memory;
    in.nowMs = now;

    G3D::Vector3 const from(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
    // The ground's refusals, for the wobble row: the directions that did not pass, with the yards the floor reached
    store.refusedNow = 0;
    // A step under a way takes the test the way's question took: else the bot stands at a corner of the mesh
    bool const way = std::any_of(in.entries, in.entries + in.entryCount, [](Entry const& e) { return e.way; });
    auto ground = [bot, &from, &store, way](float angle, float yards)
    {
        SteeringRules::GroundAnswer const answer =
            way ? GroundOnWay(bot, from, angle, yards, from.z) : GroundAt(bot, from, angle, yards);
        if (!SteeringRules::Passes(answer, yards))
        {
            long const index = std::lround(angle / (SteeringRules::TWO_PI / SteeringRules::DIRECTIONS));
            std::size_t const k = static_cast<std::size_t>(index) % SteeringRules::DIRECTIONS;
            store.refusedNow |= 1u << k;
            store.reached[k] = answer.reached;
        }
        return answer;
    };
    SteeringRules::State const before = store.last.report.state;
    {
        PerfMonitorScope const scope(Row(way ? ROW_DECIDE_WAY : ROW_DECIDE));
        store.last = SteeringRules::Decide(in, ground);
    }
    store.stepped = true;
    store.memory = store.last.memory;
    store.groundTests += store.last.groundTests;
    groundAll.fetch_add(store.last.groundTests, std::memory_order_relaxed);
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
    if (danger && store.last.decision.move == SteeringRules::Move::Go && CastingNow(bot))
        CombatRecord::StopOwnCasts(bot, CastBreak::Reason::AreaDanger);
    DangerRows(bot, store, danger, now);
    Order(bot, store, store.last.decision);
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
        WobbleRow(bot, store, move, now);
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
        return;
    Player* bot = botAI->GetBot();
    if (!SteeringRules::Watches(WatchOf(botAI, bot, raw == Raw::Move || !bot->movespline->Finalized())))
        return;
    ArmStore(botAI, bot, StoreOf(botAI), getMSTime());
}

// The watch's step (AS16, §19.6): every WATCH_MS while armed and no source has entries, the near picture and the
// attention rule, nothing else; a creature newly with attention wakes the AI. It disarms once the bot stands or fights
// with no walk's order left, dies, boards or flies. Its whole step goes to a row by the units seen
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
            creatureNear = SteeringRules::AnyRecoveryNear(watcher, store.units.data(), store.unitCount);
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
            if (post.clear || steers)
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
        if (post.clear)
        {
            if (botAI->steering)
            {
                botAI->steering->testCount = 0;
                botAI->steering->testRenew = false;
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
                                                                  : SteeringRules::Kind::Within;
                    entry.range = item.a;
                    entry.rank = RankValue(item.what == Item::What::Farther ? Rank::TestKeepOut : Rank::TestBand);
                    break;
                }
            }
            entries[count++] = entry;
        }
        if (!count)
            continue;
        Set(botAI, Source::Test, entries.data(), count, post.once ? post.lapseMs : RENEW_LAPSE_MS);
        Store& store = *botAI->steering;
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
        case Rank::FightHold:
            return "FightHold";
        case Rank::DefaultKeepOut:
            return "DefaultKeepOut";
        case Rank::FightShift:
            return "FightShift";
        case Rank::FightReach:
            return "FightReach";
        case Rank::FightKeepLow:
            return "FightKeepLow";
        case Rank::FightPlace:
            return "FightPlace";
        case Rank::FightBack:
            return "FightBack";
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
    if (entry.anchor == SteeringRules::Anchor::Point)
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
                       : decision.move == SteeringRules::Move::Stand ? "stand"
                                                                     : "none";
    lines.push_back(Acore::StringFormat(
        "[AW] {} steer: active {} state {} at {:.1f} {:.1f} moving {} list {} units {} decision {} {:.0f} deg "
        "{:.1f} yd quiet {} ms stuck {} ms; steps {} orders {} stops {} carried {} ground tests {} launches lost {} "
        "walked {:.1f} "
        "yd moving {} ms raw held {} wakes {} woken checks {} wobbles {} rows {}; {}",
        name, SteeringRules::Active(store->list) ? "true" : "false", StateName(last.report.state), bot->GetPositionX(),
        bot->GetPositionY(), bot->movespline->Finalized() ? "no" : "yes", store->list.count, store->unitCount, move,
        decision.angle / DEGREE, decision.yards, last.report.quietMs, last.report.stuckMs, store->steps, store->orders,
        store->stops, store->carried, store->groundTests, store->refusedLaunches, store->walkedYards, store->movingMs,
        store->refusedRaw, store->wakes, store->wokenChecks, store->wobbles, store->wobbleRows, all));
    // The directions the last step's ground fell short on (degrees:yards reached; not "refused": scenario.js reads
    // that word in a reply as a failed command) and the pet the default keep-outs make room for
    std::string shortOn;
    for (std::size_t k = 0; k < SteeringRules::DIRECTIONS; ++k)
        if (store->refusedNow & (1u << k))
            shortOn +=
                Acore::StringFormat(" {:.0f}:{:.1f}", SteeringRules::DirectionAngle(k) / DEGREE, store->reached[k]);
    Pet const* pet = bot->GetPet();
    std::string const petText = pet && pet->IsInWorld() ? Acore::StringFormat("pet at {:.1f} yd, margin plus {:.1f} yd",
                                                                              bot->GetExactDist2d(pet), PetYards(bot))
                                                        : std::string("pet none");
    lines.push_back(Acore::StringFormat("[AW] {} steer last step: ground short{}; {}", bot->GetName(),
                                        shortOn.empty() ? std::string(" on none") : shortOn, petText));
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
        else if (what == "farther" || what == "within")
        {
            item.what = what == "farther" ? Item::What::Farther : Item::What::Within;
            float entry = 0.0f;
            if (!ParseFloat(words, at, entry) || entry <= 0.0f || !ParseFloat(words, at, item.a))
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
    if (SteeringRules::AnyRecoveryNear(WatcherOf(bot), store.units.data(), store.unitCount))
        Stay(botAI, bot, store, now);
}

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

bool FightWantsPath(PlayerbotAI* botAI, std::uint64_t anchorId)
{
    Store const* store = botAI->steering.get();
    return store && store->fightArmed && anchorId && store->fightWhyAnchor == anchorId &&
           (store->fightWhy == FightPlaceRules::Why::Path || store->fightWhy == FightPlaceRules::Why::CannotOrder);
}

void FightPathOrdering(PlayerbotAI* botAI, bool on, bool moved)
{
    Store* store = botAI->steering.get();
    if (!store || !store->fightArmed)
        return;
    store->fightPathing = on;
    Movement::MoveSpline const* spline = botAI->GetBot()->movespline;
    if (on || !moved || spline->Finalized())
        return;
    G3D::Vector3 const end = spline->FinalDestination();
    store->fightPath = true;
    store->fightPathX = end.x;
    store->fightPathY = end.y;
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
    memo->yes = botAI->GetBot()->IsWithinLOSInMap(unit);
    sightRaysAll.fetch_add(1, std::memory_order_relaxed);
    return memo->yes;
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

bool EnemyCasts(Unit const* unit) { return unit->IsNonMeleeSpellCast(false, false, true); }

void NoteTooClose(PlayerbotAI* botAI)
{
    Store& store = StoreOf(botAI);
    store.fightTooClose = true;
    store.fightTooCloseMs = getMSTime();
}

void NoteCastDone(Player* caster, Spell* spell)
{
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

void FightMoveRefused(PlayerbotAI* botAI)
{
    Store* store = botAI->steering.get();
    if (!store || !store->fightArmed)
        return;
    std::uint32_t const now = getMSTime();
    if (SteeringRules::Active(store->list) &&
        FightPlaceRules::StepGoesFirst(store->fightCastWait, store->last.decision.move, store->memory.broken,
                                       store->memory.worstRank, now))
        return;
    store->fightRefused = true;
    store->fightRefusedMs = now;
    store->due = true;
    botAI->AddWork(BotWork::Steer);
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
            SteeringRules::Holds(store->list, SourceValue(Source::Shift))) &&
           OwnOrderRuns(botAI->GetBot(), *store);
}

SteeringRules::Report const* Read(PlayerbotAI const* botAI)
{
    return botAI->steering ? &botAI->steering->last.report : nullptr;
}

bool Active(PlayerbotAI const* botAI) { return botAI->steering && SteeringRules::Active(botAI->steering->list); }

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
    if (!store || !store->way || !store->way->route.noted ||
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

void DropBlocked(PlayerbotAI* botAI)
{
    if (botAI && botAI->steering)
        botAI->steering->blockedMs = 0;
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

bool TakeBlocked(PlayerbotAI* botAI, std::vector<ObjectGuid>* by)
{
    Store* store = botAI ? botAI->steering.get() : nullptr;
    if (!store || !store->blockedMs)
        return false;
    std::uint32_t const now = getMSTime();
    bool const fresh = getMSTimeDiff(store->blockedMs, now) <= SteeringRules::BLOCKED_HOLD_MS;
    store->blockedMs = 0;
    if (by && fresh)
        for (std::size_t i = 0; i < store->walkSeenCount; ++i)
            if (store->walkSeen[i].last == SteeringRules::WalkAnswer::Danger)
                by->push_back(ObjectGuid(store->walkSeen[i].id));
    // The walk ends here. A stamp nobody took in time, as before a fight, ends nothing: the walk's state goes on
    if (fresh || store->hold == SteeringRules::WalkHold::Blocked)
        store->way.reset();
    if (store->hold == SteeringRules::WalkHold::Blocked && SteeringRules::Holds(store->list, SourceValue(Source::Walk)))
    {
        WalkRow(botAI->GetBot(), *store, "back", "taken", static_cast<float>(getMSTimeDiff(store->walkBeginMs, now)),
                0);
        // The walk's own order still runs when the caller takes the give-up before the layer's first step under the
        // hold stopped it: left running, it walks at the creature until the next look gives up a second time (AV.38)
        if (Player* bot = botAI->GetBot(); !Carried(bot))
        {
            bot->StopMoving();
            ++store->stops;
        }
        store->hold = SteeringRules::WalkHold::None;
        store->walkWord = nullptr;
        Clear(botAI, Source::Walk);
    }
    return fresh;
}

SteeringRules::AttentionList const* Attention(PlayerbotAI const* botAI)
{
    Store const* store = botAI->steering.get();
    return store && store->watching && !SteeringRules::Active(store->list) ? &store->attention : nullptr;
}

bool Refuses(PlayerbotAI* botAI, Raw raw)
{
    if (!botAI)
        return false;
    Store* store = botAI->steering.get();
    bool const active = store && SteeringRules::Active(store->list);
    bool const fightOnly = active && OnlyFightSources(store->list);
    if (!SteeringRules::RefusesRaw(active, store && store->watching, fightOnly))
    {
        // FP3: the AI's move or stop goes through; the fight's step leaves the bot to it (a stop for FOREIGN_STOP_MS)
        if (store && store->fightArmed && raw == Raw::Move && !store->fightPathing)
        {
            store->fightRaw = true;
            store->fightRawMs = getMSTime();
        }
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
        if (!bot->IsAlive() || bot->GetMapId() != store->mapId || bot->GetInstanceId() != store->instanceId)
        {
            End(botAI, bot, *store, bot->IsAlive() ? EndWhy::Moved : EndWhy::Died);
            store->way.reset();
            store->mapId = bot->GetMapId();
            store->instanceId = bot->GetInstanceId();
        }
        // A store without entries steps only when a source changed them (the end) or while a fight is armed (CF13c);
        // the watch steps while armed
        bool const steps = SteeringRules::Active(store->list) || store->fightArmed;
        // AU12b: the end of the bot's own cast makes the step due, before the engine can begin the next cast
        bool const castEnded = store->fightSawCast && FightPlaceRules::CastEnded(store->fightSawCast, CastingNow(bot));
        if (store->due || castEnded || (steps && SteeringRules::Ended(store->nextStepMs, now)))
            Step(botAI, bot, *store, now);
        if (SteeringRules::Active(store->list))
            return;
        if (store->watching && SteeringRules::Ended(store->nextWatchMs, now))
            Watch(botAI, bot, *store, now);
        if (store->watching || store->fightArmed)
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
    else if (words[0] != "set" || !ParseItems(words, 1, post))
    {
        handler->SendErrorMessage(
            "Usage: .playerbots aw steer <bot> [print [<tag>] | clear | goal <entry>|off | set [free] [once <ms>] "
            "<item> ..]; items: "
            "place <x> "
            "<y> <range> | "
            "away <degrees> <yd> <range> | farther <entry> <yd> | within <entry> <yd> | hold");
        return false;
    }
    bool const clear = post.clear;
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
