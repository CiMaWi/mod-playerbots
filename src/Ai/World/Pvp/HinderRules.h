/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_HINDERRULES_H
#define _PLAYERBOT_HINDERRULES_H

#include <array>
#include <cstddef>
#include <cstdint>

// Hinder, then flee (open-world fights VW16): which instant tool a bot presses at an enemy player. The flight asks
// before its next step (FleeAttackersAction), and so does a bot that holds off an attacker at hand (HoldOffAction,
// VW13). The bot's own spells say what is ready. Player-free for the selftest (tests/hinder-rules-selftest.cpp)
namespace HinderRules
{
// How the pursuer hurts the bot
enum class Pursuer : std::uint8_t
{
    Contact,  // stands on the bot or runs up to it
    Shooter,  // shoots: slowed or rooted he goes on
    Caster    // casts: as the shooter, a silence stops him too
};

enum class Hold : std::uint8_t
{
    Stun,
    Daze,  // incapacitated, disoriented: ends at damage
    Fear,
    Root,
    Snare,
    Silence
};

struct Tool
{
    std::uint8_t playerClass;  // the engine's class id
    char const* spell;
    Hold hold;
    float yards;            // its reach
    float fromYards;        // nearer than this it cannot be used
    bool around;            // around the bot: it needs no target and no facing
    bool byPet = false;     // the pet delivers it to whom it attacks: only while that is the enemy
    bool knocks = false;    // throws him back as well
    bool onStrike = false;  // takes only who strikes the bot
};

// Instant tools only (Hinder::PressAt leaves out who lacks the talent for it). Their reach is that of the
// spell, talents left out
constexpr std::array TOOLS{
    Tool{1, "concussion blow", Hold::Stun, 5.0f, 0.0f, false},
    Tool{1, "intimidating shout", Hold::Fear, 8.0f, 0.0f, false},
    Tool{1, "piercing howl", Hold::Snare, 10.0f, 0.0f, true},
    Tool{1, "hamstring", Hold::Snare, 5.0f, 0.0f, false},
    Tool{2, "hammer of justice", Hold::Stun, 10.0f, 0.0f, false},
    Tool{2, "repentance", Hold::Daze, 20.0f, 0.0f, false},
    Tool{3, "scatter shot", Hold::Daze, 15.0f, 0.0f, false},
    Tool{3, "concussive shot", Hold::Snare, 35.0f, 5.0f, false},
    Tool{3, "wing clip", Hold::Snare, 5.0f, 0.0f, false},
    Tool{3, "freezing trap", Hold::Daze, 5.0f, 0.0f, true},
    Tool{3, "intimidation", Hold::Stun, 30.0f, 0.0f, false, true},
    Tool{3, "frost trap", Hold::Snare, 5.0f, 0.0f, true},
    Tool{4, "blind", Hold::Daze, 10.0f, 0.0f, false},
    Tool{4, "gouge", Hold::Daze, 5.0f, 0.0f, false},
    Tool{5, "psychic scream", Hold::Fear, 8.0f, 0.0f, true},
    Tool{5, "silence", Hold::Silence, 30.0f, 0.0f, false},
    Tool{6, "chains of ice", Hold::Snare, 20.0f, 0.0f, false},
    Tool{6, "strangulate", Hold::Silence, 30.0f, 0.0f, false},
    Tool{7, "earthbind totem", Hold::Snare, 10.0f, 0.0f, true},
    Tool{7, "frost shock", Hold::Snare, 25.0f, 0.0f, false},
    Tool{8, "frost nova", Hold::Root, 10.0f, 0.0f, true},
    Tool{8, "cone of cold", Hold::Snare, 8.0f, 0.0f, false},
    Tool{8, "slow", Hold::Snare, 30.0f, 0.0f, false},
    Tool{8, "dragon's breath", Hold::Daze, 8.0f, 0.0f, false},
    Tool{8, "blast wave", Hold::Snare, 8.0f, 0.0f, true, false, true},
    Tool{9, "death coil", Hold::Fear, 30.0f, 0.0f, false},
    Tool{9, "shadowfury", Hold::Stun, 30.0f, 0.0f, false},
    Tool{9, "curse of exhaustion", Hold::Snare, 30.0f, 0.0f, false},
    Tool{9, "howl of terror", Hold::Fear, 8.0f, 0.0f, true},
    Tool{11, "bash", Hold::Stun, 5.0f, 0.0f, false},
    Tool{11, "typhoon", Hold::Snare, 20.0f, 0.0f, false, false, true},
    Tool{11, "nature's grasp", Hold::Root, 5.0f, 0.0f, true, false, false, true},
};
static_assert(TOOLS.size() <= 32);  // the bits of `tried`

// What brings a bot that fights at hand to a player who fights from a distance, or keeps him there (VW14): the jumps
// and pulls first, each only from out of reach, then the slows. Warriors have none: a hamstring every few seconds costs
// them more than it brings (2026-12-23), and their rotation charges and intercepts
struct Closer
{
    std::uint8_t playerClass;
    char const* spell;
    float fromYards;
    float yards;
    bool slows;
};
constexpr std::array CLOSERS{
    Closer{4, "shadowstep", 8.0f, 25.0f, false},           // jumps
    Closer{6, "death grip", 8.0f, 30.0f, false},           // pulls
    Closer{11, "feral charge - cat", 8.0f, 25.0f, false},  // jumps
    Closer{6, "chains of ice", 0.0f, 20.0f, true},         // slows
    Closer{7, "frost shock", 0.0f, 25.0f, true},           // slows
};

// `slowed`: something slows him already, or he is under a control that damage breaks; `rested`: the last slow is
// AGAIN_MS old
constexpr bool Fits(Closer const& closer, std::uint8_t playerClass, float yards, bool slowed, bool rested)
{
    return closer.playerClass == playerClass && yards >= closer.fromYards && yards <= closer.yards &&
           (!closer.slows || (!slowed && rested));
}

constexpr int NONE = -1;
constexpr int NO_HELP = 0;

// How much a hold helps a bot that runs, 0: not at all. What keeps the pursuer in his place or sends him away goes
// before what only slows him
constexpr int Help(Hold hold, Pursuer pursuer)
{
    bool const contact = pursuer == Pursuer::Contact;
    switch (hold)
    {
        case Hold::Root:
            return contact ? 5 : NO_HELP;
        case Hold::Fear:
            return 4;
        case Hold::Daze:
            return 3;
        case Hold::Stun:
            return 2;
        case Hold::Snare:
            return contact ? 1 : NO_HELP;
        case Hold::Silence:
            return pursuer == Pursuer::Caster ? 1 : NO_HELP;
    }
    return NO_HELP;
}

// What the bot sees of a pursuer. `yards`: from hull to hull, as spells measure
struct Foe
{
    Pursuer pursuer;
    float yards;
    bool slowed;              // a further snare gains nothing
    bool ailing;              // damage over time runs on him: it would end a daze at once
    bool proofSnare = false;  // nothing slows him now
    bool proofRoot = false;
    bool onMate = false;  // he is on a mate of the bot, not on the bot
};

// The way a player of that class hurts, as anyone can see it: a druid by its form, a shaman or a paladin by whether it
// is casting
constexpr Pursuer PursuerOf(std::uint8_t playerClass, bool fightsInForm, bool casts)
{
    switch (playerClass)
    {
        case 3:
            return Pursuer::Shooter;
        case 5:
        case 8:
        case 9:
            return Pursuer::Caster;
        case 11:
            return fightsInForm ? Pursuer::Contact : Pursuer::Caster;
        case 2:
        case 7:
            return casts ? Pursuer::Caster : Pursuer::Contact;
        default:
            return Pursuer::Contact;
    }
}

// Slows or roots where he stands
constexpr bool Slows(Tool const& tool) { return (tool.hold == Hold::Snare || tool.hold == Hold::Root) && !tool.knocks; }

// The best tool of the class against that pursuer that is not in `tried` (the bits of the ones that were not ready), or
// NONE. `slowsOnly`: of the tools only those that slow or root where he stands
constexpr int Best(std::uint8_t playerClass, Foe const& foe, std::uint32_t tried, bool slowsOnly = false)
{
    int best = NONE;
    for (std::size_t i = 0; i < TOOLS.size(); ++i)
    {
        Tool const& tool = TOOLS[i];
        if (tool.playerClass != playerClass || (tried & (1u << i)) || foe.yards > tool.yards ||
            foe.yards < tool.fromYards || (foe.slowed && tool.hold == Hold::Snare) ||
            (foe.ailing && tool.hold == Hold::Daze) || (slowsOnly && !Slows(tool)) ||
            (foe.proofSnare && tool.hold == Hold::Snare) || (foe.proofRoot && tool.hold == Hold::Root) ||
            (foe.onMate && tool.onStrike))
            continue;
        int const help = Help(tool.hold, foe.pursuer);
        if (help != NO_HELP && (best == NONE || help > Help(TOOLS[best].hold, foe.pursuer)))
            best = static_cast<int>(i);
    }
    return best;
}

// When a flight asks for a tool. At its start, within this time: a tool under the global cooldown or a turn towards the
// pursuer still counts, the bot runs meanwhile
constexpr std::uint32_t PRESS_MS = 1500;
// Later, each time a pursuer is on the bot again: this close, this long after the last tool, so many in one flight. A
// tool wins a few seconds, and who has a way to close in is back after it
constexpr float ON_BOT_YARDS = 10.0f;
constexpr std::uint32_t AGAIN_MS = 4000;
constexpr std::uint32_t PRESSES = 3;
// A bot that fights from a distance holds off who fights at hand and is this near, every AGAIN_MS: 7 s lost fights, 2 s
// won none (2026-12-23)
constexpr float AT_HAND_YARDS = 8.0f;

constexpr bool Asks(std::uint32_t sinceStartMs, std::uint32_t presses, std::uint32_t sincePressMs, float yards)
{
    if (!presses && sinceStartMs < PRESS_MS)
        return true;
    return presses < PRESSES && yards <= ON_BOT_YARDS && (!presses || sincePressMs >= AGAIN_MS);
}

// pvp-2 VZ5: in arenas beside a healer who attacks a healer or a ranged damage dealer stays slowed while its victim has
// a slow ready. It costs no cast that heals or kills
constexpr std::uint32_t SLOW_ENDS_MS = 1500;   // a slow or root with less left counts as gone
constexpr std::uint32_t SLOW_GUARD_MS = 1500;  // between two presses: a resisted one is not pressed again at once
constexpr float URGENT_PCT = 35.0f;            // a patient under it waits for nothing (as the walk on free feet)
constexpr float NEAR_DEAD_PCT = 25.0f;         // a target under it is to be finished

struct SlowFacts
{
    std::uint32_t heldMs = 0;  // how much longer a slow of another or a root holds him; 0: free
    std::uint32_t sincePressMs = ~0u;
    float patientPct = 100.0f;  // the lowest of a healer's team; 100 for any other bot
    float targetPct = 100.0f;   // the enemy player the bot has as its target; 100 without one
};

constexpr bool SlowDue(SlowFacts const& f)
{
    return f.heldMs < SLOW_ENDS_MS && f.sincePressMs >= SLOW_GUARD_MS && f.patientPct >= URGENT_PCT &&
           f.targetPct >= NEAR_DEAD_PCT;
}

// pvp-2 VZ6: whose attacker at hand the slow is for. A bot that fights from a distance takes its own first, healer or
// not; a damage dealer, melee or ranged, then the one on its healer, then the one on a ranged mate
struct Victim
{
    bool self = false;
    bool heals = false;
    bool ranged = false;
};

// The place of that victim in the order, the lowest first; NONE: not the bot's to answer
constexpr int SlowRank(bool botHeals, bool botRanged, Victim const& victim)
{
    if (victim.self)
        return botRanged ? 0 : NONE;
    if (botHeals)
        return NONE;
    if (victim.heals)
        return 1;
    return victim.ranged ? 2 : NONE;
}

// The world log's word of a hold (literals: the log keeps the pointer)
constexpr char const* Word(Hold hold)
{
    switch (hold)
    {
        case Hold::Stun:
            return "stun";
        case Hold::Daze:
            return "daze";
        case Hold::Fear:
            return "fear";
        case Hold::Root:
            return "root";
        case Hold::Snare:
            return "snare";
        case Hold::Silence:
            return "silence";
    }
    return "none";
}
}  // namespace HinderRules

#endif
