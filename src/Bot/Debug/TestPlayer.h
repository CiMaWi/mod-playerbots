/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_TESTPLAYER_H
#define _PLAYERBOT_TESTPLAYER_H

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "Common.h"
#include "ObjectGuid.h"

class ArenaTeam;
class ChatHandler;
class LoginQueryHolder;
class Player;
class WorldPacket;
class WorldSession;

struct TestPlayerWaypoint
{
    uint32 mapId;
    float x;
    float y;
    float z;
};

// Headless stand-ins for real players in unattended tests: characters of a plain (non-bot) account, each logged in
// through its own client-less WorldSession without a PlayerbotAI, so playerbots counts them as real players. Each
// can walk a named waypoint route in a loop. A verb acts as the character a leading as=<character> token names, else
// as the first one logged in that is still present. Opt-in through Playerbots.TestPlayer.Enable; world thread only.
class TestPlayerMgr
{
public:
    static TestPlayerMgr& Instance()
    {
        static TestPlayerMgr instance;
        return instance;
    }

    // World thread, once per world tick; returns at once while no test player exists
    void Update(uint32 diff);
    // Logs every test player out (server shutdown)
    void Shutdown();
    // True for a test player from session creation to logout. Code that counts a headless session as a bot uses it
    // to count the test player as the real player it stands in for
    bool IsTestPlayer(Player const* player) const;

