/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_BOTKIND_H
#define _PLAYERBOT_BOTKIND_H

#include <cstdint>
#include <string_view>

class Player;
class PlayerbotAI;

// The bot-kind facts (rules in BotKindRules.h). The per-bot answers are PlayerbotAI::IsPersistentBot() and
// PlayerbotAI::KeepsPossessions(); these are the same answers for a site that holds only a Player*.
namespace BotKind
{
// A, the instance's role; one relaxed atomic, set at config load and ".reload config"
bool LivingWorld();

// Whether the population follows the targets (Playerbots.Population.FollowTargets in a living world): roster rotation
// and retirement; one relaxed atomic, set with A
bool FollowsTargets();

// Recomputes A and FollowsTargets from the role values; world thread
void LoadLivingWorld();

// False without an AI
bool IsPersistentBot(Player* bot);
bool KeepsPossessions(Player* bot);

// A random bot obeys no chat command from a non-GM other than itself (groups-2 GR.6, CompanyRules::CommandLevel); the
// definition is in BotKind.cpp beside PlayerbotAI::FindNewMaster, the master rule of the same kinds
bool RefusesCommand(Player* bot, Player* from);

// The one command a random bot takes from a non-GM (guilds WGU6b): "guild leave", whispered by the leader of the bot's
// guild. Cheap, on any thread
bool LeaderAsksLeave(Player* bot, Player* from, uint32_t type, std::string_view text);

// CompanyRules::StandsWithPerson for a bot, from its master and the cached kind of its group's purpose (GC5, GR.23):
// cheap, on any thread
bool StandsWithPerson(PlayerbotAI* botAI);

// BotKindRules::NoClientPlays for a character that is loading (PlayerScript::OnPlayerLoadFromDB): it needs no AI
bool NoClientPlays(Player const* player);
}  // namespace BotKind

#endif
