/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// PvP targets VG1: which enemy player a bot fights (src/Ai/Base/Table/TargetRules.h). The plan's nine invariants (plan
// 3.3) over random states with fixed seeds, one example for each term, and a small fight of two bots, two enemies and
// a healer who follows the damage. The invariants also run against wrong weights and must fail there. Exit code 1 on a
// failed check.
#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <random>
#include <string>
#include <vector>

#include "TargetRules.h"

using namespace TargetRules;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
    {
        ++passed;
        return;
    }
    ++failed;
    std::cout << "FAIL: " << what << "\n";
}

constexpr int STATES = 100000;
constexpr std::uint32_t LONG_HELD = 60000;

using Random = std::mt19937;

float Between(Random& random, float low, float high)
{
    return std::uniform_real_distribution<float>(low, high)(random);
}
bool Chance(Random& random, float share) { return Between(random, 0.0f, 1.0f) < share; }
std::uint32_t Whole(Random& random, std::uint32_t top)
{
    return std::uniform_int_distribution<std::uint32_t>(0, top)(random);
}

Facts AnyFacts(Random& random)
{
    Facts facts;
    facts.unit = 1 + Whole(random, 1000000);
    facts.health = Between(random, 0.01f, 1.0f);
    facts.reachS = Chance(random, 0.4f) ? 0.0f : Between(random, 0.0f, 15.0f);
    facts.stuck = Chance(random, 0.2f);
    facts.unseenMs = Chance(random, 0.8f) ? 0 : Whole(random, 6000);
    facts.passes = Chance(random, 0.7f) ? 1.0f : Between(random, 0.0f, 1.3f);
    facts.healed = Chance(random, 0.5f) ? 0.0f : Between(random, 0.0f, 1.0f);
    facts.mates = Chance(random, 0.5f) ? 0 : Whole(random, 9);
    facts.healer = Chance(random, 0.3f);
    facts.immune = facts.healer && Chance(random, 0.3f);
    facts.tough = facts.health * Between(random, 0.5f, 3.0f);
    facts.burst = Chance(random, 0.3f);
    facts.human = Chance(random, 0.1f);
    facts.moon = Chance(random, 0.1f);
    facts.onBot = Chance(random, 0.3f);
    return facts;
}

Facts Actable(Random& random)
{
    Facts facts = AnyFacts(random);
    facts.stuck = false;
    facts.unseenMs = 0;
    facts.passes = std::max(facts.passes, PASSES_NONE);
    return facts;
}

int PickOf(std::vector<Facts> const& enemies, int current, Weights const& weights, std::uint32_t heldMs = LONG_HELD)
{
    return Pick(enemies, current, current != NONE, heldMs, weights).index;
}

// 1: a candidate exists, one is picked. 6: the order never counts
bool OrderNeverCounts(Weights const& weights)
{
    Random random(1);
    for (int state = 0; state < STATES; ++state)
    {
        std::vector<Facts> enemies(1 + Whole(random, 7));
        for (std::size_t i = 0; i < enemies.size(); ++i)
        {
            enemies[i] = AnyFacts(random);
            enemies[i].unit = i + 1;
        }
        int const current = static_cast<int>(Whole(random, static_cast<std::uint32_t>(enemies.size()))) - 1;
        std::uint64_t const held = current == NONE ? 0 : enemies[current].unit;
        std::uint32_t const heldMs = Whole(random, 6000);
        int const first = PickOf(enemies, current, weights, heldMs);
        if (first == NONE)
            return false;
        std::uint64_t const unit = enemies[first].unit;

        std::shuffle(enemies.begin(), enemies.end(), random);
        int now = NONE;
        for (std::size_t i = 0; i < enemies.size(); ++i)
            if (held && enemies[i].unit == held)
                now = static_cast<int>(i);
        int const second = PickOf(enemies, now, weights, heldMs);
        if (second == NONE || enemies[second].unit != unit)
            return false;
    }
    return Pick({}, NONE, false, 0, weights).index == NONE;
}