    static bool HandleLoginCommand(ChatHandler* handler, char const* args);
    static bool HandleRouteCommand(ChatHandler* handler, char const* args);
    static bool HandleLogoutCommand(ChatHandler* handler, char const* args);
    static bool HandleStatusCommand(ChatHandler* handler, char const* args);
    // Whispers a character through the chat opcode handler, as a client would (the chat hooks run)
    static bool HandleWhisperCommand(ChatHandler* handler, char const* args);
    // `testplayer gm [as=<test player>] on|off`: the session gets a game master's rights until it logs out, for
    // commands a bot takes from nobody else; the account is not changed
    static bool HandleGameMasterCommand(ChatHandler* handler, char const* args);
    // Sends party chat through the chat opcode handler so the normal group chat hooks run
    static bool HandlePartyCommand(ChatHandler* handler, char const* args);
    // Guild chat, and a line on a channel the test player is on ("<channel name>: <text>"), the same way
    static bool HandleGuildChatCommand(ChatHandler* handler, char const* args);
    static bool HandleBattlegroundChatCommand(ChatHandler* handler, char const* args);
    static bool HandleChannelCommand(ChatHandler* handler, char const* args);
    // Groups a character with the test player as the leader (as an accepted invite), or "none" leaves the group
    static bool HandleGroupCommand(ChatHandler* handler, char const* args);
    // Invites a character as a client would (CMSG_GROUP_INVITE through the test player's session): the character's
    // answer decides; a bot's own trigger answers at once
    static bool HandleInviteCommand(ChatHandler* handler, char const* args);
    // .playerbots testplayer guildinvite [as=<test player>] <character> (guilds WGU6b): the client's guild invite
    static bool HandleGuildInviteCommand(ChatHandler* handler, char const* args);
    // .playerbots testplayer joinguild [as=<test player>] <bot> (guilds WGU6c): the bridge's join_guild, for cases with
    // the bridge off (PlayerbotBridge::PersonGuildWord, then PersonGuild): refused with its word, joined or invited.
    // `guildaccept [as=<test player>]`: the person accepts the invitation it holds in the game's window
    static bool HandleJoinGuildCommand(ChatHandler* handler, char const* args);
    // .playerbots testplayer guildorder [as=<test player>] <bot> make|cancel <units> <item name> (guilds WGU6g): the
    // bridge's guild_order, for cases with no bridge
    static bool HandleGuildOrderCommand(ChatHandler* handler, char const* args);
    static bool HandleGuildAcceptCommand(ChatHandler* handler, char const* args);
    // TestPlayerMail.cpp (guilds WGU6g). `mail [as=<test player>] <character> [item=<entry>:<units> ..] [money=N]
    // [cod=N]`: the client's CMSG_SEND_MAIL at the mailbox it stands at, from its backpack, a stack split as by hand.
    // `mailbox [as=<test player>] <bot> [mails=N] [returned=N] [money=N] [cod=N] [<entry>=N ..]`: the mails in its box
    // that the bot sent or returned, on their way too; answers FIXTURE check <bot>
    static bool HandleMailCommand(ChatHandler* handler, char const* args);
    static bool HandleMailboxCommand(ChatHandler* handler, char const* args);
    // The person's other client actions, each through the test player's session (GR10): "leave" leaves its group
    // (CMSG_GROUP_DISBAND), "decline" declines the pending invitation (CMSG_GROUP_DECLINE), "walk <x> <y> <z>|<place>"
    // walks to a point of its map or to a .tele place of it (a motion, no teleport), "quest <id>" (also "accept quest
    // <id>") takes a quest into its log, "attack <player>|creature <entry>" selects and attacks a unit
    // (CMSG_SET_SELECTION, CMSG_ATTACKSWING). Each takes a leading as=<character> and prints one result line
    static bool HandleLeaveCommand(ChatHandler* handler, char const* args);
    static bool HandleDeclineCommand(ChatHandler* handler, char const* args);
    // Groups-2 GR16: `wish [as=<test player>] <bot> hold|go`, the person's word on a company member's wish as the
    // bridge's wish_hold and wish_go rows give it (CompanyWishes::Board::Answer), for cases with the bridge off
    static bool HandleWishCommand(ChatHandler* handler, char const* args);
    // Groups-3 GC13: `testplayer lead [as=<test player>] <bot> me|you`: who goes first in the dungeon party's run, as
    // the bridge's lead_way (PlayerbotBridge::PersonLead). In such a party `wish` is the word on the run
    static bool HandleLeadCommand(ChatHandler* handler, char const* args);
    // Groups-2 GR18: the bridge's join_group for a person into a bot's group of bots, for cases with the bridge off:
    // the group's join rule (PlayerbotBridge::PersonJoinWord) refuses with its word, else the group's leader invites
    // the test player and it accepts
    static bool HandleJoinCommand(ChatHandler* handler, char const* args);
    // Groups-3 GC9: `enter [as=<test player>] <dungeon>` (a catalogue row's id): the person stands in the dungeon's
    // entrance and its client reports the area trigger (CMSG_AREATRIGGER); the core's own checks decide, no teleport by
    // command. The arrival is acknowledged on a later update; `status` shows the map and the instance
    static bool HandleEnterCommand(ChatHandler* handler, char const* args);
    // Groups-3 GC18: `exit [as=<test player>]`: the way back out, alike: the person stands in an area trigger of its
    // dungeon that leads into the open world and its client reports it
    static bool HandleExitCommand(ChatHandler* handler, char const* args);
    // Groups-3 GC12: `finder [as=<test player>] <dungeon> <tank|healer|damage> [accept=<seconds>]`: the client's join
    // of the dungeon finder for one dungeon (its id in the client's list) with its role (CMSG_LFG_JOIN); with accept=
    // it clicks "enter" that long after a proposal came (CMSG_LFG_PROPOSAL_RESULT), without it never. The result names
    // the finder's state after the join; a refused join fails
    static bool HandleFinderCommand(ChatHandler* handler, char const* args);
    // Groups-3 GC17, a death as the client answers it. A test player that died in a dungeon stays dead until one of
    // these; anywhere else it rises by itself. `release [as=<test player>]` releases its spirit (CMSG_REPOP_REQUEST);
    // `runback [as=<test player>] <dungeon>` walks the ghost to the dungeon's entrance and reports the area trigger
    // there (CMSG_AREATRIGGER), which lets it in and raises it; `rise [as=<test player>] yes|no` answers a raise a
    // member offers (CMSG_RESURRECT_RESPONSE)
    static bool HandleReleaseCommand(ChatHandler* handler, char const* args);
    static bool HandleRunBackCommand(ChatHandler* handler, char const* args);
    static bool HandleRiseCommand(ChatHandler* handler, char const* args);
    // .playerbots testplayer take [as=<test player>] <bot>: take_seat's stand-in (groups-2 GR19b, lab tests have no
    // bridge): the test player's yes to the seat the bot's request offered it (AssemblyMgr::TakeSeat); the answer
    // (seated, full, over, no_offer) is the verb's result
    static bool HandleTakeCommand(ChatHandler* handler, char const* args);
    // Groups-2 GR20, stand-ins of two bridge rows for cases with the bridge off: `aim [as=<test player>] <bot>
    // questing|<quest id>|dungeon <finder id or name>` is group_aim (PlayerbotBridge::PersonAimWord, then
    // PlayerbotBridge::PersonAim; a dungeon since groups-3 GC10, by the bridge's own name lookup), `follow
    // [as=<test player>] <bot>` is follow (PlayerbotBridge::PersonFollow); each answers applied, failed or refused
    // <word>
    static bool HandleAimCommand(ChatHandler* handler, char const* args);
    static bool HandleFollowCommand(ChatHandler* handler, char const* args);
    // Battlegrounds VB35, the bridge row side_order with the bridge off: `order [as=<test player>]
    // guard|take|help|come|free [number] [place]` asks the bots of its side, without a place for where it stands
    static bool HandleOrderCommand(ChatHandler* handler, char const* args);
    static bool HandleWalkCommand(ChatHandler* handler, char const* args);
    static bool HandleQuestCommand(ChatHandler* handler, char const* args);
    static bool HandleAcceptCommand(ChatHandler* handler, char const* args);
    static bool HandleAttackCommand(ChatHandler* handler, char const* args);
    // Groups-3 GC7, the game's own buttons as a client presses them: `share [as=<test player>] <quest id>` is
    // CMSG_PUSHQUESTTOPARTY; `trade [as=<test player>] <bot>` asks a bot to trade (CMSG_INITIATE_TRADE), and once the
    // bot has opened the window `trade [as=<test player>] offer <copper>` sets that money and accepts
    static bool HandleShareCommand(ChatHandler* handler, char const* args);
    static bool HandleTradeCommand(ChatHandler* handler, char const* args);
    // Groups-3 GC19: `loot [as=<test player>] free|round|group|need`: the group's leader sets the loot method, as the
    // client's menu does (CMSG_LOOT_METHOD, the threshold kept)
    static bool HandleLootCommand(ChatHandler* handler, char const* args);
    // Queues an arena grouped with one, two or four characters, comma-separated: 2v2, 3v3, 5v5 (rated: in a team of
    // that size with them, founded if missing); "leave" leaves the queue. The test player accepts every battleground
    // invite
    static bool HandleArenaQueueCommand(ChatHandler* handler, char const* args);
    // ".playerbots testplayer arenainvite": into its own team of that size, by the client's packet
    static bool HandleArenaInviteCommand(ChatHandler* handler, char const* args);
    // Queues for a battleground, alone or with "group" as the leader of its group: the others come along
    static bool HandleBattlegroundQueueCommand(ChatHandler* handler, char const* args);
    // .playerbots testplayer charter [as=<test player>] <bot> guild|arena [check] (guilds WGU1c): the person's charter
    // offered to a bot through the test player's session. The charter is put into the core's store without the vendor
    // (a guild or a 2v2 one; the bot's answer is what is tested); "check" answers a FIXTURE check row: signed or not
    static bool HandleCharterCommand(ChatHandler* handler, char const* args);
    // Opens a ready check as the leader of the test player's group, or of the named character's group (an empty
    // MSG_RAID_READY_CHECK through the leader's opcode handler)
    static bool HandleReadyCheckCommand(ChatHandler* handler, char const* args);
    // "READYANSWER <character>: <n> x ready|not ready" (n answers, the last one's state) or "none": the character's
    // answers to ready checks opened here
    static bool HandleReadyAnswerCommand(ChatHandler* handler, char const* args);
    // Any thread: a packet sent to a player: a ready check answer (kept when that player opened a check here; a bot's
    // answer to a test player also writes a `Heard` row, src ready, GC7), a chat line, a `Heard` row when it is a bot's
    // line to a test player, or the finder's proposal to a test player (GC12)
    void OnPacketSent(ObjectGuid receiver, WorldPacket const& packet);
    // Any thread: a quest progress notice (kill, item or complete) sent to a player that is no bot
    void CountQuestPacket(uint16 opcode);

private:
    // One test player: its session, its login state and its route
    class Character
    {
    public:
        bool Login(ChatHandler* handler, std::string const& name, std::string const& route, uint8 race, uint8 cls);
        bool SetRoute(ChatHandler* handler, std::string const& route);
        void Status(ChatHandler* handler);
        bool Whisper(ChatHandler* handler, std::string const& target, std::string const& text);
        bool SetGameMaster(ChatHandler* handler, bool on);
        bool Party(ChatHandler* handler, std::string const& text);
        bool GuildChat(ChatHandler* handler, std::string const& text);
        bool BattlegroundChat(ChatHandler* handler, std::string const& text);
        bool ChannelChat(ChatHandler* handler, std::string const& channel, std::string const& text);
        bool GroupWith(ChatHandler* handler, std::string const& target);
        bool Invite(ChatHandler* handler, std::string const& target);
        bool GuildInvite(ChatHandler* handler, std::string const& target);
        bool JoinGuild(ChatHandler* handler, std::string const& botName);
        bool GuildOrder(ChatHandler* handler, std::string const& botName, bool cancel, uint32 units,
                        std::string const& item);
        bool GuildAccept(ChatHandler* handler);
        bool SendMail(ChatHandler* handler, std::string const& args);
        bool CheckMailbox(ChatHandler* handler, std::string const& args);
        bool Leave(ChatHandler* handler);
        bool Decline(ChatHandler* handler);
        bool Wish(ChatHandler* handler, std::string const& botName, std::string const& word);
        bool Lead(ChatHandler* handler, std::string const& botName, std::string const& who);
        bool Join(ChatHandler* handler, std::string const& botName);
        bool Enter(ChatHandler* handler, uint32 dungeon);
        bool Exit(ChatHandler* handler);
        bool Finder(ChatHandler* handler, uint32 dungeon, uint8 role, std::optional<uint32> acceptSeconds);
        bool Release(ChatHandler* handler);
        bool RunBack(ChatHandler* handler, uint32 dungeon);
        bool Rise(ChatHandler* handler, bool yes);
        bool Take(ChatHandler* handler, std::string const& botName);
        bool Aim(ChatHandler* handler, std::string const& botName, uint32 questId, std::string const& dungeon);
        bool Follow(ChatHandler* handler, std::string const& botName);
        bool Walk(ChatHandler* handler, std::string const& where);
        bool TakeQuest(ChatHandler* handler, uint32 questId);
        bool Attack(ChatHandler* handler, std::string const& target);
        bool Share(ChatHandler* handler, uint32 questId);
        bool Trade(ChatHandler* handler, std::string const& botName);
        bool TradeOffer(ChatHandler* handler, uint32 copper);
        bool Loot(ChatHandler* handler, std::string const& word);
        bool ArenaQueue(ChatHandler* handler, std::string const& partnerNames, bool rated);
        bool ArenaInvite(ChatHandler* handler, std::string const& botName, uint32 size);
        // Its arena team of that size, founded when it has none; null after a reply why not
        ArenaTeam* OwnArenaTeam(ChatHandler* handler, Player* player, uint32 size);
        bool BattlegroundQueue(ChatHandler* handler, uint32 type, bool asGroup);
        bool Charter(ChatHandler* handler, std::string const& botName, uint8 type, bool check);
        bool OpenReadyCheck(ChatHandler* handler, std::string const& target);
        bool OrderSide(ChatHandler* handler, std::istringstream& words);
        void Update(uint32 diff);
        void Reset();

