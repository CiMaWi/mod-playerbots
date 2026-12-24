/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_REACTIONKEYS_H
#define PLAYERBOTS_REACTIONKEYS_H

#include <optional>

#include "Define.h"
#include "Reaction.h"

class Player;
class PlayerbotAI;
class Unit;

// The keys of what a player in the bot's seat sees begin (Reaction.h), read from the game: which cast, aura or effect
// it is and when it started. No value where the bot sees none. A cast's or an aura's identity is never 0.
namespace ReactionKeys
{
// The unit's cast bar, else its channel (its start from the base duration: a hasted channel looks a little older)
std::optional<SkillReaction::Key> OnCast(Unit const* caster, uint32 nowMs);
// The aura a dispel of these types (bits of DispelType) is for: one whose answer is due (DueDispel), else of the worst
// tier (DispelRules) the oldest
std::optional<SkillReaction::Key> OnDispel(PlayerbotAI* botAI, Unit* unit, uint32 dispelMask, uint32 nowMs);
// The aura of these types on the unit whose answer is due: the hand is on its way, and a worse one that lands now has
// its own reaction before it. Its identity is asked too: the same spell put on again is another aura
std::optional<SkillReaction::Key> DueDispel(PlayerbotAI* botAI, Unit const* unit, uint32 dispelMask, uint32 nowMs);
// What another unit put on this one to hold it: a loss of control before a root, a root before a silence, that before a
// slow, the oldest of its kind. movementOnly: roots and slows alone
std::optional<SkillReaction::Key> OnHold(Unit const* unit, bool movementOnly, uint32 nowMs);
// The friend's health, or the bot's own: the hit that brought it into its band where the friend is a bot, else the
// first look (BotReactions::FirstLook). A hit too long ago for the bot to have waited for it counts as now (Reaction.h,
// DateOf)
SkillReaction::Key OnHealth(Unit const* patient, uint32 firstLookMs);
// The answer to an aura the bot saw is due and the aura is still there: whoever asks for it at intervals asks now
// (LookAtAuras). Ends the due events of auras that are gone
bool AuraDue(PlayerbotAI* botAI, uint32 nowMs);
// The same, or a friend has a new aura the bot has not looked at yet (BotEvents::AllyAura)
bool LookAtAuras(PlayerbotAI* botAI, uint32 nowMs);
// What is left of the bar OnCast names, 0 for none
uint32 BarLeftMs(Unit const* caster);
// How often such a question is asked anew without a reason: in a match's combat as often as the bot may check, for an
// aura left lying (out of reach, another bot's claim) calls no one; else every intervalMs
uint32 AuraIntervalMs(PlayerbotAI* botAI, uint32 intervalMs);
// The ground effect that has hurt the bot the longest (a trap or a trigger creature has no visible start)
std::optional<SkillReaction::Key> OnGround(Player const* bot, uint32 nowMs);
}  // namespace ReactionKeys

#endif
