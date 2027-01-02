/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ENGINERULES_H
#define _PLAYERBOT_ENGINERULES_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

// When an attacked bot enters its combat engine, waits or leaves (combat-foundation CF9e, PLAN §3.11): one rule,
// asked right after the scheduler's events, so no action delay, cast wait or multiplier can hold it. The first step
// that applies decides; steps 4 to 6 only in the open world (CF9d wired step 6, the drop, and removed the release), but
// for step 6's drop of a chosen creature nobody fights, which holds in instances too (ChosenUnfought).
// Pure rules: no bots, no server, so tests/engine-rules-selftest.cpp drives them.
namespace EngineRules
{
#ifdef ENGINE_RULES_MUTANTS
enum class Mutant
{
    None,
    OtherNotAsked,    // a creature without a way is let go also when no other attacker can be fought
    ItselfAsOther,    // ... when the only fightable attacker is that creature
    GapNotAsked,      // the measured unit outlives a rest
    BesideOff,        // the rule before awareness-8 BA9: hidden and let go last wherever the creature stands
    YardsNotAsked,    // ... pass at any distance
    HeightNotAsked,   // ... on any floor
    StrikeNotAsked,   // ... also of a creature that cannot reach its victim
    LiftNotKept,      // a creature let go a second time waits a whole time again
    ShotOff,          // the rule before awareness-8 BA3: a melee bot stands before the closed way to a shooter
    ReachNotAsked,    // ... fights an attacker that neither stands in its reach nor comes to it
    ShelterNotAsked,  // ... leaves though a place out of the shooter's sight is near
    HurtNotAsked,     // ... leaves a shooter whose health falls
    AsideAsDropped,   // a shooter set aside is refused for good, as one let go
    HideForever,      // the hide has no bound
    CameNotAsked,     // ... and goes on though the shooter sees the bot or stands beside it
    HideAtOnce,       // a hide follows the last one without a pause
    SeekNotAwaited,   // the bot leaves while the search for a place still runs
    BlowsWait,        // the hide goes on under the blows of one let go or hidden beside the bot
    WalkForever,      // ... and while the bot does not get to its place
    MarkHolds,        // the rule before awareness-9 BE8: the reach mark stands beside the bot too
    StaleHeight,      // ... is overruled on any floor
    StaleSight,       // ... is overruled through a wall
    MatesNotAsked,    // a bot walks up to a shooter also beside its group (awareness-9 BE4b)
    HealsNotAsked,    // ... while it is hurt, so its heals wait for the walk
    AnswersAtOnce,    // ... before its spells had their time
    AnswerNotKept     // ... and stops at the first blow on the way
};
inline Mutant mutant = Mutant::None;
#endif

// Tuning values (CF.68)
constexpr std::uint32_t ASK_MS = 1000;              // the regular ask while the core's flag or the engine is on
constexpr std::uint32_t UNFIGHTABLE_MS = 5000;      // a lasting refusal among the attackers: leave after this
constexpr std::uint32_t UNFIGHTABLE_GAP_MS = 2000;  // attackers gone for less than this do not restart T
constexpr std::uint32_t PASSING_MS = 60000;         // only passing refusals: leave after this all the same
constexpr std::uint32_t VICTIM_MS = 30000;          // a victim whose health has not fallen this long is dropped
constexpr std::uint32_t BEGIN_MS = 5000;            // a chosen fight not begun by then: walk up and strike (AX.4)
constexpr std::uint32_t NO_WAY_MS = 2000;           // the approach finds no way to a creature this long: let go
constexpr std::uint32_t NO_WAY_GAP_MS = 4000;       // an answer this long after the last begins that time again
constexpr std::uint32_t REST_MS = 5000;             // no ask for longer than this ends the measured unit's fight
constexpr std::uint64_t DROP_MARK_MS = 300000;      // a dropped unit is refused this long from its drop (CF.76)
constexpr std::uint32_t STUCK_CAST_MS = 1000;       // a cast preparing with no time left this long is interrupted
constexpr std::uint32_t NONCOMBAT_GRACE_MS = 2000;  // a non-combat cast with this little left ends by itself
constexpr std::uint32_t TAKE_RETRY_MS = 10000;      // a leave that started no walk is taken again after this
constexpr std::uint64_t STALL_MS = 300000;          // the flag on this long with the engine out of combat: a stall row
constexpr std::uint32_t SHOT_STILL_MS = 5000;       // a shooter whose health fell within this is being fought (BA3)
constexpr std::uint32_t UNANSWERED_MS = 8000;       // a lone bot shot at without doing harm this long walks up (BE4b)
constexpr std::uint32_t SEEK_MS = 2000;             // the search for a place out of its sight goes on this long (BA3b)
constexpr std::uint32_t HIDE_MS = 15000;            // a shooter that has not come by then does not come
constexpr std::uint32_t HIDE_WALK_MS = 8000;        // a bot not at its place by then does not get there
constexpr std::uint32_t HIDE_AGAIN_MS = 60000;      // from one hide or search to the next
constexpr float BESIDE_YARDS = 12.0f;               // an attacker this near, hidden or let go, is fought (BA9)
constexpr float BESIDE_HEIGHT_YARDS = 4.0f;         // ... on the bot's floor: no more above or below it than this
constexpr float UNREACHED_MOVED_YARDS = 10.0f;      // an unreached mark sleeps once either has moved farther (KE2e)

// Why a unit is not fought (CombatTarget::Refusal and the rule's own tests). Passing: the unit's own state an
// effect sets and lifts; lasting: every other. An attacker beside the bot is asked whole (IsPassing(Attacker))
enum class Refusal : std::uint8_t
{
    None = 0,
    // passing
    Cc,            // banished, or a control damage breaks while a free enemy is in the fight (CF.88)
    Immune,        // immune to all damage
    Untargetable,  // not selectable or not attackable by flag
    Unseen,        // not visible to the bot
    // lasting
    Unreachable,  // its reach mark names its victim, the bot or a unit it owns (CF.101): no attack at it lands (KD.1)
    Unavailable,  // gone, dead or a ghost (IsUnavailableCombatTarget)
    NoAi,
    OtherMap,
    Dead,
    CharmedAlly,  // a mind-controlled player of the bot's team
    Friendly,
    Critter,
    PvpProhibited,
    Unflagged,  // a player not flagged for PvP
    Evading,
    Tapped,  // another's claim (anti kill-stealing)
    LineOfSight,
    InvalidAttack,  // the core's IsValidAttackTarget refuses
    BeyondSight,    // beyond the bot's sight distance
    Dropped,        // dropped by step 6 while its mark lasts (DropMarks, CF9d)
    Count
};

constexpr bool IsPassing(Refusal refusal)
{
    return refusal == Refusal::Cc || refusal == Refusal::Immune || refusal == Refusal::Untargetable ||
           refusal == Refusal::Unseen;
}

constexpr bool IsLasting(Refusal refusal) { return refusal != Refusal::None && !IsPassing(refusal); }

constexpr char const* Word(Refusal refusal)
{
    switch (refusal)
    {
        case Refusal::None:
            return "none";
        case Refusal::Cc:
            return "cc";
        case Refusal::Immune:
            return "immune";
        case Refusal::Untargetable:
            return "untargetable";
        case Refusal::Unseen:
            return "unseen";
        case Refusal::Unreachable:
            return "unreachable";
        case Refusal::Unavailable:
            return "unavailable";
        case Refusal::NoAi:
            return "no_ai";
        case Refusal::OtherMap:
            return "other_map";
        case Refusal::Dead:
            return "dead";
        case Refusal::CharmedAlly:
            return "charmed_ally";
        case Refusal::Friendly:
            return "friendly";
        case Refusal::Critter:
            return "critter";
        case Refusal::PvpProhibited:
            return "pvp_prohibited";
        case Refusal::Unflagged:
            return "unflagged";
        case Refusal::Evading:
            return "evading";
        case Refusal::Tapped:
            return "tapped";
        case Refusal::LineOfSight:
            return "los";
        case Refusal::InvalidAttack:
            return "invalid";
        case Refusal::BeyondSight:
            return "beyond_sight";
        case Refusal::Dropped:
            return "dropped";
        default:
            return "?";
    }
}

// An attacker's whole judgement: the predicate first (so a unit both untargetable and invalid reads passing), then
// the reach mark on its victim (CF.101), then the rule's own tests (a dropped unit is the predicate's:
// CombatTarget::PossibleRefusal reads the bot's DropMarks)
constexpr Refusal Judge(Refusal predicate, bool reachesVictim, bool validAttack, bool inLineOfSight, bool inSight)
{
    if (predicate != Refusal::None)
        return predicate;
    if (!reachesVictim)
        return Refusal::Unreachable;
    if (!validAttack)
        return Refusal::InvalidAttack;
    if (!inLineOfSight)
        return Refusal::LineOfSight;
    if (!inSight)
        return Refusal::BeyondSight;
    return Refusal::None;
}

// Where a unit or a bot stood
struct Spot
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

constexpr bool Moved(Spot const& from, Spot const& to)
{
    float const dx = to.x - from.x;
    float const dy = to.y - from.y;
    float const dz = to.z - from.z;
    return dx * dx + dy * dy + dz * dz > UNREACHED_MOVED_YARDS * UNREACHED_MOVED_YARDS;
}

// Whether a unit stands in melee range of the bot, height counted as the core counts it (Unit::IsWithinMeleeRange)
inline bool InMeleeYards(Spot const& bot, Spot const& unit, float meleeYards)
{
    float const dx = unit.x - bot.x;
    float const dy = unit.y - bot.y;
    float const dz = unit.z - bot.z;
#ifdef ENGINE_RULES_MUTANTS
    if (mutant == Mutant::StaleHeight)
        return dx * dx + dy * dy < meleeYards * meleeYards;
#endif
    return dx * dx + dy * dy + dz * dz < meleeYards * meleeYards;
}

// Whether a creature reaches its victim (awareness-9 BE8). The core's mark "cannot reach" stays until the creature
// finds a path again: one in the bot's melee range with a clear sight reaches it whatever the mark says
inline bool ReachesVictim(bool marked, bool inMelee, bool inSight)
{
#ifdef ENGINE_RULES_MUTANTS
    if (mutant == Mutant::MarkHolds)
        return !marked;
    inSight = inSight || mutant == Mutant::StaleSight;
#endif
    return !marked || (inMelee && inSight);
}

// The two places of a mark for a unit left as out of reach (KE2e)
struct Places
{
    Spot unit;
    Spot bot;
};

// The same two now. reachesVictim: it has a victim, the bot or another, and its reach mark does not name it; inMelee:
// in the bot's melee range, where one step may end what the reach mark says
struct Now
{
    Places at;
    bool reachesVictim = false;
    bool inMelee = false;
};

// Whether a unit left as out of reach is still left (KE2e): not one that reaches whom it fights or stands by the bot,
// and only while both stand where they stood. Back at the places it is left again, until its time ends
constexpr bool LeftUnreached(Places const& then, Now const& now)
{
    return !now.reachesVictim && !now.inMelee && !Moved(then.unit, now.at.unit) && !Moved(then.bot, now.at.bot);
}

// The units a bot dropped (step 6), each refused from its drop until DROP_MARK_MS after it (CF.76), and those another
// module has it leave alone for a while (CombatTarget::LeaveAlone): time ends a mark, not the fight's end, a death or a
// reset. A unit left as out of reach (KE2e) has a mark that also sleeps while LeftUnreached says no at both its places,
// where the two stood at its last mark and at the one before (one within UNREACHED_MOVED_YARDS of the latest does not
// replace the older); a drop's or LeaveAlone's mark of the same unit is the stronger one. Raw GUIDs with their end, no
// pointers, on the game-time clock Next uses. A drop prunes the expired marks; the predicate asks Empty first, as it
// runs per candidate unit
class DropMarks
{
public:
    bool Empty() const { return marks.empty(); }
    std::size_t Size() const { return marks.size(); }

