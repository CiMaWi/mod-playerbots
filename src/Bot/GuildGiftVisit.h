/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GUILDGIFTVISIT_H
#define _PLAYERBOT_GUILDGIFTVISIT_H

#include <memory>
#include <optional>
#include <vector>

#include "AuctionIndexRules.h"
#include "AuctionLineTypes.h"
#include "Define.h"
#include "GuildGiftRules.h"

class Player;

namespace BankMail
{
struct AuctionVisitData;
}

namespace UpkeepNeeds
{
struct NeedList;
}

// A member's part in the gifts among guildmates (rules GuildGiftRules.h) at its auction visit: what it tells the guild
// book, which picks the sponsor (GuildBook::AskGift), and what it buys as one. On the bot's own thread
namespace Guilds
{
// The copper the bot misses for its first riding rank and mount goes to the book (GuildBook::PushGiftWord): a new ask,
// or less than its open gift of gold holds. `needs`: its needs list, read now
void TellMountGold(Player const* bot, UpkeepNeeds::NeedList const& needs);
// It is in a bot guild, has no gift open, and its last one is long enough ago
bool MayAskForGift(Player const* bot);
// Near the end of the visit, with what it could not buy. `wanted`: its lines of bags and gear; a line without a lot in
// the house, or that it can pay, is passed over. The one it wants most goes to the book
void AskForGift(Player const* bot, AuctionIndex::Snapshot const& index, uint8 houseId,
                std::vector<AuctionRules::BuyLine> const& wanted, uint64 spendable);
// The persons a gift may go to, as the guild book last published them; empty before that
std::shared_ptr<std::vector<GuildGiftRules::GiftPerson> const> GiftPersons();
// Near the end of the visit, of a bot that knows a person of its guild well: what of this house adds to what the
// person wears goes to the book, else a `none` row under the person. `spare`: as TellSpareGold's
void LookForPersonGifts(Player const* bot, AuctionIndex::Snapshot const& index, uint8 houseId, uint64 spare);
// At the end of the visit: the copper above what its own needs keep
void TellSpareGold(Player const* bot, uint64 spare);

// A buyout for a gift the bot is to give; copper
struct GiftBuyout
{
    uint32 item = 0;
    uint32 auction = 0;
    uint32 price = 0;
    uint32 most = 0;  // what the order lets it cost
};

// The lot the bot, as a sponsor, buys on this visit, with the gold it has now. None without a gift to give, or once it
// has the thing in its bags or its mail. A gift that no lot of this house will do for is given up here. No line of the
// buy list (Planner::BuyListOf): those draw the bot into a trip and claim its gold, and nobody travels for a gift
std::optional<GiftBuyout> NextGiftBuyout(Player* bot, BankMail::AuctionVisitData const& visit,
                                         AuctionIndex::Snapshot const& index, uint8 houseId);
// The core took the buyout, or the mail of gold; copper without the postage
void NoteGiftPaid(Player const* bot, uint64 copper);
}  // namespace Guilds

#endif