// 2: whom it can act on goes before whom it cannot, also within the hold
bool ActFirst(Weights const& weights)
{
    Random random(2);
    for (int state = 0; state < STATES; ++state)
    {
        Facts const good = Actable(random);
        Facts bad = AnyFacts(random);
        bad.human = Chance(random, 0.5f);
        switch (Whole(random, 2))
        {
            case 0:
                bad.passes = Between(random, 0.0f, 0.09f);
                break;
            case 1:
                bad.unseenMs = SIGHT_GRACE_MS + 1 + Whole(random, 5000);
                break;
            default:
                bad.stuck = true;
                bad.reachS = Between(random, 0.1f, 15.0f);
                break;
        }
        for (int current : {NONE, 0, 1})
            if (PickOf({bad, good}, current, weights, 0) != 1)
                return false;
    }
    return true;
}

// 3: no lean pulls the bot 10 s away from an equal enemy in reach
bool NoWayAcross(Weights const& weights)
{
    Random random(3);
    for (int state = 0; state < STATES; ++state)
    {
        Facts near;
        near.unit = 1;
        near.health = Between(random, 0.01f, 1.0f);
        Facts far = near;
        far.unit = 2;
        far.reachS = REACH_TOP_S + Between(random, 0.0f, 5.0f);
        far.mates = Whole(random, 20);
        far.burst = Chance(random, 0.5f);
        far.human = Chance(random, 0.5f);
        far.healer = Chance(random, 0.5f);
        near.healer = far.healer;
        near.immune = far.immune = far.healer && Chance(random, 0.5f);
        for (int current : {NONE, 0, 1})
            if (PickOf({near, far}, current, weights) != 0)
                return false;
    }
    return true;
}

// 4: equal enemies, equal halves of a team on each, bursting or not: nobody swaps
bool NobodySwaps(Weights const& weights)
{
    Random random(4);
    for (int state = 0; state < STATES; ++state)
    {
        Facts own = Actable(random);
        own.human = false;
        std::uint32_t const half = 1 + Whole(random, 19);
        Facts other = own;
        own.unit = 2;
        other.unit = 1;
        own.mates = half - 1;
        other.mates = half;
        own.burst = own.mates && Chance(random, 0.5f);
        other.burst = Chance(random, 0.5f);
        if (PickOf({own, other}, 0, weights) != 0)
            return false;
    }
    return true;
}

// 5: noise, healing alone and a short loss of sight cause no switch
bool NoiseChangesNothing(Weights const& weights)
{
    Random random(5);
    for (int state = 0; state < STATES / 20; ++state)
    {
        Facts const base = [&random]()
        {
            Facts facts;
            facts.health = Between(random, 0.05f, 0.97f);
            facts.reachS = Chance(random, 0.5f) ? 0.0f : Between(random, 0.0f, 9.0f);
            facts.passes = Between(random, 0.2f, 1.0f);
            return facts;
        }();
        for (int step = 0; step < 20; ++step)
        {
            std::vector<Facts> enemies{base, base};
            for (std::size_t i = 0; i < enemies.size(); ++i)
            {
                enemies[i].unit = 2 - i;
                enemies[i].health += Between(random, -0.03f, 0.03f);
                enemies[i].reachS = std::max(0.0f, enemies[i].reachS + Between(random, -0.3f, 0.3f));
                enemies[i].unseenMs = Whole(random, SIGHT_GRACE_MS);
            }
            if (PickOf(enemies, 0, weights) != 0)
                return false;
        }
        Facts healed = base;
        healed.healed = 1.0f;
        if (PickOf({healed, base}, 0, weights) != 0)
            return false;
    }
    return true;
}

// 7: lower health never lowers the score
bool LowerIsBetter(Weights const& weights)
{
    Random random(7);
    for (int state = 0; state < STATES; ++state)
    {
        Facts const facts = Actable(random);
        Facts lower = facts;
        lower.health = Between(random, 0.0f, facts.health);
        lower.tough = facts.tough * lower.health / facts.health;
        if (Score(lower, false, weights) < Score(facts, false, weights))
            return false;
    }
    return true;
}

// 8: a nearly dead enemy under healing against a healthy current target with three mates on it
bool Finishes(Weights const& weights)
{
    Facts healthy;
    healthy.unit = 1;
    healthy.mates = 3;
    healthy.burst = true;
    Facts dying;
    dying.unit = 2;
    dying.health = 0.10f;
    dying.healed = 1.0f;
    return PickOf({healthy, dying}, 0, weights) == 1;
}

struct Property
{
    char const* name;
    bool (*holds)(Weights const&);
};

