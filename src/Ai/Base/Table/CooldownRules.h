/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_COOLDOWNRULES_H
#define PLAYERBOTS_COOLDOWNRULES_H

#include <algorithm>
#include <array>
#include <cstdint>

// Combat foundation CF17b (CF.95, CF.202, DE 3.2): whether a big cooldown (a damage row whose spell cools 2 minutes or
// more, `CombatRecord::BigCooldown`) is used now or kept for a harder fight. Pure: the caller reads the inputs; the two
// costly ones (the ground, the target's guard) are asked lazily, only where the order below reaches them.
// The order: (1) the fight is too short: hold; (2) the target is guarded: hold; (3) the fight looks hard (the danger
// the bot judges, misread by its skill, at the line that caution moves): use; (4) the place is easy (no instance, no
// hard fight remembered, no deadly ground): use, else hold with the first fact that failed.
// Against a player (PvP targets VG9; VG.8) nothing waits for a harder fight: DecideForPlayer. The team's haste
// follows it too: waiting for the mates lost fights (VG.9). A caster without an enemy player of its own asks Decide.
namespace CooldownRules
{
constexpr float HARD_DANGER = 0.4f;          // DE 3.2: a fight at this danger or more is hard
constexpr float MIN_FIGHT_S = 10.0f;         // DE 3.2: a fight shorter than this, or half the effect, is not worth it
constexpr float MAX_SKILL_ERROR = 0.4f;      // DE 3.2: the misreading at skill 1, in danger units
constexpr float CAUTION_SHIFT = 0.1f;        // DE 3.2: the line moves by this much at caution -1 or +1
constexpr uint64_t HARD_MEMORY_MS = 600000;  // DE 3.2: an earlier hard fight counts for 10 minutes
constexpr float GUARD_TAKEN = 0.5f;          // [E] damage taken at this share or less: the target is guarded (CF.204)
constexpr uint32_t SKILL_TOP = 99;           // a skill at or above this reads true
constexpr uint32_t SKILL_BOTTOM = 1;         // the lowest skill that misreads

enum class Reason : uint8_t
{
    Hard,        // use: the fight looks hard
    EasyPlace,   // use: nothing says the fight could turn hard
    Short,       // hold: the fight ends before the spell pays
    Guarded,     // hold: the target takes no damage from it
    Instance,    // hold: in an instance
    RecentHard,  // hold: a hard fight not long ago
    Deadly,      // hold: deadly ground
    Reach,       // hold: the enemy player is out of sight or reach
    Player,      // use: an enemy player the bot can hurt now
    Overlooked   // use: a reason to hold the bot does not see (Overlook.h)
};

constexpr char const* ReasonName(Reason reason)
{
    switch (reason)
    {
        case Reason::Hard:
            return "hard";
        case Reason::EasyPlace:
            return "easy_place";
        case Reason::Short:
            return "short";
        case Reason::Guarded:
            return "guarded";
        case Reason::Instance:
            return "instance";
        case Reason::RecentHard:
            return "recent_hard";
        case Reason::Deadly:
            return "deadly";
        case Reason::Reach:
            return "reach";
        case Reason::Player:
            return "player";
        case Reason::Overlooked:
            return "overlooked";
    }
    return "hard";
}

struct Facts
{
    float danger = 0.0f;      // the higher of the bot's own and its group's FightDanger::danger (DE 3.1), 0..1
    float fightS = 0.0f;      // FightDanger::fightS
    uint32_t effectMs = 0;    // the spell's length, 0 when it has none (item use and racials pass 0)
    uint32_t skill = 0;       // GetPvpSkill(), read as 0 when BotSkill::Full()
    uint64_t guid = 0;        // the bot's guid, the error's seed
    uint32_t serial = 0;      // item use's fightSerial (advanced at the fight's open), the error's seed
    float caution = 0.0f;     // the trait's unit, -1..1, minus item use's daring
    bool instance = false;    // the bot is in an instance
    bool recentHard = false;  // HardMemory::Recent
};

struct Result
{
    bool use = false;
    Reason reason = Reason::Hard;
};

// A hash of guid and fight serial, in [0, 1): the same for the whole fight, new at the next one (splitmix64)
constexpr float Unit(uint64_t guid, uint32_t serial)
{
    uint64_t z = guid + 0x9E3779B97F4A7C15ull * (static_cast<uint64_t>(serial) + 1);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    z ^= z >> 31;
    return static_cast<float>(z >> 40) / 16777216.0f;
}

// The largest misreading of a skill: MAX_SKILL_ERROR at skill 1 down to 0 at 99, 0 at skill 0 (no skill, or full
// ability)
constexpr float ErrorBound(uint32_t skill)
{
    if (skill < SKILL_BOTTOM || skill >= SKILL_TOP)
        return 0.0f;
    return MAX_SKILL_ERROR * static_cast<float>(SKILL_TOP - skill) / static_cast<float>(SKILL_TOP - SKILL_BOTTOM);
}

// The misreading of this fight: both signs (a weak player wastes a burst on an easy enemy and forgets it in a hard
// fight)
constexpr float Error(uint32_t skill, uint64_t guid, uint32_t serial)
{
    return ErrorBound(skill) * (2.0f * Unit(guid, serial) - 1.0f);
}

// The danger the bot believes, held to 0..1
constexpr float Judged(Facts const& facts)
{
    return std::clamp(facts.danger + Error(facts.skill, facts.guid, facts.serial), 0.0f, 1.0f);
}

// A careful bot (+1) calls a fight hard sooner, a daring one (-1) later
constexpr float Line(float caution) { return HARD_DANGER - CAUTION_SHIFT * caution; }

// A fight shorter than this is not worth the spell: 10 s, or half the effect when that is longer
constexpr float FloorS(uint32_t effectMs) { return std::max(MIN_FIGHT_S, static_cast<float>(effectMs) / 2000.0f); }

// deadly: asked only when the order reaches the ground; guarded: asked first after the floor
template <typename Deadly, typename Guarded>
constexpr Result Decide(Facts const& facts, Deadly&& deadly, Guarded&& guarded)
{
    if (facts.fightS < FloorS(facts.effectMs))
        return {false, Reason::Short};
    if (guarded())
        return {false, Reason::Guarded};
    if (Judged(facts) >= Line(facts.caution))
        return {true, Reason::Hard};
    if (facts.instance)
        return {false, Reason::Instance};
    if (facts.recentHard)
        return {false, Reason::RecentHard};
    if (deadly())
        return {false, Reason::Deadly};
    return {true, Reason::EasyPlace};
}

// A danger of 1 stays above every line after the largest misreading, so a fight asked at it is Hard unless guarded
static_assert(1.0f - MAX_SKILL_ERROR > HARD_DANGER + CAUTION_SHIFT);

// passes: the share of this bot's damage that the enemy's shown auras let through
constexpr Result DecideForPlayer(float passes, bool reaches)
{
    if (passes <= GUARD_TAKEN)
        return {false, Reason::Guarded};
    if (!reaches)
        return {false, Reason::Reach};
    return {true, Reason::Player};
}

// AU22b (awareness §3.9): Decide as the fight's leave asks it. A fight item use has not sampled yet (fightS 0: no
// sample holds an enemy of it, so its danger is an absence too) is asked as the shortest hard fight the rule presses
// in: it presses unless the target is guarded
template <typename Deadly, typename Guarded>
constexpr Result DecideForLeave(Facts facts, Deadly&& deadly, Guarded&& guarded)
{
    if (facts.fightS <= 0.0f)
    {
        facts.fightS = FloorS(facts.effectMs);
        facts.danger = 1.0f;
    }
    return Decide(facts, deadly, guarded);
}

// The last time an earlier fight sampled its raw danger (no error, no caution) at HARD_DANGER or more. The current
// fight is left out, so the memory never tells a misjudging bot the truth about the fight it misjudges (CF.202)
struct HardMemory
{
    uint32_t serial = 0;  // the fight the current stamp belongs to
    bool hasCurrent = false;
    uint64_t currentMs = 0;  // the current fight's last hard sample
    bool hasEarlier = false;
    uint64_t earlierMs = 0;  // the last hard sample of the fights before it

