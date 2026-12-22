/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_SCENE_H
#define _PLAYERBOT_SCENE_H

#include <atomic>
#include <string>
#include <string_view>
#include <vector>

#include "Define.h"

class ChatHandler;
class Player;
class PlayerbotAI;

// The scene's recording (awareness-3 AT3a, PLAN §3.6): for each watched bot (BotWatch, at most 16) two frames a second
// of what a human in its place would see (SceneFormat.h), the last five minutes in a ring. At `wlog mark` and
// `playerbots watch scene` the ring is copied on the world thread and the world log's writer thread formats and writes
// it to `<store>/scenes/<session>/<utc>-<bot>[-<name>].jsonl`. Nothing runs while no bot is watched or the world log is
// off. Threads: rings are made, freed and copied only on the world thread while no map update runs; a bot's map thread
// only fills its own ring's next frame.
// A player (AT3b), who has no bot AI: from `.playerbots scene me start` to `stop` (at most thirty minutes, a logout
// ends it too) the same frames with the player as the subject, the AI's inputs neutral and the fields of a bot's
// decisions empty; written as `<utc>-player[-<name>].jsonl`, a `wlog mark` writes a piece and the recording goes on.
// Nothing acts on the player: the frames only read it and the world. Same threads as a bot's ring
namespace Scene
{
// True while a ring exists; written on the world thread (Follow), one relaxed load per bot update
extern std::atomic<bool> anyScene;

inline bool Any() { return anyScene.load(std::memory_order_relaxed); }

// The bot's map thread (PlayerbotAI::UpdateAI): a frame into its ring when one is due; PerfMonitor `watch scene`
void Sample(PlayerbotAI* botAI, Player* bot);
// World thread, no map update runs (BotWatch::Update): a ring for each watched bot's guid counter, the others freed;
// a bot watched again starts an empty ring
void Follow(std::vector<uint32> const& bots);
// World thread: the bot's ring copied and queued to the writer under `name`; the reply (frames and file, or why none)
std::string Write(Player* bot, std::string_view name);

// True while a player records; written on the world thread, one relaxed load per player update
extern std::atomic<bool> anyPlayer;

inline bool AnyPlayer() { return anyPlayer.load(std::memory_order_relaxed); }

// The player's map thread (OnPlayerAfterUpdate, a player without a bot AI): a frame when one is due; `now` (the
// death hook, on the thread that killed it) takes the frame at once; PerfMonitor `scene player`
void SamplePlayer(Player* player, bool now = false);
// World thread: the player's recording starts (the stage's try, AU42; the command's start); empty, or why not
std::string StartPlayer(Player* player);
// World thread: the recording written to `file` (a whole path) and ended; false when nothing is written (no recording
// or no frame); `reply` says what was written or why not
bool StopPlayer(Player* player, std::string const& file, std::string& reply);
// World thread: a recording that reached thirty minutes is written and ends
void UpdatePlayers();
// World thread, before a logout: the player's recording is written (named logout) and ends
void OnLogout(Player* player);
// World thread, `wlog mark`: the marker's own recording written as a piece named `name`, it goes on; "; scene me: ..."
// or empty when the marker records nothing
std::string MarkPiece(Player* marker, std::string_view name);
// `.playerbots scene me|<character> start|stop [<name>]`: a character's name only for a game master or the console
bool HandleCommand(ChatHandler* handler, char const* args);
}  // namespace Scene

#endif
