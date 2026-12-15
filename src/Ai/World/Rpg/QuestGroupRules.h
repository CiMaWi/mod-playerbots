/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTGROUPRULES_H
#define _PLAYERBOT_QUESTGROUPRULES_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <utility>

#include "GoalModel.h"

// Groups-guilds WS2b (plan 3.9 points 3, 4 and 6; decisions WS.3, WS.28, WS.33, WS.34, WS.36): the one rule that
// decides who joins, stays in and leaves a quest group, when the group moves on and whom a bot asks again. Pure: no
// game header, no config, no state but the pair memory its owner holds. tests/quest-group-rules-selftest.cpp proves it
namespace Planner
{
namespace QuestGroupRules
{
constexpr std::size_t MAX_MEMBERS = 4;  // WS.3: a quest group is at most four

// Playerbots.QuestGroup.* (Bot/QuestGroupConfig.h); the defaults are first values, read from the nights
struct Tuning
{
    // 0..50: how far below its own route's rate a member's shared rate may be, and how far that widens for a close
    // friend who is also the most sociable
    std::uint32_t StayMarginPercent = 10;
    std::uint32_t MaxStayMarginPercent = 25;
    std::uint32_t JoinStepPercent = 5;     // 1..50: the newcomer's gain per member already in
    std::uint32_t LevelGap = 4;            // 0..10
    std::uint32_t CloseFriendScore = 200;  // 1..1000000: a friendship score (FriendMgr::Knows) that widens fully
    std::uint32_t WaitSeconds = 120;       // 1..3600: a stop change waits this long for a member in an interlude
    std::uint32_t AwaySeconds = 900;       // 1..86400: a member in an interlude this long leaves
    std::uint32_t AskSeconds = 1800;       // 1..604800: a pair is asked at most once in this time
    std::uint32_t EliteFillSeconds = 300;  // 1..3600: WS3a, the expected wait for the members an elite quest lacks
};

// What a route earns over its minutes (MemberRoute's worth and minutes: the shared plan's and, from a group of one
// built the same way, the member's own)
struct Figures
{
    float worth{0.0f};
    float minutes{0.0f};

