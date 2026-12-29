/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GUILDBOOK_H
#define _PLAYERBOT_GUILDBOOK_H

#include <array>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "Define.h"
#include "GuildGiftRules.h"
#include "GuildOrderAsk.h"
#include "GuildOrderBoard.h"
#include "GuildPersonRules.h"
#include "GuildPersons.h"
#include "GuildRules.h"
#include "ObjectGuid.h"

class ChatHandler;
class Guild;
class Player;

namespace Planner
{
struct WhoSnapshot;
}

namespace Guilds
{
// A guild's meeting (GuildRules, Meetings) and its place
struct GuildMeeting
{
    GuildRules::MeetingKind kind = GuildRules::MeetingKind::DungeonRun;
    GuildRules::Meeting time;  // game time; kept after its end, the next one follows it
    uint32 area = 0;           // names the place: an inn's area or a capital's zone
    uint32 map = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

// What other threads may know of a bot guild
struct ViewRow
{
    GuildRules::Aim aim = GuildRules::Aim::Questing;
    uint32 target = 0;
    GuildMeeting meeting;  // the standing one (GuildRules::IsStanding), or the last that ended
};
using GuildView = std::unordered_map<uint32, ViewRow>;  // by guild id

// Any thread: the view the world thread published last; never null (empty before Load and with
// Playerbots.Guilds.Enable = 0). A reader keeps its copy alive
std::shared_ptr<GuildView const> View();
// Any thread, from that view: the guild's meeting that stands at this game time
std::optional<GuildMeeting> StandingMeeting(uint32 guild, uint32 now);
// Any thread that may read the bot: its guild's standing meeting, if it is for the bot: a raid is not for a member
// below the raids' levels (PvE development WPE32)
std::optional<GuildMeeting> MeetingOf(Player const* bot, uint32 now);

using MasterTasks = std::unordered_map<uint32, GuildRules::MasterTask>;  // by the bot's guid counter

// Any thread, from the same publish as View: what the bot has to do at a guild master: a granted charter to buy, a full
// one to turn in, the emblem its guild lacks. Its own needs are not known to the book: it pays only from what they
// leave (GuildRules::Affords)
GuildRules::MasterTask MasterTaskOf(uint32 bot);
}  // namespace Guilds

// The owner of the bots' guild life (rules GuildRules.h): `playerbots_guild_book`, one entry per guild led by a random
// bot. A guild led by a person has no entry and is never touched: GuildPersons, a part of this book, knows what its
// members can do for each other. A guild changes between the two with its leader. Name, members, ranks and bank stay
// the core's. World thread only: all rows are loaded with one query at startup; a changed entry is written, and its
// view published, in the same tick (guilds change rarely). Other threads read Guilds::View().
// It also grants the founders' places: a sweep over the online random bots gives a faction's free place to its
// strongest wish, `playerbots_guild_charter` holds the place until the guild stands or the charter lapses, one row per
// founder. That a charter was bought is read from the core's petitions, and a bought one is offered from here.
// Each guild looks for a new member every GuildRules::INVITE_EVERY and invites one bot at a time; the invited bot's
// answer is given here too. Searches, pending invitations and refusals are memory only: a restart forgets them.
// In a person's guild a member invites only when its rank has the core's right to, up to
// GuildRules::PERSON_GUILD_MEMBERS, and the invited bot answers by how well it knows the leader.
// `playerbots_guild_member` holds what the core does not know of a member: when it joined. From it come the ranks, the
// heir of a leader that is gone and the moment a member may weigh another guild (after played time, once at a time).
// How long a member has been offline and a guild has had one member is counted while the server runs, not read from the
// core's logout time: a stopped server takes no leader and ends no guild. A change is one call on the world thread:
// everything the core could refuse is asked before the leave, so no bot is without a guild between its leave and its
// join. A leader left alone for a charter's life ends its guild.
// It also plans each guild's next meeting once the last one ended, and its leader writes the standing one into the
// message of the day; while the leader is offline the message waits. Who comes is not decided here. Shortly before the
// wait at the meeting ends it splits the members that came into dungeon parties and asks assembly for each, once per
// meeting; a restart within that minute may ask again.
// Its GuildOrderBoard holds the members' orders to each other, in the persons' guilds too. An order outlives its
// guild's entry: materials may be on their way back.
class GuildBook
{
public:
    using Member = Guilds::BotMember;

