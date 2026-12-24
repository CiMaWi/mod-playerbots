/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ENEMYFORESIGHTRULES_H
#define _PLAYERBOT_ENEMYFORESIGHTRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "EnemyPictureRules.h"

// Class matchups VM19: how much of the enemy picture a player of a given skill keeps, and what it expects of an enemy
// before it has seen it. A person watches the few cooldowns that decide a fight and knows their time left roughly; a
// weak one hardly any. All numbers that follow skill stand here. Player-free (tests/enemy-foresight-selftest.cpp)
namespace EnemyPictureRules
{
constexpr std::uint32_t MEDALLION = 42292;
constexpr std::uint32_t EVERY_MAN = 59752;  // for Himself: a human's medallion

// How much a tool decides a fight, and so whose clock is watched first. 0: it has no clock to watch
constexpr std::uint8_t WeightOf(ToolRow const& row)
{
    if (!row.longestS)
        return 0;
    bool const longClock = row.longestS >= 120;
    if (row.kinds & Immunity)
        return 100;
    if ((row.kinds & BigHeal) && row.longestS >= 600)
        return 95;  // Lay on Hands
    if ((row.kinds & BreakControl) && !(row.kinds & (Burst | Defence)) && longClock)
        return 90;  // the medallion, Every Man for Himself, Will of the Forsaken
    if ((row.kinds & (Defence | BigHeal)) && longClock)
        return 80;
    if ((row.kinds & Burst) && longClock)
        return 70;
    if (row.kinds & Reset)
        return 65;
    if ((row.kinds & (Stun | Fear | Disorient | Horror | Charm | Silence)) && row.longestS >= 45)
        return 55;
    if ((row.kinds & (Defence | Burst | StopSpell | BigHeal)) ||
        ((row.kinds & (Stun | Fear | Disorient | Horror | Silence)) && row.longestS >= 20))
        return 50;
    if ((row.kinds & Escape) && row.longestS >= 45)
        return 45;
    if (row.kinds & Interrupt)
        return 40;
    return row.longestS >= 20 ? 20 : 10;
}

// Who watches, for what decides its own fight
struct Watcher
{
    bool casts = false;        // it lives by casts that an interrupt stops
    std::uint64_t target = 0;  // the enemy it fights
};

inline bool Matters(Record const& record, Watcher const& watcher)
{
    return (watcher.target && record.enemy.guid == watcher.target) ||
           (record.healedFriend && StyleOf(record.enemy, Look{}, &record) == Style::Healer);
}

// The way out of the target and of its healer comes before all: it decides whether a control or a kill holds
inline std::uint8_t WeightFor(ToolRow const& row, Record const& record, Watcher const& watcher)
{
    std::uint8_t const weight = WeightOf(row);
    if ((row.spell == MEDALLION || row.spell == EVERY_MAN) && Matters(record, watcher))
        return 110;
    if (watcher.casts && (row.kinds & (Interrupt | Silence)) && row.longestS)
        return std::max<std::uint8_t>(weight, 85);
    return weight;
}

constexpr std::uint8_t WEIGHT_LOGGED = 65;  // from the resets on: what decides fights

// What a bot of an ability (0 to 99; 0: full ability) keeps in mind. The numbers are of people's memory for times and
// for things that change (the hub's research/pvp-refinement/cooldowns-and-prediction.md, section 4); which skill has
// which is our guess
struct Mind
{
    std::size_t clocks = 1000;     // of all its enemies together
    std::uint32_t halfLifeS = 0;   // after so long half of the uses are forgotten; 0: none
    std::uint8_t errorPct = 0;     // the error of one use, one standard deviation of its clock
    std::uint8_t lastingPct = 0;   // the bot's own, the same for all it sees: some always wait too long
    std::uint8_t lateS = 0;        // it notes a use so much late
    std::uint8_t lateLoadedS = 0;  // with other things on its mind
    bool vague = false;            // of a use whose clock had no room it still knows that there was one
};

// At the abilities 1, 25, 50, 75 and 99, a straight line between them
constexpr std::uint32_t ByAbility(std::uint8_t ability, std::array<std::uint16_t, 5> const& at)
{
    constexpr std::array<std::uint32_t, 5> ABILITIES = {1, 25, 50, 75, 99};
    std::uint32_t const of = std::clamp<std::uint32_t>(ability, 1, 99);
    std::size_t i = 1;
    while (of > ABILITIES[i])
        ++i;
    std::uint32_t const span = ABILITIES[i] - ABILITIES[i - 1];
    std::uint32_t const past = of - ABILITIES[i - 1];
    return (at[i - 1] * (span - past) + at[i] * past + span / 2) / span;
}

constexpr std::uint8_t VAGUE_FROM = 75;

constexpr Mind MindOf(std::uint8_t ability)
{
    if (!ability)
        return {};
    Mind mind;
    mind.clocks = ByAbility(ability, {1, 2, 3, 4, 6});
    mind.halfLifeS = ByAbility(ability, {300, 450, 720, 1200, 2700});
    mind.errorPct = static_cast<std::uint8_t>(ByAbility(ability, {20, 19, 18, 15, 12}));
    mind.lastingPct = static_cast<std::uint8_t>(ByAbility(ability, {25, 18, 10, 0, 0}));
    mind.lateS = static_cast<std::uint8_t>(ByAbility(ability, {3, 3, 2, 0, 0}));
    mind.lateLoadedS = static_cast<std::uint8_t>(ByAbility(ability, {10, 9, 7, 4, 2}));
    mind.vague = ability >= VAGUE_FROM;
    return mind;
}

// From an even draw a bell of hundredths of a standard deviation, cut at two and a half
constexpr std::int32_t Bell(std::uint32_t draw)
{
    std::int32_t const sum = (draw & 255) + (draw >> 8 & 255) + (draw >> 16 & 255) + (draw >> 24);  // 510 +-148
    return std::clamp((sum - 510) * 100 / 148, -250, 250);
}

// Even draws of 32 bits each
struct Draws
{
    std::uint32_t use = 0;
    std::uint32_t bot = 0;  // the same for every use the bot sees
    std::uint32_t keep = 0;
};

constexpr std::int32_t EARLY_MOST_PCT = 80;
constexpr std::int32_t LATE_MOST_PCT = 100;
constexpr std::uint32_t LATE_SHARE_MOST = 4;  // [E] a short clock is noted late by a quarter of it at most

// How wrong the bot has the clock of one use: below 0 it expects the tool back too late
constexpr std::int8_t OffPct(Mind const& mind, ToolRow const& row, Draws const& draws, bool loaded)
{
    if (!row.longestS)
        return 0;
    std::uint32_t const lateS =
        std::min<std::uint32_t>(loaded ? mind.lateLoadedS : mind.lateS, row.longestS / LATE_SHARE_MOST);
    std::int32_t const off = (mind.errorPct * Bell(draws.use) + mind.lastingPct * Bell(draws.bot)) / 100 -
                             static_cast<std::int32_t>((lateS * 100 + row.longestS / 2) / row.longestS);
    return static_cast<std::int8_t>(std::clamp(off, -LATE_MOST_PCT, EARLY_MOST_PCT));
}

// For how long it keeps the use in mind, in KEEP_UNIT_MS: each moment it may slip, whatever its age
inline std::uint8_t KeepOf(Mind const& mind, std::uint32_t draw)
{
    constexpr std::uint32_t MOST = KEEP_USE_MS / KEEP_UNIT_MS;
    if (!mind.halfLifeS)
        return 0;
    double const halves = 32.0 - std::log2(draw + 1.0);
    double const units = halves * mind.halfLifeS * MS / KEEP_UNIT_MS;
    return static_cast<std::uint8_t>(std::clamp(units, 1.0, static_cast<double>(MOST)));
}

inline Kept KeptOf(Mind const& mind, ToolRow const& row, Draws const& draws, bool loaded)
{
    return {OffPct(mind, row, draws, loaded), KeepOf(mind, draws.keep)};
}

constexpr std::uint32_t KeepMs(Use const& use) { return use.keep ? use.keep * KEEP_UNIT_MS : KEEP_USE_MS; }

// Whether the clock of this use still runs in the bot's mind
constexpr bool Watched(Use const& use, std::uint32_t nowMs)
{
    return use.tool != NO_TOOL && (use.state == UseState::Running || use.state == UseState::MayBeReset) &&
           Since(use.atMs, nowMs) < ClockMs(TOOLS[use.tool].longestS, use);
}

// Forgets what is too long ago, and of more clocks than the bot can watch the ones that decide least; of equals first
// those of an enemy that matters less, then the one soonest back. That it saw the use at all it keeps, for what it
// learns of the enemy's habits
inline void Forget(Memory& memory, Mind const& mind, std::uint32_t nowMs, Watcher const& watcher = {})
{
    std::size_t watched = 0;
    for (Record& record : memory.records)
        for (Use& use : record.uses)
        {
            if (use.state != UseState::Reset && Since(use.atMs, nowMs) >= KeepMs(use))
                use.state = UseState::Forgotten;
            watched += Watched(use, nowMs);
        }
    for (; watched > mind.clocks; --watched)
    {
        Use* least = nullptr;
        std::uint32_t leastWorth = 0;
        std::uint32_t leastLeftMs = 0;
        for (Record& record : memory.records)
            for (Use& use : record.uses)
            {
                if (!Watched(use, nowMs))
                    continue;
                std::uint32_t const leftMs = ClockMs(TOOLS[use.tool].longestS, use) - Since(use.atMs, nowMs);
                std::uint32_t const worth =
                    2u * WeightFor(TOOLS[use.tool], record, watcher) + (Matters(record, watcher) ? 1 : 0);
                if (!least || worth < leastWorth || (worth == leastWorth && leftMs < leastLeftMs))
                {
                    least = &use;
                    leastWorth = worth;
                    leastLeftMs = leftMs;
                }
            }
        least->state = mind.vague ? UseState::Vague : UseState::Forgotten;
    }
}

// A spell that only one of the class's talent trees gives, and that a fight shows soon
struct Sign
{
    std::uint32_t spell = 0;  // the first rank
    std::uint8_t tree = 0;    // 1 to 3, in the order of the talent window
};

constexpr std::array SIGNS = {
    Sign{12294, 1}, Sign{46924, 1},                  // warrior: Mortal Strike, Bladestorm
    Sign{23881, 2},                                  // Bloodthirst
    Sign{20243, 3}, Sign{46968, 3},                  // Devastate, Shockwave
    Sign{20473, 1}, Sign{53563, 1},                  // paladin: Holy Shock, Beacon of Light
    Sign{20925, 2}, Sign{53595, 2}, Sign{31935, 2},  // Holy Shield, Hammer of the Righteous, Avenger's Shield
    Sign{35395, 3}, Sign{53385, 3},                  // Crusader Strike, Divine Storm
    Sign{19574, 1}, Sign{19577, 1},                  // hunter: Bestial Wrath, Intimidation
    Sign{53209, 2}, Sign{34490, 2},                  // Chimera Shot, Silencing Shot
    Sign{53301, 3}, Sign{3674, 3},  Sign{19386, 3},  // Explosive Shot, Black Arrow, Wyvern Sting
    Sign{1329, 1},  Sign{51662, 1},                  // rogue: Mutilate, Hunger for Blood
    Sign{13750, 2}, Sign{51690, 2},                  // Adrenaline Rush, Killing Spree
    Sign{36554, 3}, Sign{51713, 3}, Sign{16511, 3},  // Shadowstep, Shadow Dance, Hemorrhage
    Sign{47540, 1}, Sign{33206, 1},                  // priest: Penance, Pain Suppression
    Sign{34861, 2}, Sign{47788, 2},                  // Circle of Healing, Guardian Spirit
    Sign{34914, 3}, Sign{47585, 3},                  // Vampiric Touch, Dispersion
    Sign{55050, 1}, Sign{49028, 1},                  // death knight: Heart Strike, Dancing Rune Weapon
    Sign{49143, 2}, Sign{49184, 2}, Sign{49203, 2},  // Frost Strike, Howling Blast, Hungering Cold
    Sign{55090, 3}, Sign{49206, 3}, Sign{49222, 3},  // Scourge Strike, Summon Gargoyle, Bone Shield
    Sign{51490, 1}, Sign{16166, 1},                  // shaman: Thunderstorm, Elemental Mastery
    Sign{17364, 2}, Sign{60103, 2}, Sign{51533, 2},  // Stormstrike, Lava Lash, Feral Spirit
    Sign{61295, 3}, Sign{974, 3},                    // Riptide, Earth Shield
    Sign{44425, 1}, Sign{12042, 1},                  // mage: Arcane Barrage, Arcane Power
    Sign{44457, 2}, Sign{31661, 2}, Sign{11129, 2},  // Living Bomb, Dragon's Breath, Combustion
    Sign{44572, 3}, Sign{11426, 3}, Sign{31687, 3},  // Deep Freeze, Ice Barrier, Summon Water Elemental
    Sign{30108, 1}, Sign{48181, 1},                  // warlock: Unstable Affliction, Haunt
    Sign{47241, 2}, Sign{47193, 2},                  // Metamorphosis, Demonic Empowerment
    Sign{50796, 3}, Sign{17962, 3}, Sign{30283, 3},  // Chaos Bolt, Conflagrate, Shadowfury
    Sign{48505, 1}, Sign{50516, 1}, Sign{33831, 1},  // druid: Starfall, Typhoon, Force of Nature
    Sign{33876, 2}, Sign{33878, 2}, Sign{50334, 2},  // Mangle in both forms, Berserk
    Sign{48438, 3}, Sign{18562, 3},                  // Wild Growth, Swiftmend
};

constexpr std::uint8_t TreeOf(std::uint32_t firstRank)
{
    for (Sign const& sign : SIGNS)
        if (sign.spell == firstRank)
            return sign.tree;
    return 0;
}

// The tree a shown form tells; 0: none
constexpr std::uint8_t TreeOf(Form form)
{
    switch (form)
    {
        case Form::Moonkin:
            return 1;
        case Form::Tree:
        case Form::Shadow:
            return 3;
        default:
            return 0;
    }
}

// The tools that nearly everybody who fights players with that tree has [E]
struct Usual
{
    PlayerClass playerClass = AnyClass;
    std::uint8_t tree = 0;
    std::uint32_t spell = 0;
};

constexpr std::array USUALS = {
    Usual{Warrior, 1, 46924},      // Bladestorm
    Usual{Warrior, 2, 12292},      // Death Wish
    Usual{Warrior, 3, 46968},      // Shockwave
    Usual{Warrior, 3, 12809},      // Concussion Blow
    Usual{Warrior, 3, 12975},      // Last Stand
    Usual{Paladin, 1, 20216},      // Divine Favor
    Usual{Paladin, 2, 31935},      // Avenger's Shield
    Usual{Paladin, 3, 20066},      // Repentance
    Usual{Hunter, 1, 19574},       // Bestial Wrath
    Usual{Hunter, 1, 19577},       // Intimidation
    Usual{Hunter, 2, 34490},       // Silencing Shot
    Usual{Hunter, 2, 23989},       // Readiness
    Usual{Hunter, 2, 19503},       // Scatter Shot
    Usual{Hunter, 3, 19386},       // Wyvern Sting
    Usual{Hunter, 3, 19503},       // Scatter Shot
    Usual{Rogue, 2, 13750},        // Adrenaline Rush
    Usual{Rogue, 2, 51690},        // Killing Spree
    Usual{Rogue, 3, 36554},        // Shadowstep
    Usual{Rogue, 3, 14185},        // Preparation
    Usual{Rogue, 3, 51713},        // Shadow Dance
    Usual{Priest, 1, 33206},       // Pain Suppression
    Usual{Priest, 1, 47540},       // Penance
    Usual{Priest, 2, 47788},       // Guardian Spirit
    Usual{Priest, 3, 15487},       // Silence
    Usual{Priest, 3, 47585},       // Dispersion
    Usual{Priest, 3, 64044},       // Psychic Horror
    Usual{DeathKnight, 1, 49028},  // Dancing Rune Weapon
    Usual{DeathKnight, 1, 55233},  // Vampiric Blood
    Usual{DeathKnight, 2, 49039},  // Lichborne
    Usual{DeathKnight, 2, 49203},  // Hungering Cold
    Usual{DeathKnight, 3, 49206},  // Summon Gargoyle
    Usual{DeathKnight, 3, 47481},  // Gnaw
    Usual{Shaman, 1, 51490},       // Thunderstorm
    Usual{Shaman, 1, 16166},       // Elemental Mastery
    Usual{Shaman, 2, 51533},       // Feral Spirit
    Usual{Shaman, 2, 30823},       // Shamanistic Rage
    Usual{Shaman, 3, 16188},       // Nature's Swiftness
    Usual{Mage, 1, 12042},         // Arcane Power
    Usual{Mage, 2, 11129},         // Combustion
    Usual{Mage, 2, 31661},         // Dragon's Breath
    Usual{Mage, 3, 44572},         // Deep Freeze
    Usual{Mage, 3, 11958},         // Cold Snap
    Usual{Mage, 3, 12472},         // Icy Veins
    Usual{Mage, 3, 33395},         // Freeze
    Usual{Warlock, 1, 19244},      // Spell Lock
    Usual{Warlock, 2, 47241},      // Metamorphosis
    Usual{Warlock, 3, 30283},      // Shadowfury
    Usual{Druid, 1, 48505},        // Starfall
    Usual{Druid, 1, 50516},        // Typhoon
    Usual{Druid, 1, 33831},        // Force of Nature
    Usual{Druid, 2, 49376},        // Feral Charge
    Usual{Druid, 2, 50334},        // Berserk
    Usual{Druid, 2, 61336},        // Survival Instincts
    Usual{Druid, 3, 17116},        // Nature's Swiftness
    Usual{Druid, 3, 18562},        // Swiftmend
};

constexpr std::uint8_t MEDALLION_FROM_LEVEL = 60;  // [E] below it few carry one

// What the bot expects of an enemy that has not shown it
struct Expects
{
    bool medallion = true;
    bool talents = true;
};

constexpr bool Expected(ToolRow const& row, Enemy const& enemy, std::uint8_t tree, Expects const& expects)
{
    // a human has the same as a birthright and wears another trinket
    if (row.spell == MEDALLION)
        return expects.medallion && enemy.level >= MEDALLION_FROM_LEVEL && enemy.race != Human;
    if (!expects.talents || !tree)
        return false;
    for (Usual const& usual : USUALS)
        if (usual.playerClass == enemy.playerClass && usual.tree == tree && usual.spell == row.spell)
            return true;
    return false;
}

// On whom a tool works that an enemy may answer with
enum class Whom : std::uint8_t
{
    Anybody,
    Itself,
    Mate  // cast on another one, who may be the bot's target
};

// Of the defences, heals and ways out; a tool of another kind works on the bot's side
constexpr bool WorksOn(std::uint32_t spell, Whom whom)
{
    switch (spell)
    {
        case 3411:  // Intervene
        case 6940:  // Hand of Sacrifice
            return whom != Whom::Itself;
        case 1044:   // Hand of Freedom
        case 1022:   // Hand of Protection
        case 633:    // Lay on Hands
        case 20216:  // Divine Favor
        case 53271:  // Master's Call
        case 33206:  // Pain Suppression
        case 47788:  // Guardian Spirit
        case 47540:  // Penance
        case 64843:  // Divine Hymn
        case 6346:   // Fear Ward
        case 8143:   // Tremor Totem
        case 8177:   // Grounding Totem
        case 16188:  // Nature's Swiftness, the shaman's
        case 17116:  // Nature's Swiftness, the druid's
        case 18562:  // Swiftmend
        case 740:    // Tranquility
            return true;
        default:
            return whom != Whom::Mate;
    }
}

// The controls that keep its owner from pressing a tool, and the tools' own answer to them: a mask per tool, of the
// kinds Silence, Stun, Fear, Disorient, Horror and Charm under which it can still be pressed (EnemyPicture::UnderMasks)
using UnderMasks = std::array<std::uint32_t, TOOLS.size()>;

constexpr std::uint32_t LOSS_OF_CONTROL = Stun | Fear | Disorient | Horror | Charm;
constexpr std::uint32_t ALL_SCHOOLS = 127;

// The kind of control one of the core's mechanics belongs to; 0: none. What shares the kind Disorient with a polymorph
// under another mechanic (sap, gouge, a freezing trap) is left out: a tool against those alone does not keep a
// polymorph off
constexpr std::uint32_t KindOfMechanic(std::int32_t mechanic)
{
    switch (mechanic)
    {
        case 1:   // charm
        case 10:  // sleep
            return Charm;
        case 2:   // disoriented
        case 17:  // polymorph
            return Disorient;
        case 3:
            return Disarm;
        case 5:   // fear
        case 23:  // turn
            return Fear;
        case 7:
            return Root;
        case 9:
            return Silence;
        case 11:
            return Snare;
        case 12:
            return Stun;
        case 24:
            return Horror;
        case 26:
            return Interrupt;
        default:
            return 0;
    }
}

// What a tool's spell says of pressing it
struct Press
{
    std::uint32_t spell = 0;
    bool silenced = false;  // a silence does not stop it
    bool stunned = false;
    bool fleeing = false;
    bool confused = false;
    bool purges = false;            // it can be pressed under what it makes immune to
    std::uint32_t immuneKinds = 0;  // by mechanic
    std::uint32_t immuneSchools = 0;
};

// A pet casts it, whatever holds its owner
constexpr bool OfPet(std::uint32_t spell)
{
    switch (spell)
    {
        case 50541:  // Snatch
        case 50245:  // Pin
        case 4167:   // Web
        case 54706:  // Venom Web Spray
        case 50479:  // Nether Shock
        case 26090:  // Pummel, the gorilla's
        case 50519:  // Sonic Blast
        case 50518:  // Ravage
        case 47481:  // Gnaw
        case 33395:  // Freeze
        case 19244:  // Spell Lock
        case 6358:   // Seduction
        case 30151:  // Intercept, the felguard's
            return true;
        default:
            return false;
    }
}

// As Spell::CheckCasterAuras has it
constexpr std::uint32_t UnderOf(Press const& press)
{
    if (OfPet(press.spell))
        return LOSS_OF_CONTROL | Silence;
    std::uint32_t under = press.silenced ? static_cast<std::uint32_t>(Silence) : 0;
    switch (press.spell)
    {
        case MEDALLION:
        case 59752:  // Every Man for Himself
        case 19574:  // Bestial Wrath
            return under | LOSS_OF_CONTROL;
        default:
            break;
    }
    if (press.stunned && press.spell != 33206)  // Pain Suppression: only with a glyph
        under |= Stun;
    if (press.fleeing)
        under |= Fear;
    if (press.stunned && press.fleeing)
        under |= Horror;  // some horrors stun, others send away
    if (press.confused)
        under |= Disorient;
    if (press.purges)
        under |= press.immuneKinds & (LOSS_OF_CONTROL | Silence);
    if (press.purges && press.immuneSchools == ALL_SCHOOLS)
        under |= LOSS_OF_CONTROL | Silence;
    return under;
}

struct Ask
{
    std::uint32_t kinds = 0;
    std::uint32_t under = 0;  // only what it can still press under all of these controls
    Whom whom = Whom::Anybody;
};

// Whether an enemy can answer with a tool of some kinds now, from the surest no to the surest yes
enum class Chance : std::uint8_t
{
    None,      // it has none, as far as the bot knows
    Spent,     // seen used and not back, or forbidden to it by an aura it shows
    MayBe,     // seen used, back by its shortest clock and not by its longest
    Expected,  // never seen, but players like this one have it
    Ready      // it has one, not seen used or surely back
};

struct Foresight
{
    Chance chance = Chance::None;
    // Counted from now: the first of them may be back, is surely back. Of Spent and MayBe
    std::uint32_t earliestMs = 0;
    std::uint32_t latestMs = 0;
};

// The strongest answer among the tools of the kinds. `look`: a form tells the talents too
inline Foresight Foresee(Enemy const& enemy, Look const& look, Record const* record, Ask const& ask,
                         UnderMasks const& under, Expects const& expects, std::uint32_t nowMs)
{
    std::uint8_t const tree = TreeOf(look.form) ? TreeOf(look.form) : record ? record->tree : 0;
    Foresight answer;
    bool used = false;
    for (std::size_t i = 0; i < TOOLS.size(); ++i)
    {
        ToolRow const& row = TOOLS[i];
        if (!(row.kinds & ask.kinds) || (under[i] & ask.under) != ask.under || !WorksOn(row.spell, ask.whom) ||
            !Fits(row, enemy))
            continue;
        bool const known = row.has == Has::Trained || (record && record->known.test(i));
        if (!known && !Expected(row, enemy, tree, expects))
            continue;
        Left const left = LeftOf(record, static_cast<std::uint8_t>(i), ask.whom != Whom::Itself, nowMs);
        if (!left.latestMs)
        {
            if (known)
                return Foresight{Chance::Ready};
            answer.chance = std::max(answer.chance, Chance::Expected);
            continue;
        }
        answer.chance = std::max(answer.chance, left.earliestMs ? Chance::Spent : Chance::MayBe);
        answer.earliestMs = used ? std::min(answer.earliestMs, left.earliestMs) : left.earliestMs;
        answer.latestMs = used ? std::min(answer.latestMs, left.latestMs) : left.latestMs;
        used = true;
    }
    return answer;
}
}  // namespace EnemyPictureRules

#endif
