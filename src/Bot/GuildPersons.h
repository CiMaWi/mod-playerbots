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
#include "GuildPersonRules.h"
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

// A guild's search for new members through its bots. Memory only: a restart forgets it
struct Recruiting
{
    uint32 nextSearch = 0;                          // game time, 0 = not set yet
    uint32 invited = 0;                             // the bot (guid counter) whose answer is awaited, 0 = none
    uint32 invitedAt = 0;                           // game time
    std::unordered_map<uint32, uint32> refusals{};  // by the bot's guid counter: the game time of its no

    void ForgetBot(uint32 bot)
    {
        refusals.erase(bot);
        if (invited == bot)
            invited = 0;
    }
};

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
// do for each other and whom they invited: aim, ranks, message and meetings stay the person's, and only a member whose
// rank has the core's right to invite asks anybody in (GuildBook::Recruit). World thread and memory only: the load and
// the book's sweep find these guilds again, and the members' recipes return as they are seen.
// A guild changes books with its leader. The members go with it, so an open order finds its guild in one of the two.
class GuildPersons
{
public:
    struct Entry
    {
        Guilds::BotMembers members{};
        Guilds::Recruiting recruiting{};
        uint32 limit = GuildRules::PERSON_GUILD_MEMBERS;  // its bots invite nobody from this size on; a fixture's value
        uint32 lastLook = 0;                              // game time, 0 = none yet
    };

    // What Look came to
    struct Looked
    {
        uint32 id = 0;          // the guild, 0 = none or a forgotten one
        bool ledByBot = false;  // a random bot leads it now
    };

    // A person's guild with a random bot in it, which is learned when it is new; else null
    Entry* Find(uint32 id);
    bool Contains(uint32 id) const { return _guilds.contains(id); }
    // From the guild book, when a person leads the guild now
    void Add(uint32 id, Guilds::BotMembers members, Guilds::Recruiting recruiting);
    // For the guild book, when a random bot leads the guild now
    Entry Release(uint32 id);
    // Once per tick, one guild: forgets one that is gone or has no random bot any more, else renews its members, unless
    // a random bot leads it now
    Looked Look(uint32 now);
    std::vector<uint32> LedByBots() const;
    // A deleted bot
    void ForgetBot(uint32 bot);
    // Publishes Guilds::PersonGuilds when it changed; empty while `enabled` is false
    void PublishView(bool enabled);

    std::size_t Size() const { return _guilds.size(); }

private:
    std::map<uint32, Entry> _guilds;  // by guild id; ordered, so the pass can go on after the last one
    uint32 _cursor = 0;
    bool _viewStale = true;
    bool _viewEnabled = false;  // at the last publish
};

#endif