    struct Entry
    {
        GuildRules::Aim aim = GuildRules::Aim::Questing;
        uint32 founder = 0;  // guid counter, 0 once the founder is deleted
        uint32 founded = 0;  // the core's creation date: a guild id can be used again after a restart
        uint32 target = 0;
        Guilds::GuildMeeting meeting{};   // the standing one, or the last that ended
        GuildRules::RunningSpan alone{};  // with one member, 0 while it has more
        Guilds::BotMembers members{};     // the table playerbots_guild_member
        std::string name;                 // memory only: names a guild that is gone
        uint32 emblemFor = 0;             // memory only: the leader that has an emblem to buy, 0 once the guild has one
        // Memory only
        uint32 lastLook = 0;     // game time of the last TallyAbsence, 0 = none since the start
        uint32 fixedTarget = 0;  // the fixture's, 0 = none
        Guilds::Recruiting recruiting{};
        std::set<uint32> arrived{};  // guid counters: who came to the current meeting, there now or not
        bool formed = false;     // the current meeting's raid or parties were asked for, or there was none to ask for
        uint32 nextRaidAsk = 0;  // game time
        std::string_view raidWord = {};  // the last try's (AskRaid)
    };

    struct Charter
    {
        GuildRules::CharterStage stage = GuildRules::CharterStage::Granted;
        uint32 petition = 0;  // the charter's item guid counter, 0 until it is bought
        uint32 since = 0;     // game time, when the stage began
        std::string name;
        // Memory only: after a restart the bots in sight are asked again
        bool full = false;
        uint32 nextOffer = 0;              // game time
        std::unordered_set<uint32> asked;  // one offer per bot and charter
    };

    // A member's word about gifts; each part stands for itself
    struct GiftWord
    {
        uint32 bot = 0;
        std::optional<uint64> spare{};                 // the copper above its own needs
        uint64 paid = 0;                               // copper it just paid for a gift, with the postage
        std::optional<GuildGiftRules::Offer> wants{};  // what it cannot pay itself
        std::optional<uint32> mount{};                 // the copper it misses for its first mount; 0: none any more
        uint32 person = 0;                             // `wants` is for this person of its guild, not for itself
    };

    static GuildBook& Instance()
    {
        static GuildBook instance;
        return instance;
    }

    // World thread, startup, after the core's guilds: a few synchronous queries; entries of guilds that are gone or
    // that a person leads now are dropped, the leftover guilds are disbanded, the charters are judged by the first
    // updates
    void Load();
    // World thread, once per world tick: judges one guild (its end, leader and ranks, its next meeting, and lets it
    // look for a member when that is due), one person's guild (its members, and the same search), one charter and a
    // slice of the bots' wishes to found or change, writes what changed
    void Update();
    // World thread, server shutdown: queues the last write behind the earlier ones
    void Shutdown();
    // World thread. A deleted bot (BotStores): its guilds have no founder from now on, its charter is gone
    void ForgetBot(uint32 bot);

    // Any thread (the bot's own): the bot stands at its guild's meeting; queue only
    void PushArrival(uint32 guild, uint32 bot);
    // World thread. When the member joined its guild of the book (game time); empty when the book has no such member
    std::optional<uint32> JoinedAt(uint32 guild, uint32 bot) const
    {
        auto const entry = _entries.find(guild);
        if (entry == _entries.end())
            return std::nullopt;
        auto const member = entry->second.members.find(bot);
        if (member == entry->second.members.end())
            return std::nullopt;
        return member->second.joined;
    }