    float Rate() const { return minutes > 0.0f ? worth / minutes : 0.0f; }
};

// A member of a group as it would be, or is: the same value answers the join and the stay
struct Member
{
    Figures shared;
    Figures alone;
    std::uint8_t level{0};
    std::uint32_t friendScore{0};  // the best with another member of this group
    float sociability{0.0f};       // TraitRules::Unit of Sociability, -1..1
};

// What a member's chosen goal is to its group (WS.36): the quest goal stays in its order, an interlude keeps the
// member while it is away, an activity leaves
enum class Use : std::uint8_t
{
    Quest,
    Interlude,
    Activity
};

// When the rates are compared (WS.34): at a join and at the natural breaks, never between
enum class Moment : std::uint8_t
{
    Join,
    Checkpoint,  // the planner's: a route order done
    RouteEnd,    // the shared route's
    Between
};

enum class Verdict : std::uint8_t
{
    Stay,
    Activity,  // leaves: chose something that is not the group's
    Away,      // leaves: an interlude too long
    Rate       // leaves: its own route pays better (the plan's word `rule`)
};

enum class Answer : std::uint8_t
{
    Join,
    Grouped,  // the newcomer is in a group: groups do not merge
    Full,
    Gap,    // the level gap (the plan's word `level_gap`)
    Gain,   // the newcomer's gain is under the join step
    Member  // a member would fail its stay test
};

inline char const* Word(Verdict verdict)
{
    switch (verdict)
    {
        case Verdict::Activity:
            return "activity";
        case Verdict::Away:
            return "away";
        case Verdict::Rate:
            return "rule";
        default:
            return "stay";
    }
}

inline char const* Word(Answer answer)
{
    switch (answer)
    {
        case Answer::Grouped:
            return "grouped";
        case Answer::Full:
            return "full";
        case Answer::Gap:
            return "level_gap";
        case Answer::Gain:
            return "gain";
        case Answer::Member:
            return "member";
        default:
            return "join";
    }
}

// A chosen goal by questing 4's kinds (QU.21, WS.33, WS.36). `classQuest`: a Quest option that is the class quest.
// `runningBack`: the executor's run back after a death, which is no goal kind. A sick wait, a buy trip for strength
// (an Errand) and the hearthstone are interludes; earning for strength is Money. None: nothing chosen, still in order.
// `ownPurpose`: a Join whose target is the asker of the bot's own purpose, the way to its own group's meeting place
// while the group gathers the members its asker asked for (WS3b): the group's own business, so it stays
inline Use Classify(Goals::GoalKind kind, bool classQuest, bool runningBack, bool ownPurpose = false)
{
    if (runningBack)
        return Use::Interlude;

    switch (kind)
    {
        case Goals::GoalKind::None:
            return Use::Quest;
        case Goals::GoalKind::Quest:
            return classQuest ? Use::Activity : Use::Quest;
        // WS3b: the group's own elite request (only its purpose's asker plans one, AsksElite), and dungeons WD26: its
        // dungeon (only the asker, DungeonPartyOf); assembly adds to the group, so asking leaves nothing
        case Goals::GoalKind::EliteQuest:
        case Goals::GoalKind::Dungeon:
            return Use::Quest;
        case Goals::GoalKind::Join:
            return ownPurpose ? Use::Quest : Use::Activity;
        case Goals::GoalKind::Errand:
        case Goals::GoalKind::BuyBag:
        case Goals::GoalKind::SickWait:
        case Goals::GoalKind::Hearth:
            return Use::Interlude;
        default:
            return Use::Activity;
    }
}

// The share of its own rate a member gives up for the group: the base, widened by friendship and sociability, each to
// half the way to the most
inline float Margin(Member const& member, Tuning const& tuning)
{
    float const base = static_cast<float>(tuning.StayMarginPercent) / 100.0f;
    float const most = static_cast<float>(std::max(tuning.StayMarginPercent, tuning.MaxStayMarginPercent)) / 100.0f;
    float const close = static_cast<float>(std::max<std::uint32_t>(tuning.CloseFriendScore, 1));
    float const friendly = std::min(static_cast<float>(member.friendScore) / close, 1.0f);
    float const sociable = std::clamp(member.sociability, 0.0f, 1.0f);
    return base + (most - base) * (friendly + sociable) * 0.5f;
}

inline bool Stays(Member const& member, Tuning const& tuning)
{
    return member.shared.Rate() >= member.alone.Rate() * (1.0f - Margin(member, tuning));
}

// How far a member falls short of its stay test, as a share of the rate it needs to stay: 0 while it stays
inline float Shortfall(Member const& member, Tuning const& tuning)
{
    float const needed = member.alone.Rate() * (1.0f - Margin(member, tuning));
    float const shared = member.shared.Rate();
    return needed > 0.0f && shared < needed ? 1.0f - shared / needed : 0.0f;
}

// Of the members reviewed at one shared plan (bit i of `reviewed`: members[i]), the one that leaves by the rule: the
// one that falls shortest (WS.36, groups and guilds WS13c). The others that fail are reviewed again on the plan made
// without it, which no longer holds its stops; -1: everyone reviewed stays
inline int Leaver(std::span<Member const> members, std::uint32_t reviewed, Tuning const& tuning)
{
    int leaver = -1;
    float worst = 0.0f;
    for (std::size_t i = 0; i < members.size() && i < 32; ++i)
    {
        if (!((reviewed >> i) & 1u))
            continue;
        float const shortfall = Shortfall(members[i], tuning);
        if (shortfall > worst)
        {
            worst = shortfall;
            leaver = static_cast<int>(i);
        }
    }
    return leaver;
}

// Whether `newcomer` joins the group of `members` (a lone bot asked is a group of one). The figures and friendships
// are those of the group with the newcomer in
inline Answer Join(Member const& newcomer, bool grouped, std::span<Member const> members, Tuning const& tuning)
{
    if (grouped)
        return Answer::Grouped;

    if (members.size() >= MAX_MEMBERS)
        return Answer::Full;

    for (Member const& member : members)
    {
        std::uint32_t const gap = member.level > newcomer.level
                                      ? static_cast<std::uint32_t>(member.level - newcomer.level)
                                      : static_cast<std::uint32_t>(newcomer.level - member.level);
        if (gap > tuning.LevelGap)
            return Answer::Gap;
    }

    // Each member already in makes the next join harder (WS.2). Strictly more, so two empty routes form no group
    float const step = static_cast<float>(tuning.JoinStepPercent) / 100.0f * static_cast<float>(members.size());
    if (!(newcomer.shared.Rate() > newcomer.alone.Rate() * (1.0f + step)))
        return Answer::Gain;

    for (Member const& member : members)
        if (!Stays(member, tuning))
            return Answer::Member;

    return Answer::Join;
}

// A member's verdict at a moment. An activity leaves at once; an interlude keeps the member until AwaySeconds,
// whatever its rates; the quest goal's rates are compared only at a join and a natural break
inline Verdict Review(Member const& member, Use use, std::uint32_t interludeSeconds, Moment moment,
                      Tuning const& tuning)
{
    if (use == Use::Activity)
        return Verdict::Activity;

    if (use == Use::Interlude)
        return interludeSeconds >= tuning.AwaySeconds ? Verdict::Away : Verdict::Stay;

    return moment == Moment::Between || Stays(member, tuning) ? Verdict::Stay : Verdict::Rate;
}

// Whether the group moves to its next stop (plan 3.9 point 4): nobody present has work at this one, and no member in
// an interlude is waited for any longer
inline bool MovesOn(bool anyHasWork, bool anyInInterlude, std::uint32_t waitedSeconds, Tuning const& tuning)
{
    return !anyHasWork && (!anyInInterlude || waitedSeconds >= tuning.WaitSeconds);
}

// A pair of bots is asked at most once per AskSeconds, whoever asks (plan 3.9 point 6). Its owner's thread only
class PairMemory
{
public:
    bool MayAsk(std::uint64_t first, std::uint64_t second, std::uint32_t now, Tuning const& tuning) const
    {
        auto const found = _asked.find(Key(first, second));
        return found == _asked.end() || now - found->second >= tuning.AskSeconds;
    }

