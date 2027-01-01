/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ENEMYPICTURE_H
#define PLAYERBOTS_ENEMYPICTURE_H

#include "Define.h"
#include "EnemyForesightRules.h"
#include "EnemyHabitRules.h"
#include "EnemyPictureRules.h"
#include "ObjectGuid.h"

class Aura;
class Player;
class PlayerbotAI;
class Spell;
class SpellInfo;
class Unit;

// Class matchups VM2: what a bot knows about an enemy player, from what the server showed it. The only code that
// touches the enemy for it: what is shown now (form, weapon, buffs, the running cast) is read when asked, what was
// seen before is noted at the cast. Nothing hidden is read: no talent, cooldown, power or AI of the enemy. Everything
// runs on the enemy's map thread. An enemy the bot is not shown now still answers from what was seen
namespace EnemyPicture
{
// The match or the map the memory belongs to; another one starts empty
struct Place
{
    uint32 mapId = 0;
    uint32 instanceId = 0;
    bool running = false;  // a match after its doors opened, always true elsewhere

    bool operator==(Place const&) const = default;
};

// The enemy players of the fight taken together
struct Crowd
{
    uint32 may = 0;           // the kinds of tool any of them has, spent or not; 0: no enemy player near
    uint32 ready = 0;         // the kinds any of them may have ready
    bool casters = false;     // one of them lives by its casts
    bool healers = false;     // one of them heals
    uint32 fearableOnMe = 0;  // the styles (StyleBit) of those on the bot in reach that show nothing that stops a fear
};

// The latest big damage cooldown an enemy who has the bot selected shows, by what the bot noticed (pvp-2 VZ10); kept
// for a moment
struct ShownBurst
{
    ObjectGuid enemy;  // empty: none
    uint32 atMs = 0;
    uint8 hurts = 0;        // as HurtsOf
    uint32 answeredBy = 0;  // the spell of the defence that took it; 0: none yet
};

struct Store
{
    Place place;
    EnemyPictureRules::Memory memory;
    uint32 forgotMs = 0;  // when what the bot's skill cannot keep was last dropped from it
    uint32 shownMs = 0;   // when the bot last looked at what its target shows
    // The answers the tables ask every tick, kept for a moment: of the last enemy asked about, and of all of them
    ObjectGuid kindsOf;
    uint32 kindsMs = 0;
    EnemyPictureRules::Kinds kinds;
    bool aroundKnown = false;
    uint32 aroundMs = 0;
    Crowd around;
    bool burstKnown = false;
    uint32 burstMs = 0;
    ShownBurst burst;
    uint32 chaseMs = 0;            // when the bot last watched who comes after it
    EnemyHabitRules::Book habits;  // how its enemies play: of no place, kept while the bot is logged in
};

// A cast went off. Before its effects (OnPlayerSpellCast): a spell that hides its caster, seen while it still is.
// After them (AllSpellScript::OnSpellCast): every other cast of a player or its pet, and the lock of an interrupt
void OnSpellGo(Player* caster, Spell const* spell);
void OnSpellCast(Spell const* spell, Unit* caster);
// An aura came on a player or left it: one that forbids it some of its tools, or a buff whose end starts a clock
void OnAuraShown(Player* wearer, Aura const* aura, bool ends);
// A stun landed on a player
void OnStun(Player* victim, Aura const* aura);
// A player died: what its enemies saw it leave unused
void OnDeath(Player* dead);

// Whether the server shows the enemy to the bot now
bool Shown(Player* bot, Unit* enemy);

// The kinds of tool (EnemyPictureRules::Tool) an enemy player has, may have ready, and has spent. Creatures and pets:
// nothing
EnemyPictureRules::Kinds KindsOf(PlayerbotAI* botAI, Unit* enemy);
// When a tool of the kind seen used is back
EnemyPictureRules::Back BackOf(PlayerbotAI* botAI, Unit* enemy, uint32 kind);
// Whether the enemy can answer with a tool of the kinds now, by what the bot saw, still remembers and expects of its
// class and talents: all of it by the bot's skill (EnemyForesightRules.h). For a choice with a purpose: is its way out
// spent, for how long, can it press it under this control, can it protect another one
EnemyPictureRules::Foresight Foresee(PlayerbotAI* botAI, Unit* enemy, EnemyPictureRules::Ask const& ask);
// Per tool, the controls under which its owner can still press it
EnemyPictureRules::UnderMasks const& UnderMasks();
// The kinds of control that what the enemy shows now keeps off; it says nothing of diminishing returns
uint32 ImmuneTo(PlayerbotAI* botAI, Unit* enemy);
// Whether a shield that the enemy player shows, and that the bot has had the time to see, wastes this spell of the
// bot's
bool TurnsAway(PlayerbotAI* botAI, Unit* enemy, SpellInfo const* info);
// How many clocks the bot can watch, for how long and how exactly
EnemyPictureRules::Mind MindOf(PlayerbotAI* botAI);
EnemyPictureRules::Style StyleOf(PlayerbotAI* botAI, Unit* enemy);
// EnemyPictureRules::PHYSICAL, MAGIC or both; 0 for a creature
uint8 HurtsOf(PlayerbotAI* botAI, Unit* enemy);
// The burst shown on the bot (ShownBurst)
ShownBurst& BurstOn(PlayerbotAI* botAI);
// Whether the bot has in mind that the enemy used an interrupt of its own at one target within the window
bool KickedWithin(PlayerbotAI* botAI, Player const* enemy, uint32 windowMs);
// The schools locked by an interrupt the bot saw, a mask
uint8 LockedSchools(PlayerbotAI* botAI, Unit* enemy);
// How long an interrupt yet locks all of the schools of the bot itself; 0: one of them is free
uint32 OwnLockMs(Player const* bot, uint8 schools);

// How the enemy tends to play, by what the bot itself was shown in this and earlier fights (EnemyHabitRules.h); as
// anybody for a creature, for one hardly met and for one who plays like most
EnemyHabitRules::Tendency TendencyOf(PlayerbotAI* botAI, Unit* enemy, EnemyHabitRules::Habit habit);
EnemyHabitRules::Moments MomentsOf(PlayerbotAI* botAI, Unit* enemy, EnemyHabitRules::Habit habit);

struct Heals
{
    bool friendSeen = false;  // healed another one, at any time of the match
    bool seen = false;        // a heal was seen at all: the two below hold
    uint32 agoMs = 0;
    ObjectGuid receiver;
};
Heals HealsSeen(PlayerbotAI* botAI, Unit* enemy);

// Its cast bar, when it is shown
struct Cast
{
    SpellInfo const* info = nullptr;  // null: none
    uint32 castMs = 0;
    uint32 elapsedMs = 0;
    ObjectGuid target;
};
Cast RunningCast(PlayerbotAI* botAI, Unit* enemy);

// Whether it shows a form or a buff that sheds roots and snares
bool Sheds(PlayerbotAI* botAI, Unit* enemy);
// Of the enemies shown within 40 yd, and for what they may have ready those out of sight whose cast was seen a moment
// ago. Kept for a moment
Crowd Around(PlayerbotAI* botAI);
// Whether an enemy player is known to heal, by what the bot saw of it in this match, also long ago
bool HealerMet(PlayerbotAI* botAI);

// The current target in the tables' words (EnemyPictureRules): false for a creature, none, or one that is not shown
bool ToSnare(PlayerbotAI* botAI, Unit* target);
bool ToCatch(PlayerbotAI* botAI, Unit* target);
bool ToDrain(PlayerbotAI* botAI, Unit* target);
bool LivesByCasts(PlayerbotAI* botAI, Unit* target);
bool ToWeaken(PlayerbotAI* botAI, Unit* target);

// Whether a fear around the bot of this spell's radius would send an enemy player, or a creature on the bot that is no
// player's pet, away. True where no players fight: there the rows alone decide
bool FearReaches(PlayerbotAI* botAI, uint32 spellId);

// Whether an enemy's cast runs that is worth a grounding totem, which costs the standing air totem and two global
// cooldowns: a control at one unit of the bot's party near it, far enough from its end for the totem to stand
bool CastToGround(PlayerbotAI* botAI);
}  // namespace EnemyPicture

#endif