    // One raw sample of fight `serial`
    constexpr void Stamp(uint32_t fight, uint64_t nowMs, float rawDanger)
    {
        if (rawDanger < HARD_DANGER)
            return;
        if (hasCurrent && fight != serial)
        {
            hasEarlier = true;
            earlierMs = currentMs;
        }
        serial = fight;
        hasCurrent = true;
        currentMs = nowMs;
    }

    // Whether a fight other than `fight` was hard within the memory
    constexpr bool Recent(uint32_t fight, uint64_t nowMs) const
    {
        bool has = hasEarlier;
        uint64_t last = earlierMs;
        if (hasCurrent && fight != serial)
        {
            has = true;
            last = currentMs;  // later than any earlier one
        }
        return has && nowMs >= last && nowMs - last < HARD_MEMORY_MS;
    }
};
// The last verdict on each big effect of one fight, by spell; an effect beyond the last place is not noted
struct BigNotes
{
    std::array<std::uint32_t, 8> spells{};
    std::array<std::uint8_t, 8> marks{};

    // Whether the mark is the spell's first or another than its last; it is kept
    bool Note(std::uint32_t spellId, std::uint8_t mark)
    {
        for (std::size_t i = 0; i < spells.size(); ++i)
        {
            if (spells[i] && spells[i] != spellId)
                continue;
            bool const isNew = spells[i] != spellId || marks[i] != mark;
            spells[i] = spellId;
            marks[i] = mark;
            return isNew;
        }
        return false;
    }

    // 0: none
    std::uint8_t MarkOf(std::uint32_t spellId) const
    {
        for (std::size_t i = 0; i < spells.size(); ++i)
            if (spells[i] == spellId)
                return marks[i];
        return 0;
    }
};

}  // namespace CooldownRules

#endif
