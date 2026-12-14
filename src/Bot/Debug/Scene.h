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

class Player;
class PlayerbotAI;

// The scene's recording (awareness-3 AT3a, PLAN §3.6): for each watched bot (BotWatch, at most 16) two frames a second
// of what a human in its place would see (SceneFormat.h), the last five minutes in a ring. At `wlog mark` and
// `playerbots watch scene` the ring is copied on the world thread and the world log's writer thread formats and writes
// it to `<store>/scenes/<session>/<utc>-<bot>[-<name>].jsonl`. Nothing runs while no bot is watched or the world log is
// off. Threads: rings are made, freed and copied only on the world thread while no map update runs; a bot's map thread
// only fills its own ring's next frame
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
}  // namespace Scene

#endif
