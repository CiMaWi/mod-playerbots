/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ENEMYPICTURERULES_H
#define PLAYERBOTS_ENEMYPICTURERULES_H

#include <algorithm>
#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>

#include "EnemyKinds.h"

// Class matchups VM1: what a bot has seen of an enemy player, and what follows from it. Pure: EnemyPicture.cpp notes
// the casts the server showed the bot and reads the form and the weapon. Nothing here can hold a talent, a cooldown or
// a strategy of the enemy, so two enemies with the same public events get the same answers
namespace EnemyPictureRules
{
// The core's class and race ids
enum PlayerClass : std::uint8_t
{
    AnyClass = 0,
    Warrior = 1,
    Paladin = 2,
    Hunter = 3,
    Rogue = 4,
    Priest = 5,
    DeathKnight = 6,
    Shaman = 7,
    Mage = 8,
    Warlock = 9,
    Druid = 11
};

enum PlayerRace : std::uint8_t
{
    AnyRace = 0,
    Human = 1,
    Orc = 2,
    NightElf = 4,
    Undead = 5,
    Tauren = 6,
    Gnome = 7,
    Troll = 8,
    BloodElf = 10,
    AllianceRaces = 101,  // every race of the side
    HordeRaces = 102
};

// Who has it
enum class Has : std::uint8_t
{
    Trained,  // every one of the class or race from its level on
    Chosen    // a talent, a pet or an item: only once seen
};

struct ToolRow
{
    PlayerClass playerClass = AnyClass;
    PlayerRace race = AnyRace;
    std::uint32_t spell = 0;  // the first rank
    std::uint8_t level = 1;
    Has has = Has::Trained;
    std::uint32_t kinds = 0;
    std::uint16_t shortestS = 0;  // the cooldown with every talent, glyph and set bonus taken [E]
    std::uint16_t longestS = 0;   // the cooldown with none, Spell.dbc's; 0: none
};

constexpr std::array TOOLS = {
    ToolRow{Warrior, AnyRace, 100, 4, Has::Trained, Closer | Stun, 13, 15},           // Charge
    ToolRow{Warrior, AnyRace, 20252, 30, Has::Trained, Closer | Stun, 15, 30},        // Intercept
    ToolRow{Warrior, AnyRace, 3411, 70, Has::Trained, Escape, 30, 30},                // Intervene
    ToolRow{Warrior, AnyRace, 6552, 38, Has::Trained, Interrupt, 10, 10},             // Pummel
    ToolRow{Warrior, AnyRace, 72, 12, Has::Trained, Interrupt, 12, 12},               // Shield Bash
    ToolRow{Warrior, AnyRace, 676, 18, Has::Trained, Disarm, 40, 60},                 // Disarm
    ToolRow{Warrior, AnyRace, 1715, 8, Has::Trained, Snare, 0, 0},                    // Hamstring
    ToolRow{Warrior, AnyRace, 5246, 22, Has::Trained, Fear, 120, 120},                // Intimidating Shout
    ToolRow{Warrior, AnyRace, 46968, 60, Has::Chosen, Stun, 17, 20},                  // Shockwave
    ToolRow{Warrior, AnyRace, 12809, 30, Has::Chosen, Stun, 30, 30},                  // Concussion Blow
    ToolRow{Warrior, AnyRace, 20230, 20, Has::Trained, Defence, 240, 300},            // Retaliation
    ToolRow{Warrior, AnyRace, 871, 28, Has::Trained, Defence, 120, 300},              // Shield Wall
    ToolRow{Warrior, AnyRace, 12975, 20, Has::Chosen, Defence, 120, 180},             // Last Stand
    ToolRow{Warrior, AnyRace, 55694, 75, Has::Trained, Defence | BigHeal, 180, 180},  // Enraged Regeneration
    ToolRow{Warrior, AnyRace, 18499, 32, Has::Trained, BreakControl, 20, 30},         // Berserker Rage
    ToolRow{Warrior, AnyRace, 23920, 64, Has::Trained, StopSpell, 9, 10},             // Spell Reflection
    ToolRow{Warrior, AnyRace, 1719, 50, Has::Trained, Burst, 160, 300},               // Recklessness
    ToolRow{Warrior, AnyRace, 12292, 30, Has::Chosen, Burst, 120, 180},               // Death Wish
    ToolRow{Warrior, AnyRace, 46924, 60, Has::Chosen, Burst | BreakControl, 75, 90},  // Bladestorm

    ToolRow{Paladin, AnyRace, 853, 8, Has::Trained, Stun | Interrupt, 30, 60},            // Hammer of Justice
    ToolRow{Paladin, AnyRace, 20066, 40, Has::Chosen, Disorient, 60, 60},                 // Repentance
    ToolRow{Paladin, AnyRace, 1044, 18, Has::Trained, Escape, 25, 25},                    // Hand of Freedom
    ToolRow{Paladin, AnyRace, 1022, 10, Has::Trained, Defence, 180, 300},                 // Hand of Protection
    ToolRow{Paladin, AnyRace, 6940, 46, Has::Trained, Defence, 120, 120},                 // Hand of Sacrifice
    ToolRow{Paladin, AnyRace, 498, 6, Has::Trained, Defence, 120, 180},                   // Divine Protection
    ToolRow{Paladin, AnyRace, 642, 34, Has::Trained, Immunity | BreakControl, 240, 300},  // Divine Shield
    ToolRow{Paladin, AnyRace, 31884, 70, Has::Trained, Burst, 120, 180},                  // Avenging Wrath
    ToolRow{Paladin, AnyRace, 633, 10, Has::Trained, Defence | BigHeal, 660, 1200},       // Lay on Hands
    ToolRow{Paladin, AnyRace, 31935, 50, Has::Chosen, Snare, 30, 30},                     // Avenger's Shield
    ToolRow{Paladin, AnyRace, 20216, 30, Has::Chosen, BigHeal, 120, 120},                 // Divine Favor

    ToolRow{Hunter, AnyRace, 5116, 8, Has::Trained, Snare, 12, 12},                   // Concussive Shot
    ToolRow{Hunter, AnyRace, 2974, 12, Has::Trained, Snare, 0, 0},                    // Wing Clip
    ToolRow{Hunter, AnyRace, 19503, 20, Has::Chosen, Disorient, 30, 30},              // Scatter Shot
    ToolRow{Hunter, AnyRace, 1499, 20, Has::Trained, Disorient, 24, 30},              // Freezing Trap
    ToolRow{Hunter, AnyRace, 60192, 80, Has::Trained, Disorient, 24, 30},             // Freezing Arrow
    ToolRow{Hunter, AnyRace, 13809, 28, Has::Trained, Snare, 24, 30},                 // Frost Trap
    ToolRow{Hunter, AnyRace, 781, 20, Has::Trained, Escape, 16, 25},                  // Disengage
    ToolRow{Hunter, AnyRace, 19263, 60, Has::Trained, Defence | StopSpell, 80, 90},   // Deterrence
    ToolRow{Hunter, AnyRace, 34490, 50, Has::Chosen, Silence | Interrupt, 20, 20},    // Silencing Shot
    ToolRow{Hunter, AnyRace, 19574, 40, Has::Chosen, Burst | BreakControl, 70, 120},  // Bestial Wrath
    ToolRow{Hunter, AnyRace, 19577, 30, Has::Chosen, Stun, 42, 60},                   // Intimidation
    ToolRow{Hunter, AnyRace, 3045, 26, Has::Trained, Burst, 180, 300},                // Rapid Fire
    ToolRow{Hunter, AnyRace, 53271, 75, Has::Trained, Escape, 60, 60},                // Master's Call
    ToolRow{Hunter, AnyRace, 19386, 40, Has::Chosen, Charm | Disorient, 54, 60},      // Wyvern Sting
    ToolRow{Hunter, AnyRace, 23989, 30, Has::Chosen, Reset, 180, 180},                // Readiness
    ToolRow{Hunter, AnyRace, 3034, 36, Has::Trained, ManaAttack, 15, 15},             // Viper Sting
    ToolRow{Hunter, AnyRace, 50541, 20, Has::Chosen, Disarm, 42, 60},                 // Snatch, a pet's from here on
    ToolRow{Hunter, AnyRace, 50245, 20, Has::Chosen, Root, 28, 40},                   // Pin
    ToolRow{Hunter, AnyRace, 4167, 20, Has::Chosen, Root, 28, 40},                    // Web
    ToolRow{Hunter, AnyRace, 54706, 20, Has::Chosen, Root, 28, 40},                   // Venom Web Spray
    ToolRow{Hunter, AnyRace, 50479, 20, Has::Chosen, Interrupt, 28, 40},              // Nether Shock
    ToolRow{Hunter, AnyRace, 26090, 20, Has::Chosen, Interrupt, 21, 30},              // Pummel
    ToolRow{Hunter, AnyRace, 50519, 20, Has::Chosen, Stun, 42, 60},                   // Sonic Blast
    ToolRow{Hunter, AnyRace, 50518, 20, Has::Chosen, Stun, 28, 40},                   // Ravage

    ToolRow{Rogue, AnyRace, 1784, 1, Has::Trained, Stealth, 4, 10},                      // Stealth
    ToolRow{Rogue, AnyRace, 1766, 12, Has::Trained, Interrupt, 10, 10},                  // Kick
    ToolRow{Rogue, AnyRace, 1776, 6, Has::Trained, Disorient, 10, 10},                   // Gouge
    ToolRow{Rogue, AnyRace, 6770, 10, Has::Trained, Disorient, 0, 0},                    // Sap
    ToolRow{Rogue, AnyRace, 1833, 26, Has::Trained, Stun, 0, 0},                         // Cheap Shot
    ToolRow{Rogue, AnyRace, 408, 30, Has::Trained, Stun, 20, 20},                        // Kidney Shot
    ToolRow{Rogue, AnyRace, 2094, 34, Has::Trained, Disorient, 120, 180},                // Blind
    ToolRow{Rogue, AnyRace, 51722, 20, Has::Trained, Disarm, 60, 60},                    // Dismantle
    ToolRow{Rogue, AnyRace, 5277, 8, Has::Trained, Defence, 120, 180},                   // Evasion
    ToolRow{Rogue, AnyRace, 2983, 10, Has::Trained, Closer | Escape, 120, 180},          // Sprint
    ToolRow{Rogue, AnyRace, 1856, 22, Has::Trained, Stealth | Escape, 120, 180},         // Vanish
    ToolRow{Rogue, AnyRace, 31224, 66, Has::Trained, StopSpell | BreakControl, 60, 90},  // Cloak of Shadows
    ToolRow{Rogue, AnyRace, 36554, 50, Has::Chosen, Closer, 20, 30},                     // Shadowstep
    ToolRow{Rogue, AnyRace, 14185, 30, Has::Chosen, Reset, 300, 480},                    // Preparation
    ToolRow{Rogue, AnyRace, 13750, 40, Has::Chosen, Burst, 135, 180},                    // Adrenaline Rush
    ToolRow{Rogue, AnyRace, 51690, 60, Has::Chosen, Burst, 75, 120},                     // Killing Spree
    ToolRow{Rogue, AnyRace, 51713, 60, Has::Chosen, Burst, 60, 60},                      // Shadow Dance

    ToolRow{Priest, AnyRace, 8122, 14, Has::Trained, Fear, 23, 38},  // Psychic Scream, longer with a glyph
    ToolRow{Priest, AnyRace, 15487, 30, Has::Chosen, Silence | Interrupt, 45, 45},  // Silence
    ToolRow{Priest, AnyRace, 33206, 50, Has::Chosen, Defence, 144, 180},            // Pain Suppression
    ToolRow{Priest, AnyRace, 47585, 60, Has::Chosen, Defence | Escape, 75, 120},    // Dispersion
    ToolRow{Priest, AnyRace, 64044, 50, Has::Chosen, Horror | Disarm, 60, 120},     // Psychic Horror
    ToolRow{Priest, AnyRace, 47788, 60, Has::Chosen, Defence, 60, 180},             // Guardian Spirit
    ToolRow{Priest, AnyRace, 10060, 40, Has::Chosen, Burst, 96, 120},               // Power Infusion
    ToolRow{Priest, AnyRace, 6346, 20, Has::Trained, BreakControl, 120, 180},       // Fear Ward
    ToolRow{Priest, AnyRace, 8129, 24, Has::Trained, ManaAttack, 0, 0},             // Mana Burn
    ToolRow{Priest, AnyRace, 47540, 60, Has::Chosen, BigHeal, 8, 12},               // Penance
    ToolRow{Priest, AnyRace, 19236, 20, Has::Chosen, BigHeal, 120, 120},            // Desperate Prayer
    ToolRow{Priest, AnyRace, 64843, 80, Has::Trained, BigHeal, 480, 480},           // Divine Hymn

    ToolRow{DeathKnight, AnyRace, 49576, 55, Has::Trained, Closer, 25, 35},                    // Death Grip
    ToolRow{DeathKnight, AnyRace, 47528, 57, Has::Trained, Interrupt, 10, 10},                 // Mind Freeze
    ToolRow{DeathKnight, AnyRace, 47476, 59, Has::Trained, Silence | Interrupt, 100, 120},     // Strangulate
    ToolRow{DeathKnight, AnyRace, 45524, 58, Has::Trained, Snare, 0, 0},                       // Chains of Ice
    ToolRow{DeathKnight, AnyRace, 48792, 62, Has::Trained, Defence | BreakControl, 120, 120},  // Icebound Fortitude
    ToolRow{DeathKnight, AnyRace, 48707, 68, Has::Trained, StopSpell, 45, 45},                 // Anti-Magic Shell
    ToolRow{DeathKnight, AnyRace, 49039, 55, Has::Chosen, BreakControl, 120, 120},             // Lichborne
    ToolRow{DeathKnight, AnyRace, 49203, 55, Has::Chosen, Disorient, 60, 60},                  // Hungering Cold
    ToolRow{DeathKnight, AnyRace, 49206, 60, Has::Chosen, Burst, 180, 180},                    // Summon Gargoyle
    ToolRow{DeathKnight, AnyRace, 49028, 60, Has::Chosen, Burst, 90, 90},                      // Dancing Rune Weapon
    ToolRow{DeathKnight, AnyRace, 47481, 56, Has::Chosen, Stun | Interrupt, 60, 60},           // Gnaw, the ghoul's
    ToolRow{DeathKnight, AnyRace, 48743, 66, Has::Trained, BigHeal, 120, 120},                 // Death Pact
    ToolRow{DeathKnight, AnyRace, 55233, 55, Has::Chosen, Defence, 60, 60},                    // Vampiric Blood

    ToolRow{Shaman, AnyRace, 57994, 16, Has::Trained, Interrupt, 5, 6},        // Wind Shear
    ToolRow{Shaman, AnyRace, 8177, 30, Has::Trained, StopSpell, 13, 15},       // Grounding Totem
    ToolRow{Shaman, AnyRace, 51514, 80, Has::Trained, Disorient, 45, 45},      // Hex
    ToolRow{Shaman, AnyRace, 51490, 60, Has::Chosen, Escape, 35, 45},          // Thunderstorm
    ToolRow{Shaman, AnyRace, 51533, 60, Has::Chosen, Burst, 180, 180},         // Feral Spirit
    ToolRow{Shaman, AnyRace, 30823, 50, Has::Chosen, Defence, 60, 60},         // Shamanistic Rage
    ToolRow{Shaman, HordeRaces, 2825, 70, Has::Trained, Burst, 300, 300},      // Bloodlust
    ToolRow{Shaman, AllianceRaces, 32182, 70, Has::Trained, Burst, 300, 300},  // Heroism
    ToolRow{Shaman, AnyRace, 16166, 40, Has::Chosen, Burst, 150, 180},         // Elemental Mastery
    ToolRow{Shaman, AnyRace, 8143, 18, Has::Trained, BreakControl, 0, 0},      // Tremor Totem
    ToolRow{Shaman, AnyRace, 2484, 6, Has::Trained, Snare, 13, 15},            // Earthbind Totem
    ToolRow{Shaman, AnyRace, 8056, 20, Has::Trained, Snare, 5, 6},             // Frost Shock
    ToolRow{Shaman, AnyRace, 16188, 30, Has::Chosen, BigHeal, 96, 120},        // Nature's Swiftness

    ToolRow{Mage, AnyRace, 118, 8, Has::Trained, Disorient, 0, 0},                       // Polymorph
    ToolRow{Mage, AnyRace, 122, 10, Has::Trained, Root, 20, 25},                         // Frost Nova
    ToolRow{Mage, AnyRace, 1953, 20, Has::Trained, Escape, 15, 15},                      // Blink
    ToolRow{Mage, AnyRace, 2139, 24, Has::Trained, Interrupt, 24, 24},                   // Counterspell
    ToolRow{Mage, AnyRace, 120, 26, Has::Trained, Snare, 8, 10},                         // Cone of Cold
    ToolRow{Mage, AnyRace, 45438, 30, Has::Trained, Immunity | BreakControl, 240, 300},  // Ice Block
    ToolRow{Mage, AnyRace, 31661, 50, Has::Chosen, Disorient, 20, 20},                   // Dragon's Breath
    ToolRow{Mage, AnyRace, 44572, 60, Has::Chosen, Stun, 30, 30},                        // Deep Freeze
    ToolRow{Mage, AnyRace, 11958, 30, Has::Chosen, Reset, 384, 480},                     // Cold Snap
    ToolRow{Mage, AnyRace, 12472, 20, Has::Chosen, Burst, 144, 180},                     // Icy Veins
    ToolRow{Mage, AnyRace, 12042, 40, Has::Chosen, Burst, 84, 120},                      // Arcane Power
    ToolRow{Mage, AnyRace, 11129, 40, Has::Chosen, Burst, 120, 120},                     // Combustion
    ToolRow{Mage, AnyRace, 55342, 80, Has::Trained, Burst, 180, 180},                    // Mirror Image
    ToolRow{Mage, AnyRace, 66, 68, Has::Trained, Stealth | Escape, 126, 180},            // Invisibility
    ToolRow{Mage, AnyRace, 11113, 30, Has::Chosen, Snare, 30, 30},                       // Blast Wave
    ToolRow{Mage, AnyRace, 31589, 50, Has::Chosen, Snare, 0, 0},                         // Slow
    ToolRow{Mage, AnyRace, 33395, 50, Has::Chosen, Root, 25, 25},                        // Freeze, the elemental's

    ToolRow{Warlock, AnyRace, 5782, 8, Has::Trained, Fear, 0, 0},                    // Fear
    ToolRow{Warlock, AnyRace, 5484, 40, Has::Trained, Fear, 32, 40},                 // Howl of Terror
    ToolRow{Warlock, AnyRace, 6789, 42, Has::Trained, Horror, 120, 120},             // Death Coil
    ToolRow{Warlock, AnyRace, 30283, 50, Has::Chosen, Stun, 20, 20},                 // Shadowfury
    ToolRow{Warlock, AnyRace, 47241, 60, Has::Chosen, Burst, 126, 180},              // Metamorphosis
    ToolRow{Warlock, AnyRace, 48020, 80, Has::Trained, Escape, 26, 30},              // Demonic Circle: Teleport
    ToolRow{Warlock, AnyRace, 19244, 36, Has::Chosen, Interrupt | Silence, 24, 24},  // Spell Lock, the felhunter's
    ToolRow{Warlock, AnyRace, 6358, 26, Has::Chosen, Charm, 0, 0},                   // Seduction, the succubus's
    ToolRow{Warlock, AnyRace, 30151, 50, Has::Chosen, Closer | Stun | Interrupt, 30, 30},  // Intercept, the felguard's
    ToolRow{Warlock, AnyRace, 5138, 24, Has::Trained, ManaAttack, 0, 0},                   // Drain Mana
    ToolRow{Warlock, AnyRace, 18223, 30, Has::Chosen, Snare, 0, 0},                        // Curse of Exhaustion

    ToolRow{Druid, AnyRace, 339, 8, Has::Trained, Root, 0, 0},                        // Entangling Roots
    ToolRow{Druid, AnyRace, 5211, 14, Has::Trained, Stun | Interrupt, 30, 60},        // Bash
    ToolRow{Druid, AnyRace, 5215, 20, Has::Trained, Stealth, 10, 10},                 // Prowl
    ToolRow{Druid, AnyRace, 9005, 36, Has::Trained, Stun, 0, 0},                      // Pounce
    ToolRow{Druid, AnyRace, 22570, 62, Has::Trained, Stun, 10, 10},                   // Maim
    ToolRow{Druid, AnyRace, 33786, 70, Has::Trained, Disorient, 0, 0},                // Cyclone
    ToolRow{Druid, AnyRace, 16979, 30, Has::Chosen, Closer | Interrupt, 15, 15},      // Feral Charge, bear
    ToolRow{Druid, AnyRace, 49376, 30, Has::Chosen, Closer, 30, 30},                  // Feral Charge, cat
    ToolRow{Druid, AnyRace, 1850, 26, Has::Trained, Closer | Escape, 144, 180},       // Dash
    ToolRow{Druid, AnyRace, 22812, 44, Has::Trained, Defence, 48, 60},                // Barkskin
    ToolRow{Druid, AnyRace, 61336, 20, Has::Chosen, Defence, 180, 180},               // Survival Instincts
    ToolRow{Druid, AnyRace, 50516, 50, Has::Chosen, Escape, 17, 20},                  // Typhoon
    ToolRow{Druid, AnyRace, 16689, 10, Has::Trained, Root, 60, 60},                   // Nature's Grasp
    ToolRow{Druid, AnyRace, 50334, 60, Has::Chosen, Burst | BreakControl, 180, 180},  // Berserk
    ToolRow{Druid, AnyRace, 48505, 60, Has::Chosen, Burst, 60, 90},                   // Starfall
    ToolRow{Druid, AnyRace, 33831, 50, Has::Chosen, Burst, 180, 180},                 // Force of Nature
    ToolRow{Druid, AnyRace, 17116, 30, Has::Chosen, BigHeal, 144, 180},               // Nature's Swiftness
    ToolRow{Druid, AnyRace, 18562, 40, Has::Chosen, BigHeal, 13, 15},                 // Swiftmend
    ToolRow{Druid, AnyRace, 740, 30, Has::Trained, BigHeal, 192, 480},                // Tranquility
    ToolRow{Druid, AnyRace, 22842, 36, Has::Trained, BigHeal, 180, 180},              // Frenzied Regeneration

    ToolRow{AnyClass, Undead, 7744, 1, Has::Trained, BreakControl, 120, 120},           // Will of the Forsaken
    ToolRow{AnyClass, Human, 59752, 1, Has::Trained, BreakControl | Escape, 120, 120},  // Every Man for Himself
    ToolRow{AnyClass, Gnome, 20589, 1, Has::Trained, Escape, 105, 105},                 // Escape Artist
    ToolRow{AnyClass, Tauren, 20549, 1, Has::Trained, Stun | Interrupt, 120, 120},      // War Stomp
    ToolRow{AnyClass, NightElf, 58984, 1, Has::Trained, Stealth, 120, 120},             // Shadowmeld
    ToolRow{AnyClass, BloodElf, 28730, 1, Has::Chosen, Silence | Interrupt, 120, 120},  // Arcane Torrent, mana
    ToolRow{AnyClass, BloodElf, 25046, 1, Has::Chosen, Silence | Interrupt, 120, 120},  // Arcane Torrent, energy
    ToolRow{AnyClass, BloodElf, 50613, 1, Has::Chosen, Silence | Interrupt, 120, 120},  // Arcane Torrent, runes
    ToolRow{AnyClass, AnyRace, 42292, 1, Has::Chosen, BreakControl | Escape, 120,
            120}};  // the medallion; its clock is the item's

constexpr std::uint8_t NO_TOOL = 0xFF;
static_assert(TOOLS.size() < NO_TOOL);

// The tool of a first rank, NO_TOOL for any other spell
constexpr std::uint8_t ToolOf(std::uint32_t firstRank)
{
    for (std::size_t i = 0; i < TOOLS.size(); ++i)
        if (TOOLS[i].spell == firstRank)
            return static_cast<std::uint8_t>(i);
    return NO_TOOL;
}

constexpr std::uint32_t MS = 1000;
constexpr std::uint32_t FORGET_MS = 600 * MS;     // an enemy not seen for longer is a new one
constexpr std::uint32_t KEEP_USE_MS = 1200 * MS;  // the longest clock of the table
constexpr std::uint32_t KEEP_UNIT_MS = 10 * MS;
constexpr std::size_t USES_MAX = 16;
constexpr std::size_t RECORDS_MAX = 16;
constexpr std::size_t SCHOOLS = 7;              // the core's schools, physical first
constexpr std::uint8_t SCHOOL_COUNT_MAX = 200;  // at this count all of them halve, so that the newer casts weigh more

// What became of a use since
enum class UseState : std::uint8_t
{
    Running,     // its clock says when the tool is back
    Reset,       // the enemy cleared the tool's clock: it is back
    MayBeReset,  // it cleared it if it has a glyph for that: back now, or by its clock
    Vague,       // a practised eye had no room for its clock: back now, or by its clock (EnemyForesightRules.h)
    Forgotten    // more than the bot can keep in mind (EnemyForesightRules.h)
};

struct Use
{
    std::uint8_t tool = NO_TOOL;
    UseState state = UseState::Running;
    std::int8_t offPct = 0;  // how wrong the bot has its clock, in percent (EnemyForesightRules.h); above 0: it is
                             // expected back too early
    std::uint8_t keep = 0;   // for how long the bot keeps it in mind, in KEEP_UNIT_MS; 0: as long as any
    std::uint32_t atMs = 0;
};

// How a bot has one use in mind
struct Kept
{
    std::int8_t offPct = 0;
    std::uint8_t keep = 0;
};

// What everybody sees of an enemy at a glance
struct Enemy
{
    std::uint64_t guid = 0;  // 0: a free record
    std::uint8_t playerClass = 0;
    std::uint8_t race = 0;
    std::uint8_t level = 0;
    bool arena = false;  // met in an arena, where the core refuses the longest cooldowns
};

// An aura everybody sees that forbids its owner some of its tools
constexpr std::uint32_t FORBEARANCE = 25771;
constexpr std::uint32_t WRATH_MARK = 61987;  // left by Avenging Wrath and by the paladin's immunities alike
constexpr std::uint32_t HYPOTHERMIA = 41425;
constexpr std::array SHUTTERS = {FORBEARANCE, WRATH_MARK, HYPOTHERMIA};

constexpr std::size_t ShutterOf(std::uint32_t aura)
{
    std::size_t i = 0;
    while (i < SHUTTERS.size() && SHUTTERS[i] != aura)
        ++i;
    return i;
}

// As the core has it: spell_pal_immunities, spell_pal_lay_on_hands, and Spell::CheckCast by the excluded aura
constexpr bool Shuts(std::uint32_t aura, std::uint32_t spell)
{
    switch (spell)
    {
        case 642:  // Divine Shield
        case 498:  // Divine Protection
        case 1022:  // Hand of Protection
        case 633:  // Lay on Hands
            return aura == FORBEARANCE || aura == WRATH_MARK;
        case 31884:  // Avenging Wrath
            return aura == WRATH_MARK;
        case 45438:  // Ice Block
            return aura == HYPOTHERMIA;
        default:
            return false;
    }
}

struct Shut
{
    std::uint32_t atMs = 0;
    std::uint32_t forMs = 0;  // 0: not shown
};

// Wraps with the core's clock
constexpr std::uint32_t Since(std::uint32_t atMs, std::uint32_t nowMs) { return nowMs - atMs; }

// The locks that run on a player, each school by its own clock: a lock of a second school ends none before it
struct Locks
{
    std::array<std::uint32_t, SCHOOLS> atMs{};
    std::array<std::uint32_t, SCHOOLS> forMs{};

