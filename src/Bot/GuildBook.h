/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GUILDBOOK_H
#define _PLAYERBOT_GUILDBOOK_H

#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

#include "Define.h"
#include "GuildRules.h"

class ChatHandler;
class Guild;

namespace Guilds
{
// What other threads may know of a bot guild
struct ViewRow
{
    GuildRules::Aim aim = GuildRules::Aim::Questing;
    uint32 target = 0;
    uint32 nextEvent = 0;  // game time, 0 = none
};
using GuildView = std::unordered_map<uint32, ViewRow>;  // by guild id

// Any thread: the view the world thread published last; never null (empty before Load and with
// Playerbots.Guilds.Enable = 0). A reader keeps its copy alive
std::shared_ptr<GuildView const> View();
}  // namespace Guilds

// The owner of the bots' guild life (rules GuildRules.h): `playerbots_guild_book`, one entry per guild led by a random
// bot. A guild led by a person has no entry and is never touched. Name, members, ranks and bank stay the core's. World
// thread only: all rows are loaded with one query at startup; a changed entry is written, and its view published, in
// the same tick (guilds change rarely). Other threads read Guilds::View().
class GuildBook
{
public:
    struct Entry
    {
        GuildRules::Aim aim = GuildRules::Aim::Questing;
        uint32 founder = 0;  // guid counter, 0 once the founder is deleted
        uint32 founded = 0;  // the core's creation date: a guild id can be used again after a restart
        uint32 target = 0;
        uint32 nextEvent = 0;  // game time, 0 = none
        std::string name;      // memory only: names a guild that is gone
    };

    static GuildBook& Instance()
    {
        static GuildBook instance;
        return instance;
    }

    // World thread, startup, after the core's guilds: one synchronous query; entries of guilds that are gone or that a
    // person leads now are dropped
    void Load();
    // World thread, once per world tick: judges one guild and writes what changed
    void Update();
    // World thread, server shutdown: queues the last write behind the earlier ones
    void Shutdown();
    // World thread. A deleted bot (BotStores): its guilds have no founder from now on
    void ForgetBot(uint32 bot);

    // .playerbots guild list: the counters and every entry
    static bool HandleListCommand(ChatHandler* handler, char const* args);
    // .playerbots guild show <member | guild name>: one entry with the core's facts
    static bool HandleShowCommand(ChatHandler* handler, char const* args);
    // .playerbots guild check <member | guild name> [entry=yes|none] [aim=A] [members=N] [target=N] [founder=<name>]:
    // a FIXTURE check
    static bool HandleCheckCommand(ChatHandler* handler, char const* args);
    // The fixtures (GM): they change a guild through the core at once, without a charter or an invitation
    // .playerbots guild found <bot> <guild name>
    static bool HandleFoundCommand(ChatHandler* handler, char const* args);
    // .playerbots guild join <bot> <member>: also a reserved bot
    static bool HandleJoinCommand(ChatHandler* handler, char const* args);
    // .playerbots guild leave <bot>: the last member's leave disbands the guild
    static bool HandleLeaveCommand(ChatHandler* handler, char const* args);
    // .playerbots guild aim <member | guild name> <questing|raiding|professions|social>
    static bool HandleAimCommand(ChatHandler* handler, char const* args);

private:
    // What a command's words name: a guild, or an entry whose guild is gone
    struct Subject
    {
        uint32 id = 0;
        Guild* guild = nullptr;
        Entry const* entry = nullptr;
    };

    GuildBook() = default;

    Subject Find(std::string_view text) const;
    std::string Describe(Subject const& subject) const;
    // Drops the entry of a guild that is gone or that a person leads, else renews its name and target
    void Judge(uint32 id);
    void Drop(uint32 id, char const* why);
    // The changed entries and the view, when there are any
    void Flush();
    void PublishView();

    std::map<uint32, Entry> _entries;  // by guild id; ordered, so the pass can go on after the last one judged
    std::unordered_set<uint32> _dirty;
    std::unordered_set<uint32> _deletes;
    uint32 _cursor = 0;
    uint64 _rowsWritten = 0;
    uint64 _rowsDeleted = 0;
    bool _viewEnabled = false;  // Playerbots.Guilds.Enable at the last publish
};

#endif