        bool IsIdle() const { return _state == State::Idle; }
        bool IsOnline() const { return OnlinePlayer() != nullptr; }
        bool Owns(Player const* player) const;
        std::string const& Name() const { return _name; }

    private:
        enum class State
        {
            Idle,
            Creating,
            Loading,
            Online
        };

        Player* OnlinePlayer() const;
        void AcceptInvites(Player* player, uint32 diff);
        void AcceptProposal(uint32 diff);
        void StartLoad();
        void OnLoaded(LoginQueryHolder const& holder);
        void StartRoute(Player* player);
        void UpdateRoute(Player* player, uint32 diff);
        void UpdateRunBack(Player* player, uint32 diff);
        bool HandleTeleport(Player* player);

        State _state = State::Idle;
        // Set by a DB callback that failed; Update tears the session down after the callbacks have run
        bool _failed = false;
        WorldSession* _session = nullptr;
        ObjectGuid _guid;
        std::string _name;
        uint32 _accountId = 0;
        uint32 _pendingTimer = 0;
        uint32 _moveTimer = 0;
        std::string _routeName;
        std::vector<TestPlayerWaypoint> const* _route = nullptr;
        uint32 _waypoint = 0;
        uint32 _attempts = 0;
        uint32 _portTimer = 0;
        // Groups-3 GC12: how long after a finder's proposal it accepts (none: never), the open one and its age
        std::optional<uint32> _acceptMs;
        uint32 _proposal = 0;
        uint32 _proposalAge = 0;
        // Groups-3 GC17: the entrance trigger its ghost runs to (0: none), and the time to its next step
        uint32 _runBack = 0;
        uint32 _runBackTimer = 0;
    };

