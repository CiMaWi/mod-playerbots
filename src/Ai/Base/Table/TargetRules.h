/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_TARGETRULES_H
#define PLAYERBOTS_TARGETRULES_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>

// PvP targets VG1 (VG.2 to VG.5, plan 3.2 and 3.3): which enemy player a bot fights. Pure: the caller reads the facts,
// all of them visible to a player. An enemy the bot can act on goes before every one it cannot; within the same class
// the score decides, in percent of a health bar. Each bot picks for itself, its mates only lean on the score.
namespace TargetRules
{
constexpr std::uint32_t SIGHT_GRACE_MS = 2000;    // [E] an enemy unseen for no longer still counts as seen
constexpr std::uint32_t HOLD_MS = 1500;           // [E] no switch this soon after the last one, HoldEnds aside
constexpr std::uint32_t STEP_HOLD_MS = 3000;      // [E] nor a step from a player to a creature or back
constexpr std::uint32_t HEALED_WINDOW_MS = 5000;  // [E] the time over which being healed is averaged
constexpr float PASSES_NONE = 0.11f;      // [E] less of the damage passes: it cannot be hurt (nine tenths off is none)
constexpr float REACH_TOP_S = 10.0f;      // [E] an enemy farther than this costs no more
constexpr float LOW_HEALTH_TOP = 0.45f;   // [E] the finish bonus starts here
constexpr float LOW_HEALTH_FULL = 0.25f;  // [E] and is whole from here down
constexpr float TOUGH_TOP = 4.0f;         // [E] no enemy counts as tougher
constexpr float HEALER_MANA = 3.5f;       // [E] a mana bar this much larger belongs to a caster
constexpr std::uint32_t HEALER_DAMAGES = 3;     // [E] a healer is seen casting damage up to so much more often
constexpr std::uint32_t HEALER_GUESS = 8;       // [E] readings of cast bars that its mana bar is worth
constexpr std::uint32_t HEALER_READINGS = 120;  // [E] with so many the older ones count half
constexpr float NEAR_S = 3.0f;                  // [E] a player within this goes before creatures (VG.5)
constexpr float NEAR_CURRENT_S = 6.0f;          // [E] the same for the current target and a human's wish

enum class Armour : std::uint8_t
{
    Cloth,
    Leather,
    Mail,
    Plate
};

// All [E], from the search in fast mode (VG.15); Sound() names what must hold between them
struct Weights
{
    float missing = 30.0f;   // for a whole missing health bar
    float low = 15.0f;       // more when nearly dead
    float reach = 6.0f;      // the cost of a second until the bot can act
    float healed = 10.0f;    // the cost of an enemy healed all the time
    float guard = 80.0f;     // the cost of damage that does not pass
    float hopeless = 20.0f;  // the cost of an enemy it cannot hurt among those it cannot act on
    float current = 12.0f;   // for the target it has
    float mate = 8.0f;       // for the first mate on it
    float moreMates = 3.0f;  // for each further one
    float burst = 3.0f;      // when one of them bursts
    float matesTop = 19.0f;  // the most that mates give
    float human = 22.0f;     // for a human's wish, instead of the mates
    float moon = 10.0f;      // the cost of an enemy marked for control
    float healer = 25.0f;    // for an enemy that heals
    float immune = 50.0f;    // the cost of a healer who has an immunity
    float tough = 66.0f;     // the cost of an average health bar the team must get through (ToughShare)
    float setup = 45.0f;     // for the enemy the team's set-up names (NameForSetup)
};

struct Facts
{
    std::uint64_t unit = 0;      // the enemy's guid, for equal scores only
    float health = 1.0f;         // its health share
    float reachS = 0.0f;         // seconds until the bot can act on it, 0 in reach
    bool stuck = false;          // the bot is held in place, or no longer runs after it (Steering::CannotReach)
    std::uint32_t unseenMs = 0;  // since the bot itself last saw it
    float passes = 1.0f;      // the share of the bot's damage its shown auras let through, above 1 when it takes more
    float tough = 1.0f;       // what the team must get through to kill it (ToughShare)
    bool healer = false;      // it looks like a healer (IsHealer)
    bool immune = false;      // a healer whose kind has an immunity, spent or not
    float healed = 0.0f;      // the share of the last seconds in which it was being healed (HealedShare)
    std::uint32_t mates = 0;  // members of the group fighting it, a human whose wish counts left out
    bool burst = false;       // one of them bursts on it, and this bot has a big cooldown ready
    bool human = false;       // a human of the group fights it or marked it
    bool moon = false;        // marked for control
    bool onBot = false;       // it attacks the bot
    bool setup = false;       // the set-up names this one (NameForSetup)
    float extra = 0.0f;       // another plan's term (an objective's enemy, VB)
};

enum class Reason : std::uint8_t
{
    Keep,     // no change
    First,    // the bot had no target
    Gone,     // the target is no candidate any more
    Guarded,  // the bot's damage does not pass
    Sight,    // out of sight
    Reach,    // out of reach for a bot that cannot move, or much nearer elsewhere
    Human,    // a human's wish
    Mate,     // mates fight another
    Finish,   // another is nearly dead
    Better    // any other term
};

constexpr char const* ReasonName(Reason reason)
{
    switch (reason)
    {
        case Reason::Keep:
            return "keep";
        case Reason::First:
            return "first";
        case Reason::Gone:
            return "gone";
        case Reason::Guarded:
            return "guarded";
        case Reason::Sight:
            return "sight";
        case Reason::Reach:
            return "reach";
        case Reason::Human:
            return "human";
        case Reason::Mate:
            return "mate";
        case Reason::Finish:
            return "finish";
        case Reason::Better:
            return "better";
    }
    return "better";
}

constexpr bool Hurts(Facts const& facts) { return facts.passes >= PASSES_NONE; }
constexpr bool Seen(Facts const& facts) { return facts.unseenMs <= SIGHT_GRACE_MS; }
constexpr bool InReach(Facts const& facts) { return facts.reachS <= 0.0f; }

constexpr bool CanAct(Facts const& facts) { return Hurts(facts) && Seen(facts) && (InReach(facts) || !facts.stuck); }

constexpr float FinishTerm(Facts const& facts, Weights const& weights)
{
    float const health = std::clamp(facts.health, 0.0f, 1.0f);
    float const low = std::clamp((LOW_HEALTH_TOP - health) / (LOW_HEALTH_TOP - LOW_HEALTH_FULL), 0.0f, 1.0f);
    return weights.missing * (1.0f - health) + weights.low * low;
}

constexpr float KindTerm(Facts const& facts, Weights const& weights)
{
    float const healer = facts.healer ? weights.healer - (facts.immune ? weights.immune : 0.0f) : 0.0f;
    return healer - weights.tough * std::clamp(facts.tough, 0.0f, TOUGH_TOP);
}

// A human's wish goes before the bot's own taste: the wished enemy counts as soft as the softest of them, and as the
// kind of the best of them: a healer without an immunity, then one who does not heal
constexpr void WishBeforeTaste(std::span<Facts> enemies)
{
    float softest = TOUGH_TOP;
    bool healer = false;
    bool other = false;
    for (Facts const& facts : enemies)
    {
        softest = std::min(softest, facts.tough);
        healer = healer || (facts.healer && !facts.immune);
        other = other || !facts.healer;
    }
    for (Facts& facts : enemies)
        if (facts.human)
        {
            facts.tough = softest;
            facts.healer = healer || (facts.healer && !other);
            facts.immune = facts.healer && !healer;
        }
}

constexpr float ReachTerm(Facts const& facts, Weights const& weights)
{
    return -weights.reach * std::clamp(facts.reachS, 0.0f, REACH_TOP_S);
}

constexpr float MateTerm(Facts const& facts, Weights const& weights)
{
    if (!facts.mates)
        return 0.0f;
    float const mates = weights.mate + weights.moreMates * static_cast<float>(facts.mates - 1);
    return std::min(mates + (facts.burst ? weights.burst : 0.0f), weights.matesTop);
}

// A human's wish stands in for the mates: it never adds to them
constexpr float WishTerm(Facts const& facts, Weights const& weights)
{
    return facts.human ? weights.human : MateTerm(facts, weights);
}

// Comparable only between two enemies of the same class (CanAct)
constexpr float Score(Facts const& facts, bool current, Weights const& weights = {})
{
    float const keep = current ? weights.current : 0.0f;
    if (!CanAct(facts))
        return ReachTerm(facts, weights) + keep - (Hurts(facts) ? 0.0f : weights.hopeless);

    return FinishTerm(facts, weights) + KindTerm(facts, weights) + ReachTerm(facts, weights) +
           WishTerm(facts, weights) + keep + facts.extra + (facts.setup ? weights.setup : 0.0f) -
           weights.healed * std::clamp(facts.healed, 0.0f, 1.0f) -
           weights.guard * std::clamp(1.0f - facts.passes, 0.0f, 1.0f) - (facts.moon ? weights.moon : 0.0f);
}

// What keeps bots from swapping their targets (invariants 4 and 5): neither a mate that bursts nor healing alone
// outweighs the target a bot has; and neither the mates nor a wish outweighs a way across the field (3). What kind of
// enemy it is may: a soft healer far away won more fights than an armoured enemy nearby (VG.15)
constexpr bool Sound(Weights const& weights)
{
    return weights.mate + weights.burst < weights.current && weights.moreMates + weights.burst < weights.current &&
           weights.healed < weights.current &&
           // The set-up's victim goes before a healer who is not being healed, not before a soft one or an immunity,
           // and no further than across the field
           (weights.setup == 0.0f || weights.setup > weights.healer + weights.healed) &&
           weights.setup < weights.tough && weights.setup < weights.immune &&
           weights.setup + weights.current < weights.reach * REACH_TOP_S &&
           std::max(weights.human, weights.matesTop) + weights.current < weights.reach * REACH_TOP_S &&
           weights.missing >= 0.0f && weights.low >= 0.0f && weights.tough >= 0.0f;
}
static_assert(Sound({}));

// The average of "is being healed" over the window, one reading after the last
constexpr float HealedShare(float last, bool healedNow, std::uint32_t sinceMs)
{
    float const part = std::min(1.0f, static_cast<float>(sinceMs) / (0.5f * static_cast<float>(HEALED_WINDOW_MS)));
    return last + ((healedNow ? 1.0f : 0.0f) - last) * part;
}

// A player for whom the bot leaves the creatures aside (VG.5)
constexpr bool BeforeCreatures(Facts const& facts, bool current)
{
    return CanAct(facts) && (facts.onBot || facts.reachS <= (current || facts.human ? NEAR_CURRENT_S : NEAR_S));
}

// What an enemy's cast bar says about it
enum class Bar : std::uint8_t
{
    None,
    Heal,
    Damage
};

// What a player sees of an enemy that may be a healer: its class, its form, the size of its mana bar and its casts
struct HealerSigns
{
    bool healerClass = false;   // priest, paladin, shaman or druid
    bool damageForm = false;    // a form in which it does not heal
    float mana = 0.0f;          // its mana bar over what its class and level have without gear
    std::uint32_t heals = 0;    // readings that saw it cast a heal
    std::uint32_t damages = 0;  // or damage
};

constexpr bool IsHealer(HealerSigns const& signs)
{
    if (!signs.healerClass || signs.damageForm)
        return false;
    // The mana bar is the first guess, a few seconds of cast bars outweigh it. Healers cast damage spells too, the
    // others hardly a heal
    bool const caster = signs.mana >= HEALER_MANA;
    std::uint32_t const heals = signs.heals + (caster ? HEALER_GUESS : 0);
    std::uint32_t const damages = signs.damages + (caster ? 0 : HEALER_GUESS);
    return heals * HEALER_DAMAGES >= damages * (caster ? 1 : HEALER_DAMAGES);
}

// What armour of its kind takes off a physical hit, over what is left: an estimate from what the enemy wears
constexpr float ArmourOf(Armour armour, bool shield)
{
    float const worn = armour == Armour::Plate     ? 1.05f
                       : armour == Armour::Mail    ? 0.65f
                       : armour == Armour::Leather ? 0.45f
                                                   : 0.25f;
    return worn + (shield ? 0.45f : 0.0f);
}

// The health the team must get through, in average health bars of the enemies: the armour counts for the physical
// share of the damage of the bot and its mates
constexpr float ToughShare(float health, float averageHealth, float armour, float physical)
{
    return averageHealth > 0.0f ? health / averageHealth * (1.0f + armour * physical) : 0.0f;
}

// A creature nearly dead is finished before a player that attacks (open-world fights VW7): turning away would leave it
// on the bot. leftS: how long it lives under the damage of the bot's side, an estimate, so the player waits no longer
// than FINISH_WAIT_MS (waitedMs)
constexpr float FINISH_CREATURE_S = 3.0f;       // [E]
constexpr std::uint32_t FINISH_WAIT_MS = 5000;  // [E]
constexpr bool FinishesCreature(float leftS, std::uint32_t waitedMs)
{
    return leftS <= FINISH_CREATURE_S && waitedMs < FINISH_WAIT_MS;
}

// A player out of the bot's reach for a while (kited, or no way leads there) is left aside for the creatures on the
// bot; after ASIDE_MS, or once he is in reach, he counts again
struct Chase
{
    std::uint32_t outMs = 0;    // since when the bot, on him, has him out of reach, 0: it has not
    std::uint32_t asideMs = 0;  // when it left him aside, 0: not
    std::uint32_t readMs = 0;   // the last reading
};
constexpr std::uint32_t CHASE_GAP_MS = 2000;  // [E] not read for so long: the chase begins anew
constexpr std::uint32_t CHASE_MS = 8000;      // [E]
constexpr std::uint32_t ASIDE_MS = 10000;     // [E]
constexpr bool OutOfReach(Chase& chase, float reachS, bool current, std::uint32_t nowMs)
{
    bool const gap = nowMs - chase.readMs >= CHASE_GAP_MS;
    chase.readMs = nowMs;
    if (reachS <= 0.0f)
        chase.outMs = chase.asideMs = 0;
    else if (!current || (gap && chase.outMs))
        chase.outMs = 0;
    else if (!chase.outMs)
        chase.outMs = nowMs;
    else if (nowMs - chase.outMs >= CHASE_MS)
    {
        chase.outMs = 0;
        chase.asideMs = nowMs;
    }
    if (chase.asideMs && nowMs - chase.asideMs >= ASIDE_MS)
        chase.asideMs = 0;
    return chase.asideMs != 0;
}

constexpr int NONE = -1;

struct Choice
{
    int index = NONE;              // the enemy to fight
    Reason reason = Reason::Keep;  // why not the current one
    float margin = 0.0f;           // by how much, 0 where the two are not of the same class
};

// Whether left goes before right: the class, the score, then the nearer and the guid, so the list's order never counts
constexpr bool Before(Facts const& left, bool leftCurrent, Facts const& right, bool rightCurrent,
                      Weights const& weights)
{
    bool const act = CanAct(left);
    if (act != CanAct(right))
        return act;
    float const leftScore = Score(left, leftCurrent, weights);
    float const rightScore = Score(right, rightCurrent, weights);
    if (leftScore != rightScore)
        return leftScore > rightScore;
    if (leftCurrent != rightCurrent)
        return leftCurrent;
    if (left.reachS != right.reachS)
        return left.reachS < right.reachS;
    return left.unit < right.unit;
}

// Why the bot leaves `from` for `to`: what is wrong with the old one, else the term that gained the most
constexpr Reason ReasonOf(Facts const& from, Facts const& to, Weights const& weights)
{
    if (!Hurts(from))
        return Reason::Guarded;
    if (!Seen(from))
        return Reason::Sight;
    if (!CanAct(from))
        return Reason::Reach;

    if (to.human && !from.human)
        return Reason::Human;
    float const wish = WishTerm(to, weights) - WishTerm(from, weights);
    float const finish = FinishTerm(to, weights) - FinishTerm(from, weights);
    float const reach = ReachTerm(to, weights) - ReachTerm(from, weights);
    float const guard = weights.guard * (std::min(to.passes, 1.0f) - std::min(from.passes, 1.0f));
    float const other = KindTerm(to, weights) - KindTerm(from, weights) + weights.healed * (from.healed - to.healed) +
                        to.extra - from.extra + (from.moon ? weights.moon : 0.0f) - (to.moon ? weights.moon : 0.0f);
    float const most = std::max({wish, finish, reach, guard, other});
    if (most == wish)
        return to.human ? Reason::Human : Reason::Mate;
    if (most == finish)
        return Reason::Finish;
    if (most == reach)
        return Reason::Reach;
    return most == guard ? Reason::Guarded : Reason::Better;
}

// The set-up's victim (0: none) is marked for a choice without a living target, and holds the bot that has it: the
// set-up never turns a bot in the middle of a fight. A human's wish for any enemy silences it
constexpr void NameForSetup(std::span<Facts> enemies, int current, std::uint64_t victim)
{
    bool const turns = current == NONE || enemies[current].unit == victim;
    if (!victim || !turns || std::any_of(enemies.begin(), enemies.end(), [](Facts const& f) { return f.human; }))
        return;
    for (Facts& facts : enemies)
        facts.setup = facts.unit == victim;
}

// current: the index of the target the bot has, NONE when it has none among the enemies (hadTarget: it had one that is
// no candidate any more). heldMs: since its last switch
constexpr Choice Pick(std::span<Facts const> enemies, int current, bool hadTarget, std::uint32_t heldMs,
                      Weights const& weights = {})
{
    int best = NONE;
    for (std::size_t i = 0; i < enemies.size(); ++i)
    {
        int const index = static_cast<int>(i);
        if (best == NONE || Before(enemies[i], index == current, enemies[best], best == current, weights))
            best = index;
    }

    if (best == NONE || best == current)
        return {best, Reason::Keep, 0.0f};
    if (current == NONE)
        return {best, hadTarget ? Reason::Gone : Reason::First, 0.0f};

    Facts const& from = enemies[current];
    Facts const& to = enemies[best];
    bool const sameClass = CanAct(from) == CanAct(to);
    // The hold ends for a target the bot cannot act on while it can on another, and for a human's wish
    if (sameClass && heldMs < HOLD_MS && !(to.human && !from.human))
        return {current, Reason::Keep, 0.0f};
    return {best, ReasonOf(from, to, weights),
            sameClass ? Score(to, false, weights) - Score(from, true, weights) : 0.0f};
}
}  // namespace TargetRules

#endif