    // World thread. An order of `asker` to `crafter`, both members of one guild of either book; the guild, the id and
    // the state are set here. Ask::Ask: it stands, else why not. The caller judged the rest (GuildOrderRules::JudgeAsk)
    GuildOrderRules::Ask AskOrder(GuildOrderRules::Order order);
    // World thread. The person that asked wants it no more; false: it has no such order, or it is owed back already
    bool CancelOrder(uint32 order, uint32 person);
    // Any thread (the asker's own): what it wants made; queue only, and the next Update asks for it
    void PushWish(GuildOrderRules::Wish wish);
    // Any thread: the bot tells the person of its order (Guilds::TellNotice), at the next update
    void PushNotice(uint32 bot, uint32 person, char const* detail, std::vector<GuildOrderRules::Material> missing = {});
    // World thread. Finds the crafters of a wish and asks for its first order that is worth it
    GuildOrderRules::Chosen AskFor(GuildOrderRules::Wish const& wish);
    // Any thread (the bot's own): queue only, the next Update takes it
    void PushGiftWord(GiftWord word);
    // World thread. Picks the sponsor for what a member found, or for the gold it misses (no item, `price` the sum),
    // and asks for the gift. Ask::Nobody: a row says so where no member may give it
    GuildOrderRules::Ask AskGift(uint32 receiver, GuildGiftRules::Offer const& offer);
    // The same for a person's gift: `sponsor` found the thing, and is judged alone
    GuildOrderRules::Ask AskPersonGift(uint32 person, uint32 sponsor, GuildGiftRules::Offer const& offer);
    // World thread, a fixture: the bot's open orders have run `seconds` longer; the number of them
    uint32 AgeOrders(uint32 bot, uint32 seconds);
    // Any thread (the bot's own): GuildOrderBoard::Push
    void TellOrder(uint32 order, uint32 bot, GuildOrderRules::Event event, GuildOrderBoard::MountGold gold = {},
                   GuildOrderRules::Brought brought = {})
    {
        _orders.Push(order, bot, event, gold, std::move(brought));
    }

    // World thread. The bot stands at a guild master: it does there what it has to do (Guilds::MasterTaskOf), through
    // the core's handlers and for its own money
    void ActAtMaster(Player* bot, ObjectGuid master);
    // World thread. The bot turns in a guild charter; the guild it makes gets its entry
    void TurnIn(Player* bot, ObjectGuid charter);
    // World thread. A random bot's guild charter was offered to the bot: it signs or declines
    void AnswerOffer(Player* bot, ObjectGuid petition);
    // World thread. A random bot invited the bot into a guild of either book: it joins or declines, into a person's
    // guild as if its leader had asked
    void AnswerInvite(Player* bot);
    // World thread. A person invited the random bot into its guild, or offered it its guild charter: the bot answers by
    // GuildRules::AnswerPerson, joins (signs) or declines, and says why
    void AnswerPersonInvite(Player* bot, Player* person);
    void AnswerPersonCharter(Player* bot, Player* person, ObjectGuid petition);
    // World thread. A person asks the bot in conversation for one guild (the bridge's join_guild): what it comes to. A
    // refusal writes its decision row, and the bot names the member that may invite when it may not itself
    GuildRules::PersonGuild JudgePersonAsk(Player* bot, Player* person);
    // World thread. Does what JudgePersonAsk allows: the bot leaves its guild and joins the person's in this call, the
    // person's word being the invitation, or its guild invites the person, who answers in the game's window. False when
    // it is refused by now or the core refuses
    bool ActOnPersonAsk(Player* bot, Player* person);

