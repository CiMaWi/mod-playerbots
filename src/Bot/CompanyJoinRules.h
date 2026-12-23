/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_COMPANYJOINRULES_H
#define _PLAYERBOT_COMPANYJOINRULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "CompanyRules.h"
#include "QuestGroupRules.h"

// Groups-2 GR17 (plan 3.6, decisions GR.10 and GR.11): whether a random bot joins a person's group, and whether a
// group of bots lets a person in. Both are the quest groups' join rule (QuestGroupRules::JoinBar, Margin) with the
// person as a member or as the newcomer, raised by how well each bot knows the person (FriendMgr::Knows, the
// acquaintance score). Its own header: QuestGroupRules.h includes GoalModel.h, which includes CompanyRules.h. Pure;
// company-rules-selftest.cpp proves it
namespace CompanyRules
{
namespace QGR = Planner::QuestGroupRules;

// The answer and its word, one per refusing term (GR.11; a decline's starter says it)
enum class Reply : uint8_t
{
    Take,
    Full,      // the person's group holds four bots (the cap counts bots), or the bots' group holds a person already
    Busy,      // where the bot stands does not yield to an offer (Standing)
    Level,     // the level gap (WS.5, Playerbots.QuestGroup.LevelGap)
    Gain,      // the company does not pay against the bot's own plan, and the bot knows the person
    Stranger,  // the same, and the bot does not know the person (its score below Knowing::knowScore)
    Count
};
constexpr std::array<char const*, static_cast<size_t>(Reply::Count)> REPLY_WORDS = {"take",  "full", "busy",
                                                                                    "level", "gain", "stranger"};

inline char const* ReplyWord(Reply reply)
{
    size_t const index = static_cast<size_t>(reply);
    return index < REPLY_WORDS.size() ? REPLY_WORDS[index] : "take";
}

// Where the bot stands when the offer comes, by the offers' status rule (YieldAtPlan, WS.78)
enum class Standing : uint8_t
{
    Free,    // alone, on a trip or a running order: a take ends it (a target in hand is answered at the plan after)
    Paired,  // in a group of bots (a questing pair): the take owns the leave, so the company must rank above its share
    Interlude,  // on its way to an own need it put first: an errand, the stone home, the sick wait
    Seated      // a seat the status rule holds: a dungeon or elite party, another person's company
};

// What knowing the person adds at the full score, as a share of the bot's own plan's rate
constexpr float KNOWN_BONUS = 0.5f;

inline bool Knows(uint32_t score, Knowing const& knowing) { return score >= knowing.knowScore; }

// How well the bot knows the person: 0 up to the threshold, rising evenly to 1 at QuestGroup's CloseFriendScore (at
// least a point beyond the threshold)
inline float KnownShare(uint32_t score, Knowing const& knowing, QGR::Tuning const& tuning)
{
    if (score <= knowing.knowScore)
        return 0.0f;
    uint32_t const full = std::max(tuning.CloseFriendScore, knowing.knowScore + 1);
    return std::min(static_cast<float>(score - knowing.knowScore) / static_cast<float>(full - knowing.knowScore), 1.0f);
}

// WS.5's gap, between the bot and the person only: a company's work is the person's
inline bool LevelApart(uint8_t a, uint8_t b, QGR::Tuning const& tuning)
{
    return static_cast<uint32_t>(a > b ? a - b : b - a) > tuning.LevelGap;
}

namespace Detail
{
// A refusal on worth: `gain` for a bot that knows the person, `stranger` for one that does not
inline Reply Short(uint32_t score, Knowing const& knowing)
{
    return Knows(score, knowing) ? Reply::Gain : Reply::Stranger;
}
}  // namespace Detail

// A random bot invited by a person
struct Invitation
{
    QGR::Figures shared;  // its share on the company's plan with the person (GroupRoute's build with them, GR13)
    QGR::Figures own;     // its own plan's now: alone, or its share in its group of bots
    uint8_t level = 0;
    QGR::Seat seat;  // its class and spec, for the fit
    uint8_t personLevel = 0;
    std::vector<QGR::Seat> party;  // the person's group as it stands, the person among them
    size_t botSeats = 0;           // the bots in it (BotSeats)
    uint32_t score = 0;            // Knows(bot, person)
    Standing standing = Standing::Free;
};

// The verdict with its figures, in the bot's own rate (per minute): the company's rate plus the known bonus, against
// the join rule's bar on its own rate
struct Priced
{
    Reply reply = Reply::Take;
    float worth = 0.0f;
    float bar = 0.0f;
};

// The terms in order: full, busy, level, then the worth. The worth is the join rule's: the bot's rate in the company
// (GR16d's AtPerson: a share with no stop of its own earns nothing) against JoinBar on its own rate, with the person's
// group as the members (the person counts for the size and the fit); a paired bot's bar is at least its share. Knowing
// the person adds up to KNOWN_BONUS of its own rate; a bot with nothing of its own takes when it knows the person
inline Priced Price(Invitation const& invitation, QGR::Tuning const& tuning, Knowing const& knowing)
{
    Priced priced;
    if (invitation.botSeats >= MAX_BOTS)
        priced.reply = Reply::Full;
    else if (invitation.standing == Standing::Interlude || invitation.standing == Standing::Seated)
        priced.reply = Reply::Busy;
    else if (LevelApart(invitation.level, invitation.personLevel, tuning))
        priced.reply = Reply::Level;
    if (priced.reply != Reply::Take)
        return priced;

    std::vector<QGR::Member> members(invitation.party.size());
    for (size_t i = 0; i < members.size(); ++i)
        members[i].seat = invitation.party[i];
    QGR::Member newcomer;
    newcomer.seat = invitation.seat;
    float share = QGR::JoinBar(newcomer, members, tuning);
    if (invitation.standing == Standing::Paired)
        share = std::max(share, 1.0f);

    float const own = invitation.own.Rate();
    priced.bar = own * share;
    priced.worth =
        QGR::AtPerson(invitation.shared).Rate() + own * KNOWN_BONUS * KnownShare(invitation.score, knowing, tuning);
    bool const nothingOwn = own <= 0.0f && Knows(invitation.score, knowing);
    if (!nothingOwn && !(priced.worth > priced.bar))
        priced.reply = Detail::Short(invitation.score, knowing);
    return priced;
}

// A bot of the group a person asks to join (the bridge's join_group): `member` holds its figures with the person in
// (shared) and its own plan's (alone), its level, friendship and sociability as the join rule reads them
// Groups-3 GC21 (GC.15): whether the group knows what a mate would get with the person in: its figures from a plan of
// the group (Priced), not worked out yet (NotYet), or never (NoPlan: the group makes no plan, a meet or one formed by
// hand)
enum class Weighed : uint8_t
{
    Priced,
    NotYet,
    NoPlan
};

struct Mate
{
    QGR::Member member;
    uint32_t score = 0;  // Knows(mate, person)
    Weighed weighed = Weighed::Priced;
};

struct Asked
{
    std::vector<Mate> mates;  // the group's bots
    Roster roster;            // the group as it stands
    uint8_t personLevel = 0;
    Standing standing = Standing::Free;  // the group's: Seated while a dungeon or an elite party holds it
};

// The group's join rule with the person as the newcomer (plan 3.6): full when a person is in already (one per company,
// GroupRoute::Seated) or the party would pass five (the cap counts bots, not the person); busy while a seat holds the
// group; level by any bot's gap; then every bot's stay test at the size with the person in (QuestGroupRules::Margin),
// its share at the person (AtPerson) raised by knowing the person as in Price. The first bot that fails says the word.
// GC21 (GC.15): only a priced bot is tested; when none refuses and one is not priced yet the answer is busy (the ask
// makes the group work the price out); a group that makes no plan is asked by full, busy and level alone
inline Reply PersonJoins(Asked const& asked, QGR::Tuning const& tuning, Knowing const& knowing)
{
    if (Holds(asked.roster, Who::Person) || asked.roster.size() > MAX_BOTS)
        return Reply::Full;
    if (asked.standing == Standing::Interlude || asked.standing == Standing::Seated)
        return Reply::Busy;
    for (Mate const& mate : asked.mates)
        if (LevelApart(mate.member.level, asked.personLevel, tuning))
            return Reply::Level;

    size_t const size = asked.mates.size() + 1;
    bool unpriced = false;
    for (Mate const& mate : asked.mates)
    {
        if (mate.weighed != Weighed::Priced)
        {
            unpriced = unpriced || mate.weighed == Weighed::NotYet;
            continue;
        }
        float const own = mate.member.alone.Rate();
        if (own <= 0.0f && Knows(mate.score, knowing))
            continue;
        float const worth =
            QGR::AtPerson(mate.member.shared).Rate() + own * KNOWN_BONUS * KnownShare(mate.score, knowing, tuning);
        if (!(worth >= own * (1.0f - QGR::Margin(mate.member, tuning, size))))
            return Detail::Short(mate.score, knowing);
    }
    return unpriced ? Reply::Busy : Reply::Take;
}
}  // namespace CompanyRules

#endif