    TestPlayerMgr() = default;

    bool Login(ChatHandler* handler, std::string name, std::string const& route, uint8 race, uint8 cls);
    bool Logout(ChatHandler* handler, std::string args);
    // The test player a verb acts as: the one a leading as=<character> token names (the token is taken off args),
    // else the first one logged in that is still present. Null after a failure message to the handler
    Character* Pick(ChatHandler* handler, std::string& args);
    Character* Find(std::string const& name) const;
    void ClearReadyChecks();
    void OnChatSent(ObjectGuid receiver, WorldPacket const& packet);
    void OnProposal(ObjectGuid receiver, WorldPacket const& packet);
    void OnReadyAnswer(ObjectGuid receiver, ObjectGuid member, uint8 state);

    static std::vector<TestPlayerWaypoint> const* FindRoute(std::string const& name);
    static std::string RouteNames();

    // In login order; the first is the one a verb without as= acts as
    std::vector<std::unique_ptr<Character>> _characters;
    // The ready check answers by member, sent from the members' map threads
    std::mutex _readyLock;
    struct ReadyAnswer
    {
        uint8 State = 0;
        uint32 Count = 0;
    };
    std::map<ObjectGuid, ReadyAnswer> _readyAnswers;
    std::set<ObjectGuid> _readyOpeners;
    // The test players online, asked from whichever thread sends one of them a chat line (the Heard row)
    std::mutex _hearLock;
    std::set<ObjectGuid> _hearers;
    // The finder's open proposal to a test player (under _hearLock)
    std::map<ObjectGuid, uint32> _proposals;
    // Quest progress notices to players that are no bots since the test player's last reset, shown by its status
    std::atomic<uint32> _questKills{0};
    std::atomic<uint32> _questItems{0};
    std::atomic<uint32> _questCompletes{0};
};

#endif