    // guid dropped at nowMs: its mark from now for lastMs (a unit dropped again starts anew, one with a later end keeps
    // it); the expired ones go
    void Add(std::uint64_t guid, std::uint64_t nowMs, std::uint64_t lastMs = DROP_MARK_MS)
    {
        Put({guid, nowMs + lastMs, false, {}, {}}, nowMs);
    }

    // guid, a shooter whose way is closed, set aside at nowMs (awareness-8 BA3): a mark as a drop's, which the rule
    // ends once the bot can fight no other attacker
    void SetAside(std::uint64_t guid, std::uint64_t nowMs)
    {
        Put({guid, nowMs + DROP_MARK_MS, false, {}, {}, false, std::nullopt, true}, nowMs);
    }

    // Whether the unit's running mark set it aside
    bool Aside(std::uint64_t guid, std::uint64_t nowMs) const
    {
        Mark const* mark = Find(guid);
        return mark && mark->aside && !mark->lifted && nowMs < mark->endMs;
    }

    // guid left as out of reach at nowMs, it and the bot standing at these places. Marked anew while its mark runs, the
    // earlier places count too: the engine leaves it where the bot stood, the core's clock ends the fight in the flight
    void AddUnreached(std::uint64_t guid, std::uint64_t nowMs, Places const& places)
    {
        Put({guid, nowMs + DROP_MARK_MS, true, places, places}, nowMs);
    }

    // The unit's mark ends now. An unreached one stays: it sleeps and wakes by itself, by where the two stand
    void End(std::uint64_t guid)
    {
        marks.erase(std::remove_if(marks.begin(), marks.end(),
                                   [guid](Mark const& mark) { return mark.guid == guid && !mark.unreached; }),
                    marks.end());
    }

