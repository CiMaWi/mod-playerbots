/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GUILDGIFTVISIT_H
#define _PLAYERBOT_GUILDGIFTVISIT_H

#include <vector>

#include "AuctionIndexRules.h"
#include "AuctionLineTypes.h"
#include "Define.h"

class Player;

// A member's part in the gifts among guildmates (rules GuildGiftRules.h) at its auction visit: what it tells the guild
// book, which picks the sponsor (GuildBook::AskGift). On the bot's own thread
namespace Guilds
{
// It is in a bot guild, has no gift open, and its last one is long enough ago
bool MayAskForGift(Player const* bot);
// Near the end of the visit, with what it could not buy. `wanted`: its lines of bags and gear; a line without a lot in
// the house, or that it can pay, is passed over. The one it wants most goes to the book
void AskForGift(Player const* bot, AuctionIndex::Snapshot const& index, uint8 houseId,
                std::vector<AuctionRules::BuyLine> const& wanted, uint64 spendable);
// At the end of the visit: the copper above what its own needs keep
void TellSpareGold(Player const* bot, uint64 spare);
}  // namespace Guilds

#endif
