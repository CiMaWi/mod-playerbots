/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GUILDRULES_H
#define _PLAYERBOT_GUILDRULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>
#include <vector>

#include "TraitRules.h"

// The judgements of the bots' guilds: who founds one, what it is for, how large it wants to be, who joins, changes,
// leads and may be replaced. Game-free: callers fill plain facts from their snapshots, and no rule looks at more than
// one guild's members or one bot's offers. The first values are judged by the population that
// tests/guild-rules-selftest.cpp simulates.
//
// - Spans are seconds of running server time; the span between two judgements of a change is played time.
// - A friend is a pair at or above FriendRules' friend score; the caller counts them.
// - Every worth is a sum of parts between 0 and 1 times their weight, so a bar can be read against the weights.
namespace GuildRules
{
constexpr uint32_t HOUR = 3600;
constexpr uint32_t DAY = 24 * HOUR;
constexpr uint32_t NEVER = std::numeric_limits<uint32_t>::max();  // "how long ago" of what never happened

constexpr uint32_t DEFAULT_BOTS_PER_GUILD = 50;
constexpr uint32_t DEFAULT_RESERVED_PERCENT = 30;

constexpr uint32_t NEAR_LEVELS = 5;

inline bool LevelsNear(uint32_t a, uint32_t b) { return (a > b ? a - b : b - a) <= NEAR_LEVELS; }

inline bool NearCap(uint32_t level, uint32_t cap) { return level + NEAR_LEVELS >= cap; }

// ---- Open or reserved

constexpr uint64_t RESERVED_SALT = 0x6715D0A7B1E55EDULL;

// A reserved bot stays out of every bot guild. Rolled by the guid alone; a higher percentage only adds bots
inline bool IsReserved(uint32_t guid, uint32_t reservedPercent)
{
    uint64_t state = guid ^ RESERVED_SALT;
    return TraitRules::NextRandom(state) % 100 < reservedPercent;
}

// ---- Places

// Per faction: how many bot guilds its bots carry
inline uint32_t Places(uint32_t factionBots, uint32_t botsPerGuild)
{
    return botsPerGuild ? factionBots / botsPerGuild : 0;
}

// Living guilds and running charters both hold a place. Fewer places than guilds only stops new charters
inline uint32_t FreePlaces(uint32_t places, uint32_t livingGuilds, uint32_t runningCharters)
{
    uint32_t const taken = livingGuilds + runningCharters;
    return places > taken ? places - taken : 0;
}

// ---- Founding

constexpr float WISH_DRIVE = 0.4f;
constexpr float WISH_CONFIDENCE = 0.35f;
constexpr float WISH_SOCIABILITY = 0.25f;
constexpr float WISH_BAR = 0.15f;  // about three bots in ten
constexpr uint32_t FOUNDER_FRIENDS = 2;
constexpr uint32_t FOUNDER_COPPER = 1000;   // the charter's 10 silver
constexpr uint32_t CHARTER_LIFE = 7 * DAY;  // Playerbots.Guilds.CharterSeconds
constexpr uint32_t GRANT_LIFE = DAY;        // a place granted and no charter bought for it

struct FounderFacts
{
    uint32_t guid = 0;
    float wish = 0.0f;
    uint32_t openGuildlessFriends = 0;
    uint64_t copper = 0;
    uint64_t reserveCopper = 0;
    uint32_t sinceLapsedCharter = NEVER;
    bool open = false;
    bool inGuild = false;
    bool promised = false;  // holds or signed a running charter
};

// -1..+1
inline float Wish(TraitRules::BotTraits const& traits)
{
    using TraitRules::Trait;
    using TraitRules::Unit;
    return WISH_DRIVE * Unit(traits, Trait::Drive) + WISH_CONFIDENCE * Unit(traits, Trait::Confidence) +
           WISH_SOCIABILITY * Unit(traits, Trait::Sociability);
}

// A founder whose charter lapsed waits another charter's life, so the strongest wish can't hold a place forever
inline bool MayFound(FounderFacts const& facts, uint32_t charterLife)
{
    return facts.open && !facts.inGuild && !facts.promised && facts.wish >= WISH_BAR &&
           facts.openGuildlessFriends >= FOUNDER_FRIENDS && facts.copper >= facts.reserveCopper + FOUNDER_COPPER &&
           facts.sinceLapsedCharter >= charterLife;
}

// The order of asking while more bots wish than there are places
inline bool AsksSooner(FounderFacts const& a, FounderFacts const& b)
{
    return a.wish != b.wish ? a.wish > b.wish : a.guid < b.guid;
}

enum class CharterState : uint8_t
{
    Running,
    Full,
    Lapsed
};

// A full charter has a second life to be turned in, so it ends too when its founder never comes
inline CharterState JudgeCharter(uint32_t signatures, uint32_t signaturesNeeded, uint32_t age, uint32_t charterLife)
{
    bool const full = signatures >= signaturesNeeded;
    if (age >= charterLife && (!full || age - charterLife >= charterLife))
        return CharterState::Lapsed;

    return full ? CharterState::Full : CharterState::Running;
}

inline bool GrantLapsed(uint32_t age, uint32_t charterLife) { return age >= std::min(GRANT_LIFE, charterLife); }

// What the book holds of a founder; the first two take a place
enum class CharterStage : uint8_t
{
    Granted,  // it may buy its charter
    Bought,
    Lapsed  // it waits before it may ask again
};
constexpr std::size_t CHARTER_STAGE_COUNT = 3;
constexpr std::array<std::string_view, CHARTER_STAGE_COUNT> CHARTER_STAGE_WORDS = {"granted", "bought", "lapsed"};

constexpr std::string_view CharterStageWord(CharterStage stage)
{
    return CHARTER_STAGE_WORDS[static_cast<std::size_t>(stage)];
}

constexpr bool TakesPlace(CharterStage stage) { return stage != CharterStage::Lapsed; }

constexpr uint32_t CHARTER_ITEM = 5863;
constexpr uint32_t OFFER_EVERY = 3;  // seconds between two offers of one charter

// ---- At the guild master

// What a bot has to do at a guild master, in the order of a founding
enum class MasterTask : uint8_t
{
    None,
    BuyCharter,
    TurnIn,
    BuyEmblem
};

constexpr uint32_t EMBLEM_COPPER = 100000;  // the core's 10 gold

constexpr uint32_t PriceOf(MasterTask task)
{
    return task == MasterTask::BuyCharter ? FOUNDER_COPPER : task == MasterTask::BuyEmblem ? EMBLEM_COPPER : 0;
}

// The price above what the bot's own needs keep; a full charter is turned in for nothing
constexpr bool Affords(MasterTask task, uint64_t copper, uint64_t reserveCopper)
{
    uint32_t const price = PriceOf(task);
    return !price || (copper >= price && copper - price >= reserveCopper);
}

// ---- Aim

enum class Aim : uint8_t
{
    Questing,
    Raiding,
    Professions,
    Social
};
constexpr std::size_t AIM_COUNT = 4;
constexpr std::array<std::string_view, AIM_COUNT> AIM_WORDS = {"questing", "raiding", "professions", "social"};

constexpr std::string_view AimWord(Aim aim) { return AIM_WORDS[static_cast<std::size_t>(aim)]; }

constexpr bool ParseAim(std::string_view word, Aim& aim)
{
    for (std::size_t i = 0; i < AIM_COUNT; ++i)
        if (AIM_WORDS[i] == word)
        {
            aim = static_cast<Aim>(i);
            return true;
        }

    return false;
}

// What each aim's raw score is for a bot of a given wish (base + perWish * wish) and its spread around that, fitted
// over the bots that wish to found (the selftest measures it). A founder's score is what it has beyond that, so the
// wish, which shares its traits with raiding and social, decides who founds and not what for
struct AimScale
{
    float base;
    float perWish;
    float spread;
};
constexpr std::array<AimScale, AIM_COUNT> AIM_SCALES = {{
    {0.08f, 0.0f, 0.32f},
    {0.01f, 0.8f, 0.16f},
    {0.14f, 0.0f, 0.24f},
    {-0.02f, 0.5f, 0.30f},
}};
constexpr float FIT_PER_SCORE = 0.8f;

inline bool HasInterest(TraitRules::BotTraits const& traits, TraitRules::Interest interest)
{
    uint8_t const stored = static_cast<uint8_t>(static_cast<uint8_t>(interest) + 1);
    return std::find(traits.Interests.begin(), traits.Interests.end(), stored) != traits.Interests.end();
}

// Before scaling, each about -1..+1
inline float RawAimScore(TraitRules::BotTraits const& traits, Aim aim)
{
    using TraitRules::Interest;
    using TraitRules::Trait;
    using TraitRules::Unit;
    switch (aim)
    {
        case Aim::Questing:
            return 0.5f * Unit(traits, Trait::Curiosity) + 0.5f * Unit(traits, Trait::Patience);
        case Aim::Raiding:
            return 0.5f * Unit(traits, Trait::Drive) + 0.25f * Unit(traits, Trait::Aggression) +
                   0.25f * Unit(traits, Trait::Confidence);
        case Aim::Professions:
            return (HasInterest(traits, Interest::Crafting) ? 0.4f : 0.0f) +
                   (HasInterest(traits, Interest::Trading) ? 0.3f : 0.0f) + 0.3f * Unit(traits, Trait::Thrift);
        case Aim::Social:
            return 0.5f * Unit(traits, Trait::Sociability) + 0.25f * Unit(traits, Trait::Warmth) +
                   0.25f * Unit(traits, Trait::Talkativeness);
    }
    return 0.0f;
}

// In spreads from what a founder of this wish has on average
inline float AimScore(TraitRules::BotTraits const& founder, Aim aim)
{
    AimScale const& scale = AIM_SCALES[static_cast<std::size_t>(aim)];
    return (RawAimScore(founder, aim) - scale.base - scale.perWish * Wish(founder)) / scale.spread;
}

// The founder's best aim; it stays the guild's when the leader changes
inline Aim AimOf(TraitRules::BotTraits const& founder)
{
    Aim best = Aim::Questing;
    for (std::size_t i = 1; i < AIM_COUNT; ++i)
        if (AimScore(founder, static_cast<Aim>(i)) > AimScore(founder, best))
            best = static_cast<Aim>(i);
    return best;
}

// How well an aim suits any bot, 0..1
inline float AimFit(TraitRules::BotTraits const& traits, Aim aim)
{
    return std::clamp(0.5f + FIT_PER_SCORE * RawAimScore(traits, aim), 0.0f, 1.0f);
}

// ---- Target size

constexpr uint32_t SMALL_TARGET_MIN = 20;
constexpr uint32_t SMALL_TARGET_MAX = 30;
constexpr uint32_t SOCIAL_TARGET = 60;
constexpr uint32_t RAID_SIZE_PERCENT = 140;
constexpr uint64_t TARGET_SALT = 0x5A7E0F6D1C3B29ULL;

// The largest raid of the tier that ends at `levelCap`: 40 up to 60, 25 above (the tier is known by its cap alone)
inline uint32_t LargestRaid(uint32_t levelCap) { return levelCap <= 60 ? 40 : 25; }

// The tier's largest raid plus 40 %: 56 for a raid of 40
inline uint32_t RaidSize(uint32_t largestRaid) { return (largestRaid * RAID_SIZE_PERCENT + 50) / 100; }

// 20 to 30, each guild its own, fixed by its id
inline uint32_t SmallTarget(uint32_t guildId)
{
    uint64_t state = guildId ^ TARGET_SALT;
    return SMALL_TARGET_MIN +
           static_cast<uint32_t>(TraitRules::NextRandom(state) % (SMALL_TARGET_MAX - SMALL_TARGET_MIN + 1));
}

// The size a guild wants, no hard stop. A raiding guild's rises with the share of its members near the cap
inline uint32_t Target(Aim aim, uint32_t guildId, uint32_t members, uint32_t membersNearCap, uint32_t largestRaid)
{
    if (aim == Aim::Social)
        return SOCIAL_TARGET;

    uint32_t const smallest = SmallTarget(guildId);
    uint32_t const raid = RaidSize(largestRaid);
    if (aim != Aim::Raiding || !members || raid <= smallest)
        return smallest;

    return smallest + (raid - smallest) * std::min(membersNearCap, members) / members;
}

// ---- What a guild lacks

constexpr uint32_t MEMBERS_PER_TANK = 8;
constexpr uint32_t MEMBERS_PER_HEALER = 4;
constexpr uint32_t MEMBERS_PER_CRAFTER = 10;

// One for each full or started `perMember` members: a guild of 9 lacks its second tank
inline bool Lacks(uint32_t have, uint32_t members, uint32_t perMember)
{
    return have * perMember < std::max<uint32_t>(members, 1);
}
inline bool LacksTank(uint32_t tanks, uint32_t members) { return Lacks(tanks, members, MEMBERS_PER_TANK); }
inline bool LacksHealer(uint32_t healers, uint32_t members) { return Lacks(healers, members, MEMBERS_PER_HEALER); }
inline bool LacksCraft(uint32_t crafters, uint32_t members) { return Lacks(crafters, members, MEMBERS_PER_CRAFTER); }

// ---- Joining: both worths

constexpr float FRIENDS_WEIGHT = 1.0f;
constexpr float LEVEL_WEIGHT = 0.5f;
constexpr float AIM_WEIGHT = 0.5f;
constexpr uint32_t FRIENDS_FULL = 3;       // more friends inside add nothing
constexpr float LEVEL_NEUTRAL = 0.5f;      // where the aim asks for no level
constexpr float MISSING_ROLE_PART = 0.6f;  // of a raiding guild's preference, before drive
constexpr float OVER_COST = 0.20f;         // per member above the target: friends pass up to about ten
constexpr float GUILD_BAR = 0.0f;          // up to its target a guild takes anyone, the worthiest first
constexpr float BOT_BAR = 0.20f;           // without friends inside or near levels the aim must suit it

struct GuildFacts
{
    Aim aim = Aim::Questing;
    uint32_t members = 0;
    uint32_t membersNear = 0;  // within NEAR_LEVELS of the candidate
    uint32_t target = 0;
};

struct CandidateFacts
{
    uint32_t friendsInside = 0;
    float drive = 0.0f;        // -1..+1
    float aimFit = 0.0f;       // AimFit of the guild's aim
    bool fillsRole = false;    // a role the guild lacks
    bool bringsCraft = false;  // a craft the guild lacks
};

inline float FriendsPart(uint32_t friendsInside)
{
    return static_cast<float>(std::min(friendsInside, FRIENDS_FULL)) / static_cast<float>(FRIENDS_FULL);
}

inline float NearPart(GuildFacts const& guild)
{
    return guild.members
               ? static_cast<float>(std::min(guild.membersNear, guild.members)) / static_cast<float>(guild.members)
               : 0.0f;
}

// What this bot is worth to the guild. The first member above the target already costs
inline float WorthToGuild(GuildFacts const& guild, CandidateFacts const& bot)
{
    float level = NearPart(guild);
    float preference = 0.0f;
    switch (guild.aim)
    {
        case Aim::Questing:
            preference = level;
            break;
        case Aim::Raiding:
            // Lower levels stay welcome
            level = std::max(level, LEVEL_NEUTRAL);
            preference = (bot.fillsRole ? MISSING_ROLE_PART : 0.0f) +
                         (1.0f - MISSING_ROLE_PART) * std::clamp(bot.drive, 0.0f, 1.0f);
            break;
        case Aim::Professions:
            preference = bot.bringsCraft ? 1.0f : 0.0f;
            break;
        case Aim::Social:
            level = LEVEL_NEUTRAL;
            preference = bot.friendsInside ? 1.0f : 0.0f;
            break;
    }

    uint32_t const over = guild.members + 1 > guild.target ? guild.members + 1 - guild.target : 0;
    return FRIENDS_WEIGHT * FriendsPart(bot.friendsInside) + LEVEL_WEIGHT * level + AIM_WEIGHT * preference -
           OVER_COST * static_cast<float>(over);
}

inline float WorthToBot(GuildFacts const& guild, CandidateFacts const& bot)
{
    return FRIENDS_WEIGHT * FriendsPart(bot.friendsInside) + LEVEL_WEIGHT * NearPart(guild) + AIM_WEIGHT * bot.aimFit;
}

inline bool GuildWants(float worthToGuild) { return worthToGuild >= GUILD_BAR; }
inline bool BotWants(float worthToBot) { return worthToBot >= BOT_BAR; }

// ---- Ranks

// The core's default ranks, in their order
enum class Rank : uint8_t
{
    Leader,
    Officer,
    Veteran,
    Member,
    Initiate
};
constexpr std::array<std::string_view, 5> RANK_WORDS = {"leader", "officer", "veteran", "member", "initiate"};

constexpr std::string_view RankWord(Rank rank) { return RANK_WORDS[static_cast<std::size_t>(rank)]; }

constexpr uint32_t MEMBERS_PER_OFFICER = 8;
constexpr uint32_t MEMBER_AFTER = DAY;
constexpr uint32_t VETERAN_AFTER = 3 * DAY;
constexpr uint32_t ACTIVE_WITHIN = 3 * DAY;
constexpr uint32_t LEADER_GONE_AFTER = 14 * DAY;

struct MemberFacts
{
    uint32_t guid = 0;
    uint32_t inGuild = 0;     // since it joined
    uint32_t offlineFor = 0;  // 0 while online
    Rank rank = Rank::Initiate;
};

inline bool IsActive(MemberFacts const& member) { return member.offlineFor < ACTIVE_WITHIN; }

inline bool ServedLonger(MemberFacts const& a, MemberFacts const& b)
{
    return a.inGuild != b.inGuild ? a.inGuild > b.inGuild : a.guid < b.guid;
}

// The rank of every member, in the order given: the longest-serving active members past their first days are the
// officers, one for each full eight members. A veteran away for long is a member until it is back
inline std::vector<Rank> AssignRanks(std::vector<MemberFacts> const& members, uint32_t leader)
{
    std::vector<Rank> ranks(members.size(), Rank::Initiate);
    std::vector<std::size_t> service;
    for (std::size_t i = 0; i < members.size(); ++i)
    {
        MemberFacts const& member = members[i];
        if (member.guid == leader)
            ranks[i] = Rank::Leader;
        else if (member.inGuild >= MEMBER_AFTER)
        {
            bool const active = IsActive(member);
            ranks[i] = active && member.inGuild >= VETERAN_AFTER ? Rank::Veteran : Rank::Member;
            if (active)
                service.push_back(i);
        }
    }

    std::size_t const seats = std::min(service.size(), members.size() / MEMBERS_PER_OFFICER);
    std::sort(service.begin(), service.end(),
              [&members](std::size_t a, std::size_t b) { return ServedLonger(members[a], members[b]); });
    for (std::size_t i = 0; i < seats; ++i)
        ranks[service[i]] = Rank::Officer;

    return ranks;
}

inline bool MayInvite(Rank rank) { return rank <= Rank::Veteran; }

inline bool LeaderGone(uint32_t leaderOfflineFor) { return leaderOfflineFor >= LEADER_GONE_AFTER; }

// The longest-serving active officer; a guild without one takes the next lower rank that has an active member.
// Nothing when nobody else is active: the leader stays, and the next look asks again
inline std::optional<uint32_t> PickSuccessor(std::vector<MemberFacts> const& members, uint32_t leader)
{
    MemberFacts const* best = nullptr;
    for (MemberFacts const& member : members)
    {
        if (member.guid == leader || !IsActive(member))
            continue;

        if (!best || (member.rank != best->rank ? member.rank < best->rank : ServedLonger(member, *best)))
            best = &member;
    }
    return best ? std::optional<uint32_t>(best->guid) : std::nullopt;
}

// ---- Inviting

constexpr uint32_t INVITE_EVERY = HOUR / 3;      // between two searches of a guild
constexpr uint32_t INVITE_ANSWERED_WITHIN = 60;  // seconds; then the invitation is taken back
constexpr uint32_t REFUSAL_REMEMBERED = 7 * DAY;

// In the order of asking
enum class InviteSource : uint8_t
{
    Friend,
    GroupedWith,
    Zone
};
constexpr std::array<std::string_view, 3> INVITE_SOURCE_WORDS = {"friend", "grouped_with", "zone"};

constexpr std::string_view InviteSourceWord(InviteSource source)
{
    return INVITE_SOURCE_WORDS[static_cast<std::size_t>(source)];
}

enum class AskVerdict : uint8_t
{
    Ask,
    NoRight,
    InvitePending,
    OtherFaction,
    Reserved,
    InGuild,
    Promised,
    RefusedLately
};

struct AskFacts
{
    Rank inviter = Rank::Initiate;
    bool invitePending = false;  // of any member of the guild
    bool sameFaction = false;
    bool open = false;
    bool inGuild = false;
    bool promised = false;  // holds or signed a running charter
    uint32_t sinceRefusal = NEVER;
};

inline AskVerdict MayAsk(AskFacts const& facts)
{
    if (!MayInvite(facts.inviter))
        return AskVerdict::NoRight;
    if (facts.invitePending)
        return AskVerdict::InvitePending;
    if (!facts.sameFaction)
        return AskVerdict::OtherFaction;
    if (!facts.open)
        return AskVerdict::Reserved;
    if (facts.inGuild)
        return AskVerdict::InGuild;
    if (facts.promised)
        return AskVerdict::Promised;
    if (facts.sinceRefusal < REFUSAL_REMEMBERED)
        return AskVerdict::RefusedLately;
    return AskVerdict::Ask;
}

struct InviteCandidate
{
    uint32_t guid = 0;
    InviteSource source = InviteSource::Zone;
    float worthToGuild = 0.0f;
};

// The index of the one to invite among those MayAsk lets through: by source, then by worth
inline std::optional<std::size_t> PickInvite(std::vector<InviteCandidate> const& candidates)
{
    std::optional<std::size_t> best;
    for (std::size_t i = 0; i < candidates.size(); ++i)
    {
        InviteCandidate const& candidate = candidates[i];
        if (!GuildWants(candidate.worthToGuild))
            continue;

        if (!best || candidate.source < candidates[*best].source ||
            (candidate.source == candidates[*best].source && candidate.worthToGuild > candidates[*best].worthToGuild))
            best = i;
    }
    return best;
}

// Who is offered a charter first: the founder's friends, then the nearest. A stranger only in a city
struct OfferCandidate
{
    bool isFriend = false;
    float yards = 0.0f;
};

inline bool OfferedSooner(OfferCandidate const& a, OfferCandidate const& b)
{
    return a.isFriend != b.isFriend ? a.isFriend : a.yards < b.yards;
}

inline bool MayOffer(OfferCandidate const& candidate, bool inCity, float sightYards)
{
    return (candidate.isFriend || inCity) && candidate.yards <= sightYards;
}

// Both sides of a charter's offer: the signer judges the founder and the signers so far as the guild they will be
enum class SignAnswer : uint8_t
{
    Signs,
    OtherSide,
    Reserved,
    InGuild,
    Promised,
    LowWorth
};
constexpr std::array<std::string_view, 6> SIGN_ANSWER_WORDS = {"signs",    "other_side", "reserved",
                                                               "in_guild", "promised",   "low_worth"};

constexpr std::string_view SignAnswerWord(SignAnswer answer)
{
    return SIGN_ANSWER_WORDS[static_cast<std::size_t>(answer)];
}

inline SignAnswer JudgeOffer(bool sameFaction, bool open, bool inGuild, bool promised, float worthToBot)
{
    if (!sameFaction)
        return SignAnswer::OtherSide;
    if (!open)
        return SignAnswer::Reserved;
    if (inGuild)
        return SignAnswer::InGuild;
    if (promised)
        return SignAnswer::Promised;
    return BotWants(worthToBot) ? SignAnswer::Signs : SignAnswer::LowWorth;
}

inline bool Signs(bool sameFaction, bool open, bool inGuild, bool promised, float worthToBot)
{
    return JudgeOffer(sameFaction, open, inGuild, promised, worthToBot) == SignAnswer::Signs;
}

// ---- Changing

constexpr uint32_t CHANGE_SPAN = 10 * HOUR;
constexpr float CHANGE_MORE_FRIENDS = 2.0f;
constexpr float CHANGE_PER_FRIEND_HERE = 0.5f;
constexpr float CHANGE_LOYALTY_FRIENDS = 2.0f;  // more friends asked of a wholly loyal bot
constexpr float RAID_DRIVE = 0.3f;              // a noticeable trait
constexpr float RAID_LOYALTY = 0.3f;
constexpr float RAID_PER_FRIEND = 0.1f;

enum class Change : uint8_t
{
    Stay,
    ForFriends,
    ForRaiding
};
constexpr std::array<std::string_view, 3> CHANGE_WORDS = {"stay", "friends", "raiding"};

constexpr std::string_view ChangeWord(Change change) { return CHANGE_WORDS[static_cast<std::size_t>(change)]; }

struct ChangeFacts
{
    uint32_t sinceJudged = 0;  // played time
    uint32_t sinceJoined = 0;  // played time
    float loyalty = 0.0f;      // -1..+1
    float drive = 0.0f;
    bool nearCap = false;
    uint32_t friendsHere = 0;
    uint32_t friendsThere = 0;
    Aim aimHere = Aim::Questing;
    Aim aimThere = Aim::Questing;
    float worthThereToGuild = 0.0f;  // the new guild's answer
    float worthThereToBot = 0.0f;
};

inline bool ChangeIsDue(uint32_t sinceJudged, uint32_t sinceJoined)
{
    return sinceJudged >= CHANGE_SPAN && sinceJoined >= CHANGE_SPAN;
}

inline Change JudgeChange(ChangeFacts const& facts)
{
    if (!ChangeIsDue(facts.sinceJudged, facts.sinceJoined) || !GuildWants(facts.worthThereToGuild) ||
        !BotWants(facts.worthThereToBot))
        return Change::Stay;

    float const here = static_cast<float>(facts.friendsHere);
    float const there = static_cast<float>(facts.friendsThere);
    float const loyalty = std::max(facts.loyalty, 0.0f);
    if (facts.nearCap && facts.aimThere == Aim::Raiding && facts.aimHere != Aim::Raiding &&
        facts.drive >= RAID_DRIVE + RAID_LOYALTY * loyalty + RAID_PER_FRIEND * std::max(here - there, 0.0f))
        return Change::ForRaiding;

    if (there - here >= CHANGE_MORE_FRIENDS + CHANGE_PER_FRIEND_HERE * here + CHANGE_LOYALTY_FRIENDS * loyalty)
        return Change::ForFriends;

    return Change::Stay;
}

// A leader that changes hands over first; without an heir it stays. Alone it may leave, which ends the guild
inline bool MustHandOver(Rank rank, uint32_t members) { return rank == Rank::Leader && members > 1; }

// ---- The end, and the replacement at the cap

// `aloneFor`: how long the guild has had one member
inline bool GuildEnds(uint32_t members, uint32_t aloneFor)
{
    return !members || (members == 1 && aloneFor >= CHARTER_LIFE);
}

// A bot at the cap the level 1 stream may not replace for its bot guild's sake
inline bool KeptFromReplacement(Aim aim, Rank rank) { return aim == Aim::Raiding || rank == Rank::Leader; }

// ---- Leftover guilds

// The load disbands the guilds the old code seeded: not in the book, led by a random bot, and nobody but random bots
// in it, online or not. A person, or a bot of a person's account, keeps the guild
inline bool DisbandsAtLoad(bool inBook, bool leaderIsRandomBot, std::vector<bool> const& memberIsRandomBot)
{
    return !inBook && leaderIsRandomBot &&
           std::all_of(memberIsRandomBot.begin(), memberIsRandomBot.end(), [](bool bot) { return bot; });
}
}  // namespace GuildRules

#endif
