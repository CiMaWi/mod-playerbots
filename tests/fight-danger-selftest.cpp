/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Combat foundation CF17a (CF.124, DE 3.1): one danger value, the bot's own and its group's (ItemSpendRules.h
// FightDangerOf). The design's scale values for a bot alone (one equal enemy 0.08, two 0.59, one elite 0.68), for the
// own and the group's value alike; the group cases (five against three normal enemies low, against six elites hard,
// a boss raises the group's value to its floor and leaves the own, a member missing from the list lowers the group's
// life, an enemy on a pet waits, a held or fleeing one waits, a dead member is none); life and fight seconds
// monotone; the burst term of a measured loss (KC.28: a weak, a nearly dead or no living enemy; a steady small loss;
// none without a measured loss); a seeded search over random situations for the value's bounds. Item use's own
// selftest keeps Danger's.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <random>
#include <string>
#include <vector>

#include "ItemSpendRules.h"

using namespace ItemUse;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::cout << "FAIL: " << what << "\n";
    }
}

bool Near(float value, float expected, float tolerance) { return std::fabs(value - expected) <= tolerance; }

constexpr std::uint8_t LEVEL = 20;

// An enemy of the bot's level in the fight; onBot: it hits the bot, onGroup: it hits the bot or a member
NearUnit Enemy(Rank rank, bool onBot, bool onGroup)
{
    NearUnit unit;
    unit.level = LEVEL;
    unit.rank = rank;
    unit.inFight = true;
    unit.onBot = onBot;
    unit.onGroup = onGroup || onBot;
    return unit;
}

NearUnit Member(float healthPct)
{
    NearUnit unit;
    unit.level = LEVEL;
    unit.rank = Rank::Player;
    unit.healthPct = healthPct;
    unit.inFight = true;
    unit.friendly = true;
    return unit;
}

// A fight with no measured loss (before the first hit): the expected loss decides, as the design's hand values do
Situation Fight(std::uint8_t groupSize, std::vector<NearUnit> const& units, float healthPct = 100.0f)
{
    Situation situation;
    situation.level = LEVEL;
    situation.healthPct = healthPct;
    situation.maxHealth = 10000;
    situation.inFight = true;
    situation.groupSize = groupSize;
    for (NearUnit const& unit : units)
        if (situation.unitCount < MAX_NEAR)
            situation.units[situation.unitCount++] = unit;
    return situation;
}

std::vector<NearUnit> Repeat(NearUnit const& unit, std::size_t times) { return std::vector<NearUnit>(times, unit); }

std::vector<NearUnit> Plus(std::vector<NearUnit> units, std::vector<NearUnit> const& more)
{
    units.insert(units.end(), more.begin(), more.end());
    return units;
}