    // The unit is fought again from now (awareness-8 BA9): its mark refuses nothing until it is let go anew. The mark
    // stays and remembers the time, so that a second one within it is not lifted too. An unreached one stays as it is
    void Lift(std::uint64_t guid, std::uint64_t nowMs)
    {
        for (Mark& mark : marks)
            if (mark.guid == guid && !mark.unreached && nowMs < mark.endMs)
            {
                mark.lifted = true;
                mark.liftedMs = nowMs;
            }
    }

    // When the unit's running mark was lifted, none if it never was
    std::optional<std::uint64_t> LiftedMs(std::uint64_t guid, std::uint64_t nowMs) const
    {
        Mark const* mark = Find(guid);
        return mark && nowMs < mark->endMs ? mark->liftedMs : std::nullopt;
    }

    // Whether guid's mark runs at nowMs, wherever the two stand
    bool Holds(std::uint64_t guid, std::uint64_t nowMs) const
    {
        Mark const* mark = Find(guid);
        return mark && !mark->lifted && nowMs < mark->endMs;
    }

    // Whether the unit is refused now. read() gives Now and is asked for a running unreached mark alone
    template <class Read>
    bool Holds(std::uint64_t guid, std::uint64_t nowMs, Read const& read) const
    {
        Mark const* mark = Find(guid);
        if (!mark || mark->lifted || nowMs >= mark->endMs)
            return false;
        if (!mark->unreached)
            return true;
        Now const now = read();
        return LeftUnreached(mark->places, now) || LeftUnreached(mark->before, now);
    }

    // The first marked unit that test names, 0 without one; the ended marks not yet pruned are asked too
    template <class Test>
    std::uint64_t FirstOf(Test const& test) const
    {
        for (Mark const& mark : marks)
            if (test(mark.guid))
                return mark.guid;
        return 0;
    }

private:
    struct Mark
    {
        std::uint64_t guid = 0;
        std::uint64_t endMs = 0;
        bool unreached = false;
        Places places;
        Places before;        // those of the mark this one replaced while it ran, else the same as places
        bool lifted = false;  // it refuses nothing now (Lift)
        std::optional<std::uint64_t> liftedMs = std::nullopt;  // kept by the mark that replaces it while it runs
        bool aside = false;                                    // SetAside's
    };

    Mark const* Find(std::uint64_t guid) const
    {
        for (Mark const& mark : marks)
            if (mark.guid == guid)
                return &mark;
        return nullptr;
    }

    // added replaces the unit's mark and the later end stays. A running mark that time alone ends is left as it is by
    // an unreached one: longer it would refuse a unit that has come into reach
    void Put(Mark added, std::uint64_t nowMs)
    {
        if (Mark const* old = Find(added.guid))
        {
            if (added.unreached && !old->unreached && !old->lifted && nowMs < old->endMs)
                return;
            if (nowMs < old->endMs)
                added.liftedMs = old->liftedMs;
            if (added.unreached && old->unreached && nowMs < old->endMs)
            {
                bool const same =
                    !Moved(old->places.unit, added.places.unit) && !Moved(old->places.bot, added.places.bot);
                added.before = same ? old->before : old->places;
            }
            added.endMs = std::max(added.endMs, old->endMs);
        }
        marks.erase(std::remove_if(marks.begin(), marks.end(), [&added, nowMs](Mark const& mark)
                                   { return mark.guid == added.guid || mark.endMs <= nowMs; }),
                    marks.end());
        marks.push_back(added);
    }