    std::uint32_t Left(std::size_t school, std::uint32_t nowMs) const
    {
        std::uint32_t const since = Since(atMs[school], nowMs);
        return since < forMs[school] ? forMs[school] - since : 0;
    }

    // A school that is locked already keeps its clock: an interrupt stops no cast of it
    void Note(std::uint8_t schools, std::uint32_t lastMs, std::uint32_t nowMs)
    {
        for (std::size_t i = 0; i < SCHOOLS; ++i)
            if ((schools & (1u << i)) && !Left(i, nowMs))
            {
                atMs[i] = nowMs;
                forMs[i] = lastMs;
            }
    }

    // The schools locked now, a bit each
    std::uint8_t Running(std::uint32_t nowMs) const
    {
        std::uint8_t schools = 0;
        for (std::size_t i = 0; i < SCHOOLS; ++i)
            if (Left(i, nowMs))
                schools |= 1u << i;
        return schools;
    }

    // How long all of the schools yet stay locked; 0: one of them is free
    std::uint32_t LeftOfAll(std::uint8_t schools, std::uint32_t nowMs) const
    {
        std::uint32_t least = 0;
        for (std::size_t i = 0; i < SCHOOLS; ++i)
        {
            if (!(schools & (1u << i)))
                continue;
            std::uint32_t const left = Left(i, nowMs);
            if (!left)
                return 0;
            least = least ? std::min(least, left) : left;
        }
        return least;
    }
};

struct Record
{
    Enemy enemy;
    std::uint32_t seenMs = 0;
    std::array<Use, USES_MAX> uses{};  // one per tool, the last use of it; the oldest gives way
    std::bitset<TOOLS.size()> known;   // every tool seen used, kept when its use gave way
    std::array<Shut, SHUTTERS.size()> shuts{};
    std::array<std::uint8_t, SCHOOLS> damageCasts{};
    std::array<std::uint8_t, SCHOOLS> healCasts{};
    std::uint8_t tree = 0;  // the talents it plays by, 1 to 3, by what was seen (EnemyForesightRules.h); 0: not known
    bool healedFriend = false;  // kept once seen
    std::uint32_t healMs = 0;   // the last heal seen, and whom it was for; no receiver: none seen
    std::uint64_t healReceiver = 0;
    Locks locks;  // as seen on it
};

struct Memory
{
    std::array<Record, RECORDS_MAX> records{};
};

inline Record const* Find(Memory const& memory, std::uint64_t guid, std::uint32_t nowMs)
{
    for (Record const& record : memory.records)
        if (guid != 0 && record.enemy.guid == guid)
            return Since(record.seenMs, nowMs) <= FORGET_MS ? &record : nullptr;
    return nullptr;
}

// The enemy's record, made at need: a free one, else the one seen longest ago gives way
inline Record& Touch(Memory& memory, Enemy const& enemy, std::uint32_t nowMs)
{
    Record* place = &memory.records.front();
    for (Record& record : memory.records)
    {
        if (record.enemy.guid == enemy.guid)
        {
            place = &record;
            break;
        }
        if (place->enemy.guid != 0 &&
            (record.enemy.guid == 0 || Since(record.seenMs, nowMs) > Since(place->seenMs, nowMs)))
            place = &record;
    }
    if (place->enemy.guid != enemy.guid || Since(place->seenMs, nowMs) > FORGET_MS)
        *place = Record{};
    place->enemy = enemy;
    place->seenMs = nowMs;
    return *place;
}

// Whether a reset clears the tool: Preparation the rogue's escapes, Cold Snap the mage's frost, Readiness all the
// hunter's but Bestial Wrath
constexpr bool Clears(ToolRow const& reset, ToolRow const& tool)
{
    if (!(reset.kinds & Reset) || tool.playerClass != reset.playerClass || (tool.kinds & Reset))
        return false;
    switch (tool.spell)
    {
        case 5277:   // Evasion
        case 2983:   // Sprint
        case 1856:   // Vanish
        case 36554:  // Shadowstep
        case 1766:   // Kick
        case 51722:  // Dismantle
        case 122:    // Frost Nova
        case 120:    // Cone of Cold
        case 45438:  // Ice Block
        case 44572:  // Deep Freeze
        case 12472:  // Icy Veins
            return true;
        case 19574:  // Bestial Wrath
            return false;
        default:
            return tool.playerClass == Hunter;
    }
}

// Preparation clears these two only with a glyph, which nobody sees
constexpr bool ClearsByGlyph(ToolRow const& tool) { return tool.spell == 1766 || tool.spell == 51722; }

inline void NoteTool(Record& record, std::uint8_t tool, std::uint32_t nowMs, Kept const& kept = {})
{
    if (tool >= TOOLS.size())
        return;
    Use* place = &record.uses.front();
    for (Use& use : record.uses)
    {
        if (use.tool == tool)
        {
            place = &use;
            break;
        }
        if (place->tool != NO_TOOL && (use.tool == NO_TOOL || Since(use.atMs, nowMs) > Since(place->atMs, nowMs)))
            place = &use;
    }
    *place = Use{tool, UseState::Running, kept.offPct, kept.keep, nowMs};
    record.known.set(tool);
    if (TOOLS[tool].kinds & Reset)
        for (Use& use : record.uses)
        {
            if (use.tool == NO_TOOL || !Clears(TOOLS[tool], TOOLS[use.tool]))
                continue;
            if (!ClearsByGlyph(TOOLS[use.tool]))
                use.state = UseState::Reset;
            else if (use.state == UseState::Running)
                use.state = UseState::MayBeReset;
        }
}

// The clock of these starts when what they gave is used up or ends (SPELL_ATTR0_COOLDOWN_ON_EVENT)
constexpr bool StartsAtEnd(std::uint32_t firstRank)
{
    switch (firstRank)
    {
        case 1784:   // Stealth
        case 5215:   // Prowl
        case 11129:  // Combustion
        case 16166:  // Elemental Mastery
        case 16188:  // Nature's Swiftness, the shaman's
        case 17116:  // Nature's Swiftness, the druid's
        case 20216:  // Divine Favor
            return true;
        default:
            return false;
    }
}

// What the tool gave ended: a use the bot has in mind runs from now
inline void NoteEnd(Record& record, std::uint8_t tool, std::uint32_t nowMs)
{
    for (Use& use : record.uses)
        if (use.tool == tool && (use.state == UseState::Running || use.state == UseState::Vague))
            use.atMs = nowMs;
}

inline void NoteShut(Record& record, std::uint32_t aura, std::uint32_t forMs, std::uint32_t nowMs)
{
    if (std::size_t const i = ShutterOf(aura); i < SHUTTERS.size())
        record.shuts[i] = Shut{nowMs, forMs};
}

inline void NoteSchools(std::array<std::uint8_t, SCHOOLS>& counts, std::uint32_t schoolMask)
{
    bool full = false;
    for (std::size_t i = 0; i < SCHOOLS; ++i)
        if (schoolMask & (1u << i))
            full = ++counts[i] >= SCHOOL_COUNT_MAX || full;
    if (full)
        for (std::uint8_t& count : counts)
            count /= 2;
}

inline void NoteDamage(Record& record, std::uint32_t schoolMask) { NoteSchools(record.damageCasts, schoolMask); }

inline void NoteHeal(Record& record, std::uint32_t schoolMask, std::uint64_t receiver, std::uint32_t nowMs)
{
    NoteSchools(record.healCasts, schoolMask);
    record.healedFriend = record.healedFriend || (receiver != 0 && receiver != record.enemy.guid);
    record.healReceiver = receiver;
    record.healMs = nowMs;
}

inline void NoteLock(Record& record, std::uint8_t schoolMask, std::uint32_t forMs, std::uint32_t nowMs)
{
    record.locks.Note(schoolMask, forMs, nowMs);
}

inline std::uint8_t LockedSchools(Record const& record, std::uint32_t nowMs) { return record.locks.Running(nowMs); }

inline Use const* UseOf(Record const* record, std::uint8_t tool)
{
    if (record)
        for (Use const& use : record->uses)
            if (use.tool == tool)
                return &use;
    return nullptr;
}

// The enemy's latest big damage cooldown the bot has in mind, used within the window; nullptr: none
inline Use const* BurstWithin(Record const* record, std::uint32_t nowMs, std::uint32_t windowMs)
{
    Use const* latest = nullptr;
    if (record)
        for (Use const& use : record->uses)
            if (use.tool < TOOLS.size() && (TOOLS[use.tool].kinds & Burst) && Since(use.atMs, nowMs) <= windowMs &&
                (!latest || Since(use.atMs, nowMs) < Since(latest->atMs, nowMs)))
                latest = &use;
    return latest;
}

constexpr bool OfRace(PlayerRace asked, std::uint8_t race)
{
    bool const horde = race == Orc || race == Undead || race == Tauren || race == Troll || race == BloodElf;
    switch (asked)
    {
        case AnyRace:
            return true;
        case HordeRaces:
            return horde;
        case AllianceRaces:
            return !horde;
        default:
            return race == asked;
    }
}

constexpr bool Fits(ToolRow const& row, Enemy const& enemy)
{
    return (row.playerClass == AnyClass || row.playerClass == enemy.playerClass) && OfRace(row.race, enemy.race) &&
           row.level <= enemy.level && !(enemy.arena && row.spell == 633);  // Lay on Hands, 20 minutes
}

// The interrupts a player presses himself at one enemy: what a cast broken off on purpose can draw. No stun, no pet's,
// no charge and no silence around its caster
constexpr bool IsKick(std::uint32_t firstRank)
{
    switch (firstRank)
    {
        case 6552:   // Pummel
        case 72:     // Shield Bash
        case 34490:  // Silencing Shot
        case 1766:   // Kick
        case 15487:  // Silence
        case 47528:  // Mind Freeze
        case 47476:  // Strangulate
        case 57994:  // Wind Shear
        case 2139:   // Counterspell
            return true;
        default:
            return false;
    }
}

// Whether the bot has in mind that the enemy used one of its kicks within the window
inline bool KickedWithin(Record const* record, std::uint32_t nowMs, std::uint32_t windowMs)
{
    if (record)
        for (Use const& use : record->uses)
            if (use.tool != NO_TOOL && use.state != UseState::Reset && use.state != UseState::Forgotten &&
                Since(use.atMs, nowMs) <= windowMs && IsKick(TOOLS[use.tool].spell))
                return true;
    return false;
}

// A clock of the table as the bot has it in mind for this use
constexpr std::uint32_t ClockMs(std::uint16_t clockS, Use const& use)
{
    return clockS * MS / 100 * static_cast<std::uint32_t>(100 - use.offPct);
}

// Whether its own use keeps it on its cooldown for sure: seen within its shortest clock
constexpr bool OnCooldown(ToolRow const& row, Use const* use, std::uint32_t nowMs)
{
    return use && use->state == UseState::Running && Since(use->atMs, nowMs) < ClockMs(row.shortestS, *use);
}

// The clock that a tool's use starts for the others of its group
struct SharedClock
{
    std::uint32_t spell = 0;
    std::uint8_t group = 0;
    std::uint16_t shortestS = 0;
    std::uint16_t longestS = 0;
};

// By the categories of Spell.dbc; the first group by spell_linked_spell
constexpr std::array SHARED = {
    SharedClock{42292, 1, 45, 45},                                   // the medallion
    SharedClock{7744, 1, 45, 45},                                    // Will of the Forsaken
    SharedClock{1499, 2, 24, 30},    SharedClock{60192, 2, 24, 30},  // Freezing Trap and Arrow
    SharedClock{13809, 2, 24, 30},                                   // Frost Trap
    SharedClock{1719, 3, 12, 12},    SharedClock{871, 3, 12, 12},    // Recklessness, Shield Wall
    SharedClock{20230, 3, 12, 12},                                   // Retaliation
    SharedClock{6552, 4, 10, 10},    SharedClock{72, 4, 12, 12},     // Pummel, Shield Bash
    SharedClock{16979, 5, 15, 15},   SharedClock{49376, 5, 15, 15},  // Feral Charge, bear and cat
    SharedClock{16166, 6, 150, 180},                                 // Elemental Mastery
    SharedClock{16188, 6, 96, 120},                                  // Nature's Swiftness, the shaman's
};

constexpr SharedClock const* SharedOf(std::uint32_t spell)
{
    for (SharedClock const& shared : SHARED)
        if (shared.spell == spell)
            return &shared;
    return nullptr;
}

// How long a tool yet is not to be had, by its shortest and by its longest clock; both 0: it is ready
struct Left
{
    std::uint32_t earliestMs = 0;
    std::uint32_t latestMs = 0;

