/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GUILDORDERBOARD_H
#define _PLAYERBOT_GUILDORDERBOARD_H

#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

#include "DatabaseEnvFwd.h"
#include "Define.h"
#include "GuildOrderLedger.h"

class Player;
class PlayerbotsDatabaseConnection;

namespace Guilds
{
// Any thread: the bot's open orders as the world thread published them last; never null. Their states may be a tick
// old, their running time is that of the last change. A mail's order is looked up here, so a bot sees only its own
std::shared_ptr<GuildOrderRules::BotOrders const> OrdersOf(uint32 bot);

// Any thread: the units the bot holds for its orders (GuildOrderAsk.h HeldUnits), wherever they lie. They are not its
// own: it neither sells, gives nor uses them
uint32 HeldForOrders(uint32 bot, uint32 entry);
// Any thread: of them, what its own crafts leave alone (GuildOrderAsk.h HeldForCrafts)
uint32 HeldForCrafts(uint32 bot, uint32 entry);
// The bot's own thread or the world thread. The units of an item in the bags that the bot's own crafts may take
uint32 OwnInBags(Player const* bot, uint32 entry);
// Every unit of the item in the bags is an order's
bool AllForOrders(Player const* bot, uint32 entry);
}  // namespace Guilds

// Copper mailed to a bot for its first mount. Outside of the board: Clang and GCC refuse a nested class with member
// initializers as a default argument of the class around it
struct GuildMountGold
{
    uint32 receiver = 0;
    uint32 copper = 0;
};

// The guild book's part that holds the guild orders (rules GuildOrderRules.h, memory GuildOrderLedger.h):
// `playerbots_guild_order`, one row per open order and per closed one of a person that is still remembered, and
// `playerbots_guild_mount_gift`, one per bot that was given gold for its first mount. The book calls it on the world
// thread and writes its rows in the book's own transaction. An order changes by a bot's word (Push), by a deletion, or
// by the look at one order per tick, which finds every way a member leaves and every deadline.
class GuildOrderBoard
{
public:
    using MountGold = GuildMountGold;

    // World thread, startup, after the book's entries: two synchronous queries, a third with a person's craft order
    void Load();
    // World thread. Ask::Ask: the order stands, else why not. The caller knows that both are members of a guild of
    // either book
    GuildOrderRules::Ask Ask(GuildOrderRules::Order const& order, uint32 now);
    // World thread, a fixture: GuildOrderRules::Ledger::Age
    uint32 Age(uint32 bot, uint32 seconds, uint32 now);
    // Any thread (the bot's own): what the bot did for an order; queue only. Both ends of a mail tell the same event;
    // its sender adds the gold in it, which counts also when the order is over; the word on a person's craft order
    // brings its mail or units
    void Push(uint32 order, uint32 bot, GuildOrderRules::Event event, MountGold gold = {},
              GuildOrderRules::Brought brought = {});
    // World thread: GuildOrderRules::Ledger::Cancel, after the words told so far
    bool Cancel(uint32 order, uint32 asker, uint32 now);
    // World thread: GuildOrderRules::Ledger::MayBeGiven
    bool MayBeGiven(uint32 bot, bool gold) const { return _ledger.MayBeGiven(bot, gold); }
    // World thread: GuildOrderRules::Ledger::LowerGold, after the words told so far
    bool LowerGold(uint32 asker, uint32 missing, uint32 now);
    // World thread: GuildOrderRules::Ledger::AddGiven
    void AddGiven(uint32 sponsor, uint64 copper, uint32 now) { _ledger.AddGiven(sponsor, copper, now); }
    // World thread, once per tick
    void Update(uint32 now, std::function<bool(uint32)> const& inBook);
    // World thread, server shutdown, before the last write
    void Shutdown(uint32 now);
    // World thread. A deleted bot: its orders end
    void ForgetBot(uint32 bot, uint32 now);

    bool HasWrites() const { return _ledger.HasWrites(); }
    // World thread: the changed rows go into the transaction
    void Write(SQLTransaction<PlayerbotsDatabaseConnection> const& transaction);
    // World thread: publishes the orders when they changed or `enabled` did; empty while it is false
    void PublishView(bool enabled);

    std::size_t Size() const { return _ledger.Size(); }

private:
    struct Word
    {
        uint32 order = 0;
        uint32 bot = 0;
        GuildOrderRules::Event event = GuildOrderRules::Event::GaveUp;
        MountGold gold;
        GuildOrderRules::Brought brought;
    };

    void TakeWords(uint32 now);
    // The world log's rows of the changes
    void LogChanges();

    GuildOrderRules::Ledger _ledger;
    std::mutex _wordsLock;
    std::vector<Word> _words;  // under the lock
    std::atomic<bool> _wordsQueued{false};
    bool _viewEnabled = false;  // at the last publish
};

#endif
