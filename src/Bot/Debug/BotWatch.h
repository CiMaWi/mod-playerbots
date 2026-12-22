/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_BOTWATCH_H
#define _PLAYERBOT_BOTWATCH_H

#include <functional>
#include <string>
#include <string_view>

#include "Define.h"

class ChatHandler;
class Player;
class PlayerbotAI;
class Unit;

namespace EventLog
{
enum class EventType : uint8_t;
}

namespace WorldLogFormat
{
struct DecisionRow;
}

// The watch (questing WQ53, decision WQ.54): every real player in the world watches one named bot. Once a second the
// player's camera is put on the bot and its body kept near it, the player's level, money, items and quest log are made
// the bot's, its health and power bar show the bot's kind and share, and what the bot does and why is said to the
// player in plain words, made from its decision rows (WatchWords.h, test tools TT25), each sentence also a "[Watch]"
// line of Playerbots.log. A test tool for test characters on test servers: it changes the watching character freely and
// restores nothing. The login watch (global progression
// GP38, Playerbots.Watch.OnLogin, on only on worlds): without a named bot, each real player entering the world watches
// an online bot of its own race and class (none: a normal login), the next one on "playerbots watch next".
namespace BotWatch
{
// World thread, once per world tick (no map update runs); returns at once while no bot is watched
void Update(uint32 diff);
// Any thread: a decision row as it is written; kept for the watchers when it is the watched bot's
void NoteDecision(WorldLogFormat::DecisionRow const& row);
// Any thread: an event as it is written; the watched bot's order ends, dangers and failed legs are said (AT2a)
void NoteEvent(Player const* bot, EventLog::EventType type, std::string_view source, uint32 id);
// Any thread: a fight the bot did not choose opened on it (it has no decision row)
void NoteAttacked(Player const* bot, Unit const* attacker);
// "playerbots watch <bot>|off", without a word the state; "why [<bot>]": a watched bot's goal, status, order,
// trip, steering and last five decisions (AT2b); "scene [<bot>] [<name>]": its last five minutes to a file (Scene.h)
bool HandleCommand(ChatHandler* handler, char const* args);
// "playerbots watch next [<watcher>]": the login watch's next bot of the player's race and class (a watcher named by
// the console or a game master)
bool HandleNextCommand(ChatHandler* handler, char const* args);
// Any thread: the player is a watcher this tick (its level, items and quests are a bot's copy; the world log and the
// starters leave it out)
bool IsWatcher(Player const* player);
// The watcher's map thread, after each of its updates: a watcher's health and power go back to what the last mirror
// set, so its own regeneration does not move them between two mirrors; for any other player one relaxed load
void HoldVitals(Player* player);
// The order as `watch why` names it: "<order word>, quest <id> <title>", the quest the executor picked last (before
// its first pick the order's first expected one); empty without an order or a quest. On the bot's map thread or the
// world thread
std::string OrderText(PlayerbotAI* botAI);
// Any thread: the watched bot's kept decision rows (`watch why`'s last five) after `afterSeq`, a running number (0:
// before the first), oldest first, each to `take`; afterSeq becomes the newest taken (a scene's frame takes each once)
void DecisionsAfter(uint32 bot, uint32& afterSeq,
                    std::function<void(std::string_view kind, std::string const& choice, std::string const& reason,
                                       float value)> const& take);
// World thread: the bot this player watches, the command's bot, else its login watch's; null when none is online
Player* WatchedBotOf(Player const* watcher);
}  // namespace BotWatch

#endif