    constexpr void Add(Use const& use, std::uint16_t shortestS, std::uint16_t longestS, std::uint32_t nowMs)
    {
        if (use.state == UseState::Reset || use.state == UseState::Forgotten)
            return;
        std::uint32_t const since = Since(use.atMs, nowMs);
        std::uint32_t const shortest = use.state == UseState::Running ? ClockMs(shortestS, use) : 0;
        std::uint32_t const longest = ClockMs(longestS, use);
        earliestMs = std::max(earliestMs, shortest > since ? shortest - since : 0);
        latestMs = std::max(latestMs, longest > since ? longest - since : 0);
    }
};

// By what else keeps it back than its own use: a shown aura that forbids it, and a use that started its clock too.
// `onMate`: it may also go to a mate, whom the owner's own auras do not concern
inline Left HeldBack(Record const& record, std::uint8_t tool, bool onMate, std::uint32_t nowMs)
{
    std::uint32_t const spell = TOOLS[tool].spell;
    Left left;
    if (!onMate || (spell != 1022 && spell != 633))
        for (std::size_t i = 0; i < SHUTTERS.size(); ++i)
        {
            std::uint32_t const since = Since(record.shuts[i].atMs, nowMs);
            if (since < record.shuts[i].forMs && Shuts(SHUTTERS[i], spell))
            {
                left.earliestMs = std::max(left.earliestMs, record.shuts[i].forMs - since);
                left.latestMs = std::max(left.latestMs, left.earliestMs);
            }
        }
    if (SharedClock const* const own = SharedOf(spell))
        for (Use const& use : record.uses)
            if (use.tool != NO_TOOL && use.tool != tool)
                if (SharedClock const* const other = SharedOf(TOOLS[use.tool].spell);
                    other && other->group == own->group)
                    left.Add(use, other->shortestS, other->longestS, nowMs);
    return left;
}

inline Left LeftOf(Record const* record, std::uint8_t tool, bool onMate, std::uint32_t nowMs)
{
    if (!record)
        return {};
    Left left = HeldBack(*record, tool, onMate, nowMs);
    if (Use const* const use = UseOf(record, tool))
        left.Add(*use, TOOLS[tool].shortestS, TOOLS[tool].longestS, nowMs);
    return left;
}

// What the enemy has, may have ready, and has spent, a mask of kinds each. No record: nothing was seen yet
struct Kinds
{
    std::uint32_t may = 0;
    std::uint32_t ready = 0;  // one of the kind may be back: for a danger
    std::uint32_t spent = 0;  // one was used and none of the kind can be back: for an opening
};

inline Kinds KindsOf(Enemy const& enemy, Record const* record, std::uint32_t nowMs)
{
    Kinds kinds;
    std::uint32_t used = 0;
    for (std::size_t i = 0; i < TOOLS.size(); ++i)
    {
        ToolRow const& row = TOOLS[i];
        if (!Fits(row, enemy))
            continue;
        if (row.has == Has::Chosen && !(record && record->known.test(i)))
            continue;
        kinds.may |= row.kinds;
        if (LeftOf(record, static_cast<std::uint8_t>(i), true, nowMs).earliestMs)
            used |= row.kinds;
        else
            kinds.ready |= row.kinds;
    }
    kinds.spent = used & ~kinds.ready;
    return kinds;
}

// When a used tool of the kind is back, counted from now; earliest by the shortest clock, latest by the longest
struct Back
{
    bool known = false;  // one of the kind was seen
    std::uint32_t earliestMs = 0;
    std::uint32_t latestMs = 0;
};

// The first of the kind to come back
inline Back BackOf(Record const& record, std::uint32_t kind, std::uint32_t nowMs)
{
    Back back;
    for (Use const& use : record.uses)
    {
        if (use.tool == NO_TOOL || use.state == UseState::Forgotten || !(TOOLS[use.tool].kinds & kind))
            continue;
        Left const left = LeftOf(&record, use.tool, true, nowMs);
        back.earliestMs = back.known ? std::min(back.earliestMs, left.earliestMs) : left.earliestMs;
        back.latestMs = back.known ? std::min(back.latestMs, left.latestMs) : left.latestMs;
        back.known = true;
    }
    return back;
}

// The form and the weapon everybody sees
enum class Form : std::uint8_t
{
    None,
    Animal,  // cat or bear
    Moonkin,
    Tree,
    Shadow,
    Travel  // travel form, ghost wolf: says nothing of the style
};

enum class Weapon : std::uint8_t
{
    Unknown,
    TwoHand,  // no staff
    TwoWeapons,
    Shield,
    Staff,
    OneHand
};

constexpr float DEEP_MANA = 3.5f;  // [E] as the targets plan's first guess (TargetRules::HEALER_MANA)

// A mana bar this much larger than what class and level give without gear: the enemy wears a caster's gear
constexpr bool DeepMana(std::uint32_t mana, std::uint32_t ungeared)
{
    return ungeared && static_cast<float>(mana) >= DEEP_MANA * static_cast<float>(ungeared);
}

struct Look
{
    Form form = Form::None;
    Weapon weapon = Weapon::Unknown;
    bool deepMana = false;
};

constexpr std::uint32_t Sum(std::array<std::uint8_t, SCHOOLS> const& counts)
{
    std::uint32_t sum = 0;
    for (std::uint8_t const count : counts)
        sum += count;
    return sum;
}

// Whoever healed a friend is a healer unless it does more damage than healing by a clear measure
constexpr std::uint32_t DAMAGE_OVER_HEAL = 2;  // [E]

inline Style StyleOf(Enemy const& enemy, Look const& look, Record const* record)
{
    switch (enemy.playerClass)
    {
        case Warrior:
        case Rogue:
        case DeathKnight:
            return Style::Melee;
        case Hunter:
        case Mage:
        case Warlock:
            return Style::Ranged;
        default:
            break;
    }
    if (look.form == Form::Animal)
        return Style::Melee;
    if (look.form == Form::Moonkin || look.form == Form::Shadow)
        return Style::Ranged;
    if (look.form == Form::Tree)
        return Style::Healer;

    std::uint32_t const heals = record && record->healedFriend ? Sum(record->healCasts) : 0;
    std::uint32_t const damages = record ? Sum(record->damageCasts) : 0;
    if (heals > 0 && damages <= DAMAGE_OVER_HEAL * heals)
        return Style::Healer;
    // Before the first cast the mana bar tells: a priest that deals damage and a druid that casts wear their form
    if (enemy.playerClass == Priest)
        return damages > 0 ? Style::Ranged : look.deepMana ? Style::Healer : Style::Unknown;
    if (enemy.playerClass != Druid && (look.weapon == Weapon::TwoWeapons || look.weapon == Weapon::TwoHand))
        return Style::Melee;
    if (enemy.playerClass == Druid && damages == 0 && look.deepMana)
        return Style::Healer;
    // a druid with a cat's or bear's two-hander casts a little between two forms: it stays open
    if (enemy.playerClass == Druid && look.weapon == Weapon::TwoHand)
        return Style::Unknown;
    if (enemy.playerClass == Shaman || enemy.playerClass == Druid)
        return damages > 0 ? Style::Ranged : Style::Unknown;
    // a paladin with a shield: a healer or a protector
    return look.deepMana ? Style::Healer : Style::Unknown;
}

constexpr std::uint8_t PHYSICAL = 1;
constexpr std::uint8_t MAGIC = 2;

// How its damage comes: PHYSICAL, MAGIC or both. By its class, then by what was seen
inline std::uint8_t HurtsOf(Enemy const& enemy, Look const& look, Record const* record)
{
    switch (enemy.playerClass)
    {
        case Warrior:
        case Rogue:
        case Hunter:
            return PHYSICAL;
        case Mage:
        case Warlock:
        case Priest:
            return MAGIC;
        case DeathKnight:
        case Paladin:
            return PHYSICAL | MAGIC;
        default:
            break;
    }
    if (look.form == Form::Animal)
        return PHYSICAL;
    if (look.form == Form::Moonkin || look.form == Form::Tree)
        return MAGIC;
    Style const style = StyleOf(enemy, look, record);
    if (style == Style::Ranged || style == Style::Healer)
        return MAGIC;
    return PHYSICAL | MAGIC;
}

// What the bot sees of an enemy player's movement and state, for a snare
struct Mover
{
    Style style = Style::Unknown;
    bool onBot = false;  // it has the bot selected
    bool moving = false;
    bool slowed = false;  // a snare, a root or a stun holds it now
    bool sheds = false;
    float yards = 0.0f;
};

constexpr float NEARS_YARDS = 25.0f;   // [E] from here a melee player arrives within a few seconds
constexpr float ESCAPES_YARDS = 5.0f;  // melee reach

// A melee player that comes for a bot who fights from afar
constexpr bool ToSnare(Mover const& mover)
{
    return mover.style == Style::Melee && mover.onBot && !mover.slowed && !mover.sheds && mover.yards <= NEARS_YARDS;
}

// One who fights from afar and leaves the reach of a bot who fights in melee
constexpr bool ToCatch(Mover const& mover)
{
    return (mover.style == Style::Ranged || mover.style == Style::Healer) && !mover.slowed && !mover.sheds &&
           (mover.moving || mover.yards > ESCAPES_YARDS);
}

constexpr float KILL_HEALTH = 40.0f;   // [E] below it the kill is nearer than an empty mana bar
constexpr float DRAIN_MANA = 15.0f;    // [E]

// A healer whose mana is worth more than its health
constexpr bool ToDrain(Style style, float healthPct, float manaPct)
{
    return style == Style::Healer && healthPct >= KILL_HEALTH && manaPct >= DRAIN_MANA;
}

constexpr std::int32_t WEAKENED_PCT = -40;  // [E] the strikes and the poison that halve heals; lesser marks leave room

// A player whose heals are worth weakening: one of its side heals, and nothing weakens them yet
constexpr bool ToWeaken(bool healerAmong, std::int32_t healingPct) { return healerAmong && healingPct > WEAKENED_PCT; }

// Who lives by its casts
constexpr bool LivesByCasts(Style style, std::uint8_t hurts)
{
    return style == Style::Healer || (style == Style::Ranged && (hurts & MAGIC));
}

// What a shield an enemy shows does to what is cast at it, a mask
enum Shield : std::uint8_t
{
    Deflects = 1 << 0,  // from the front: spells and shots
    Reflects = 1 << 1,  // spells at it alone go back to their caster
    Repels = 1 << 2,    // spells miss it
    Soaks = 1 << 3      // takes up most of a spell, lets no lasting effect through
};

// A spell or a shot of the bot
struct Shot
{
    bool magic = false;     // else a shot; blows are another matter
    bool straight = false;  // no reflection takes it: an area, an ability
    bool behind = false;    // the enemy cannot see the bot, or it is stunned
    bool sure = false;      // it cannot miss
    bool strips = false;    // it removes a buff or stops a cast: no shell takes that up
};

constexpr std::int32_t SHIELD_SHARE_PCT = 60;  // [E] a weaker one is no reason to hold a spell

// Whether the shot is wasted on the shields
constexpr bool TurnsAway(std::uint8_t shields, Shot const& shot)
{
    std::uint8_t stops = 0;
    if (!shot.behind && !shot.sure)
        stops |= Deflects;
    if (shot.magic && !shot.straight)
        stops |= Reflects;
    if (shot.magic && !shot.sure)
        stops |= Repels;
    if (shot.magic && !shot.strips)
        stops |= Soaks;
    return (shields & stops) != 0;
}
}  // namespace EnemyPictureRules

#endif
