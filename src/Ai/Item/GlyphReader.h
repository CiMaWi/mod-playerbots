/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GLYPHREADER_H
#define _PLAYERBOT_GLYPHREADER_H

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "GlyphRules.h"

class Player;
class PlayerbotAI;

// The glyphs a random bot's talent groups lack (economy EC62b, EC.27): GlyphRules.h over the game's data, worked out
// on the world thread and kept per bot, so the buff strategy's read and the item usage (map threads) only look it up
namespace GlyphReader
{
constexpr std::size_t GROUPS = 2;                                    // the main group, the PvP group
using Missing = std::array<std::vector<GlyphRules::Place>, GROUPS>;  // GlyphRules::Missing, per group

// The glyph slots of each talent group the bot has, read from the talent packet the client gets (the core shows only
// the active group's). The bot's map thread, or the world thread while the map threads wait
std::vector<GlyphRules::Slots> SlotsOf(Player* bot);

// World thread: the bot's answer worked out now and kept. Called at the login, a swap of the talent group, and for
// every online random bot once per 300 s (Loadout::UpdateBuyPicks). Not for a bot that is no random bot
void Refresh(Player* bot);
// The bot's map thread, or the world thread while the map threads wait: what a factory pass puts into the empty slots
// of the random bot's active group: the same ranking a bot buys by, so a listed glyph above its level or without its
// spell gives its slot to the next one of the list
std::vector<GlyphRules::Place> Granted(Player* bot);
// Any thread: Refresh now on the world thread, else at its next update (a glyph went in, a level, a new spec)
void RefreshSoon(Player* bot);
// The bot's logout: its answer dropped
void Forget(std::uint32_t guid);

// Any thread: what the last Refresh kept, null before one
std::shared_ptr<Missing const> MissingOf(std::uint32_t guid);

// The bot's map thread, or the world thread while the map threads wait: what the bot would buy now (GlyphRules::WantsOf
// over the kept answer), at its earning rate, without what its bags, bank and mail hold (the caller read the mail's
// units). None for a bot that uses no item on its own, before the first Refresh and without the reference table
std::vector<GlyphRules::Want> WantsOf(PlayerbotAI* botAI);
// The same threads: whether the bot knows a recipe that makes the glyph; it makes its own and buys none (EC62c)
bool Makes(Player* bot, std::uint32_t item);

// The bot's map thread: what a glyph item in its bags is for, against the active group's slots now; none before the
// first Refresh
std::optional<GlyphRules::HeldAnswer> AnswerOf(Player* bot, std::uint32_t item);
// The bot's map thread: the glyph stays in the bags (a group lacks it, or a random bot has no answer yet)
bool Keeps(Player* bot, std::uint32_t item);
}  // namespace GlyphReader

#endif