void Alone()
{
    // the scale values: a bot alone, its own value and the group's (no member listed) the same
    FightDanger const one = FightDangerOf(Fight(1, {Enemy(Rank::Normal, true, false)}));
    FightDanger const two = FightDangerOf(Fight(1, Repeat(Enemy(Rank::Normal, true, false), 2)));
    FightDanger const elite = FightDangerOf(Fight(1, {Enemy(Rank::Elite, true, false)}));
    Check(Near(one.danger, 0.08f, 0.005f), "scale: one equal enemy alone is 0.08");
    Check(Near(two.danger, 0.59f, 0.005f), "scale: two equal enemies alone are 0.59");
    Check(Near(elite.danger, 0.68f, 0.005f), "scale: one elite alone is 0.68");
    Check(one.groupDanger == one.danger && two.groupDanger == two.danger && elite.groupDanger == elite.danger,
          "scale: alone the group's value is the own");
    Check(one.groupLiveS == one.liveS && elite.groupLiveS == elite.liveS, "alone: the group's life is the own");
    Check(Near(one.fightS, 12.0f, 0.001f) && Near(one.liveS, 40.0f, 0.01f),
          "seconds: one equal enemy lasts 12 s, the bot lives 40 s");
    Check(Near(two.fightS, 24.0f, 0.001f) && Near(two.liveS, 20.0f, 0.01f),
          "seconds: two enemies last 24 s, the bot lives 20 s");

    // a remembered enemy (positioning VP11): it hits nobody the bot knows of, and still counts
    NearUnit hidden = Enemy(Rank::Player, false, false);
    hidden.recalled = true;
    FightDanger const lone = FightDangerOf(Fight(1, {Enemy(Rank::Normal, true, false)}));
    FightDanger const joined = FightDangerOf(Fight(1, {Enemy(Rank::Normal, true, false), hidden}));
    Check(joined.danger > lone.danger && joined.fightS > lone.fightS, "recalled: a hidden enemy adds to the danger");

    // the own value is Danger, the item rule's
    Situation measured = Fight(1, {Enemy(Rank::Normal, true, false)});
    measured.healthLossPerSecond = 500.0f;  // 5 % a second, measured
    Check(FightDangerOf(measured).danger == Danger(measured), "own: the value is item use's Danger");
    Check(Near(FightDangerOf(measured).liveS, 20.0f, 0.01f), "own: the measured loss sets the life seconds");

    // no fight, an ended fight, no enemy, no health
    Situation calm = Fight(1, {Enemy(Rank::Normal, true, false)});
    calm.inFight = false;
    FightDanger const none = FightDangerOf(calm);
    Check(none.danger == 0.0f && none.groupDanger == 0.0f && none.fightS == 0.0f && none.liveS == NO_LOSS_SECONDS,
          "no fight: no danger, no fight seconds, no loss");
    Situation ended = Fight(1, {Enemy(Rank::Boss, true, false)});
    ended.fightEnded = true;
    Check(FightDangerOf(ended).groupDanger == 0.0f, "an ended fight: no danger, no boss floor");
    FightDanger const empty = FightDangerOf(Fight(5, Repeat(Member(100.0f), 4)));
    Check(empty.danger == 0.0f && empty.groupDanger == 0.0f && empty.groupLiveS == NO_LOSS_SECONDS,
          "no enemy: no danger for the group either");
    FightDanger const dead = FightDangerOf(Fight(1, {Enemy(Rank::Normal, true, false)}, 0.0f));
    Check(dead.danger == 1.0f && dead.liveS == 0.0f, "no health: the own value is 1, no life left");

    // the cap: a hopeless fight stays finite
    FightDanger const hopeless = FightDangerOf(Fight(1, Repeat(Enemy(Rank::Boss, true, false), 16), 0.01f));
    Check(std::isfinite(hopeless.danger) && hopeless.danger <= 1.0f && hopeless.danger > 0.99f &&
              std::isfinite(hopeless.groupDanger) && hopeless.groupDanger <= 1.0f,
          "cap: a hopeless fight is near 1 and finite");
}