constexpr std::array<Property, 7> PROPERTIES{{{"1 and 6: one is picked, whatever the order", OrderNeverCounts},
                                              {"2: whom it can act on goes first", ActFirst},
                                              {"3: no way across the field", NoWayAcross},
                                              {"4: nobody swaps", NobodySwaps},
                                              {"5: noise changes nothing", NoiseChangesNothing},
                                              {"7: lower health never lowers the score", LowerIsBetter},
                                              {"8: a dying enemy is finished", Finishes}}};

void Invariants()
{
    for (Property const& property : PROPERTIES)
        Check(property.holds({}), property.name);

    auto const breaks = [](auto change, bool (*holds)(Weights const&), std::string const& what)
    {
        Weights weights;
        change(weights);
        Check(!holds(weights), "wrong weights fail: " + what);
    };
    breaks([](Weights& w) { w.mate = 14.0f; }, NobodySwaps, "the first mate above the current target");
    breaks([](Weights& w) { w.burst = 6.0f; }, NobodySwaps, "a mate's burst above the current target");
    breaks([](Weights& w) { w.reach = 2.0f; }, NoWayAcross, "a cheap way");
    breaks([](Weights& w) { w.healed = 15.0f; }, NoiseChangesNothing, "healing above the current target");
    breaks([](Weights& w) { w.current = 0.0f; }, NoiseChangesNothing, "no bonus for the current target");
    breaks(
        [](Weights& w)
        {
            w.missing = -5.0f;
            w.tough = 0.0f;
        },
        LowerIsBetter, "health counts for the healthy");
    breaks([](Weights& w) { w.low = 0.0f; }, Finishes, "no bonus for a nearly dead enemy");

    Weights wrong;
    wrong.mate = 10.0f;
    Check(!Sound(wrong), "Sound refuses a first mate that outweighs the target");
}

void Examples()
{
    auto const wins = [](Facts better, Facts worse, std::string const& what)
    {
        better.unit = 2;
        worse.unit = 1;
        Check(PickOf({worse, better}, NONE, {}) == 1, what);
    };
    Facts plain;
    Facts facts;
    facts.health = 0.5f;
    wins(facts, plain, "the weaker one");
    facts = {};
    facts.reachS = 1.0f;
    wins(plain, facts, "the nearer one");
    facts = {};
    facts.healed = 0.5f;
    wins(plain, facts, "the one nobody heals");
    facts = {};
    facts.passes = 0.5f;
    wins(plain, facts, "the one without a guard");
    facts = {};
    facts.mates = 1;
    wins(facts, plain, "the mate's enemy");
    Facts human;
    human.human = true;
    facts.mates = 5;
    wins(human, facts, "the human's wish before many mates");
    // Beside a soft healer: the wish goes first, but it does not lead across the field
    std::array<Facts, 2> wished{};
    wished[0].unit = 1;
    wished[0].healer = true;
    wished[0].tough = 0.8f;
    wished[1].unit = 2;
    wished[1].human = true;
    wished[1].tough = 2.4f;
    WishBeforeTaste(wished);
    Check(Pick(wished, 0, true, LONG_HELD).index == 1, "the human's wish before the bot's own taste");
    wished[1].healer = wished[1].immune = true;
    WishBeforeTaste(wished);
    Check(Pick(wished, 0, true, LONG_HELD).index == 1, "also at a healer who has an immunity");
    std::array<Facts, 2> alone{};
    alone[0].unit = 1;
    alone[0].healer = alone[0].immune = true;
    alone[1].unit = 2;
    alone[1].human = true;
    alone[1].reachS = REACH_TOP_S;
    WishBeforeTaste(alone);
    Check(!alone[1].healer && Pick(alone, 0, true, LONG_HELD).index == 0,
          "beside no other healer the wish does not lead across the field either");
    wished[1].reachS = REACH_TOP_S;
    Check(Pick(wished, 0, true, LONG_HELD).index == 0, "but not across the field");
    facts = {};
    facts.moon = true;
    wins(plain, facts, "the one not marked for control");
    facts = {};
    facts.healer = true;
    wins(facts, plain, "the healer");
    facts.immune = true;
    wins(plain, facts, "another one before a healer who has an immunity");
    facts = {};
    facts.tough = 0.8f;
    wins(facts, plain, "the one with less health and armour to get through");
    facts = {};
    facts.extra = 1.0f;
    wins(facts, plain, "another plan's term");
    Facts both;
    both.human = true;
    both.mates = 5;
    Check(Score(both, false) == Score(human, false), "a wish and mates do not add up");
}