    // .playerbots guild list: the counters and every entry
    static bool HandleListCommand(ChatHandler* handler, char const* args);
    // .playerbots guild show <member | guild name>: one entry with the core's facts
    static bool HandleShowCommand(ChatHandler* handler, char const* args);
    // .playerbots guild check <member | bot | guild name> [entry=yes|none] [aim=A] [members=N] [target=N]
    // [founder=<name>] and, of a bot, [open=yes|no] [wish=yes|no] [charter=none|granted|bought|lapsed] [free=yes|no]:
    // [rank=<rank>|none]: a FIXTURE check. wish: it would be granted a place; free: its faction has one, by the last
    // sweep's bots. Of a guild also [event=yes|none], a meeting stands, and [motd=yes|none], the message of the day is
    // the stored meeting's announcement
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
    // .playerbots guild reserve <bot>: it counts as a reserved bot until the restart
    static bool HandleReserveCommand(ChatHandler* handler, char const* args);
    // .playerbots guild recruit <member | guild name> [expect=<bot>|none]: the guild looks for a member now, and
    // invites whom it picks. A FIXTURE check of the pick
    static bool HandleRecruitCommand(ChatHandler* handler, char const* args);
    // .playerbots guild target <member | guild name> <size>: its target size until the restart, 0 = its own again. Of
    // a person's guild the size from which its bots invite nobody
    static bool HandleTargetCommand(ChatHandler* handler, char const* args);
    // .playerbots guild age <member> <days> [<played hours>]: it joined so much longer ago and its guild, if it has one
    // member, has been alone for so much longer; it joined and last weighed another guild so many played hours earlier
    static bool HandleAgeCommand(ChatHandler* handler, char const* args);
    // .playerbots guild away <member> <days>: it counts as offline for so long until the restart, 0 = as it is
    static bool HandleAwayCommand(ChatHandler* handler, char const* args);
    // .playerbots guild review <member>: its guild's end, leader and ranks are judged now, then whether it changes
    static bool HandleReviewCommand(ChatHandler* handler, char const* args);
    // .playerbots guild event <member | guild name> [at=<seconds> | end]: its next meeting is planned now, as if it had
    // none yet, and announced. at=: the standing one, else a planned one, starts so many seconds from now (or before
    // now), at the same place. end: the standing one is over. A FIXTURE check that it was done
    static bool HandleEventCommand(ChatHandler* handler, char const* args);
    // .playerbots guild charter <bot> <guild name>: it is granted a place under that name, whatever its wish
    static bool HandleCharterCommand(ChatHandler* handler, char const* args);

private:
    // What a command's words name: a guild, or an entry whose guild is gone
    struct Subject
    {
        uint32 id = 0;
        Guild* guild = nullptr;
        Entry const* entry = nullptr;
        uint32 bot = 0;  // guid counter of a random bot named, 0 for a guild's or a person's name
    };

    // What a guild's search came to
    struct Search
    {
        uint32 bot = 0;  // guid counter of the invited, 0 = nobody
        GuildRules::InviteSource source = GuildRules::InviteSource::Zone;
        float worth = 0.0f;  // to the guild
        size_t candidates = 0;
        char const* why = "";  // nobody was invited
    };

    // What a member's look at other guilds came to
    struct Review
    {
        bool judged = false;
        GuildRules::Change change = GuildRules::Change::Stay;
        std::string_view why = "";  // it stays
    };

    // A person's ask for one guild, weighed
    struct PersonPlan
    {
        GuildRules::PersonGuild end = GuildRules::PersonGuild::NoGuild;
        Guild* guild = nullptr;     // the one both would be in, null when neither has one
        Player* inviter = nullptr;  // who invites into it
        uint32 score = 0;           // the bot's acquaintance with the person
        uint32 friends = 0;  // BotJoins and its refusals: the bot's in its own guild; else the person's in the bot's
    };

    GuildBook() = default;