void Group()
{
    std::vector<NearUnit> const four = Repeat(Member(100.0f), 4);

    // five against three normal enemies on one member: low
    FightDanger const low = FightDangerOf(Fight(5, Plus(Repeat(Enemy(Rank::Normal, false, true), 3), four)));
    Check(Near(low.groupDanger, 0.0115f, 0.002f), "group: five against three normal enemies is low (0.01)");
    Check(low.danger < low.groupDanger, "group: the bot no enemy hits is safer than its group");
    Check(Near(low.fightS, 7.2f, 0.001f), "group: the fight's seconds are shared by five");
    Check(Near(low.groupLiveS, 5.0f / (3.0f / 40.0f), 0.01f), "group: five lives over three enemies' loss");

    // against six elites: hard
    FightDanger const hard = FightDangerOf(Fight(5, Plus(Repeat(Enemy(Rank::Elite, false, true), 6), four)));
    Check(Near(hard.groupDanger, 0.81f, 0.01f), "group: five against six elites is hard (0.81)");

    // a boss on the tank, the bot a damage dealer: the own value low, the group's at the floor
    FightDanger const boss = FightDangerOf(Fight(5, Plus({Enemy(Rank::Boss, false, true)}, four)));
    Check(Near(boss.danger, 0.045f, 0.005f), "boss: a damage dealer's own value stays low (0.05)");
    Check(boss.groupDanger == BOSS_DANGER, "boss: the group's value is raised to the floor");
    NearUnit fallen = Enemy(Rank::Boss, false, true);
    fallen.healthPct = 0.0f;
    FightDanger const after = FightDangerOf(Fight(5, Plus({fallen, Enemy(Rank::Normal, false, true)}, four)));
    Check(after.groupDanger < BOSS_DANGER, "boss: a dead boss raises nothing");
    NearUnit grey = Enemy(Rank::Boss, false, false);  // a grey boss on the bot's pet: little danger of its own
    grey.level = 1;
    Situation loneFight = Fight(1, {grey});
    loneFight.level = 31;
    FightDanger const lone = FightDangerOf(loneFight);
    Check(lone.groupDanger >= BOSS_DANGER && lone.danger < lone.groupDanger,
          "boss: alone the floor is the group's only, the own has none");
    FightDanger const overwhelmed = FightDangerOf(Fight(5, Plus(Repeat(Enemy(Rank::Boss, false, true), 3), four)));
    Check(overwhelmed.groupDanger > BOSS_DANGER, "boss: the floor is a floor, a harder fight reads above it");

    // a member missing from the list lowers the group's life and raises its danger
    std::vector<NearUnit> const enemies = Repeat(Enemy(Rank::Elite, false, true), 2);
    FightDanger const full = FightDangerOf(Fight(5, Plus(enemies, four)));
    FightDanger const missing = FightDangerOf(Fight(5, Plus(enemies, Repeat(Member(100.0f), 3))));
    Check(missing.groupLiveS < full.groupLiveS && missing.groupDanger > full.groupDanger,
          "group: a member out of the list lowers the group's life");
    Check(missing.fightS == full.fightS, "group: one fight length, whoever is listed");
    FightDanger const hurt = FightDangerOf(Fight(5, Plus(enemies, Repeat(Member(50.0f), 4))));
    Check(hurt.groupLiveS < full.groupLiveS, "group: hurt members live shorter");
    FightDanger const ownHurt = FightDangerOf(Fight(5, Plus(enemies, four), 30.0f));
    Check(ownHurt.groupLiveS < full.groupLiveS, "group: the bot's own health is part of the group's");

    // a dead member is none: with only bodies listed the group's value is the own
    Situation bodyFight = Fight(5, Plus({Enemy(Rank::Elite, true, false)}, Repeat(Member(0.0f), 4)));
    bodyFight.healthLossPerSecond = 500.0f;  // measured: the own differs from any expected group value
    FightDanger const bodies = FightDangerOf(bodyFight);
    Check(bodies.groupDanger == bodies.danger && bodies.groupLiveS == bodies.liveS,
          "group: bodies are no members, the group's value is the own");

    // an enemy on a pet waits: half its strength, against one on a member
    FightDanger const onPet = FightDangerOf(Fight(5, Plus({Enemy(Rank::Normal, false, false)}, four)));
    FightDanger const onMate = FightDangerOf(Fight(5, Plus({Enemy(Rank::Normal, false, true)}, four)));
    Check(Near(onPet.groupLiveS, 5.0f / (WAITING_SHARE / 40.0f), 0.01f),
          "pet: an enemy on a pet counts at the waiting share");
    Check(onPet.groupLiveS > onMate.groupLiveS, "pet: an enemy on a pet is less dangerous than one on a member");

    // a held or a fleeing enemy on a member waits too
    NearUnit held = Enemy(Rank::Normal, false, true);
    held.held = true;
    NearUnit runner = Enemy(Rank::Normal, false, true);
    runner.flees = true;
    Check(FightDangerOf(Fight(5, Plus({held}, four))).groupLiveS == onPet.groupLiveS,
          "group: a held enemy on a member waits");
    Check(FightDangerOf(Fight(5, Plus({runner}, four))).groupLiveS == onPet.groupLiveS,
          "group: a fleeing enemy on a member waits");
    NearUnit heldOnBot = Enemy(Rank::Normal, true, true);
    heldOnBot.held = true;
    Check(FightDangerOf(Fight(1, {heldOnBot})).danger <
              FightDangerOf(Fight(1, {Enemy(Rank::Normal, true, false)})).danger,
          "own: a held enemy on the bot waits");
    // CF.148: a rooted enemy (the core's breakable test, not held) hits, a stunned one waits
    NearUnit rooted = Enemy(Rank::Normal, true, true);
    rooted.controlled = true;
    Check(
        FightDangerOf(Fight(1, {rooted})).danger == FightDangerOf(Fight(1, {Enemy(Rank::Normal, true, false)})).danger,
        "own: an enemy the breakable test calls controlled but no hold attacks on");
    Check(FightDangerOf(Fight(5, Plus({rooted}, four))).groupLiveS ==
              FightDangerOf(Fight(5, Plus({Enemy(Rank::Normal, false, true)}, four))).groupLiveS,
          "group: a rooted enemy on a member hits as a free one");

    // the own value counts an enemy on a member as waiting, shared by the group
    Check(Near(low.danger, 0.0029f, 0.0005f), "own: an enemy on a member waits for the bot, shared by five");
}