void Reasons()
{
    auto const reason = [](Facts from, Facts to, std::uint32_t heldMs = LONG_HELD)
    {
        from.unit = 1;
        to.unit = 2;
        std::array<Facts, 2> const enemies{from, to};
        return Pick(enemies, 0, true, heldMs).reason;
    };
    Facts const plain;
    Facts from;
    from.passes = 0.0f;
    Check(reason(from, plain, 0) == Reason::Guarded, "a guarded target is left at once");
    from = {};
    from.unseenMs = SIGHT_GRACE_MS + 1;
    Check(reason(from, plain, 0) == Reason::Sight, "a target out of sight is left");
    from = {};
    from.stuck = true;
    from.reachS = 2.0f;
    Check(reason(from, plain, 0) == Reason::Reach, "a held bot leaves a target out of reach");
    from = {};
    from.reachS = 5.0f;
    Check(reason(from, plain) == Reason::Reach, "a far target is left for one in reach");
    Check(reason(from, plain, HOLD_MS - 1) == Reason::Keep, "not within the hold");
    Facts to;
    to.health = 0.1f;
    Check(reason(plain, to) == Reason::Finish, "a dying enemy");
    to = {};
    to.human = true;
    Check(reason(plain, to, 0) == Reason::Human, "a human's wish ends the hold");
    to = {};
    to.mates = 9;
    Check(reason(plain, to) == Reason::Mate, "many mates");

    std::array<Facts, 1> const one{plain};
    Check(Pick(one, NONE, false, 0).reason == Reason::First, "the first target");
    Check(Pick(one, NONE, true, 0).reason == Reason::Gone, "the old target is gone");
    Check(Pick(one, 0, true, 0).reason == Reason::Keep, "no change");

    // Nobody can be acted on: the bot stays with its target instead of standing without one
    Facts hidden;
    hidden.unseenMs = 9000;
    Check(reason(hidden, hidden) == Reason::Keep, "two enemies it cannot act on: the same one");
    Facts const nearer = hidden;
    hidden.reachS = 1.5f;
    Check(reason(hidden, nearer) == Reason::Keep, "among them the target it has outweighs 1.5 s");
    Facts guarded;
    guarded.passes = 0.0f;
    Check(reason(guarded, hidden) == Reason::Keep && reason(guarded, nearer) == Reason::Guarded,
          "among them one it could hurt goes before one it cannot, if it is not farther");
    Facts blink;
    blink.unseenMs = 1500;
    Check(reason(blink, plain) == Reason::Keep, "a target out of sight for 1.5 s is kept");
    // Equal scores: the current one stays, whatever the guid (weights without its bonus)
    Weights level;
    level.current = 0.0f;
    std::array<Facts, 2> tie{plain, plain};
    tie[0].unit = 9;
    tie[1].unit = 1;
    Check(Pick(tie, 0, true, LONG_HELD, level).index == 0, "a tie keeps the target");
}