    std::vector<Mark> marks;
};

// A unit under a control (CF.88): breakable, the core's damage test (Unit::HasBreakableByDamageCrowdControlAura: the
// take-damage interrupt flag on a confuse, fear, stun, root or transform aura; one under a damage cap fails it;
// Hex is read apart, CombatTarget::BreakableAura); banished, UNIT_STATE_ISOLATED. A unit free of both is free: the
// attackers scan folds one bit over its units
constexpr bool FreeOfControl(bool breakable, bool banished) { return !breakable && !banished; }

// The control clause of the predicate (CF.88, I-C8): banish always, as it cannot be damaged; a control damage breaks
// only while the fight has a free enemy (the bit), and not on the unit the master ordered
constexpr bool RefusedForControl(bool breakable, bool banished, bool freeEnemy, bool ordered)
{
    return banished || (breakable && freeEnemy && !ordered);
}

// The master's order (CF.88): its unit (a raw GUID, 0 for none) is exempt from the control clause and the drop's mark
// until the bot attacks another unit by its own pick or the rule drops the unit; a new order exempts it again
constexpr std::uint64_t OrderAfterAttack(std::uint64_t ordered, std::uint64_t attacked)
{
    return attacked == ordered ? ordered : 0;
}

constexpr std::uint64_t OrderAfterDrop(std::uint64_t ordered, std::uint64_t dropped)
{
    return dropped == ordered ? 0 : ordered;
}

constexpr bool Exempts(std::uint64_t ordered, std::uint64_t guid) { return ordered != 0 && guid == ordered; }

// What holds the bot (step 3); each hold ends by its owner
enum class Held : std::uint8_t
{
    None = 0,
    Leaving,  // a flight under way, the judgement's leave not yet taken, world PvP's leave, constraint
              // flee/nofight/passive
    Order,    // a strategy that holds the bot passive (passive, move from group)
    Carried,  // a taxi flight, a vehicle seat without the attack flag
    Channel   // a hold's channel (Tame Beast, the quest use channel)
};

constexpr char const* Word(Held held)
{
    switch (held)
    {
        case Held::Leaving:
            return "leaving";
        case Held::Order:
            return "order";
        case Held::Carried:
            return "carried";
        case Held::Channel:
            return "channel";
        default:
            return "none";
    }
}

enum class CastState : std::uint8_t
{
    None = 0,
    Preparing,  // a cast in its cast time (the core's SPELL_STATE_PREPARING)
    Running     // a channel (SPELL_STATE_CASTING)
};

struct Cast
{
    CastState state = CastState::None;
    bool hold = false;         // a hold's channel: it stays its hold's
    bool heal = false;         // a cast with a heal effect: it runs on (CF.286)
    bool wayOut = false;       // a hearthstone or class teleport: it runs on too, it ends the danger (KG.2)
    std::uint32_t msLeft = 0;  // cast or channel time left
};

struct Attacker
{
    Refusal refusal = Refusal::None;  // Judge's result
    float distance = 0.0f;
    bool measured = false;  // it is step 6's unit
    float height = 0.0f;    // it stands this many yards above the bot, below it if negative
    bool strikes = false;   // it reaches its victim (its reach mark does not name it)
    bool noWay = false;     // step 6's unit, and the approach has found no way to it for NO_WAY_MS
    std::optional<std::uint64_t> sinceLiftMs = std::nullopt;  // since its mark was lifted, none if it never was
    bool inReach = false;  // in the bot's melee range, or a melee attacker on its way there; read for ShotFromClosed
    bool aside = false;    // Dropped, by DropMarks::SetAside
};

// Beside the bot: near and on its floor (awareness-8 BA.5)
inline bool Beside(Attacker const& attacker)
{
    bool close = attacker.distance <= BESIDE_YARDS;
    bool floor = attacker.height <= BESIDE_HEIGHT_YARDS && attacker.height >= -BESIDE_HEIGHT_YARDS;
#ifdef ENGINE_RULES_MUTANTS
    close = close || mutant == Mutant::YardsNotAsked;
    floor = floor || mutant == Mutant::HeightNotAsked;
#endif
    return close && floor;
}

// An attacker that strikes the bot from beside it, refused only because a corner hides it or because it was let go
// (awareness-8 BA.5): the bot fights it, for in a flight it strikes the back. Not one without a way to it,
// nor one let go again PASSING_MS after its mark was lifted
inline bool FoughtBeside(Attacker const& attacker)
{
    bool strikes = attacker.strikes;
    bool spent = attacker.refusal == Refusal::Dropped && attacker.sinceLiftMs && *attacker.sinceLiftMs >= PASSING_MS;
#ifdef ENGINE_RULES_MUTANTS
    if (mutant == Mutant::BesideOff)
        return false;
    strikes = strikes || mutant == Mutant::StrikeNotAsked;
    spent = spent && mutant != Mutant::LiftNotKept;
#endif
    return (attacker.refusal == Refusal::LineOfSight || attacker.refusal == Refusal::Dropped) && strikes &&
           !attacker.noWay && Beside(attacker) && !spent;
}

// A shooter set aside waits only while the bot can fight another attacker, wherever it stands (awareness-8 BA3)
inline bool SetAside(Attacker const& attacker)
{
#ifdef ENGINE_RULES_MUTANTS
    if (mutant == Mutant::AsideAsDropped)
        return false;
#endif
    return attacker.refusal == Refusal::Dropped && attacker.aside;
}

inline bool IsPassing(Attacker const& attacker)
{
    return IsPassing(attacker.refusal) || FoughtBeside(attacker) || SetAside(attacker);
}

inline bool IsLasting(Attacker const& attacker) { return attacker.refusal != Refusal::None && !IsPassing(attacker); }

constexpr bool IsFightable(Attacker const& attacker) { return attacker.refusal == Refusal::None; }

// Step 6's unit (CF.101): the bot's victim; in combat without one, the engine's target if a creature (the core gives
// the bot no victim on a creature whose reach mark is set, while the engine pursues it)
enum class Measure : std::uint8_t
{
    None = 0,
    Victim,
    Target
};

constexpr Measure Measured(bool engineInCombat, bool victim, bool targetCreature)
{
    if (victim)
        return Measure::Victim;
    return engineInCombat && targetCreature ? Measure::Target : Measure::None;
}

// What the rule sees at an ask. attackers: units on the bot's PvE references, alive, not in their evade state, not a
// player's, whose victim is the bot or a unit it owns
struct Facts
{
    std::vector<Attacker> attackers;
    bool engineInCombat = false;  // the combat engine runs (BOT_STATE_COMBAT)
    bool flag = false;            // the core's combat flag
    Held held = Held::None;
    bool instanced = false;  // a dungeon, raid, battleground or arena
    bool noRetreat = false;  // the bot does not leave: the leave writes its row only
    Cast cast;
    bool victim = false;              // the bot has a measured unit (Measured: its victim or the engine's target)
    bool victimCreature = false;      // a creature
    bool victimMarked = false;        // a creature that evades every attack now (its reach mark or its evade state)
    std::uint32_t victimStillMs = 0;  // since the measured unit's pick or its health's last fall
    std::uint32_t readyMs = 0;        // since the bot could begin (ReadySince)
    bool waits = false;               // told to wait, or a neighbour to hold first (ReadySince)
    bool pulls = false;               // a pull is under way
    bool victimFell = false;          // its health fell since its pick
    bool victimFought = false;        // the measured unit fights somebody, or its health fell since its pick
    bool wayClosed = false;           // the bot stands on its way to the unit's reach and gets no nearer
    std::uint32_t noWayMs = 0;        // the approach has found no way to the unit for this long (NoWayMs)
    bool walkBlocked = false;         // no way leads to it round a creature, and its walk's owner waits to hear so
    bool stealthed = false;
    bool melee = false;         // the bot fights in melee; read before a closed way alone
    bool victimShoots = false;  // the measured creature strikes the bot, and from a range
    bool alone = false;         // no member of its group is near; read, as hurt, once a shooter stands unharmed (BE4b)
    bool hurt = false;          // the bot needs its heals first
    bool beside = false;        // the bot stands within its melee range of the measured unit
    bool shelter = false;       // a place it does not see is near (awareness-8 BA3b)
    bool seeks = false;         // ... is still looked for
    bool hides = false;         // the bot goes to such a place, or stands there
    bool unseen = false;        // ... and it still serves
    bool there = false;         // ... and the bot stands there
};

// The approach's answers for one creature: no way, from the first to the last of a row (awareness-8 BA.10). Any other
// answer for it ends the row; another creature, or a gap, begins a new one
struct NoWayRow
{
    std::uint64_t unit = 0;  // 0 for none
    std::uint32_t firstMs = 0;
    std::uint32_t lastMs = 0;
};

// The bot's memory between asks; the rule alone writes it, but for victimFell and noWay
struct Memory
{
    bool unfightable = false;  // attackers, none fightable, since unfightableSinceMs (T)
    std::uint64_t unfightableSinceMs = 0;
    std::uint64_t unfightableSeenMs = 0;  // the last ask with such attackers
    bool waitWritten = false;             // the wait row of this T
    bool leaveWritten = false;            // the leave row of this T
    bool stepUpWritten = false;           // the step-up row of this T
    std::uint64_t nextTakeMs = 0;         // a leave is taken again no sooner than this
    bool stuck = false;                   // the cast has been preparing with no time left since stuckSinceMs
    std::uint64_t stuckSinceMs = 0;
    Held lastHold = Held::None;  // the hold of the last held row
    bool heldFlag = false;       // the core's flag at the last held ask
    bool stall = false;          // the flag on, the engine out of combat, unheld, open world, since stallSinceMs
    std::uint64_t stallSinceMs = 0;
    bool stallWritten = false;  // the stall row of this stretch
    bool victimFell = false;    // the measured unit's health fell since its pick (kept by the ask, for victimFought)
    std::uint64_t shooter = 0;  // the shooter the bot walks up to (AnswersShooter), 0 for none
    bool answers = false;       // ... and it walks now: the last answer (kept by the ask, for the trigger)
    NoWayRow noWay;             // the approach's answers (NoteWay, PlayerbotAI::NoteWay)
    std::optional<std::uint64_t> seekMs = std::nullopt;  // the last search for a place out of a shooter's sight began
    std::optional<std::uint64_t> hidMs = std::nullopt;   // the last hide began
};

enum class Step : std::uint8_t
{
    None = 0,       // nothing applies
    StuckCast,      // 1
    NonCombatCast,  // 2
    Held,           // 3
    Enter,          // 4
    NoneFightable,  // 5: wait, step up, fight again or leave
    Drop,           // 6
    Shot            // before 6's 30 s: a shooter behind closed ground (ShotFromClosed)
};

enum class Act : std::uint8_t
{
    Nothing = 0,
    Interrupt,  // interrupt the running cast
    Enter,      // attack the unit through the attack action; its row only when the attack takes
    Leave,      // the flight with cause unfightable
    StepUp,     // attack the hidden unit all the same: the combat engine's approach walks into its sight (BA9)
    Again,      // lift the unit's mark, or end it if it was set aside, then attack it (BA9, BA3)
    Drop,       // mark the victim (DropMarks), then drop it
    Switch,     // attack the unit in the victim's place and set the victim aside (BA3)
    Hide        // go where the victim does not see the bot, and let it come (BA3b)
};

constexpr int NO_UNIT = -1;
constexpr int VICTIM = -2;

struct Decision
{
    Step step = Step::None;
    Act act = Act::Nothing;
    bool row = false;                 // write the decision row
    bool leave = false;               // step 5: the leave (else the wait)
    bool enter = false;               // step 2: the same ask enters the fight at the unit (KG.3)
    Refusal refusal = Refusal::None;  // the reason of a wait or a leave: the unit's refusal
    Held held = Held::None;           // the reason of a held row
    bool wayClosed = false;           // the reason of a drop: no way to the unit (else no progress)
    bool hides = false;               // the bot goes to its hidden place or stays there; false ends a hide
    int unit = NO_UNIT;               // index into Facts::attackers, or VICTIM
    std::uint64_t valueMs = 0;        // ms since T (wait, leave), ms left (casts), ms still (drop)
};

constexpr char const* Choice(Decision const& decision)
{
    switch (decision.step)
    {
        case Step::StuckCast:
            return "stuck_cast";
        case Step::NonCombatCast:
            return "noncombat_cast";
        case Step::Held:
            return "held";
        case Step::Enter:
            return "enter";
        case Step::NoneFightable:
            if (decision.leave)
                return "leave";
            return decision.act == Act::StepUp ? "step_up" : decision.act == Act::Again ? "again" : "wait";
        case Step::Drop:
            return "drop";
        case Step::Shot:
            return decision.act == Act::Switch ? "switch" : decision.act == Act::Hide ? "hide" : "leave";
        default:
            return "none";
    }
}

// The nearest attacker that passes test, or NO_UNIT
template <typename Test>
int Nearest(Facts const& facts, Test test)
{
    int best = NO_UNIT;
    for (int i = 0; i < static_cast<int>(facts.attackers.size()); ++i)
    {
        Attacker const& attacker = facts.attackers[i];
        if (test(attacker) && (best == NO_UNIT || attacker.distance < facts.attackers[best].distance))
            best = i;
    }
    return best;
}

inline bool AnyFightable(Facts const& facts) { return Nearest(facts, IsFightable) != NO_UNIT; }

// The nearest attacker that is, or is not, refused for good
inline int NearestPassing(Facts const& facts)
{
    return Nearest(facts, [](Attacker const& attacker) { return IsPassing(attacker); });
}

inline int NearestLasting(Facts const& facts)
{
    return Nearest(facts, [](Attacker const& attacker) { return IsLasting(attacker); });
}

// An attacker the bot can fight in place of step 6's unit
inline bool OtherFightable(Facts const& facts)
{
#ifdef ENGINE_RULES_MUTANTS
    if (mutant == Mutant::OtherNotAsked)
        return true;
    if (mutant == Mutant::ItselfAsOther)
        return AnyFightable(facts);
#endif
    return std::any_of(facts.attackers.begin(), facts.attackers.end(), [](Attacker const& attacker)
                       { return !attacker.measured && attacker.refusal == Refusal::None; });
}

// A fight in progress (I4): the engine in combat and its victim's health fell within VICTIM_MS of its pick or last
// fall. A victim that evades every attack is none (KD.1): its health cannot fall. Nor is one the bot only steps up to
// (BA9): hidden beside it, no blow fallen yet; nor one the approach finds no way to, as the bot stands before it
inline bool FightInProgress(Facts const& facts)
{
    bool const stepsUp =
        !facts.victimFell &&
        std::any_of(
            facts.attackers.begin(), facts.attackers.end(), [](Attacker const& attacker)
            { return attacker.measured && attacker.refusal == Refusal::LineOfSight && FoughtBeside(attacker); });
    bool const noWay = !facts.victimFell && !facts.pulls && facts.noWayMs >= NO_WAY_MS;
    return facts.engineInCombat && facts.victim && !facts.victimMarked && !stepsUp && !noWay &&
           facts.victimStillMs < VICTIM_MS;
}

// What step 5 does about the attackers beside the bot while every refusal passes (BA9): the one let go is fought again,
// once in the time of its mark, one set aside whenever it comes to that; a hidden one is attacked, unless the bot
// already steps up to one; one set aside elsewhere waits for that. Not in a cast, a pull or a fight in progress
inline Act ActBeside(Facts const& facts, int& unit)
{
    if (facts.cast.state != CastState::None || facts.pulls || FightInProgress(facts))
        return Act::Nothing;
    auto const hidden = [](Attacker const& attacker)
    { return attacker.refusal == Refusal::LineOfSight && FoughtBeside(attacker); };
    int const next = Nearest(facts, hidden);
    int const again =
        Nearest(facts,
                [next](Attacker const& attacker)
                {
                    return (SetAside(attacker) && (next == NO_UNIT || Beside(attacker))) ||
                           (attacker.refusal == Refusal::Dropped && !attacker.sinceLiftMs && FoughtBeside(attacker));
                });
    if (again != NO_UNIT)
    {
        unit = again;
        return Act::Again;
    }
    int const held =
        Nearest(facts, [&hidden](Attacker const& attacker) { return attacker.measured && hidden(attacker); });
    if (next == NO_UNIT || (facts.engineInCombat && held != NO_UNIT))
        return Act::Nothing;
    unit = next;
    return Act::StepUp;
}

// The moment since which the bot could begin its chosen fight: within its spell reach, with no order to wait and no
// neighbour to hold first (HoldFirstRules::State::Pending, awareness-5 AX7d1); while one of them fails it is now
constexpr std::uint32_t ReadySince(std::uint32_t sinceMs, std::uint32_t nowMs, bool toldToWait, bool inReach,
                                   bool holdPending)
{
    return toldToWait || !inReach || holdPending ? nowMs : sinceMs;
}

// The start of the measured unit's still time (victimStillMs), moved on by the time since the last ask while the bot is
// away for air (water-movement WM12c): a rise and a refill of up to 18 s are no fight that gets nowhere
constexpr std::uint32_t StillSince(std::uint32_t sinceMs, std::uint32_t askedMs, std::uint32_t nowMs, bool forAir)
{
    return forAir ? sinceMs + (nowMs - askedMs) : sinceMs;
}

// Whether the measured unit's fight ended unseen: nobody asks out of combat (a death, a rest), so the time since the
// last ask is none in which the fight got nowhere (awareness-8 BA.10). The same unit chosen again is a new pick
inline bool Rested(std::uint32_t askedMs, std::uint32_t nowMs)
{
#ifdef ENGINE_RULES_MUTANTS
    if (mutant == Mutant::GapNotAsked)
        return false;
#endif
    return nowMs - askedMs > REST_MS;
}

// The approach's answer for the unit now
constexpr void NoteWay(NoWayRow& row, std::uint64_t unit, bool noWay, std::uint32_t nowMs)
{
    if (!noWay)
    {
        if (row.unit == unit)
            row = {};
        return;
    }
    if (row.unit != unit || nowMs - row.lastMs > NO_WAY_GAP_MS)
        row = {unit, nowMs, nowMs};
    row.lastMs = nowMs;
}

// How long the approach has found no way to the unit
constexpr std::uint32_t NoWayMs(NoWayRow const& row, std::uint64_t unit, std::uint32_t nowMs)
{
    return row.unit == unit && nowMs - row.lastMs <= NO_WAY_GAP_MS ? row.lastMs - row.firstMs : 0;
}

// Whether the rule is asked at this update: at a time set for it, each ASK_MS of a fight, and at once while the bot,
// not in combat, is held at a walk given up on the way to its chosen creature: the hold lasts one turn of the AI
// (SteeringRules::EndTurn), and ChosenOutOfWay reads it. In combat that rule lets the hold be. O(1), at every update
constexpr bool AskNow(bool due, bool fights, std::uint32_t sinceAskMs, bool engineInCombat, bool flag, bool givenUp)
{
    return due || (fights && sinceAskMs >= ASK_MS) || (givenUp && engineInCombat && !flag);
}

// A chosen fight that did not begin (AX.4): a creature is chosen, the bot could begin BEGIN_MS ago, and no blow fell
// and no combat came. The bot walks up and strikes. A healer in its group's fight is in combat and stays where it is
inline bool ChosenNotBegun(Facts const& facts)
{
    return facts.engineInCombat && !facts.flag && facts.victim && facts.victimCreature && facts.held == Held::None &&
           !facts.pulls && !facts.stealthed && facts.cast.state == CastState::None && facts.victimStillMs >= BEGIN_MS &&
           facts.readyMs >= BEGIN_MS;
}

// A chosen creature nobody fights yet, whose way is still closed at BEGIN_MS (AX.4): it is let go, as no walk up can
// begin that fight. One that fights somebody keeps step 6's VICTIM_MS. One whose walk was given up at another creature
// (Steering::AttackBlocked) goes at once, but not in combat: the walk's owner hears nothing there, and it may be the
// creature that strikes the bot. One the approach finds no way to goes after NO_WAY_MS (awareness-8 BA.10); if it
// fights somebody, only when the bot can fight another attacker instead
inline bool ChosenOutOfWay(Facts const& facts)
{
    return facts.engineInCombat && facts.victim && facts.victimCreature && !facts.pulls &&
           facts.cast.state == CastState::None &&
           ((facts.walkBlocked && !facts.flag) ||
            (!facts.victimFought && facts.wayClosed && facts.victimStillMs >= BEGIN_MS) ||
            (facts.noWayMs >= NO_WAY_MS && (!facts.victimFought || OtherFightable(facts))));
}

// Whether a bot that fights from afar walks up to the measured creature and strikes it (awareness-9 BE4b): alone, shot
// at from a range, it did no harm for UNANSWERED_MS (a heal spec without a damage spell, a caster without mana), and a
// shooter does not come to it. Once on its way it goes on until it stands beside the shooter, whatever falls on the
// way. Invariant: a hurt bot does not walk, since the walk to a melee reach refuses the heals a move breaks (CF.122);
// nor one beside its group, which fights for it
inline bool AnswersShooter(Facts const& facts, Memory& memory, std::uint64_t unit)
{
    bool const shot = facts.engineInCombat && facts.flag && facts.victimCreature && facts.victimShoots &&
                      facts.held == Held::None && !facts.instanced && !facts.pulls && !facts.stealthed &&
                      !facts.waits && !facts.wayClosed && facts.noWayMs < NO_WAY_MS;
    bool alone = facts.alone;
    bool hurt = facts.hurt;
    std::uint32_t dueMs = UNANSWERED_MS;
#ifdef ENGINE_RULES_MUTANTS
    alone = alone || mutant == Mutant::MatesNotAsked;
    hurt = hurt && mutant != Mutant::HealsNotAsked;
    dueMs = mutant == Mutant::AnswersAtOnce ? 0 : dueMs;
    if (mutant == Mutant::AnswerNotKept)
        memory.shooter = 0;
#endif
    if (!shot || !alone || facts.beside || memory.shooter != unit)
        memory.shooter = 0;
    if (shot && alone && !facts.beside && facts.victimStillMs >= dueMs && facts.readyMs >= dueMs)
        memory.shooter = unit;
    return memory.shooter && !hurt && facts.cast.state == CastState::None;
}

// Whether step 6's unit shoots a melee bot from where the bot does not get to it (awareness-8 BA3): it stands on its
// way without a step nearer, or the approach finds none. Not while its health falls: a mate or a throw fights it
inline bool ShotFromClosed(Facts const& facts)
{
    bool hurt = facts.victimFell && facts.victimStillMs < SHOT_STILL_MS;
#ifdef ENGINE_RULES_MUTANTS
    if (mutant == Mutant::ShotOff)
        return false;
    hurt = hurt && mutant != Mutant::HurtNotAsked;
#endif
    return facts.engineInCombat && facts.victim && facts.victimCreature && facts.victimShoots && facts.melee &&
           (facts.wayClosed || facts.noWayMs >= NO_WAY_MS) && !hurt && !facts.pulls &&
           facts.cast.state == CastState::None;
}

// Another attacker in the bot's reach that it can fight, NO_UNIT without one
inline int OtherInReach(Facts const& facts)
{
    return Nearest(facts,
                   [](Attacker const& attacker)
                   {
                       bool inReach = attacker.inReach;
#ifdef ENGINE_RULES_MUTANTS
                       inReach = inReach || mutant == Mutant::ReachNotAsked;
#endif
                       return !attacker.measured && inReach && IsFightable(attacker);
                   });
}

// One hide in HIDE_AGAIN_MS: two shooters do not send the bot to and fro
inline bool MayHide(Memory const& memory, std::uint64_t nowMs)
{
#ifdef ENGINE_RULES_MUTANTS
    if (mutant == Mutant::HideAtOnce)
        return true;
#endif
    return !memory.hidMs || nowMs - *memory.hidMs >= HIDE_AGAIN_MS;
}

// Whether the ask looks for a place out of the shooter's sight: only where AnswerShot would take one, and for SEEK_MS
// in HIDE_AGAIN_MS
inline bool Seeks(Facts const& facts, Memory& memory, std::uint64_t nowMs)
{
    if (facts.held != Held::None || facts.instanced || !ShotFromClosed(facts) || OtherInReach(facts) != NO_UNIT ||
        !MayHide(memory, nowMs))
        return false;
    if (!memory.seekMs || nowMs - *memory.seekMs >= HIDE_AGAIN_MS)
        memory.seekMs = nowMs;
    return nowMs - *memory.seekMs < SEEK_MS;
}

// What the bot does about it: another attacker in reach is fought; else it goes where the shooter does not see it; else
// it leaves. A leave that started no walk is taken again after TAKE_RETRY_MS, and nothing holds step 6 until then
inline bool AnswerShot(Facts const& facts, Memory& memory, std::uint64_t nowMs, Decision& decision)
{
    int const other = OtherInReach(facts);
    bool shelter = facts.shelter && MayHide(memory, nowMs);
    bool seeks = facts.seeks;
#ifdef ENGINE_RULES_MUTANTS
    shelter = shelter && mutant != Mutant::ShelterNotAsked;
    seeks = seeks && mutant != Mutant::SeekNotAwaited;
#endif
    if (other == NO_UNIT && !shelter && seeks)
        return true;
    if (other == NO_UNIT && !shelter && nowMs < memory.nextTakeMs)
        return false;
    decision.step = Step::Shot;
    decision.row = true;
    decision.unit = other != NO_UNIT ? other : VICTIM;
    decision.valueMs = facts.victimStillMs;
    if (other != NO_UNIT)
        decision.act = Act::Switch;
    else if (shelter)
    {
        decision.act = Act::Hide;
        decision.hides = true;
        memory.hidMs = nowMs;
    }
    else
    {
        decision.leave = true;
        decision.act = facts.noRetreat ? Act::Nothing : Act::Leave;
        memory.nextTakeMs = nowMs + TAKE_RETRY_MS;
    }
    return true;
}

// A bot behind cover from the shooters it set aside, nobody else to fight (awareness-8 BA3b): it waits for them to
// come, and fights the nearest once it stands beside the bot or sees its place. After HIDE_MS the bot leaves, after
// HIDE_WALK_MS if it has not got there. Beside an attacker it cannot fight at all, or one that strikes it from beside,
// step 5 decides
inline bool AnswerHidden(Facts const& facts, Memory& memory, std::uint64_t nowMs, Decision& decision)
{
    int const shooter = Nearest(facts, SetAside);
    if (shooter == NO_UNIT || NearestLasting(facts) != NO_UNIT)
        return false;
    bool struck = Nearest(facts, [](Attacker const& attacker)
                          { return !SetAside(attacker) && FoughtBeside(attacker); }) != NO_UNIT;
    bool there = facts.there;
#ifdef ENGINE_RULES_MUTANTS
    struck = struck && mutant != Mutant::BlowsWait;
    there = there || mutant == Mutant::WalkForever;
#endif
    if (struck)
        return false;
    std::uint64_t const sinceMs = memory.hidMs ? nowMs - *memory.hidMs : HIDE_MS;
    bool came = !facts.unseen || Beside(facts.attackers[shooter]);
    bool late = sinceMs >= (there ? HIDE_MS : HIDE_WALK_MS);
#ifdef ENGINE_RULES_MUTANTS
    came = came && mutant != Mutant::CameNotAsked;
    late = late && mutant != Mutant::HideForever;
#endif
    memory.unfightable = false;
    if (!came && !late)
    {
        decision.hides = true;
        return true;
    }
    decision.unit = shooter;
    decision.row = true;
    decision.valueMs = sinceMs;
    if (came || facts.noRetreat)
    {
        decision.step = Step::NoneFightable;
        decision.act = Act::Again;
        decision.refusal = Refusal::Dropped;
        return true;
    }
    decision.step = Step::Shot;
    decision.act = Act::Leave;
    decision.leave = true;
    return true;
}

// A chosen creature nobody fights, for VICTIM_MS: no combat came, no blow fell and it fights nobody (dungeons-5 DN11).
// The one drop in an instance: its driver chooses the creatures and holds the party, but nothing of it ends the combat
// engine without the combat flag. A pull, an order to wait, a neighbour held first and stealth are waits with a reason
inline bool ChosenUnfought(Facts const& facts)
{
    return facts.engineInCombat && !facts.flag && facts.victim && facts.victimCreature && !facts.victimFought &&
           !facts.waits && !facts.pulls && !facts.stealthed && facts.cast.state == CastState::None &&
           facts.victimStillMs >= VICTIM_MS;
}

// Step 6's act: the measured unit is let go and marked
inline Decision DropVictim(Facts const& facts, bool wayClosed)
{
    Decision decision;
    decision.wayClosed = wayClosed;
    decision.step = Step::Drop;
    decision.act = Act::Drop;
    decision.row = true;
    decision.unit = VICTIM;
    decision.valueMs = facts.victimStillMs;
    return decision;
}

// Step 5's leave condition, in one place: a lasting refusal among the attackers from T + UNFIGHTABLE_MS, whatever
// the refusal from T + PASSING_MS, and no fight in progress (R1: a bot past its bound leaves once its fight ends or
// stalls; T runs on through the fight)
inline bool LeaveDue(Facts const& facts, std::uint64_t sinceT)
{
    bool const lasting = NearestLasting(facts) != NO_UNIT;
    return (sinceT >= PASSING_MS || (lasting && sinceT >= UNFIGHTABLE_MS)) && !FightInProgress(facts);
}

// The rule. memory is the bot's own, written at every ask
inline Decision Next(Facts const& facts, Memory& memory, std::uint64_t nowMs)
{
    Decision decision;

    // Step 1: a cast preparing with no time left for STUCK_CAST_MS (either engine)
    bool const noTimeLeft = facts.cast.state == CastState::Preparing && facts.cast.msLeft == 0;
    if (!noTimeLeft)
        memory.stuck = false;
    else if (!memory.stuck)
    {
        memory.stuck = true;
        memory.stuckSinceMs = nowMs;
    }
    if (memory.stuck && nowMs - memory.stuckSinceMs >= STUCK_CAST_MS)
    {
        memory.stuck = false;
        // This ask returns before step 5: it is no gap in T
        if (!facts.attackers.empty() && nowMs - memory.unfightableSeenMs < UNFIGHTABLE_GAP_MS)
            memory.unfightableSeenMs = nowMs;
        decision.step = Step::StuckCast;
        decision.act = Act::Interrupt;
        decision.row = true;
        decision.valueMs = nowMs - memory.stuckSinceMs;
        return decision;
    }

    // Step 2: a cast or channel running out of combat with a fightable attacker on the bot; a hold's channel stays.
    // One with NONCOMBAT_GRACE_MS or less left ends by itself: nothing until then (CF.101), so no enter waits behind
    // it; an endless channel reads 0 left and is entered. A heal runs on as such a cast does (CF.286): the healer's
    // first combat act; a way out too (KG.2), it ends the danger. Step 1 before them still stops a stuck one. The break
    // enters the fight in the same ask (KG.3), so no peaceful action starts the cast again between; not while held or
    // in an instance
    bool const fightable = AnyFightable(facts);
    bool const ownCast = facts.cast.state != CastState::None && !facts.cast.hold && !facts.engineInCombat && fightable;
    bool const runsOn = facts.cast.heal || facts.cast.wayOut;
    if (ownCast && (runsOn || (facts.cast.msLeft > 0 && facts.cast.msLeft <= NONCOMBAT_GRACE_MS)))
        return decision;
    if (ownCast && facts.cast.msLeft > NONCOMBAT_GRACE_MS)
    {
        decision.step = Step::NonCombatCast;
        decision.act = Act::Interrupt;
        decision.row = true;
        decision.unit = Nearest(facts, IsFightable);
        decision.valueMs = facts.cast.msLeft;
        decision.enter = facts.held == Held::None && !facts.instanced;
        if (decision.enter)
        {
            memory.unfightable = false;
            memory.lastHold = Held::None;
        }
        return decision;
    }

    // Step 3: held. The row when a hold begins and at each combat edge under it
    if (facts.held != Held::None)
    {
        memory.unfightable = false;
        decision.step = Step::Held;
        decision.held = facts.held;
        decision.row = facts.held != memory.lastHold || facts.flag != memory.heldFlag;
        memory.lastHold = facts.held;
        memory.heldFlag = facts.flag;
        return decision;
    }
    memory.lastHold = Held::None;

    // In an instance the fights are its driver's, but for a chosen one that never begins
    if (facts.instanced)
    {
        memory.unfightable = false;
        return ChosenUnfought(facts) ? DropVictim(facts, false) : decision;
    }

    // Step 4: a fightable attacker and the engine not in combat: the nearest fightable one
    bool const unfightable = !facts.attackers.empty() && !fightable;
    if (fightable)
        memory.unfightable = false;
    if (fightable && !facts.engineInCombat)
    {
        decision.step = Step::Enter;
        decision.act = Act::Enter;
        decision.row = true;
        decision.unit = Nearest(facts, IsFightable);
        return decision;
    }

    if (unfightable && facts.hides && AnswerHidden(facts, memory, nowMs, decision))
        return decision;

    // Step 5: attackers, none fightable since T: wait while every refusal is passing, else leave. One beside the bot,
    // hidden or let go, is fought meanwhile (ActBeside). T outlasts a short gap: the core's clock ends an unreachable
    // creature's reference 5 s after the last act, and it attacks again (KD.1)
    if (unfightable)
    {
        if (!memory.unfightable || nowMs - memory.unfightableSeenMs >= UNFIGHTABLE_GAP_MS)
        {
            memory.unfightable = true;
            memory.unfightableSinceMs = nowMs;
            memory.waitWritten = false;
            memory.leaveWritten = false;
            memory.stepUpWritten = false;
            memory.nextTakeMs = 0;
        }
        memory.unfightableSeenMs = nowMs;
        std::uint64_t const sinceT = nowMs - memory.unfightableSinceMs;
        decision.step = Step::NoneFightable;
        decision.valueMs = sinceT;
        if (LeaveDue(facts, sinceT))
        {
            int const lasting = NearestLasting(facts);
            decision.unit = lasting != NO_UNIT ? lasting : NearestPassing(facts);
            decision.refusal = facts.attackers[decision.unit].refusal;
            decision.leave = true;
            decision.row = !memory.leaveWritten;
            memory.leaveWritten = true;
            if (!facts.noRetreat && nowMs >= memory.nextTakeMs)
            {
                decision.act = Act::Leave;
                memory.nextTakeMs = nowMs + TAKE_RETRY_MS;
            }
            return decision;
        }
        decision.unit = NearestLasting(facts);
        if (decision.unit != NO_UNIT)
        {
            // a lasting refusal not yet due (before its bound, or a fight in progress): nothing yet
            decision.refusal = facts.attackers[decision.unit].refusal;
            return decision;
        }
        decision.unit = NearestPassing(facts);
        decision.act = ActBeside(facts, decision.unit);
        decision.refusal = facts.attackers[decision.unit].refusal;
        if (decision.act != Act::Nothing)
        {
            // each lift its row, the step up one in a T: it is tried again while the bot does not hold the unit
            decision.row = decision.act == Act::Again || !memory.stepUpWritten;
            memory.stepUpWritten = memory.stepUpWritten || decision.act == Act::StepUp;
            return decision;
        }
        decision.row = !memory.waitWritten;
        memory.waitWritten = true;
        return decision;
    }

    // Step 6: a measured creature whose health has not fallen for VICTIM_MS (I3), or one whose way is closed
    // (ChosenOutOfWay); the act marks it (I5). Before both, one that shoots the bot from closed ground: of two such
    // shooters neither is let go for the other
    bool const outOfWay = ChosenOutOfWay(facts);
    if (ShotFromClosed(facts) && AnswerShot(facts, memory, nowMs, decision))
        return decision;
    if (outOfWay || (facts.victim && facts.victimCreature && facts.victimStillMs >= VICTIM_MS))
        return DropVictim(facts, outOfWay);
    return decision;
}

// The night trace (CF.101): true once per stretch in which the core's flag has been on STALL_MS with the engine out of
// combat, nothing held and in the open world; a held or instanced ask restarts the stretch
inline bool StallDue(Facts const& facts, Memory& memory, std::uint64_t nowMs)
{
    if (!facts.flag || facts.engineInCombat || facts.held != Held::None || facts.instanced)
    {
        memory.stall = false;
        return false;
    }
    if (!memory.stall)
    {
        memory.stall = true;
        memory.stallSinceMs = nowMs;
        memory.stallWritten = false;
    }
    if (memory.stallWritten || nowMs - memory.stallSinceMs < STALL_MS)
        return false;
    memory.stallWritten = true;
    return true;
}
}  // namespace EngineRules

#endif
