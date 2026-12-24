/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTROUTE_H
#define _PLAYERBOT_QUESTROUTE_H

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <span>
#include <utility>
#include <vector>

#include "PlannerSnapshot.h"
#include "QuestFields.h"
#include "QuestIndex.h"
#include "QuestOrderTypes.h"
#include "QuestPlanTypes.h"

// What a quest route shares with its build on the travel graph's nodes (NodeRoute.h; questing plan WQ17c, WQ.40 to
// WQ.43): the route's tuning values, the log as the plan expects it to be and its advance after a stop, a stop and its
// worth per minute. Pure rules for a planner worker: no game header, no config, no state. tests/node-route-selftest.cpp
// proves them
namespace Planner
{
namespace Route
{
static_assert(ORDER_HAND_IN == QuestFields::HAND_IN && ORDER_TAKE == QuestFields::TAKE);

// Tuning values
constexpr float HORIZON_MINUTES = 30.0f;     // a stop is added while the route before it is shorter
constexpr std::size_t MAX_STOPS = 5;         // a handful
constexpr float ALLOWANCE_YARDS = 184.0f;    // the median of the user's detours (WQ.37's research)
constexpr float STAY_MINUTES = 5.0f;         // the slice a stop is offered for, and its order's bound
constexpr float STAY_FLOOR_MINUTES = 0.25f;  // no stop is priced below it
constexpr std::size_t FIRST_STOPS = 3;       // a route is built from each of the best so many first stops (QT.17)

// Groups-guilds WS2a: what a member's own work reads in a group's log advance (GroupRoute.h): its prices and its
// given-up quests (sorted), each member's own (WS.35)
struct MemberAsk
{
    QuestFields::Pricing pricing{};
    std::span<std::uint32_t const> givenUp;
};

// What the log's advance reads of the bot (Advance)
struct Ask
{
    std::uint8_t team{0};
    std::uint8_t groupSize{0};
    std::span<std::uint32_t const> givenUp;  // sorted: the bot's given-up quests, which give no need (WQ34)
    QuestFields::Pricing pricing{};
    // Questing-4 QU39 (QU.33): a sick bot's safe area (Goals::Situation::sickSafePlace, questing-3 QT8): a take opens
    // only the safe visits (Detail::Opened); null: all it opens
    QuestFields::PlaceTest const* safe{nullptr};
    // Groups-guilds WS2a: a group's members by their bit in QuestFields::Need::members; a need's follow-ups and
    // hand-in are its holders' own, at their own prices. Empty: the bot's own route
    std::span<MemberAsk const> members;
};

// The log as the plan expects it to be: the needs (those a stop opens are appended). It has no limit (WQ40)
struct Log
{
    std::vector<QuestFields::Need> needs;
};

struct Stop
{
    QuestOrder order;
    // The stop's count: its credits' pull and its hand-ins; a take counts nothing itself, the work it opens at the
    // stop's node in the same stay does (questing-4 QU.32)
    float worth{0.0f};
};

inline float StopValue(float worth, float walkMinutes, float stayMinutes)
{
    float const minutes = walkMinutes + stayMinutes;
    return minutes > 0.0f ? worth / minutes : 0.0f;
}

namespace Detail
{
// The credits the plan takes off a need for a stop: the stop's expected credits, rounded
inline std::uint32_t Taken(QuestFields::Need const& need, float credits)
{
    return std::min(need.left, static_cast<std::uint32_t>(std::lround(credits)));
}

// The needs of one quest as a slot of the log would give them
inline std::vector<QuestFields::Need> NeedsOf(QuestIndex const& index, Ask const& ask, std::uint32_t quest, bool ready)
{
    QuestSlot slot;
    slot.quest = quest;
    slot.state = ready ? QuestPlan::SLOT_COMPLETE : 0;
    return QuestFields::Needs(index, std::span<QuestSlot const>(&slot, 1), ask.team, ask.pricing, ask.groupSize,
                              ask.givenUp);
}

// Groups-guilds WS2a: the ask of one holder (a bit of Need::members) with its own prices and given-up quests; 0 or
// an ask without members: the ask itself
inline Ask HolderAsk(Ask const& ask, std::uint8_t holder)
{
    std::size_t const member = holder ? static_cast<std::size_t>(std::countr_zero(holder)) : ask.members.size();
    if (member >= ask.members.size())
        return ask;
    Ask own = ask;
    own.pricing = ask.members[member].pricing;
    own.givenUp = ask.members[member].givenUp;
    return own;
}

// The needs of one quest as a slot of the log would give them to each holder of `members` (0: the bot), each at its
// own prices and marked as its own, those its holders share merged (QuestFields::MergeHolders)
inline std::vector<QuestFields::Need> HoldersNeedsOf(QuestIndex const& index, Ask const& ask, std::uint32_t quest,
                                                     bool ready, std::uint8_t members)
{
    if (!members)
        return NeedsOf(index, ask, quest, ready);
    std::vector<QuestFields::Need> needs;
    for (std::uint32_t member = 0; member < QuestFields::MEMBER_BITS; ++member)
    {
        std::uint8_t const holder = static_cast<std::uint8_t>(1u << member);
        if (!(members & holder))
            continue;
        std::vector<QuestFields::Need> own = NeedsOf(index, HolderAsk(ask, holder), quest, ready);
        for (QuestFields::Need& need : own)
            need.members = holder;
        needs.insert(needs.end(), std::make_move_iterator(own.begin()), std::make_move_iterator(own.end()));
    }
    QuestFields::MergeHolders(needs);
    return needs;
}

// The needs a take opens: the quest's objectives, or its hand-in at once when it has none; on a sick bot's route only
// the safe visits among them (questing-4 QU.33: a sick route holds nothing that needs a fight). Groups-guilds WS2a: a
// take of a group's members (`members`, Need::members) opens each holder's own (HoldersNeedsOf)
inline std::vector<QuestFields::Need> Opened(QuestIndex const& index, Ask const& ask, std::uint32_t quest,
                                             std::uint8_t members = 0)
{
    std::vector<QuestFields::Need> opened = HoldersNeedsOf(index, ask, quest, false, members);
    if (opened.empty())
        opened = HoldersNeedsOf(index, ask, quest, true, members);
    return ask.safe ? QuestFields::SafeVisits(index, std::move(opened), ask.team, *ask.safe) : opened;
}

// The uses that waited for an item (QuestFields::Needs leaves them out) the log now expects as fetched: a need of the
// quest whose item's need has no credit left, not in the log yet; each holder of `members` its own (0: the bot)
inline std::vector<QuestFields::Need> Freed(QuestIndex const& index, Ask const& ask,
                                            std::span<QuestFields::Need const> needs, std::uint32_t quest,
                                            std::uint8_t members)
{
    std::vector<QuestFields::Need> freed;
    QuestRecord const* record = index.Find(quest);
    if (!record)
        return freed;
    for (std::uint32_t member = 0; member < (members ? QuestFields::MEMBER_BITS : 1); ++member)
    {
        std::uint8_t const holder = members ? static_cast<std::uint8_t>(1u << member) : 0;
        if (members && !(members & holder))
            continue;
        auto const logged = [&needs, quest, holder](std::uint32_t objective)
        {
            return std::find_if(
                needs.begin(), needs.end(), [quest, objective, holder](QuestFields::Need const& need)
                { return need.quest == quest && need.objective == objective && (!holder || (need.members & holder)); });
        };
        QuestSlot slot;
        slot.quest = quest;
        bool fetched = false;
        for (std::uint32_t at = 0; at < record->objectives.size(); ++at)
        {
            std::int32_t const item = record->objectives[at].poiIndex - POI_FIRST_ITEM;
            auto const need = logged(at);
            if (record->objectives[at].kind != ObjectiveKind::Item || item < 0 ||
                item >= static_cast<std::int32_t>(slot.items.size()) || need == needs.end() || need->left)
                continue;
            slot.items[static_cast<std::size_t>(item)] = std::numeric_limits<std::uint16_t>::max();
            fetched = true;
        }
        if (!fetched)
            continue;
        Ask const own = HolderAsk(ask, holder);
        for (QuestFields::Need& need : QuestFields::Needs(index, std::span<QuestSlot const>(&slot, 1), own.team,
                                                          own.pricing, own.groupSize, own.givenUp))
            if (need.objective < ORDER_TAKE && QuestExec::ObjectiveAt(*record, need.objective).needs != POI_NONE &&
                logged(need.objective) == needs.end())
            {
                need.members = holder;
                freed.push_back(std::move(need));
            }
    }
    QuestFields::MergeHolders(freed);
    return ask.safe ? QuestFields::SafeVisits(index, std::move(freed), ask.team, *ask.safe) : freed;
}

}  // namespace Detail

// The log after an order as the plan expects it: the expected credits off their needs, the pull of each quest worked
// read anew (QuestFields::Repull, questing-4 QU39); a taken quest gets its objective needs (Detail::Opened); a quest
// whose credits are then all expected gets its hand-in need. Groups-guilds WS2a: in a group's log a need is its
// members' (QuestOrderNeed::members), and each holder of the quest whose credits are all expected gets its own hand-in;
// the holders who finish it in one order get theirs as one need (HoldersNeedsOf: they hand in side by side), also when
// their credits were each member's own needs (an item)
inline void Advance(QuestIndex const& index, Ask const& ask, Log& log, QuestOrder const& order)
{
    std::vector<std::pair<std::uint32_t, std::uint8_t>> worked;
    for (QuestOrderNeed const& expected : order.expected)
    {
        auto const it = std::find_if(log.needs.begin(), log.needs.end(),
                                     [&expected](QuestFields::Need const& need)
                                     {
                                         return need.left && need.quest == expected.quest &&
                                                need.objective == expected.objective &&
                                                need.members == expected.members;
                                     });
        if (it == log.needs.end())
            continue;
        std::uint32_t const taken = std::min(it->left, expected.credits);
        if (!taken)
            continue;
        it->left -= taken;
        if (expected.objective == ORDER_HAND_IN)
            continue;
        if (expected.objective == ORDER_TAKE)
        {
            std::vector<QuestFields::Need> const opened = Detail::Opened(index, ask, expected.quest, expected.members);
            log.needs.insert(log.needs.end(), opened.begin(), opened.end());
        }
        else
        {
            auto const same = std::find_if(worked.begin(), worked.end(),
                                           [&expected](auto const& one) { return one.first == expected.quest; });
            if (same == worked.end())
                worked.emplace_back(expected.quest, expected.members);
            else
                same->second |= expected.members;
        }
    }
    for (auto const& [quest, members] : worked)
    {
        std::vector<QuestFields::Need> const freed = Detail::Freed(index, ask, log.needs, quest, members);
        log.needs.insert(log.needs.end(), freed.begin(), freed.end());
        QuestFields::Repull(log.needs, quest);
        std::uint8_t ready = 0;  // the holders whose credits of the quest are all expected
        for (std::uint32_t member = 0; member < QuestFields::MEMBER_BITS; ++member)
        {
            std::uint8_t const holder = members ? static_cast<std::uint8_t>(1u << member) : 0;
            if (members && !(members & holder))
                continue;
            bool open = false;
            bool handIn = false;
            for (QuestFields::Need const& need : log.needs)
                if (need.quest == quest && (!holder || (need.members & holder)))
                {
                    handIn = handIn || need.objective == ORDER_HAND_IN;
                    open = open || (need.objective < ORDER_TAKE && need.left);
                }
            if (!open && !handIn)
                ready |= holder;
            if (!members)
            {
                if (!open && !handIn)
                {
                    std::vector<QuestFields::Need> const own = Detail::NeedsOf(index, ask, quest, true);
                    log.needs.insert(log.needs.end(), own.begin(), own.end());
                }
                break;
            }
        }
        if (ready)
        {
            std::vector<QuestFields::Need> const own = Detail::HoldersNeedsOf(index, ask, quest, true, ready);
            log.needs.insert(log.needs.end(), own.begin(), own.end());
        }
    }
}

}  // namespace Route
}  // namespace Planner

#endif