    void Asked(std::uint64_t first, std::uint64_t second, std::uint32_t now) { _asked[Key(first, second)] = now; }

    // Groups and guilds WS16d-2 (WS.41): the ask of the pair now, which it stamps; refused without a stamp while a side
    // is in an interlude (an errand, the sick wait, the hearth), so that pair is asked again at its next moment and not
    // only after AskSeconds
    bool TakeAsk(std::uint64_t first, std::uint64_t second, std::uint32_t now, Tuning const& tuning, bool interlude)
    {
        if (interlude || !MayAsk(first, second, now, tuning))
            return false;
        Asked(first, second, now);
        return true;
    }

    // A yes that could not be applied was no answer: the pair may be asked again at once
    void Forget(std::uint64_t first, std::uint64_t second) { _asked.erase(Key(first, second)); }

    // Forgets the pairs that may be asked again
    void Prune(std::uint32_t now, Tuning const& tuning)
    {
        std::erase_if(_asked, [&](auto const& entry) { return now - entry.second >= tuning.AskSeconds; });
    }

    std::size_t Size() const { return _asked.size(); }

private:
    static std::pair<std::uint64_t, std::uint64_t> Key(std::uint64_t first, std::uint64_t second)
    {
        return std::minmax(first, second);
    }

    std::map<std::pair<std::uint64_t, std::uint64_t>, std::uint32_t> _asked;
};
}  // namespace QuestGroupRules
}  // namespace Planner

#endif
