/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTUSEEXECRULES_H
#define _PLAYERBOT_QUESTUSEEXECRULES_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>

#include "ItemUseTypes.h"
#include "QuestExecRules.h"
#include "QuestUseRules.h"

// The quest executor's use of a quest item at an objective's rule target (questing WT35b, PLAN 3.2): which rule the
// bot works by, what it does at a target it sees, and what a refusal of the item-use framework means for the order.
// No game header: tests/quest-use-exec-selftest.cpp checks it
namespace Planner
{
namespace QuestExec
{
constexpr char const* NO_ITEM = "no_item";    // no rule's item is in the bags (none is handed out): the need closes
constexpr char const* NO_SPELL = "no_spell";  // a class-spell rule the bot knows no rank of
constexpr std::uint8_t USE_RETRIES = 3;       // refusals that waiting may change, per target, before it is passed over
constexpr float USE_REACH_MIN_YARDS = 3.0f;   // the walk in: the rule's range less a margin, within these bounds
constexpr float USE_REACH_MAX_YARDS = 15.0f;
constexpr float USE_REACH_MARGIN_YARDS = 2.0f;
constexpr float USE_REACH_RISE_YARDS = 5.0f;  // the room on the floor under a target that hangs over it

// The rule the bot works an objective by: of the objective's own rules, else of the rules that complete the quest
// (QuestIndex attaches those to the event or to the objectives no spawn places), the first of the objective's kind
// whose item the bot holds or whose spell it knows (a ranked class spell lists a rule per rank); of these a use that
// credits comes before one that only leads to the goal, as in the index (q7647). None: the word
struct UsePick
{
    QuestUseRule const* rule{nullptr};
    char const* word{nullptr};
};

template <typename Iterator, typename Holds, typename Knows>
UsePick PickRule(Iterator first, Iterator last, std::uint32_t objective, UseKind kind, Holds holds, Knows knows,
                 std::uint8_t step = 0)
{
    bool items = false;
    for (std::uint32_t const wanted : {objective, USE_COMPLETES_QUEST})
    {
        QuestUseRule const* leads = nullptr;
        for (Iterator it = first; it != last; ++it)
        {
            QuestUseRule const& rule = *it;
            if (rule.objective != wanted || rule.kind != kind || rule.spellId == 0 || rule.step != step)
                continue;
            items = items || rule.itemId != 0;
            if (!(rule.itemId ? holds(rule.itemId) : knows(rule.spellId)))
                continue;
            if (rule.credits)
                return {&rule, nullptr};
            if (!leads)
                leads = &rule;
        }
        if (leads)
            return {leads, nullptr};
    }
    return {nullptr, items ? NO_ITEM : NO_SPELL};
}

// Whether the objective's uses at one target go on after `step` (HandUse::step: a heal, then a blessing)
template <typename Iterator>
bool HasNextStep(Iterator first, Iterator last, std::uint32_t objective, std::uint8_t step)
{
    return std::any_of(first, last, [objective, step](QuestUseRule const& rule)
                       { return rule.objective == objective && rule.step == step + 1; });
}

// How long a used target is held for the credit: the script's own time where the rule knows it (QuestUseRule::waitMs)
constexpr std::uint32_t USE_HOLD_MS = 2500;
inline std::uint32_t HoldMs(std::uint32_t waitMs) { return std::max(USE_HOLD_MS, waitMs); }

// How far from the target the bot stands to use: inside the spell's range, and near enough to see the target. A target
// that hangs `rise` yards over the floor (a marker at a tower's top, q10078) is used from the floor under it, as far as
// the range allows; a spell with a nearest distance is used from a little beyond it
inline float UseReach(float rangeYards, float rise = 0.0f, float minYards = 0.0f)
{
    float const inRange = std::max(rangeYards - USE_REACH_MARGIN_YARDS, USE_REACH_MIN_YARDS);
    float const usual = std::min(inRange, USE_REACH_MAX_YARDS);
    float const beyond = minYards > 0.0f ? minYards + USE_REACH_RISE_YARDS : 0.0f;
    return std::max(usual, std::min(inRange, std::max(rise + USE_REACH_RISE_YARDS, beyond)));
}

// Whether a rule's targets are gameobjects (an item used on an object, a lock's key, a spell focus) or creatures
inline bool UsesObject(UseKind kind) { return kind == UseKind::Object || kind == UseKind::Focus; }

// What a seek or an engagement sees of a target, a unit or an object (an object is never dead and never wanted dead):
// in the world, dead, whether the rule wants it dead, passed over in this run, within reach and in sight, and whether
// a timed use of the bot is running
struct UseSeen
{
    bool present{false};
    bool dead{false};
    bool wantDead{false};
    bool passed{false};
    bool inReach{false};
    bool pending{false};
    bool taken{false};  // another player's use of the quest item runs on it (its aura): the credit is theirs
    // Questing-coverage: the bot may fight the target; it is not weak enough yet for the use; a creature the use
    // does not take nearby is there and may be fought
    bool foe{false};
    bool strong{false};
    bool blocked{false};
    bool close{false};  // nearer than the spell takes a target
};

enum class UseAct : std::uint8_t
{
    Skip,   // gone, passed over, or not in the life state the rule wants: the next target
    Wait,   // a timed use runs: no second request
    Walk,   // walk into reach
    Fight,  // fight first: the target down or weak, or the creature in the way of the use
    Use     // ask the framework
};

// Whether a target has too much health for a spell that asks for a weak one (UseSpell::weakPct). Counted as
// Unit::HealthBelowPct counts, by which the game sets the aura state of 20 %
inline bool TooStrong(std::uint8_t weakPct, std::uint32_t health, std::uint32_t maxHealth)
{
    return weakPct && health >= std::uint64_t{maxHealth} * weakPct / 100;
}

// Whether the target itself is still to be fought: alive where the use wants a corpse, or too strong for it
inline bool NeedsFight(UseSeen const& seen) { return (seen.wantDead && !seen.dead) || seen.strong; }

inline UseAct UseVerdict(UseSeen const& seen)
{
    if (seen.pending)
        return UseAct::Wait;
    if (!seen.present || seen.passed || seen.taken || seen.close || (seen.dead && !seen.wantDead))
        return UseAct::Skip;
    // A target the use wants dead or weak is fought first, when the bot may
    bool const fights = NeedsFight(seen);
    if (fights && !seen.foe)
        return UseAct::Skip;
    if (!seen.inReach)
        return UseAct::Walk;
    return fights || seen.blocked ? UseAct::Fight : UseAct::Use;
}

// What a refusal of the framework means here: wait and ask again (bounded, then the target is passed over), pass the
// target over at once, or end the order with the cause's word (a use waiting cannot change: PLAN 3.3)
enum class Refusal : std::uint8_t
{
    Retry,
    PassOver,
    GiveUp,
    Repoint,  // QS29: another stand point at the object (AfterUseRefusal only)
    Wait      // questing-3 QT9: the item's cooldown is waited out at the target; counts no try
};

// One row per cause, in ItemUse::Cause order (CAUSE_WORDS)
constexpr std::array<Refusal, ItemUse::CAUSE_COUNT> REFUSALS = {{
    Refusal::Retry,     // none: no request (the test's nouse)
    Refusal::GiveUp,    // no_effect
    Refusal::GiveUp,    // no_item
    Refusal::GiveUp,    // not_equipped
    Refusal::GiveUp,    // level
    Refusal::GiveUp,    // skill
    Refusal::GiveUp,    // class
    Refusal::GiveUp,    // cant_use
    Refusal::Wait,      // not_ready: a cooldown
    Refusal::Retry,     // potion
    Refusal::GiveUp,    // no_charges
    Refusal::Retry,     // busy: a cast, the global cooldown
    Refusal::Retry,     // dead: the bot
    Refusal::Retry,     // no_control
    Refusal::Retry,     // in_flight: a taxi carries the bot; the flight ends
    Refusal::Retry,     // in_fight: the fight actions fight first
    Refusal::GiveUp,    // not_in_fight
    Refusal::GiveUp,    // arena
    Refusal::GiveUp,    // place
    Refusal::GiveUp,    // form: a real shapeshift is left before the use
    Refusal::Retry,     // seated: a meal runs
    Refusal::PassOver,  // no_target
    Refusal::PassOver,  // target: not this one (its life state, its side)
    Refusal::PassOver,  // full
    Refusal::Retry,     // range
    Refusal::Retry,     // too_close
    Refusal::Retry,     // sight
    Refusal::Retry,     // focus
    Refusal::Retry,     // engine
    Refusal::Retry,     // handler
}};

inline Refusal RefusalOf(ItemUse::Cause cause)
{
    std::size_t const index = static_cast<std::size_t>(cause);
    return index < REFUSALS.size() ? REFUSALS[index] : Refusal::GiveUp;
}

// After a refusal with `tries` refusals at this target before it: a retriable cause is passed over at the last try
inline Refusal AfterRefusal(ItemUse::Cause cause, std::uint8_t tries)
{
    Refusal const refusal = RefusalOf(cause);
    return refusal == Refusal::Retry && tries + 1 >= USE_RETRIES ? Refusal::PassOver : refusal;
}

// Questing-2 QS29: a sight refusal at an object is not asked again where the bot stands: one request per stand point,
// then the walk to another point of the object (the points this hold refused are avoided, NewRpgBaseAction::Approach),
// and after SIGHT_POINTS points the object is left for the status (Leave). `points`: the points refused at this
// object before. A unit's sight refusal and every other cause as AfterRefusal
constexpr std::uint8_t SIGHT_POINTS = 3;
constexpr std::uint32_t REPOINT_MS = 10000;  // the walk to the next point; over it, the object is left
constexpr std::size_t LEFT_TARGETS = 32;     // the objects left for sight in the status: no seek or look holds them

inline Refusal AfterUseRefusal(ItemUse::Cause cause, std::uint8_t tries, bool object, std::uint8_t points)
{
    if (!object || cause != ItemUse::Cause::Sight)
        return AfterRefusal(cause, tries);
    return points + 1 < SIGHT_POINTS ? Refusal::Repoint : Refusal::PassOver;
}

// Questing-3 QT48: a refusal that waiting does not change (the game's own checks: engine, handler). A need that
// passed over LASTING_TARGETS targets for one with no use between closes with that cause's word (CloseWorked)
constexpr std::uint8_t LASTING_TARGETS = 3;

// A target is about to be passed over for `cause`: counts a lasting one in `targets` (0 again after a use); true:
// the need closes instead
inline bool LastingEnds(ItemUse::Cause cause, std::uint8_t& targets)
{
    if (cause != ItemUse::Cause::Engine && cause != ItemUse::Cause::Handler)
        return false;
    return ++targets >= LASTING_TARGETS;
}

// The objects left, a ring of LEFT_TARGETS apart from the passed ring (an empty id is none); Remembered reads it
template <typename Id, std::size_t N>
void Leave(std::array<Id, N>& left, std::uint8_t& next, Id const& id)
{
    static_assert(N == LEFT_TARGETS, "the left set holds LEFT_TARGETS");
    if (id == Id{} || Remembered(left, id))
        return;
    left[next % N] = id;
    next = static_cast<std::uint8_t>((next + 1) % N);
}

// The order's end word of a cause that ends it: no_item for the item's absence (PLAN 4 WT35b), else
// refused:<cause> (the ItemUse row's own word)
constexpr std::array<char const*, ItemUse::CAUSE_COUNT> REFUSED_WORDS = {
    "refused:none",       "refused:no_effect",    "no_item",          "refused:not_equipped", "refused:level",
    "refused:skill",      "refused:class",        "refused:cant_use", "refused:not_ready",    "refused:potion",
    "refused:no_charges", "refused:busy",         "refused:dead",     "refused:no_control",   "refused:in_flight",
    "refused:in_fight",   "refused:not_in_fight", "refused:arena",    "refused:place",        "refused:form",
    "refused:seated",     "refused:no_target",    "refused:target",   "refused:full",         "refused:range",
    "refused:too_close",  "refused:sight",        "refused:focus",    "refused:engine",       "refused:handler"};
static_assert(REFUSED_WORDS.back() != nullptr, "a row per cause: a new ItemUse cause gets its rows in both tables");

inline char const* GiveUpWord(ItemUse::Cause cause)
{
    std::size_t const index = static_cast<std::size_t>(cause);
    return index < REFUSED_WORDS.size() ? REFUSED_WORDS[index] : "refused:none";
}

// The quest_use row's result word (world-log.md): one row per request, written at the request. used, pending (a timed
// use: its end is the framework's ItemUse row, no second quest_use row) or refused:<cause> (the ItemUse cause word)
inline std::string UseRowWord(ItemUse::Outcome outcome, ItemUse::Cause cause)
{
    if (outcome == ItemUse::Outcome::Used)
        return "used";
    if (outcome == ItemUse::Outcome::Pending)
        return "pending";
    return "refused:" + std::string(ItemUse::CauseWord(cause));
}

// How the request aims, by the item record's shape (INTERFACE 6.1: the record decides, not the rule's kind): at the
// unit, at the bot itself (an item used near its target, at a focus), at the spot where the target stands, or at the
// object (a lock's key, an item on an object)
enum class UseAim : std::uint8_t
{
    Unit,
    Self,
    Spot,
    Object
};

inline UseAim AimOf(ItemUse::Shape shape)
{
    switch (shape)
    {
        case ItemUse::Shape::None:
        case ItemUse::Shape::Self:
            return UseAim::Self;
        case ItemUse::Shape::Ground:
            return UseAim::Spot;
        case ItemUse::Shape::Object:
            return UseAim::Object;
        default:
            return UseAim::Unit;
    }
}
// A class spell rule (no item): the bot's own cast. The quest_use row says used, or refused:cast when the engine's cast
// check refused it; a refused cast is tried again at the same target, then the target is passed over (bounded)
constexpr char const* CAST_REFUSED = "refused:cast";

inline Refusal AfterCast(std::uint8_t tries) { return tries + 1 >= USE_RETRIES ? Refusal::PassOver : Refusal::Retry; }

// WT35b part 2: the channel of a quest use (a taming rod's 20 s) runs while the bot's AI would fight the beast it
// aggroes; the AI's swing, shot or cast cancels the channel, and the core credits only an end that is not a cancel. The
// update holds the AI through the bot's own pending quest use, as the upkeep's Tame Beast hold does (WU21b-2), and
// lets it fight at low health (UpkeepNeeds::TameBreaksOff)
inline bool HoldsUseChannel(bool usePending, bool channels, bool breaksOff)
{
    return usePending && channels && !breaksOff;
}

// WT35g: after the hold a used target is passed over, unless the use turned it into another creature (its entry
// changed): that one is the kill step's now (QuestExecRules.h KillsAfterUse). Gone (entry 0): passed over. A summon's
// anchor is never passed over: it serves the next use when nothing came (another's creature was up; WT35g's bare
// q9174 run), the kill step takes what appears and the order's give-up clock bounds a use that brings nothing
inline bool PassesUsed(UseBrings brings, std::uint32_t entryBefore, std::uint32_t entryNow)
{
    return brings != UseBrings::Summon && (entryNow == 0 || entryNow == entryBefore);
}

// WQL2b review note 2 (here by QuestExecRules.h's line cap): a walk to place `key` that gained nothing tries that place
// only while its objective has another usable place on the map left untried; the only one's walk starts again instead
// (travel may find the way on a fresh plan), bounded by the order's give-up clock, as the enders' StallTries
template <typename HasSkill>
bool PlaceStallTries(QuestRecord const& quest, std::uint32_t mapId, std::uint8_t team, HasSkill hasSkill,
                     std::vector<PlaceKey> const& tried, PlaceKey key)
{
    std::uint32_t const i = ObjectiveOf(key);
    if (i >= ObjectiveCount(quest))
        return true;
    std::vector<AreaPoint> const& areas = ObjectiveAt(quest, i).areas;
    for (std::uint32_t a = 0; a < areas.size(); ++a)
        if (Key(i, a) != key && areas[a].mapId == mapId && AreaUsable(areas[a], team, hasSkill) &&
            !WasTried(tried, Key(i, a)))
            return true;
    return false;
}
}  // namespace QuestExec
}  // namespace Planner

#endif