    Subject Find(std::string_view text) const;
    std::string Describe(Subject const& subject) const;
    // Drops the entry of a guild that is gone or that a person leads (its members go to the persons' book), else renews
    // its name, target and members
    void Judge(uint32 id);
    void KnowMembers(uint32 id, Entry& entry, Guild const& guild, uint32 now);
    // The one-time disband of GuildRules::DisbandsAtLoad
    void DisbandLeftovers();
    // After Judge, never at the load: the end of a guild left alone, the heir of a leader that is gone, the ranks
    void Govern(uint32 id, uint32 now);
    // Counts the running time since the guild's last look to its offline members and to a guild of one
    void TallyAbsence(uint32 id, Entry& entry, Guild const& guild, uint32 now);
    std::vector<GuildRules::MemberFacts> MembersOf(Entry const& entry, Guild const& guild, uint32 now) const;
    void TakeArrivals();
    void TakeWishes();
    void TakeNotices();
    void TakeGiftWords();
    // Publishes Guilds::GiftPersons, once per refresh of the who-list
    void LookAtGiftPersons();
    // The bots of a guild of either book, null when neither has it
    Guilds::BotMembers* BotsOf(uint32 guild);
    // The search of a guild of either book, null when neither has it
    Guilds::Recruiting* RecruitingOf(uint32 guild);
    // The guild of an order stands: a book has it, or a person leads it whom the memory-only book does not know yet
    bool StandsForOrders(uint32 guild) const;
    // The members that can cast the recipe, or have the skill to gather it: read from who is online, remembered of
    // the others
    std::vector<GuildOrderRules::Crafter> CraftersOf(Guilds::BotMembers const& members,
                                                     GuildOrderRules::WishRecipe const& recipe) const;
    // Every member as one that may give the receiver something
    std::vector<GuildGiftRules::Sponsor> SponsorsOf(Guilds::BotMembers const& members, uint32 receiver) const;
    // Seconds; 0 while online. `bot`: the member, null when it is offline
    uint32 OfflineFor(uint32 guid, Member const& member, Player const* bot) const;
    // Plans the next meeting when none stands, asks for its raid or forms its parties in time, and keeps its
    // announcement
    void Meet(uint32 id, uint32 now);
    std::vector<GuildRules::Raider> ActiveOf(Entry const& entry, Guild const& guild, uint32 now) const;
    // One try to ask for the meeting's raid, picked anew: by the leader or an officer at the meeting
    // (GuildRules::RaidAskers), offered first to the others there. The row gives the outcome when it changes
    void AskRaid(uint32 id, Entry& entry, Guild const& guild, uint32 now);
    // The meeting after `last`, a raid where GuildRules::PickRaid finds one, at a place near its members that are
    // online; empty when planned, else the reason
    std::string_view PlanNext(uint32 id, GuildRules::Meeting const& last, uint32 now);
    // The members at the meeting, split into parties (GuildRules::SplitMeeting), each asked for; the row says why none
    void FormParties(uint32 id, Entry const& entry, Guild const& guild);
    // The party's request, offered to its other members alone: by the split's asker, else by the first member that
    // assembly does not refuse. False when it refuses all
    bool AskParty(uint32 id, GuildRules::MeetingParty const& party) const;
    // The member leaves by the core; the last one's leave ends the guild and its entry
    void Remove(uint32 bot, uint32 id);
    // An open member whose span is over weighs its friends' guilds and a raiding one, and goes to the first worth it
    Review ReviewChange(Player* bot, uint32 now);
    // The heir of a guild whose leader wants to go; nothing for a guild that is not the book's
    std::optional<uint32> HeirOf(Guild const& guild, uint32 now) const;
    // Empty when nothing keeps the bot, guildless or not, from moving to the inviter's guild; else the reason
    std::string_view MayMove(Player* bot, Player* inviter, Guild const& there, uint32 now) const;
    // Leave (a guildless bot has none), invitation and join in one go; empty when done, else the reason and the bot is
    // where it was
    std::string_view MoveTo(Player* bot, Player* inviter, Guild& there, uint32 now);
    PersonPlan PlanWithPerson(Player* bot, Player* person, uint32 now) const;
    void Drop(uint32 id, char const* why);
    // A guild the bot just made
    void AddEntry(Player* founder, Guild& guild);
    // A person's guild that a random bot leads now: its entry, with the members the persons' book knew
    void TakeBack(uint32 id);
    // The entry of a guild led by a random bot, with its leader's aim, and the veterans' right to invite
    Entry& MakeEntry(Guild& guild);
    // The changed rows and the views, when there are any
    void Flush();
    void PublishView();