void Monotone()
{
    std::vector<NearUnit> const four = Repeat(Member(100.0f), 4);
    float lastFight = 0.0f;
    float lastLive = NO_LOSS_SECONDS + 1.0f;
    float lastGroupLive = NO_LOSS_SECONDS + 1.0f;
    bool fightRises = true;
    bool liveFalls = true;
    bool groupLiveFalls = true;
    for (std::size_t enemies = 1; enemies <= 10; ++enemies)
    {
        std::vector<NearUnit> units = Repeat(Enemy(Rank::Normal, true, true), enemies);
        FightDanger const value = FightDangerOf(Fight(5, Plus(units, four)));
        fightRises = fightRises && value.fightS > lastFight;
        liveFalls = liveFalls && value.liveS < lastLive;
        groupLiveFalls = groupLiveFalls && value.groupLiveS < lastGroupLive;
        lastFight = value.fightS;
        lastLive = value.liveS;
        lastGroupLive = value.groupLiveS;
    }
    Check(fightRises, "monotone: more enemies, a longer fight");
    Check(liveFalls, "monotone: more enemies, a shorter own life");
    Check(groupLiveFalls, "monotone: more enemies, a shorter group life");

    float lastHealthLive = 0.0f;
    bool liveRises = true;
    for (float health = 10.0f; health <= 100.0f; health += 10.0f)
    {
        FightDanger const value = FightDangerOf(Fight(1, {Enemy(Rank::Normal, true, false)}, health));
        liveRises = liveRises && value.liveS > lastHealthLive;
        lastHealthLive = value.liveS;
    }
    Check(liveRises, "monotone: more health, a longer own life");

    float lastMembersLive = 0.0f;
    bool membersRaise = true;
    for (std::size_t members = 1; members <= 4; ++members)
    {
        FightDanger const value =
            FightDangerOf(Fight(5, Plus(Repeat(Enemy(Rank::Elite, false, true), 3), Repeat(Member(100.0f), members))));
        membersRaise = membersRaise && value.groupLiveS > lastMembersLive;
        lastMembersLive = value.groupLiveS;
    }
    Check(membersRaise, "monotone: more members listed, a longer group life");
}

