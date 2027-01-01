/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Combat foundation CF17c (CF.189, DE 3.3): when a Defensive or self-heal row is due (src/Ai/Base/Table/
// DefensiveRules.h). Each tier just below, at and above its line with the own danger 0.14 and 0.16; the almost-full
// band gone; each tier's seconds with the fight shorter and longer; an enemy at 5 % and no living enemy (KC.28: the
// tier clause and the time clause both hold, no enemy-left floor); the no-loss 3600 s never due by time; a second big
// one held, released at 3 s; a heal never held; the running test asked only when it decides; the big line. Exit code 1
// on a failed check.
#include <array>
#include <cstdint>
#include <iostream>
#include <string>

#include "DefensiveRules.h"
#include "RogueRows.h"

using namespace DefensiveRules;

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

struct TierCase
{
    spec::HealthTier tier;
    float linePct;  // the config's defaults: CriticalHealth 25, LowHealth 45, MediumHealth 65, AlmostFullHealth 85
    float seconds;  // the design's 3 / 6 / 10 / 15 s
    char const* name;
};

constexpr std::array<TierCase, 4> TIERS = {{{spec::HealthTier::Critical, 25.0f, 3.0f, "critical"},
                                            {spec::HealthTier::Low, 45.0f, 6.0f, "low"},
                                            {spec::HealthTier::Medium, 65.0f, 10.0f, "medium"},
                                            {spec::HealthTier::AlmostFull, 85.0f, 15.0f, "almost full"}}};

// A fight the bot wins in time: no loss measured or expected (3600 s), a long fight, a fresh enemy
Facts Calm(TierCase const& tier, float healthPct, float danger)
{
    Facts facts;
    facts.healthPct = healthPct;
    facts.linePct = tier.linePct;
    facts.tier = tier.tier;
    facts.danger = danger;
    facts.liveS = 3600.0f;
    facts.fightS = 30.0f;
    return facts;
}

// Full health, a safe danger reading: only the time clause can make it due
Facts Pressed(TierCase const& tier, float liveS, float fightS)
{
    Facts facts = Calm(tier, 100.0f, 0.0f);
    facts.liveS = liveS;
    facts.fightS = fightS;
    return facts;
}

bool Never() { return true; }

// pvp-2 VZ10: a shown burst is a reason of its own, for small tools only
void ShownBursts()
{
    for (TierCase const& tier : TIERS)
    {
        std::string const name = std::string(tier.name) + ": ";
        Facts facts = Calm(tier, 100.0f, 0.0f);
        facts.shownBurst = true;
        Check(Reached(facts) == Reason::None, name + "a shown burst is no reason for a tool that is not small");
        facts.lesser = true;
        Check(Reached(facts) == Reason::Shown, name + "a shown burst makes a small tool due at full health");
        Check(Due(facts, false, Never), name + "a small tool answers the shown burst");
        facts.shownBurst = false;
        Check(Reached(facts) == Reason::None, name + "a small tool with no shown burst waits");
    }
    Facts low = Calm(TIERS[1], 20.0f, 0.9f);
    low.lesser = true;
    low.shownBurst = true;
    Check(Reached(low) == Reason::Tier, "under the line the tier stays the reason, so the burst is not spent on it");
    Check(AnswersShown(0, 22812), "a burst nobody answered is open");
    Check(AnswersShown(22812, 22812), "the tool that took the burst stays due until it is cast");
    Check(!AnswersShown(22812, 30823), "one tool a shown burst: another one does not answer it again");
}

void TierLines()
{
    for (TierCase const& tier : TIERS)
    {
        std::string const name = std::string(tier.name) + ": ";
        Check(Reached(Calm(tier, tier.linePct - 1.0f, 0.16f)) == Reason::Tier,
              name + "just below the line with danger 0.16 is due by its tier");
        Check(Reached(Calm(tier, tier.linePct - 1.0f, 0.14f)) == Reason::None,
              name + "just below the line with danger 0.14 is not due");
        Check(Reached(Calm(tier, tier.linePct, 0.16f)) == Reason::None,
              name + "at the line is not below it (the health triggers' reading)");
        Check(Reached(Calm(tier, tier.linePct + 1.0f, 0.16f)) == Reason::None,
              name + "just above the line with danger 0.16 is not due");
        Check(Reached(Calm(tier, tier.linePct + 1.0f, 0.99f)) == Reason::None,
              name + "above the line no danger makes the tier due");
        Check(Reached(Calm(tier, 1.0f, 0.15f)) == Reason::None, name + "danger exactly 0.15 is not above it");
    }
    // the almost-full band (65 to 85 %) is gone: at or below the line for every tier
    Check(Reached(Calm(TIERS[3], 50.0f, 0.16f)) == Reason::Tier,
          "almost full: a bot at 50 % in a dangerous fight is due (the old band waited)");
    Check(Reached(Calm(TIERS[3], 5.0f, 0.16f)) == Reason::Tier, "almost full: due at 5 % too");
}

void TimeClause()
{
    for (TierCase const& tier : TIERS)
    {
        std::string const name = std::string(tier.name) + ": ";
        Check(Reached(Pressed(tier, tier.seconds, tier.seconds + 1.0f)) == Reason::Time,
              name + "living the tier's seconds in a longer fight is due by time, at full health");
        Check(Reached(Pressed(tier, tier.seconds - 0.5f, 60.0f)) == Reason::Time,
              name + "living less than the tier's seconds is due by time");
        Check(Reached(Pressed(tier, tier.seconds, tier.seconds)) == Reason::None,
              name + "a fight as long as the life is not longer: not due");
        Check(Reached(Pressed(tier, tier.seconds * 0.5f, tier.seconds * 0.4f)) == Reason::None,
              name + "a fight shorter than the life is not due (the bot wins in time)");
        Check(Reached(Pressed(tier, tier.seconds + 0.5f, 60.0f)) == Reason::None,
              name + "living longer than the tier's seconds is not due by time");
    }
    Check(Reached(Pressed(TIERS[0], 5.0f, 60.0f)) == Reason::None &&
              Reached(Pressed(TIERS[1], 5.0f, 60.0f)) == Reason::Time,
          "5 s left: the low row is due, the critical row waits for its 3 s");

    // the no-loss value: nothing takes health, never due by time whatever the fight
    for (TierCase const& tier : TIERS)
        Check(Reached(Pressed(tier, 3600.0f, 100000.0f)) == Reason::None,
              std::string(tier.name) + ": the no-loss 3600 s is never due by time");
}

// KC.28: no enemy-left floor. Under its line with danger above 0.15 (FightDanger's burst term) the bot reaches its tier
// against an enemy at 5 % (a fight of 0.6 s: KILL_SECONDS at 5 %) and with no living enemy (no fight seconds)
void NearlyDead()
{
    for (TierCase const& tier : TIERS)
    {
        std::string const name = std::string(tier.name) + ": ";
        Facts dying = Calm(tier, 1.0f, 0.9f);
        dying.liveS = 2.0f;  // the fight ends first: the time clause does not hold
        dying.fightS = 0.6f;
        Check(Reached(dying) == Reason::Tier,
              name + "an enemy at 5 %: under the line with danger 0.9 reaches the tier");
        dying.fightS = 0.0f;
        Check(Reached(dying) == Reason::Tier,
              name + "no living enemy: under the line with danger 0.9 reaches the tier");

        Facts burst = Pressed(tier, tier.seconds, tier.seconds + 1.0f);
        Check(Reached(burst) == Reason::Time, name + "a nearly dead enemy: the time clause still holds");
    }
}

void SecondBig()
{
    int asked = 0;
    auto const runs = [&asked]()
    {
        ++asked;
        return true;
    };
    auto const free = [&asked]()
    {
        ++asked;
        return false;
    };

    Facts tier = Calm(TIERS[1], 30.0f, 0.5f);  // due by its tier, the life long
    Check(!Due(tier, true, runs), "a big row is held while another big one runs");
    Check(Due(tier, true, free), "a big row is due when no other big one runs");
    Check(Due(tier, false, runs), "a row that is not big (a heal) is never held");

    Facts last = Pressed(TIERS[0], 3.0f, 60.0f);  // due by time, 3 s left
    Check(Due(last, true, runs), "at 3 s left a second big one is released");
    last.liveS = 2.0f;
    Check(Due(last, true, runs), "below 3 s too");
    Facts close = Pressed(TIERS[1], 3.1f, 60.0f);
    Check(!Due(close, true, runs), "at 3.1 s left the second big one is still held");

    // the running test is asked only when it decides: a due big row with more than 3 s left
    asked = 0;
    Due(Calm(TIERS[1], 90.0f, 0.5f), true, runs);
    Check(asked == 0, "not reached: the running test is not asked");
    Due(tier, false, runs);
    Check(asked == 0, "not big: the running test is not asked");
    Due(last, true, runs);
    Check(asked == 0, "3 s or less left: the running test is not asked");
    Due(tier, true, runs);
    Check(asked == 1, "a due big row with time left asks the running test once");

    Check(!Due(Calm(TIERS[1], 90.0f, 0.5f), false, Never), "not reached: never due, big or not");
}

void BigLine()
{
    Check(IsBig(120000, true), "a 2 min cooldown with an aura on the bot is big");
    Check(IsBig(600000, true), "a 10 min cooldown with an aura is big");
    Check(!IsBig(119999, true), "below 2 min is not big");
    Check(!IsBig(300000, false), "no aura on the bot (a heal) is not big");
}
// KE5b: the rogue's Evasion rows at the config's default lines, by its health and its attackers
bool EvasionDue(float healthPct, uint32_t attackers)
{
    for (spec::Row const& row : rogue::SurviveRows.rows)
    {
        if (row.action != "evasion")
            continue;
        TierCase const* tier = nullptr;
        for (TierCase const& each : TIERS)
            if (each.tier == row.health)
                tier = &each;
        bool holds = tier != nullptr;
        for (uint8_t t = 0; t < row.whenCount; ++t)
            holds = holds && spec::AttackerTermHolds(row.when[t], attackers);
        if (holds && Reached(Calm(*tier, healthPct, 0.5f)) != Reason::None)
            return true;
    }
    return false;
}

void Evasion()
{
    Check(EvasionDue(60.0f, 2), "evasion: two attackers below medium health");
    Check(!EvasionDue(60.0f, 1), "evasion: one attacker below medium health is no reason");
    Check(!EvasionDue(70.0f, 3), "evasion: above medium health it waits, whatever attacks");
    Check(EvasionDue(40.0f, 1), "evasion: low health, one attacker");
}
}  // namespace

int main()
{
    ShownBursts();
    TierLines();
    TimeClause();
    NearlyDead();
    SecondBig();
    BigLine();
    Evasion();
    std::cout << "defensive-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
