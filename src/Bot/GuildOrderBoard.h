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

class PlayerbotsDatabaseConnection;

namespace Guilds
{
// Any thread: the bot's open orders as the world thread published them last; never null. Their states may be a tick
// old, their running time is that of the last change. A mail's order is looked up here, so a bot sees only its own
std::shared_ptr<GuildOrderRules::BotOrders const> OrdersOf(uint32 bot);
}  // namespace Guilds

// The guild book's part that holds the guild orders (rules GuildOrderRules.h, memory GuildOrderLedger.h):
// `playerbots_guild_order`, one row per open order. The book calls it on the world thread and writes its rows in the
// book's own transaction. An order changes by a bot's word (Push), by a deletion, or by the look at one order per tick,
// which finds every way a member leaves and every deadline.
class GuildOrderBoard
{
public:
    // World thread, startup, after the book's entries: one synchronous query
    void Load();
    // World thread. Ask::Ask: the order stands, else why not. The caller knows that both are members of a book guild
    GuildOrderRules::Ask Ask(GuildOrderRules::Order const& order, uint32 now);
    // Any thread (the bot's own): what the bot did for an order; queue only. Both ends of a mail tell the same event
    void Push(uint32 order, uint32 bot, GuildOrderRules::Event event);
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