void Creatures()
{
    Facts facts;
    facts.reachS = 2.0f;
    Check(BeforeCreatures(facts, false), "a player close by goes before creatures");
    facts.reachS = 5.0f;
    Check(!BeforeCreatures(facts, false), "a player across the field does not");
    Check(BeforeCreatures(facts, true), "the current one still does");
    facts.reachS = 9.0f;
    Check(!BeforeCreatures(facts, true), "until it is far");
    facts.human = true;
    Check(!BeforeCreatures(facts, false), "a human's wish does not lead across the field either");
    facts.reachS = 5.0f;
    Check(BeforeCreatures(facts, false), "nearer it does");
    facts.reachS = 9.0f;
    facts.human = false;
    facts.onBot = true;
    Check(BeforeCreatures(facts, false), "one that attacks the bot does");
    facts.passes = 0.0f;
    Check(!BeforeCreatures(facts, false), "not when it cannot be hurt");
    Check(FinishesCreature(3.0f, 0) && FinishesCreature(0.0f, 4999), "a creature with 3 s to live is finished first");
    Check(!FinishesCreature(3.1f, 0), "one that lives longer is not");
    Check(!FinishesCreature(1.0f, 5000), "a player waits no longer than that for it");

    Chase chase;
    auto const chased = [&chase](std::uint32_t fromMs, std::uint32_t toMs)
    {
        bool aside = false;
        for (std::uint32_t ms = fromMs; ms <= toMs; ms += 500)
            aside = OutOfReach(chase, 1.0f, true, ms);
        return aside;
    };
    Check(!chased(1000, 8500), "a chase goes on for 8 s");
    Check(chased(9000, 9000), "then the player is left aside");
    Check(OutOfReach(chase, 1.0f, false, 18999) && !OutOfReach(chase, 1.0f, false, 19000), "for 10 s");
    chase = {0, 9000, 9000};
    Check(!OutOfReach(chase, 0.0f, false, 9500) && !OutOfReach(chase, 1.0f, false, 9600), "or until he is in reach");
    chase = {};
    Check(!chased(1000, 8000) && !OutOfReach(chase, 0.0f, true, 8500) && !chased(9000, 16500),
          "a hit begins the 8 s anew");
    chase = {};
    Check(!chased(1000, 3000) && !chased(60000, 67500) && chased(68000, 68500), "and so does a pause");
}

// Two bots, two equal enemies 2 s away, and a healer who heals whom the first bot hits: how often a bot switches
void SmallFight()
{
    Random random(9);
    constexpr int FIGHTS = 1000;
    constexpr int STEPS = 60;
    constexpr std::uint32_t STEP_MS = 500;
    int switches = 0;
    int early = 0;
    for (int fight = 0; fight < FIGHTS; ++fight)
    {
        std::array<int, 2> target{0, 1};
        std::array<std::uint32_t, 2> held{LONG_HELD, LONG_HELD};
        std::array<std::array<float, 2>, 2> way{{{2.0f, 2.0f}, {2.0f, 2.0f}}};
        std::array<float, 2> health{0.6f, 0.6f};
        std::array<float, 2> healed{0.0f, 0.0f};
        for (int step = 0; step < STEPS; ++step)
        {
            for (int bot = 0; bot < 2; ++bot)
            {
                std::array<Facts, 2> enemies;
                for (int enemy = 0; enemy < 2; ++enemy)
                {
                    enemies[enemy].unit = enemy + 1;
                    enemies[enemy].health = health[enemy];
                    enemies[enemy].tough = health[enemy] * 1.5f;
                    enemies[enemy].reachS = way[bot][enemy];
                    enemies[enemy].healed = healed[enemy];
                    enemies[enemy].mates = target[1 - bot] == enemy ? 1 : 0;
                    enemies[enemy].burst = Chance(random, 0.5f);
                }
                Choice const choice = Pick(enemies, target[bot], true, held[bot]);
                if (choice.index != target[bot])
                {
                    ++switches;
                    early += held[bot] < HOLD_MS ? 1 : 0;
                    target[bot] = choice.index;
                    held[bot] = 0;
                }
                held[bot] += STEP_MS;
                float& own = way[bot][target[bot]];
                own = std::max(0.0f, own - 0.5f + Between(random, 0.0f, 0.3f));
            }
            for (int enemy = 0; enemy < 2; ++enemy)
            {
                bool const heals = enemy == target[0];
                healed[enemy] = HealedShare(healed[enemy], heals, STEP_MS);
                health[enemy] = std::clamp(
                    health[enemy] + (heals ? 0.015f : 0.0f) - (target[0] == enemy || target[1] == enemy ? 0.02f : 0.0f),
                    0.05f, 1.0f);
            }
        }
    }
    // One bot-minute a fight
    Check(switches <= 2 * FIGHTS, "at most two switches a minute: " + std::to_string(switches) + " in " +
                                      std::to_string(FIGHTS) + " bot-minutes");
    Check(early == 0, "none within the hold");
}

