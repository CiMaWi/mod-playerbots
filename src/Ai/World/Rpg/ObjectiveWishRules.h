/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_OBJECTIVEWISHRULES_H
#define _PLAYERBOT_OBJECTIVEWISHRULES_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

#include "ObjectiveStateRules.h"
#include "ObjectiveTable.h"

// A bot's wish to go to an outdoor PvP objective (outdoor-pvp-objectives WOP12, plan section 3.3). Pure: the facts come
// in as plain data, so the planner's workers may call it. No quota, no share of the population: who has no reason
// stays away, and an empty objective is fine (WOP.5). tests/objective-wish-selftest.cpp checks it.
//
// - Refused with a word: closed, too low, not fit, held by a group, locked, nothing to do, left or failed lately.
// - The worth has four parts: the objective's quests, counted as questing counts them; honor and tokens the bot has a
//   use for; an own point being taken; the pleasure of it. The last three are minutes of play.
// - A peaceable bot wishes little, never nothing: whether it fights is world PvP's (WOP.9).
namespace Objectives
{
// Plain defaults, start values
struct WishTuning
{
    float pleasureMinutes{6.0f};  // the play an average bot sees in it
    float aggressionSpan{0.8f};   // share up or down at the ends of the trait
    float cautionSpan{0.4f};      // share down or up at the ends of the trait
    float defendMinutes{8.0f};    // an own point being taken, at full faction zeal
    float zealSpan{0.6f};         // defendMinutes' share up or down at the ends of the trait
    float outgrownLevels{10.0f};  // this far above the area's level the pleasure is halved
    float stayMinutes{25.0f};     // how long a visit runs at most, for an average drive
    float driveSpan{0.6f};        // stayMinutes' share up or down at the ends of the trait
    float returnMinutes{45.0f};   // an area just left is not wished for again before
    float failedMinutes{120.0f};  // an area a visit failed at
    float partyPleasure{1.5f};    // the pleasure of an area that takes a group
    float pastimeWalk{15.0f};     // minutes: nobody walks farther for the fun of it
    float questWalk{60.0f};       // or for one of its quests, or for a reward it saves up for
    float rewardMinutes{40.0f};   // the most a visit's honor and tokens count
};

enum class Refusal : std::uint8_t
{
    None,
    Off,          // the area's row does not hold on this server, or world PvP is switched off
    Closed,       // the tier has its map or zone closed
    TooLow,       // below the area's level
    Unfit,        // dead or with resurrection sickness
    Grouped,      // in a group that does not go: a person's without the flag, or one with a purpose of its own
    Locked,       // no point can be taken now
    NothingToDo,  // the bot's side holds all it can, as far as the bot knows
    LeftLately,
    FailedLately,
    AskedLately,  // it asked for a party for it lately
    NoWay,
    TooFar,
    Unwilling,  // no reason of its own to join another's party
    Count
};
inline constexpr char const* REFUSAL_WORDS[] = {
    "none",          "off",         "closed",        "too_low",      "unfit",  "grouped", "locked",
    "nothing_to_do", "left_lately", "failed_lately", "asked_lately", "no_way", "too_far", "unwilling"};
static_assert(sizeof(REFUSAL_WORDS) / sizeof(REFUSAL_WORDS[0]) == static_cast<std::size_t>(Refusal::Count));
inline char const* Word(Refusal refusal) { return REFUSAL_WORDS[static_cast<std::size_t>(refusal)]; }

// Traits as the planner holds them: -1 to 1, 0 the average
struct WishTraits
{
    float aggression{0.0f};
    float caution{0.0f};
    float factionZeal{0.0f};
    float drive{0.0f};
};

struct WishFacts
{
    std::uint8_t side{SIDE_ALLIANCE};
    std::uint8_t level{1};
    bool usable{true};  // the area's row holds and world PvP is on
    bool open{true};    // the tier has the zone open
    bool fit{true};     // alive, no resurrection sickness
    bool grouped{false};
    bool partied{false};  // in a group or with a live purpose: it asks for no party of its own
    // What the bot knows of the area: what it sees there, or saw when it was last there; empty: nothing
    std::optional<AreaState> known;
    std::uint32_t knownMinutesAgo{0};
    std::optional<float> leftMinutesAgo;    // its last visit's end
    std::optional<float> failedMinutesAgo;  // its last failed visit's end
    std::optional<float> askedMinutesAgo;   // its last request for a party
    float questWorth{0.0f};                 // the area's quests it holds open or could take now, in quests
    float currencyMinutes{0.0f};            // honor and tokens it has a use for (WOP26)
    WishTraits traits;
};

// What it saw before a long absence may have changed: only fresh knowledge says that an area has no work
inline bool Fresh(WishFacts const& bot, WishTuning const& tuning = {})
{
    return bot.known && static_cast<float>(bot.knownMinutesAgo) < tuning.returnMinutes;
}

inline constexpr char const* REASON_QUEST = "quest";
inline constexpr char const* REASON_REWARD = "reward";
inline constexpr char const* REASON_DEFEND = "defend";
inline constexpr char const* REASON_PLEASURE = "pleasure";
inline constexpr char const* REASON_PARTY = "party";  // with the party it serves (WOP22b), no wish of its own

struct Wish
{
    Refusal refusal{Refusal::None};
    float quests{0.0f};       // questing's unit
    float minutes{0.0f};      // minutes of play: the other three parts
    float stayMinutes{0.0f};  // how long the visit runs at most
    char const* reason{""};   // the largest part: quest, reward, defend, pleasure

