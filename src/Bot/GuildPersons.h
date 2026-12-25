/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GUILDPERSONS_H
#define _PLAYERBOT_GUILDPERSONS_H

#include <cstddef>
#include <map>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "Define.h"
#include "GuildRules.h"
#include "ObjectGuid.h"

class Guild;
class Player;

namespace Guilds
{
// A guild's member that is a bot. A person's membership is no book's: its rank stays as it is, it is no heir
struct BotMember
{
    uint32 joined = 0;                 // game time
    int32 joinedPlayed = 0;            // seconds of its played time
    int32 judgedPlayed = 0;            // when it last weighed another guild
    GuildRules::RunningSpan absent{};  // offline without a break, 0 while online
    // Memory only: the profession spells it knew when it was last looked at online, sorted, and when that was (game
    // time). A restart forgets them until the member is seen again
    std::vector<uint32> recipes{};
    uint32 recipesAt = 0;
    uint16 herbalism = 0;  // the skill values at the same look
    uint16 mining = 0;
    // Memory only: the copper above its own needs, as it told at its last auction visit
    uint64 spare = 0;
};
using BotMembers = std::unordered_map<uint32, BotMember>;  // by guid counter

// By the account: IsRandomBot is false for a bot that is not streamed now
bool OnBotAccount(ObjectGuid guid);
// Without any bot account (the module is off or has none yet) nobody can be judged a person
bool LedByPerson(Guild const& guild);

struct MemberChanges
{
    std::vector<uint32> gone;
    std::vector<uint32> added;
};
// Brings the members up to the core's. A new one is added when it is online: its played time is not known before
MemberChanges SyncMembers(BotMembers& members, Guild const& guild, uint32 now);
// Looks at the recipes of the online member that was looked at longest ago
void LearnRecipes(BotMembers& members, uint32 now);

using GuildIds = std::unordered_set<uint32>;
// Any thread: the persons' guilds that GuildPersons knew at its last publish; never null (empty with
// Playerbots.Guilds.Enable = 0)
std::shared_ptr<GuildIds const> PersonGuilds();
// Any thread: the members of the bot's guild order from each other and sponsor each other. True for a bot guild (View)
// and for a person's (PersonGuilds)
bool MembersHelp(Player const* bot);
}  // namespace Guilds

// The guild book's part for the guilds that a person leads and a random bot is in. It knows only what their members can
// do for each other: aim, ranks, message and meetings stay the person's. World thread and memory only: the load and the
// book's sweep find these guilds again, and the members' recipes return as they are seen.
// A guild changes books with its leader. The members go with it, so an open order finds its guild in one of the two.
class GuildPersons
{
public:
    // The members of a person's guild with a random bot in it, which is learned when it is new; else null
    Guilds::BotMembers* Find(uint32 id);
    bool Contains(uint32 id) const { return _guilds.contains(id); }
    // From the guild book, when a person leads the guild now
    void Add(uint32 id, Guilds::BotMembers members);
    // For the guild book, when a random bot leads the guild now
    Guilds::BotMembers Release(uint32 id);
    // Once per tick, one guild: forgets one that is gone or has no random bot any more, else renews its members. The
    // guild's id when a random bot leads it now, else 0
    uint32 Look(uint32 now);
    std::vector<uint32> LedByBots() const;
    // A deleted bot
    void ForgetBot(uint32 bot);
    // Publishes Guilds::PersonGuilds when it changed; empty while `enabled` is false
    void PublishView(bool enabled);

    std::size_t Size() const { return _guilds.size(); }

private:
    struct Entry
    {
        Guilds::BotMembers members{};
        uint32 lastLook = 0;  // game time, 0 = none yet
    };

    std::map<uint32, Entry> _guilds;  // by guild id; ordered, so the pass can go on after the last one
    uint32 _cursor = 0;
    bool _viewStale = true;
    bool _viewEnabled = false;  // at the last publish
};

#endif
