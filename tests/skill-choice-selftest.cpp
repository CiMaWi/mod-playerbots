/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the one permission rule (src/Bot/Skill/SkillChoice.h), and that the tactic gate answers as it did
// before it shared that rule: the old formulas stand below, copied from TacticGate.h at f3248473.
#include <cstdio>
#include <string>

#include "SkillChoice.h"

namespace
{
unsigned checks = 0;
unsigned failed = 0;

void Check(bool ok, std::string const& what)
{
    ++checks;
    if (ok)
        return;

    ++failed;
    std::printf("FAIL %s\n", what.c_str());
}

uint8 OldKnownFrom(uint8 knownFromSkill, uint32 spread, uint64 guid, TacticId id)
{
    if (knownFromSkill == 0)
        return 0;

    uint64 const hash = SplitMix64(((guid << 8) | static_cast<uint64>(id)) ^ TacticGateSalt::Knowledge);
    return static_cast<uint8>(std::clamp<int32>(knownFromSkill + SkillGateJitter(hash, spread), 1, 100));
}

bool OldUsedInWindow(uint64 guid, TacticId id, uint32 chancePercent, uint32 windowMs, uint32 nowMs)
{
    if (chancePercent >= SKILL_GATE_FULL)
        return true;

    if (chancePercent == 0)
        return false;

    uint64 const window = TacticUseWindow(guid, windowMs, nowMs);
    uint64 const hash = SplitMix64((guid << 32) ^ (static_cast<uint64>(id) << 56) ^ window ^ TacticGateSalt::Use);
    return hash % 100 < chancePercent;
}

void RunGateEquality()
{
    unsigned knownWrong = 0;
    unsigned usedWrong = 0;
    unsigned passWrong = 0;
    for (uint32 n = 0; n < 200000; ++n)
    {
        uint64 const seed = SplitMix64(n);
        uint64 const guid = n % 2 ? seed % 1000000 + 1 : seed >> 32;
        TacticId const id = static_cast<TacticId>(n % TACTIC_COUNT);
        uint8 const from = static_cast<uint8>((seed >> 8) % 101);
        uint32 const spread = (seed >> 16) % 31;
        uint32 const chance = (seed >> 24) % 102;
        uint32 const windowMs = (seed >> 32) % 20000;
        uint32 const nowMs = static_cast<uint32>(SplitMix64(seed));
        knownWrong += TacticKnownFrom(from, spread, guid, id) != OldKnownFrom(from, spread, guid, id);
        bool const old = OldUsedInWindow(guid, id, chance, windowMs, nowMs);
        usedWrong += TacticUsedInWindow(guid, id, chance, windowMs, nowMs) != old;

        TacticGateState state;
        bool const known = (seed >> 3) & 1;
        bool const full = ((seed >> 4) & 7) == 0;
        state.KnownMask = known ? TacticBit(id) : TACTIC_ALL_MASK & ~TacticBit(id);
        state.UseChance[static_cast<uint32>(id)] = static_cast<uint8>(chance);
        passWrong += TacticGatePasses(state, id, full, guid, windowMs, nowMs) != (full || (known && old));
    }

    Check(knownWrong == 0, "gate: knowledge threshold differs: " + std::to_string(knownWrong));
    Check(usedWrong == 0, "gate: window answer differs: " + std::to_string(usedWrong));
    Check(passWrong == 0, "gate: TacticGatePasses differs: " + std::to_string(passWrong));
}

constexpr Choice SHARE = {"selftest share", TACTIC_SCOPE_ALL, 0, 30, 30};
constexpr Choice LERPED = {"selftest lerped", TACTIC_SCOPE_ALL, 0, 20, 90};
constexpr Choice KNOWN = {"selftest known", TACTIC_SCOPE_ALL, 40, 100, 100};
constexpr Choice NOBODY = {"selftest nobody", TACTIC_SCOPE_ARENA, 100, 0, 0};
static_assert(ChoiceKey(SHARE.name) != ChoiceKey(LERPED.name));

ChoiceBot MakeBot(uint8 skill, uint64 guid)
{
    ChoiceBot bot;
    bot.skill = skill;
    bot.knowledge = skill;
    bot.discipline = skill;
    bot.drawGuid = guid;
    bot.botGuid = guid;
    bot.knowledgeSpread = 15;
    return bot;
}

bool Ask(Choice const& choice, ChoiceBot const& bot, uint64 occasion, bool full = false,
         TacticContext context = TacticContext::Arena)
{
    return ChoiceAnswer(choice, bot, context, full, occasion);
}

double Share(Choice const& choice, ChoiceBot const& bot)
{
    constexpr uint32 Occasions = 200000;
    uint32 taken = 0;
    for (uint32 occasion = 0; occasion < Occasions; ++occasion)
        taken += Ask(choice, bot, occasion);

    return 100.0 * taken / Occasions;
}

void RunChoiceChecks()
{
    // The same occasion, the same answer
    unsigned changed = 0;
    unsigned yes = 0;
    ChoiceBot const bot = MakeBot(50, 4711);
    for (uint64 occasion = 0; occasion < 100; ++occasion)
    {
        bool const first = Ask(SHARE, bot, occasion);
        yes += first;
        for (int again = 0; again < 1000; ++again)
            changed += Ask(SHARE, bot, occasion) != first;
    }

    Check(changed == 0 && yes > 0 && yes < 100, "one occasion, one answer");

    // Shares over many occasions, for several bots
    for (uint64 guid : {1ULL, 4711ULL, 123456ULL})
    {
        double const flat = Share(SHARE, MakeBot(50, guid));
        Check(std::fabs(flat - 30.0) < 1.0, "share 30: " + std::to_string(flat));
        for (uint8 skill : {uint8(1), uint8(50), uint8(99)})
        {
            double const expected = SkillUseChance(20, 90, skill, 1.0f);
            double const got = Share(LERPED, MakeBot(skill, guid));
            Check(std::fabs(got - expected) < 1.0,
                  "share at skill " + std::to_string(skill) + ": " + std::to_string(got));
        }
    }

    // Two bots with each other's guid in the occasion answer apart: at share 30 they agree on about 58 % of the pairs
    uint32 agree = 0;
    constexpr uint32 Pairs = 20000;
    for (uint64 pair = 1; pair <= Pairs; ++pair)
    {
        uint64 const other = pair + Pairs;
        agree += Ask(SHARE, MakeBot(50, pair), other << 32) == Ask(SHARE, MakeBot(50, other), pair << 32);
    }

    double const agreePercent = 100.0 * agree / Pairs;
    Check(std::fabs(agreePercent - 58.0) < 3.0, "bots that name each other agree: " + std::to_string(agreePercent));

    // Skill 0 always (also below a threshold), in scope
    ChoiceBot zero = MakeBot(0, 4711);
    unsigned refused = 0;
    for (uint64 occasion = 0; occasion < 1000; ++occasion)
        refused += !Ask(NOBODY, zero, occasion);

    Check(refused == 0, "skill 0 always");

    // Below the bot's own threshold never, from it on always (share 100)
    unsigned below = 0;
    unsigned above = 0;
    for (uint64 guid = 1; guid <= 1000; ++guid)
    {
        uint8 const from = SkillKnownFrom(KNOWN.knownFrom, 15, guid, ChoiceKey(KNOWN.name));
        for (uint8 skill = 1; skill <= 99; ++skill)
        {
            bool const answer = Ask(KNOWN, MakeBot(skill, guid), skill);
            below += skill < from && answer;
            above += skill >= from && !answer;
        }
    }

    Check(below == 0 && above == 0, "knowledge threshold");

    // Outside the scope never, at skill 0 and with full ability too
    unsigned outside = 0;
    for (TacticContext context : {TacticContext::Battleground, TacticContext::OpenWorldPvp, TacticContext::Pve})
        for (uint64 occasion = 0; occasion < 100; ++occasion)
        {
            outside += Ask(NOBODY, zero, occasion, false, context);
            outside += Ask(NOBODY, MakeBot(99, 1), occasion, true, context);
        }

    Check(outside == 0, "outside the scope never");
    Check(Ask(NOBODY, MakeBot(99, 1), 1, true), "full ability takes it");
}
}  // namespace

int main()
{
    RunGateEquality();
    RunChoiceChecks();
    std::printf("skill-choice selftest: %u passed, %u failed\n", checks - failed, failed);
    return failed ? 1 : 0;
}