// Random situations: the bounds hold, alone the group's value is the own, a living boss floors the group's
void Search(std::uint32_t seed, std::uint32_t rounds)
{
    std::mt19937 random(seed);
    std::uniform_int_distribution<int> coin(0, 1);
    std::uniform_int_distribution<int> rankOf(0, 5);
    std::uniform_int_distribution<int> countOf(0, static_cast<int>(MAX_NEAR));
    std::uniform_int_distribution<int> levelOf(1, 80);
    std::uniform_int_distribution<int> groupOf(1, 40);
    std::uniform_real_distribution<float> pct(0.0f, 100.0f);
    std::uint32_t bounds = 0;
    std::uint32_t alone = 0;
    std::uint32_t floor = 0;
    for (std::uint32_t round = 0; round < rounds; ++round)
    {
        Situation situation;
        situation.level = static_cast<std::uint8_t>(levelOf(random));
        situation.healthPct = pct(random);
        situation.maxHealth = 10000;
        situation.healthLossPerSecond = coin(random) ? pct(random) * 10.0f : 0.0f;
        situation.inFight = true;
        situation.groupSize = static_cast<std::uint8_t>(groupOf(random));
        bool members = false;
        bool boss = false;
        int const count = countOf(random);
        for (int i = 0; i < count; ++i)
        {
            NearUnit unit;
            unit.level = static_cast<std::uint8_t>(levelOf(random));
            unit.rank = static_cast<Rank>(rankOf(random));
            unit.healthPct = coin(random) ? pct(random) : 0.0f;
            unit.inFight = coin(random);
            unit.onBot = coin(random);
            unit.onGroup = coin(random);
            unit.controlled = coin(random) && coin(random);
            unit.held = coin(random) && coin(random);
            unit.flees = coin(random) && coin(random);
            unit.friendly = coin(random) && coin(random);
            members = members || (unit.friendly && unit.healthPct > 0.0f);
            boss = boss || (!unit.friendly && unit.inFight && unit.healthPct > 0.0f && unit.rank == Rank::Boss);
            situation.units[situation.unitCount++] = unit;
        }
        FightDanger const value = FightDangerOf(situation);
        bool const bounded = value.danger >= 0.0f && value.danger <= 1.0f && value.groupDanger >= 0.0f &&
                             value.groupDanger <= 1.0f && value.liveS >= 0.0f && value.liveS <= NO_LOSS_SECONDS &&
                             value.groupLiveS >= 0.0f && value.groupLiveS <= NO_LOSS_SECONDS && value.fightS >= 0.0f &&
                             std::isfinite(value.fightS);
        if (!bounded)
            ++bounds;
        if (!members && !boss && (value.groupDanger != value.danger || value.groupLiveS != value.liveS))
            ++alone;
        if (boss && value.groupDanger < BOSS_DANGER)
            ++floor;
    }
    Check(bounds == 0, "search: every value within its bounds (" + std::to_string(bounds) + " out)");
    Check(alone == 0, "search: with no member the group's value is the own (" + std::to_string(alone) + " differ)");
    Check(floor == 0, "search: a living boss floors the group's value (" + std::to_string(floor) + " below)");
}

// KC.28: a measured loss is also weighed as a burst of BURST_SECONDS, against a weak or nearly dead enemy and with no
// living enemy sampled; without a measured loss the value is the old one (the expected loss has no burst term)
NearUnit Wounded(float healthPct, std::uint8_t level = LEVEL)
{
    NearUnit unit = Enemy(Rank::Normal, true, false);
    unit.healthPct = healthPct;
    unit.level = level;
    return unit;
}

// The bot at healthPct with a measured loss of lossPct of its health a second
Situation Losing(std::vector<NearUnit> const& units, float healthPct, float lossPct)
{
    Situation situation = Fight(1, units, healthPct);
    situation.healthLossPerSecond = lossPct * static_cast<float>(situation.maxHealth) / 100.0f;
    return situation;
}