    bool Is() const { return refusal == Refusal::None && (quests > 0.0f || minutes > 0.0f); }
};

namespace Detail
{
inline float Span(float trait, float span) { return 1.0f + std::clamp(trait, -1.0f, 1.0f) * span; }

// The lock a bot saw runs on while it is away
inline bool LockedNow(AreaState const& state, std::uint32_t minutesAgo)
{
    return state.locked && state.lockMinutes > minutesAgo;
}

inline bool AreaHasWork(AreaRow const& row, AreaState const& state, std::uint8_t side)
{
    if (row.work == Work::Carry)
        return true;
    for (std::size_t at = 0; at < row.points.size() && at < MAX_POINTS; ++at)
        if (HasWork(state.points[at], side))
            return true;
    return (row.work == Work::Plant && StandardDue(state, side)) ||
           (row.work == Work::Town && RoostThreatens(state, side));
}

// The other side is taking ground there. An own point and one that was never owned look alike to the client then; both
// are worth defending
inline bool UnderAttack(AreaRow const& row, AreaState const& state, std::uint8_t side)
{
    for (std::size_t at = 0; at < row.points.size() && at < MAX_POINTS; ++at)
        if (state.points[at].takenBy && *state.points[at].takenBy != side)
            return true;
    return row.work == Work::Town && RoostThreatens(state, side);
}
}  // namespace Detail

// Whether the bot goes there only with a party: to an area that takes a group. Not while its side holds it or fights
// for it now, as far as the bot knows: help is for whoever comes
inline bool NeedsParty(AreaRow const& row, WishFacts const& bot, WishTuning const& tuning = {})
{
    if (row.party <= 1)
        return false;
    if (!Fresh(bot, tuning))
        return true;
    return bot.known->points[0].owner != bot.side &&
           (bot.knownMinutesAgo || !Detail::UnderAttack(row, *bot.known, bot.side));
}

// How long a visit runs at most, from its first arrival
inline float StayMinutes(float drive, WishTuning const& tuning = {})
{
    return tuning.stayMinutes * Detail::Span(drive, tuning.driveSpan);
}

// The first rule that refuses the area to the bot
inline Refusal WhyNot(AreaRow const& row, WishFacts const& bot, WishTuning const& tuning = {})
{
    if (!bot.usable)
        return Refusal::Off;
    if (!bot.open)
        return Refusal::Closed;
    if (bot.level < row.minLevel)
        return Refusal::TooLow;
    if (!bot.fit)
        return Refusal::Unfit;
    if (bot.grouped)
        return Refusal::Grouped;
    if (bot.failedMinutesAgo && *bot.failedMinutesAgo < tuning.failedMinutes)
        return Refusal::FailedLately;
    if (bot.leftMinutesAgo && *bot.leftMinutesAgo < tuning.returnMinutes)
        return Refusal::LeftLately;
    if (bot.known)
    {
        if (Detail::LockedNow(*bot.known, bot.knownMinutesAgo))
            return Refusal::Locked;
        if (Fresh(bot, tuning) && !Detail::AreaHasWork(row, *bot.known, bot.side))
            return Refusal::NothingToDo;
    }
    if (NeedsParty(row, bot, tuning))
    {
        if (bot.partied)
            return Refusal::Grouped;
        if (bot.askedMinutesAgo && *bot.askedMinutesAgo < tuning.returnMinutes)
            return Refusal::AskedLately;
    }
    return Refusal::None;
}

// The way's own refusal, once it is measured (minutes; negative or NaN: none was found)
inline Refusal WayRefusal(Wish const& wish, float walkMinutes, WishTuning const& tuning = {})
{
    if (!(walkMinutes >= 0.0f))
        return Refusal::NoWay;
    bool const errand = wish.quests > 0.0f || wish.reason == std::string_view(REASON_REWARD);
    return walkMinutes > (errand ? tuning.questWalk : tuning.pastimeWalk) ? Refusal::TooFar : Refusal::None;
}

// Whether the wish is a reason of the bot's own, which puts the area before its other pastimes. `crowded`: the side has
// all the company there that is welcome
inline bool OwnReason(Wish const& wish, WishTraits const& traits, bool crowded)
{
    constexpr float NOTICEABLE = 0.3f;  // as TraitRules' and the goal model's
    if (!wish.Is() || crowded)
        return false;
    if (wish.reason == std::string_view(REASON_REWARD))
        return true;
    if (wish.reason == std::string_view(REASON_DEFEND))
        return traits.aggression > -NOTICEABLE;
    return wish.reason == std::string_view(REASON_PLEASURE) && traits.aggression >= NOTICEABLE;
}

inline Wish WishFor(AreaRow const& row, WishFacts const& bot, WishTuning const& tuning = {})
{
    Wish wish;
    wish.refusal = WhyNot(row, bot, tuning);
    if (wish.refusal != Refusal::None)
        return wish;
    float pleasure = tuning.pleasureMinutes * Detail::Span(bot.traits.aggression, tuning.aggressionSpan) *
                     Detail::Span(-bot.traits.caution, tuning.cautionSpan);
    if (row.party > 1)
        pleasure *= tuning.partyPleasure;
    if (tuning.outgrownLevels > 0.0f)
        pleasure /= 1.0f + static_cast<float>(bot.level - row.minLevel) / tuning.outgrownLevels;
    // An attack seen a while ago is over
    bool const attacked = bot.known && !bot.knownMinutesAgo && Detail::UnderAttack(row, *bot.known, bot.side);
    float const defend = attacked ? tuning.defendMinutes * Detail::Span(bot.traits.factionZeal, tuning.zealSpan) : 0.0f;
    float const reward = std::clamp(bot.currencyMinutes, 0.0f, tuning.rewardMinutes);
    wish.quests = std::max(bot.questWorth, 0.0f);
    wish.minutes = pleasure + defend + reward;
    wish.stayMinutes = StayMinutes(bot.traits.drive, tuning);
    // A quest is a reason a bot sets out for, whatever else it enjoys there
    wish.reason = wish.quests > 0.0f                                      ? REASON_QUEST
                  : reward > 0.0f && reward >= std::max(defend, pleasure) ? REASON_REWARD
                  : defend > pleasure                                     ? REASON_DEFEND
                                                                          : REASON_PLEASURE;
    return wish;
}
}  // namespace Objectives

#endif