void Kinds()
{
    Check(!IsHealer({false, false, 9.0f, 5, 0}), "a class that cannot heal is no healer");
    Check(IsHealer({true, false, HEALER_MANA, 0, 0}), "a healer's class with a caster's mana looks like one");
    Check(!IsHealer({true, false, 1.5f, 0, 0}), "with a fighter's mana it does not");
    Check(!IsHealer({true, false, 1.5f, 3, 0}) && IsHealer({true, false, 1.5f, HEALER_GUESS, 0}),
          "one heal changes nothing, a few seconds of healing do");
    Check(IsHealer({true, false, 9.0f, 0, 6}) && !IsHealer({true, false, 9.0f, 0, 60}),
          "one damage spell changes nothing with a caster's mana, a rotation does");
    Check(IsHealer({true, false, 9.0f, 20, 60}) && !IsHealer({true, false, 9.0f, 2, 60}),
          "a healer casts some damage, a damage dealer heals now and then");
    Check(!IsHealer({true, true, 9.0f, 5, 0}), "nor one in a form that does not heal");

    Check(ToughShare(20000.0f, 20000.0f, 1.0f, 0.0f) == 1.0f, "armour does not stop spells");
    Check(ToughShare(20000.0f, 20000.0f, 1.0f, 1.0f) == 2.0f, "it stops physical damage");
    Check(ToughShare(10000.0f, 20000.0f, 1.0f, 0.5f) == 0.75f, "a mixed team stands between");
    Check(ToughShare(10000.0f, 0.0f, 1.0f, 0.5f) == 0.0f, "no enemy, no share");
    Check(ArmourOf(Armour::Plate, false) > ArmourOf(Armour::Mail, false) &&
              ArmourOf(Armour::Mail, false) > ArmourOf(Armour::Leather, false) &&
              ArmourOf(Armour::Leather, false) > ArmourOf(Armour::Cloth, false) &&
              ArmourOf(Armour::Mail, true) > ArmourOf(Armour::Mail, false),
          "heavier armour and a shield stop more");
}

void Healing()
{
    float share = 0.0f;
    for (int step = 0; step < 20; ++step)
        share = HealedShare(share, true, 500);
    Check(share > 0.95f, "healed all the time counts whole");
    Check(HealedShare(0.0f, true, 500) < 0.25f, "one reading counts little");
    Check(HealedShare(1.0f, false, 60000) == 0.0f, "an old reading is gone");
}

// The set-up's victim (VZ16): a fresh choice turns to him, nothing turns in mid-fight
void Setups()
{
    constexpr std::uint64_t HEALER = 1;
    constexpr std::uint64_t PARTNER = 2;
    Facts healer;
    healer.unit = HEALER;
    healer.healer = true;
    Facts partner;
    partner.unit = PARTNER;
    partner.healed = 1.0f;
    auto const pick = [&](int current, std::uint64_t victim, std::uint32_t heldMs, Facts first, Facts second)
    {
        std::array<Facts, 2> enemies{first, second};
        NameForSetup(enemies, current, victim);
        return Pick(std::span<Facts const>(enemies), current, false, heldMs).index;
    };
    Check(pick(NONE, 0, LONG_HELD, healer, partner) == 0, "without a set-up the healer is chosen");
    Check(pick(NONE, PARTNER, LONG_HELD, healer, partner) == 1, "a fresh choice turns to the set-up's victim");
    Check(pick(0, PARTNER, LONG_HELD, healer, partner) == 0, "nothing turns in the middle of a fight");
    Check(pick(1, PARTNER, LONG_HELD, healer, partner) == 1, "who fights the named one stays on him");
    // partner, hold now, over, partner again: the choice does not go back and forth
    Check(pick(1, 0, HOLD_MS - 1, healer, partner) == 1, "a set-up that ends for a moment turns nobody");
    Check(pick(1, PARTNER, LONG_HELD, healer, partner) == 1, "and is the same when it is back");
    Check(pick(1, 0, LONG_HELD, healer, partner) == 0, "without a set-up the choice is the old one");
    Facts wished = healer;
    wished.human = true;
    Check(pick(NONE, PARTNER, LONG_HELD, wished, partner) == 0, "a human's wish stays above it");
    Facts tough = partner;
    tough.tough = 2.0f;
    Check(pick(NONE, PARTNER, LONG_HELD, healer, tough) == 0, "an average health bar more stays above it");
    Facts out = partner;
    out.passes = 0.0f;
    Check(pick(NONE, PARTNER, LONG_HELD, healer, out) == 0, "a target it cannot act on stays below");
}
}  // namespace

int main()
{
    Invariants();
    Examples();
    Reasons();
    Creatures();
    SmallFight();
    Healing();
    Kinds();
    Setups();
    std::cout << "target-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