void Burst()
{
    // 31 % to 2 % in two samples a second apart (14.5 % a second): above 0.15 at either, against a weak enemy (a grey
    // one of level 1 at full health) and against an enemy at 5 %, which the fight term alone puts at 0.07 on the first
    std::vector<NearUnit> const weak = {Wounded(100.0f, 1)};
    std::vector<NearUnit> const dying = {Wounded(5.0f)};
    for (float const health : {31.0f, 16.5f})
    {
        std::string const at = health > 20.0f ? " at 31 %" : " at 16.5 %";
        Check(FightDangerOf(Losing(weak, health, 14.5f)).danger > 0.15f, "burst: 14.5 %/s against a weak enemy" + at);
        Check(FightDangerOf(Losing(dying, health, 14.5f)).danger > 0.15f,
              "burst: 14.5 %/s against an enemy at 5 %" + at);
    }
    Check(Near(FightDangerOf(Losing(dying, 31.0f, 14.5f)).liveS, 31.0f / 14.5f, 0.001f),
          "burst: the measured loss sets the life seconds against a nearly dead enemy");

    // no living enemy sampled: none at all, or only a dead one; 20 %/s at 40 % lives 2 s
    NearUnit fallen = Wounded(0.0f);
    for (std::vector<NearUnit> const& units : {std::vector<NearUnit>{}, std::vector<NearUnit>{fallen}})
    {
        FightDanger const value = FightDangerOf(Losing(units, 40.0f, 20.0f));
        std::string const which = units.empty() ? "no enemy" : "a dead enemy";
        Check(value.fightS == 0.0f, "burst: " + which + " leaves no fight seconds");
        Check(value.danger > 0.15f, "burst: " + which + ", 20 %/s at 40 % is above 0.15");
        Check(Near(value.liveS, 2.0f, 0.001f), "burst: " + which + ", 20 %/s at 40 % lives 2 s");
    }

    // a steady small loss stays quiet: 2 %/s at 80 % against an enemy at 10 %, and the fight term decides against a
    // fresh normal enemy (about 0.08)
    Check(FightDangerOf(Losing({Wounded(10.0f)}, 80.0f, 2.0f)).danger < 0.05f,
          "burst: a steady 2 %/s at 80 % against an enemy at 10 % stays below 0.05");
    float const fresh = FightDangerOf(Losing({Wounded(100.0f)}, 80.0f, 2.0f)).danger;
    Check(Near(fresh, SpendDetail::DangerOfRatio(KILL_SECONDS * 0.02f / 0.8f), 0.0001f) && Near(fresh, 0.08f, 0.01f),
          "burst: against a fresh enemy the fight term alone decides (0.08)");

    // without a measured loss the old value: one enemy at 10 % on a bot at full health, the expected loss
    FightDanger const expected = FightDangerOf(Fight(1, {Wounded(10.0f)}));
    Check(Near(expected.danger, SpendDetail::DangerOfRatio(KILL_SECONDS * 0.1f * (1.0f / KILLED_SECONDS)), 0.00001f),
          "no measured loss: the fight term alone, no burst");
    Check(Near(expected.liveS, KILLED_SECONDS, 0.01f), "no measured loss: the expected loss sets the life seconds");
    Situation still = Fight(1, {});
    Check(FightDangerOf(still).danger == 0.0f && FightDangerOf(still).liveS == NO_LOSS_SECONDS,
          "no measured loss and no enemy: no danger, no loss");
}
// PvP survival VR1: the bot's own danger in a fight with players
NearUnit Rival(bool onBot)
{
    NearUnit unit = Enemy(Rank::Player, onBot, false);
    return unit;
}

struct PlayerScene
{
    Situation situation;
    LiveRules::LossWindow window;
    LiveRules::PlayerFight fight;
    std::uint32_t startMs = 100000;

    explicit PlayerScene(std::size_t enemies)
    {
        situation = Fight(2, Repeat(Rival(true), enemies));
        for (std::size_t i = 0; i < enemies; ++i)
            situation.units[i].guid = i + 1;
        situation.playerFight = true;
    }

    void Hit(std::uint32_t atMs, float pct)
    {
        window.Add(startMs + atMs, static_cast<std::uint32_t>(pct * 100.0f), true);
        situation.healthPct -= pct;
    }

    // What the sampler does, then the danger
    FightDanger At(std::uint32_t atMs)
    {
        std::uint32_t const nowMs = startMs + atMs;
        situation.playerLoss = window.Read(nowMs);
        fight.Step(nowMs, true, situation.playerLoss.measured);
        situation.newcomerStrength = 0.0f;
        for (std::size_t i = 0; i < situation.unitCount; ++i)
            if (situation.units[i].onBot && fight.Joins(nowMs, situation.units[i].guid))
                situation.newcomerStrength += SpendDetail::Strength(situation.units[i], situation.level);
        situation.fightAgeMs = fight.AgeMs(nowMs);
        situation.hitInFight = fight.Hit();
        return FightDangerOf(situation);
    }
};

constexpr float LOW_SECONDS = 6.0f;       // DefensiveRules' tiers
constexpr float CRITICAL_SECONDS = 3.0f;

