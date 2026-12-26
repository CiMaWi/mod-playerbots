/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_BANKRULESINPUT_H
#define _PLAYERBOT_BANKRULESINPUT_H

#include <memory>

#include "AuctionRules.h"
#include "BankRules.h"

class Item;
class Player;
class PlayerbotAI;

// The live bags and bank as the plain inputs of BankRules.h. Runs on the bot's own map thread inside its AI update
// or on the world thread, only at login, from commands and at a bank visit: never per tick. Nothing here keeps an
// Item* past the call and nothing creates an Item.
namespace BankMail
{
// The bot's level, the horizon and the upgrade threshold
KeepBotIn BuildKeepBot(Player const* bot);
// The bags' and the bank's items with what the providers read (worth now, use worth, wearable, scores against the
// worn items), and the room in both
BankIn BuildBankIn(PlayerbotAI* botAI);
// Fills the bot's BankKnowledge from the bank's items: the kept list (the bank items the rule keeps now, by later
// worth), the free bank item slots and the due summary; and reads the carried keeps
void RefreshBankKnowledge(PlayerbotAI* botAI);
// The bag items the rule keeps for a later level, judged from the bags, the bank and the item answer's claims now. The
// one writer of BankKnowledge::carried, which it returns: whoever decides about the carried stacks (a sale, a listing,
// an errand's offer) reads them here. What stays stored is for the item usage, which is asked too often to judge the
// bags each time, and for display; a level-up, a bank visit and full bags renew it too. Only gear above the bot's
// level is read. Empty for a bot that does not keep its possessions.
// leaveOut: claims of the item answer that do not count (ItemAnswer::MaskOf). The guild bank's is the one asked for:
// what the bot would keep if nothing came from it (GuildBankRules::JudgeBags' facts); the caller reads again without
// it after, or the item usage goes on by that view
CarriedKeeps const& ReadCarriedKeeps(PlayerbotAI* botAI, std::uint32_t leaveOut = 0);
// The later worth of one carried kept item of the entry, or 0 (KeptWorthEach at the bot's level)
uint32_t CarriedWorthEach(PlayerbotAI* botAI, uint32_t entry);
// Auction house WA3b: what a vendor pays for units of the item now, as its sell handler reads it (V of WA.17)
uint32_t AuctionVendorPayout(Item const* item, uint32_t units);
// What the bank rule's reader reads of one carried or banked item; writes nothing (the item answer, CN20b)
class KeepReader
{
public:
    explicit KeepReader(PlayerbotAI* botAI);
    ~KeepReader();
    KeepReader(KeepReader const&) = delete;
    KeepReader& operator=(KeepReader const&) = delete;
    KeepItemIn Read(Item const* item);

private:
    struct State;
    std::unique_ptr<State> state;
};
// Whether the bot would wear the gear at its required level, or its own when higher, by the bank rule's gates
bool WearableLater(Player const* bot, ItemTemplate const* proto);
// Whether auction stock may hold the item, by the bank rule's gate
bool AuctionMayHold(ItemTemplate const* proto, AuctionRules::Table const& reference);
}  // namespace BankMail

#endif
