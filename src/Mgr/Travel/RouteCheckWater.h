/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ROUTECHECKWATER_H
#define PLAYERBOTS_ROUTECHECKWATER_H

// `playerbots route check water` (water movement, WM5): does the server agree with a map tile's water boxes?
// - `<folder> <MMMXXYY>... [seed=N]`: reads <folder>/<tile>.mwater (the hub's tools/nav/water-boxes.js; not the
//   server's data folder) and asks per tile 2,000 cell centres inside boxes and 2,000 outside them, in boxes' columns,
//   of the server's water rule, and 500 open lines inside the boxes of its line of sight and its terrain height.
//   Writes <LogsDir>/route-check-water-<time>.tsv: every disagreement, a summary per tile and `# complete`.
// - `line <file>`: lines `map x1 y1 z1 x2 y2 z2`; per line the sight on it and at a swimmer's radius left, right,
//   above and below it, into <LogsDir>/route-check-water-lines-<time>.tsv.
// - `status`, `stop`.
// Game object models are not spawned on the maps asked and so not seen.
// Read only (SEC_GAMEMASTER); runs on the world thread in slices (it creates the grids it asks, instance maps' base
// maps too), so use it on a lab without bots. From a session the call is queued to the world thread.

class ChatHandler;

namespace RouteCheckWater
{
bool HandleWaterCommand(ChatHandler* handler, char const* args);
}  // namespace RouteCheckWater

#endif
