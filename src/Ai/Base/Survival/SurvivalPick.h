/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_SURVIVALPICK_H
#define PLAYERBOTS_SURVIVALPICK_H

#include <string>
#include <string_view>

#include "AnswerRules.h"
#include "Define.h"
#include "ObjectGuid.h"

class Player;
class PlayerbotAI;
class SpellInfo;
class Unit;

// PvP survival (VR3): the game side of AnswerRules. The class table's Defensive rows and self-heals stay the one list
// of tools; the rows ask here in fights with players. The bot's map thread
namespace Survival
{
// What the spell is; a spell the core does not know: no tool
AnswerRules::Tool ToolOf(uint32 spellId);

// The physical share of the damage the bot or a member takes: measured, else what the classes of the players on it do
float PhysicalShare(PlayerbotAI* botAI, Player* player);

// The share of that damage the running protections of the bot take away, whoever cast them
float Protected(Player const* bot, float physicalShare);

// The players whose cast or weapon is at the bot now
uint32 PlayersOn(Player const* bot);

// Whether the small defences' arena rows stand (spec::IsSmallDefence) and a small defence answers a shown burst
// (pvp-2 VZ10, Tune.h def.sees)
bool SmallDefences(PlayerbotAI* botAI);
// Against players a mage's last mana is Ice Block's while that is ready and Hypothermia does not bar it: Mana Shield
// burns the mana to its end (VR18)
bool KeepsManaForIceBlock(Player* bot);

// The bot knows the spell, it does not cool, and the bot can pay for it
bool Ready(Player* bot, uint32 spellId);

// A spell the bot can press inside a hold of this aura type; holdSpellId: the hold's spell, which an immunity may lift
bool WorksIn(Player const* bot, uint32 spellId, uint32 hold, uint32 holdSpellId = 0);

// A stun, a fear, a silence or a locked school keeps the bot from pressing the spell now
bool HeldBack(Player const* bot, uint32 spellId);

// The seconds the bot lives once the tool works
float LiveAfter(PlayerbotAI* botAI, uint32 spellId, AnswerRules::Tool const& tool, float physicalShare);

// A big answer waits for the critical tier: early in an arena match
bool Saves(Player const* bot, AnswerRules::Tool const& tool);

enum class Use : uint8
{
    Flight  // on the run: only what is instant and neither roots nor stops the bot
};

struct Pick
{
    uint32 spellId = 0;  // 0: none
    ObjectGuid target;
    std::string_view reason;  // the row's action
    std::string source;       // the row, for the cast gate (CastSourceScope)
    uint32 atMs = 0;
};

// Whether a freeing tool is spent on what holds the bot in a fight with players (VR5, BreakRules). `frees`: the tool's
// mechanics; `cooldownMs`: until it could be used again. Writes a survive decision when the answer for a hold changes
bool BreaksFree(PlayerbotAI* botAI, uint64 frees, uint32 cooldownMs, bool awayOnly = false);

// The answers of the bot's table that are ready and fit the damage. hold: the control's aura type, 0 for none, and its
// spell
struct Answers
{
    bool selfTool = false;    // an instant one that works inside the hold
    bool selfAnswer = false;  // one that works once the bot is free, or the bot heals
    bool mateAnswer = false;  // a heal, a protection, a control or an interrupt for a mate
    bool mateTool = false;    // a protection
    uint32 selfSpell = 0;     // the first of selfTool
};
Answers ReadyAnswers(PlayerbotAI* botAI, uint32 hold, uint32 holdSpellId);

// VR6, KE.3: the mate the bot protects with this tool, against players and creatures; nullptr: none
Unit* MateToProtect(PlayerbotAI* botAI, uint32 spellId);

// Whether another saver is on the mate already, or another bot has just claimed him for one
bool SavedByAnother(PlayerbotAI* botAI, Unit const* mate);

// The bot pressed a tool for the mate: his other mates see it, and a decision row says it
void NoteProtects(PlayerbotAI* botAI, Unit* mate, std::string_view reason, std::string const& spell);

// The first Defensive or self-heal row of the bot's table that is due, ready and fits the use. It answers while the
// non-combat engine runs too. One answer per tick; it presses nothing
Pick PickFor(PlayerbotAI* botAI, Use use);
}  // namespace Survival

#endif