    bool IsOpen(uint32 bot) const;
    // A place granted to it, a charter it holds, or its signature on another's
    bool IsPromised(uint32 bot) const;
    // Its money, friends and promise are read only when it has the wish. The reserve stays 0: the errand judges it
    GuildRules::FounderFacts FactsOf(uint32 bot) const;
    uint32 FreePlaces(uint32 team) const;
    // The next bots of the sweep; at its end each faction's strongest wish gets a free place
    void Sweep(uint32 now);
    void Grant(GuildRules::FounderFacts const& founder, uint32 free, uint32 now);
    // The place and the name are the founder's until its charter ends
    void Promise(uint32 founder, std::string const& name, uint32 now);
    // The core takes it for a charter, and no guild and no charter has it
    bool IsFreeName(std::string const& name) const;
    // A free name of the pool that suits the founder (GuildRules::DrawName), empty when none is left
    std::string PickName(uint32 founder) const;
    void JudgeCharter(uint32 owner, uint32 now);
    // One offer of the charter to a guildless bot in sight, by the game's own packet: the bot answers when it reads it
    void OfferCharter(uint32 owner, Charter& charter, uint32 now);
    // What the guild the charter would make is worth to the bot
    float WorthToSigner(uint32 bot, uint32 owner, uint32 petition) const;
    // Takes back an invitation nobody answered, and searches when it is time; a guild of either book
    void Recruit(uint32 id, uint32 now);
    // The guild's search through an online member that may invite: its friends, the bots it was grouped with, its zone.
    // A book's guild weighs them, a person's takes any
    Search Invite(uint32 id, uint32 now);
    // A bot of a person's guild invited the bot
    void AnswerForPerson(Player* bot, Guild& guild);
    // An hourly row of the bot, for the readings of guildless bots, guild sizes and levels
    void WriteCensus(uint32 bot, uint32 team) const;
    void Lapse(uint32 owner, char const* why, uint32 signatures, uint32 now);
    void RemoveCharter(uint32 owner);

    std::vector<GuildRules::PoolName> _names;  // playerbots_guild_names, read at the load
    std::map<uint32, Entry> _entries;          // by guild id; ordered, so the pass can go on after the last one judged
    std::unordered_set<uint32> _dirty;
    std::unordered_set<uint32> _deletes;
    // A member's rows to write and to delete: the guild and the bot
    std::set<std::pair<uint32, uint32>> _dirtyMembers;
    std::set<std::pair<uint32, uint32>> _deletedMembers;
    std::mutex _arrivalsLock;
    std::vector<std::pair<uint32, uint32>> _arrivals;  // under the lock: the guild and the bot
    std::atomic<bool> _arrivalsQueued{false};
    std::mutex _wishesLock;
    std::vector<GuildOrderRules::Wish> _wishes;  // under the lock
    std::atomic<bool> _wishesQueued{false};
    struct Notice
    {
        uint32 bot = 0;
        uint32 person = 0;
        char const* detail = nullptr;
        std::vector<GuildOrderRules::Material> missing;
    };
    std::mutex _noticesLock;
    std::vector<Notice> _notices;  // under the lock
    std::atomic<bool> _noticesQueued{false};
    std::mutex _giftWordsLock;
    std::vector<GiftWord> _giftWords;  // under the lock
    std::atomic<bool> _giftWordsQueued{false};
    uint64 _giftPersonsSeen = 0;  // the who-list's refresh LookAtGiftPersons read last
    uint32 _cursor = 0;
    GuildPersons _persons;
    GuildOrderBoard _orders;
    std::map<uint32, Charter> _charters;  // by the founder's guid counter; ordered as _entries
    std::unordered_set<uint32> _dirtyCharters;
    std::unordered_set<uint32> _deletedCharters;
    uint32 _charterCursor = 0;
    std::unordered_set<uint32> _reserved;      // the fixture's, memory only
    std::unordered_map<uint32, uint32> _away;  // the fixture's, memory only: by guid counter, seconds offline
    // The sweep under way
    std::shared_ptr<Planner::WhoSnapshot const> _sweep;  // null between sweeps
    size_t _sweepNext = 0;
    uint32 _sweepAt = 0;                                                // game time of the next one
    std::array<std::optional<GuildRules::FounderFacts>, 2> _strongest;  // by TeamId
    std::array<uint32, 2> _teamBots{};                                  // of the last sweep, by TeamId
    uint32 _censusAt = 0;                                               // game time of the next census, 0 = not set yet
    bool _inCensus = false;                                             // the sweep under way writes it
    bool _viewStale = false;  // a bot's task at the guild master changed without a row
    uint64 _rowsWritten = 0;
    uint64 _rowsDeleted = 0;
    bool _viewEnabled = false;  // Playerbots.Guilds.Enable at the last publish
};

#endif