void Players()
{
    bool calm = true;
    for (std::uint32_t phase = 0; phase < 1000; phase += 10)
    {
        PlayerScene scene(1);
        scene.startMs += phase;
        scene.At(0);
        scene.Hit(500, 15.0f);
        for (std::uint32_t ms = 500; ms < 7000; ms += 100)
            calm = calm && scene.At(ms).liveS > LOW_SECONDS;
    }
    Check(calm, "players: one 15 % hit never makes the low tier due, at any phase of the clock");

    PlayerScene unhurt(2);
    unhurt.At(0);
    FightDanger const later = unhurt.At(5000);
    Check(later.danger == 0.0f && later.liveS == NO_LOSS_SECONDS, "players: unhurt for 5 s with two on the bot");
    unhurt.situation.units[unhurt.situation.unitCount] = Rival(true);
    unhurt.situation.units[unhurt.situation.unitCount++].guid = 9;
    Check(unhurt.At(5100).danger == 0.0f, "players: a third who joins an unhurt bot");
    for (std::uint32_t ms = 5200; ms < 12000; ms += 100)
    {
        unhurt.situation.units[2].onBot = ms % 1000 < 500;
        calm = calm && unhurt.At(ms).danger == 0.0f;
    }
    Check(calm, "players: a caster who swaps his target back and forth");

    PlayerScene lull(2);
    lull.At(0);
    lull.Hit(500, 85.0f);
    lull.At(600);
    FightDanger const pillar = lull.At(6600);
    Check(!lull.situation.playerLoss.measured && pillar.liveS <= CRITICAL_SECONDS + 0.01f && pillar.danger > 0.15f,
          "players: at 15 % in a lull of 6 s the critical tier is due");

    PlayerScene burst(1);
    burst.At(0);
    burst.Hit(500, 20.0f);
    Check(burst.At(500).liveS > LOW_SECONDS, "players: the first 20 % hit is no emergency");
    burst.Hit(1200, 20.0f);
    Check(burst.At(1200).liveS <= LOW_SECONDS, "players: the second within 0.7 s makes the low tier due");
    burst.Hit(1900, 20.0f);
    Check(burst.At(1900).liveS <= CRITICAL_SECONDS, "players: the third makes the critical tier due");

    burst.situation.heals.Add({0.5f, 1.0f});
    FightDanger const healed = burst.At(1900);
    Check(healed.liveS > healed.burstS && healed.burstS <= CRITICAL_SECONDS, "players: a heal about to land");

    PlayerScene drained(1);
    drained.situation.units[0].healthPct = 10.0f;
    float const alone = drained.At(0).fightS;
    drained.situation.enemyHealerSeen = true;
    Check(drained.At(0).fightS > 5.0f * alone, "players: a low enemy with a healer is not nearly dead");

    // creatures: none of the player facts is read
    Situation creature = Fight(1, Repeat(Enemy(Rank::Normal, true, false), 2), 60.0f);
    FightDanger const before = FightDangerOf(creature);
    creature.playerLoss = {5000.0f, 1.0f, true};
    creature.enemyHealerSeen = true;
    creature.newcomerStrength = 4.0f;
    FightDanger const after = FightDangerOf(creature);
    Check(before.danger == after.danger && before.liveS == after.liveS && before.fightS == after.fightS &&
              after.burstS == after.liveS,
          "creatures: the player facts change nothing");
}

// awareness-5 AX7a: the measured loss knows who has hit already, `expected` also a fighter just come
void SecondComes()
{
    NearUnit const equal = Wounded(100.0f);
    FightDanger const two = FightDangerOf(Losing({equal, equal}, 100.0f, 2.5f));
    Check(Near(two.danger, 0.265f, 0.005f), "second comes: measured at 1/40 a second, danger stays under 0.4");
    Check(Near(two.expected, 0.59f, 0.005f), "second comes: expected reads the two, 0.59");
    Check(two.groupDanger == two.danger, "second comes: alone the group's value is still the measured own");

    NearUnit const lesser = Wounded(100.0f, LEVEL - 3);
    FightDanger const weak = FightDangerOf(Losing({lesser, lesser}, 100.0f, 2.5f));
    Check(weak.expected > 0.0f && weak.expected < 0.4f, "second comes: two of three levels less stay under 0.4");

    FightDanger const unmeasured = FightDangerOf(Fight(1, {equal, equal}));
    Check(unmeasured.expected == unmeasured.danger, "second comes: without a measured loss expected is danger");
    Check(FightDangerOf(Losing({}, 100.0f, 2.5f)).expected == 0.0f, "second comes: no enemy, nothing expected");
    Check(FightDangerOf(Losing({equal}, 0.0f, 2.5f)).expected == 0.0f, "second comes: no health, nothing expected");
}
}  // namespace

int main()
{
    Players();
    Alone();
    Group();
    Monotone();
    Burst();
    SecondComes();
    Search(20261218u, 100000u);
    std::cout << "fight-danger: " << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}
