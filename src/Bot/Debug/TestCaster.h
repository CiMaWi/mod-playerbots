/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_TESTCASTER_H
#define PLAYERBOTS_TESTCASTER_H

#include "Define.h"

class ChatHandler;
class Player;
class PlayerbotAI;

// Casts and hits on order, for tests of what a bot does about them. A command posts on the world thread; the bot's map
// thread runs the order from the early block of PlayerbotAI::UpdateAI (BotWork::TestCast), so it goes on while the AI
// waits or is held (`route constraint <bot> passive|nodamage`).
//
// playerbots testcast <bot>[/<creature entry>] <spell> <target|-> <breakMs|0> <againMs> [n]
//   The bot, or a creature of the entry that stands before it (summoned once, hostile, held, hard to kill), casts the
//   spell n times (1) at the target (-: the caster's own selection; a creature: the bot), breaks each cast off breakMs
//   after its start (0: never) and begins the next againMs after the last one's end. Cost, cooldown, form and whether
//   the bot knows the spell do not count; range and sight do.
// playerbots testcast <bot> stop: ends the bot's casts and kills; its creatures go
// playerbots testkill <bot> <creature entry> <health> <n> <pauseMs>
//   The bot kills n such creatures (summoned as above, with that health) one after another: each stands there pauseMs
//   after the last one's death, once the bot is out of combat, and finds it fresh (full health and mana, no cooldown).
// playerbots testhurt <bot> <percent> [<enemy>|-]
//   The enemy (a player; -: the bot's own creature, else whoever attacks the bot) hits it for so much of its health.
//
// Every step is a line "TESTCAST ..." with getMSTime() stamps, the clock of the reaction trace (playerbots.reaction):
//   start caster <raw guid> target <raw guid> spell <id> cast <ms> at <ms>
//   gone ... why <done|break|stopped> after <ms> at <ms>      (stopped: by someone else, as an interrupt)
//   aura ... on at <ms> / aura ... off left <ms> at <ms>      (what the cast put on its target; left > 0: removed)
//   kill <bot> creature <n left> after <ms since it stood there> hurt <ms since its first wound> at <ms>
//   hurt <bot> by <raw guid> amount <n> health <percent> at <ms>
namespace TestCaster
{
bool HandleCastCommand(ChatHandler* handler, char const* args);
bool HandleHurtCommand(ChatHandler* handler, char const* args);
bool HandleKillCommand(ChatHandler* handler, char const* args);
// The bot's own map thread, while BotWork::TestCast is set
void Update(PlayerbotAI* botAI, Player* bot);
}  // namespace TestCaster

#endif
