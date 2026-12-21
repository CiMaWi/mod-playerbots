/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GOALMODELLOG_H
#define _PLAYERBOT_GOALMODELLOG_H

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "GoalModel.h"

// WT14-2: the ranked goals as world-log decision rows (kind "goal", family rule 14). A pure mapping from a Ranked to
// rows (no Player, no WorldLog), so the offline selftest checks it and WT16 emits the same rows where it applies a
// plan. One row per ranking: the best option, its next ones as alt1..alt3 (their value per minute):
//   choice  <kind>:<target>, e.g. grind:12, quest:30, money:spot_7, move_zone:camp_21, quest:quest_40, rest:0
//           (kind words of KIND_WORDS; the target type of TARGET_WORDS where the kind does not say what the id is)
//   reason  the option's reason word (earn, route_far, class_quest ...), [a-z0-9_:]
//   value   the option's value per minute (a quest option's in quests, the others' in XP-equivalent units), 0 for
//           an unusable number
// A failed ranking gives none:0 with the failure as the reason. Trait numbers never appear (C4). With the questing
// test's setting a second row may follow: skipped:questing_only (AddSkipped), the options the setting dropped; a
// questing member's: skipped:qgroup, the options its group took.
namespace Planner::GoalLog
{
constexpr std::size_t ALTERNATIVES = 3;

struct Alt
{
    std::string choice;
    float value{0.0f};
};

struct Row
{
    std::string choice;
    std::string reason;
    float value{0.0f};
    std::vector<Alt> alternatives;
    std::uint32_t ref{0};  // questing-4 QU37c: a variation's draw seed (VariationRows); 0 otherwise
};

inline float Safe(float value) { return std::isfinite(value) ? value : 0.0f; }

// Groups and guilds WS20f (WS.84): the reasons a none row names, the most dropped first (the world log's decision row
// holds five alternatives, DECISION_ALTERNATIVES)
constexpr std::size_t DROP_REASONS = 5;

// The questing test's skipped options (questing WQ37): one more row after the ranking's when the setting dropped any,
// choice skipped:questing_only, value their count, alternatives the first ones as <kind>:<target> at 0. Never a goal.
// Groups-2 GR1a: the same row for the options a questing group took from its member, skipped:qgroup (the purpose
// kind is the questing group's: LeftToGroup drops nothing for another); groups-2 GR14: skipped:company, the options
// outside a company member's company set (LeftToCompany)
inline void AddSkipped(Goals::Ranked const& ranked, std::vector<Row>& rows, char const* reason)
{
    Row row;
    for (Goals::Dropped const& dropped : ranked.dropped)
    {
        if (dropped.reason != reason)
            continue;
        row.value += 1.0f;
        if (row.alternatives.size() < ALTERNATIVES)
            row.alternatives.push_back(
                {Goals::LogWord(std::string(Goals::KindWord(dropped.kind)) + ":" + std::to_string(dropped.target)),
                 0.0f});
    }
    if (row.value <= 0.0f)
        return;
    row.choice = std::string("skipped:") + reason;
    row.reason = reason;
    rows.push_back(std::move(row));
}

inline void AddSkipped(Goals::Ranked const& ranked, std::vector<Row>& rows)
{
    AddSkipped(ranked, rows, Goals::QUESTING_ONLY_REASON);
    AddSkipped(ranked, rows, Goals::QUESTING_GROUP_REASON);
    AddSkipped(ranked, rows, Goals::COMPANY_REASON);
}

// WS20f (WS.84): a none row's alternatives, how many options each reason dropped: <reason> at its count, the most
// first, then by first drop. O(drops x reasons)
inline void AddDropped(Goals::Ranked const& ranked, Row& row)
{
    std::vector<std::pair<std::string, std::size_t>> counts;
    for (Goals::Dropped const& dropped : ranked.dropped)
    {
        std::string word = Goals::LogWord(dropped.reason);
        auto const it =
            std::find_if(counts.begin(), counts.end(), [&word](auto const& count) { return count.first == word; });
        if (it != counts.end())
            ++it->second;
        else
            counts.emplace_back(std::move(word), 1);
    }
    std::stable_sort(counts.begin(), counts.end(), [](auto const& a, auto const& b) { return a.second > b.second; });
    for (std::size_t i = 0; i < counts.size() && i < DROP_REASONS; ++i)
        row.alternatives.push_back({counts[i].first, static_cast<float>(counts[i].second)});
}

inline std::vector<Row> Rows(Goals::Ranked const& ranked)
{
    std::vector<Row> rows;
    Row row;
    if (!ranked.ok || ranked.options.empty())
    {
        row.choice = "none:0";
        row.reason = Goals::LogWord(ranked.ok ? "no_options" : (ranked.failure.empty() ? "failed" : ranked.failure));
        AddDropped(ranked, row);
        rows.push_back(std::move(row));
        AddSkipped(ranked, rows);
        return rows;
    }
    Goals::Option const& best = ranked.options.front();
    row.choice = Goals::ChoiceWord(best);
    row.reason = Goals::LogWord(best.reason.empty() ? "none" : best.reason);
    row.value = Safe(best.valuePerMinute);
    for (std::size_t i = 1; i < ranked.options.size() && row.alternatives.size() < ALTERNATIVES; ++i)
        row.alternatives.push_back({Goals::ChoiceWord(ranked.options[i]), Safe(ranked.options[i].valuePerMinute)});
    rows.push_back(std::move(row));
    AddSkipped(ranked, rows);
    return rows;
}

// Questing-4 QU37c: the row of a variation a checkpoint drew (Goals::ReplanDecision): the trip as the choice, reason
// `variation`, the ranking's first other options as its alternatives (the quest goal it interrupts first) and the
// draw's seed as ref, so the draw replays from the row (Goals::VariationDrawn)
inline std::vector<Row> VariationRows(Goals::Ranked const& ranked, Goals::Option const& chosen, std::uint32_t seed)
{
    Row row;
    row.choice = Goals::ChoiceWord(chosen);
    row.reason = Goals::VARIATION_REASON;
    row.value = Safe(chosen.valuePerMinute);
    row.ref = seed;
    for (Goals::Option const& option : ranked.options)
        if (row.alternatives.size() < ALTERNATIVES && !Goals::SameTarget(option, chosen))
            row.alternatives.push_back({Goals::ChoiceWord(option), Safe(option.valuePerMinute)});
    std::vector<Row> rows;
    rows.push_back(std::move(row));
    AddSkipped(ranked, rows);
    return rows;
}

// Questing-3 QT3c: what each route option of a ranking was worth, beside the goal row (which lists four options by
// value only): `near` with its minutes, `far` with the move's counted trip, the content's minutes and the bot's taste
// for the zone. Rows only for the route options the ranking holds. QT5a (QT.46, a reading only): `near` also gives the
// best far place's worth per minute without the zone's factors (`far_plain`, 0 without far routes) and the race bias
// of the zone the bot stands in (`stand_bias`), its zone that zone; a night check reads stays that cost much by them.
// Planner-4 PW5: `far` also gives the move's zone_factor (MoveFactor) and its zone draws' part (draw); a ranking that
// shows the near option and a far place with worth but no far option gives one more row (AddFarDropRow)
struct OptionRow
{
    char const* word{""};
    float value{0.0f};  // the option's value per minute
    std::vector<Alt> figures;
    std::uint32_t zone{0};  // far: the move's zone; near: the zone the bot stands in (0 without far routes)
};

// Planner-4 PW5: why a ranking that shows the near option and a far place with worth (far_plain > 0) shows no far
// option. `far_drop`: Goals::BestFarRoute kept no candidate; value the far candidates, figures those it left out,
// counted in its order (no_node: no first node; no_worth: no worth with the zone's factors; destination: a zone the bot
// may not move to, FarTaste::FarDestination), then the best plain candidate's zone_factor and draw; ref its zone.
// `far_lost`: it kept one the ranking lacks; value the move's worth a minute (the zone's factors in), figures its
// zone_factor, draw and drop (1: Add dropped it as its questing group's, qgroup; 2: dropped for another reason; 0:
// ranked below the RANK_KEEP options kept); ref its zone. The draw is the zone draws' part of the zone factor, so
// zone_factor / draw is the unseen zone's and the race biases' part
constexpr char const* FAR_DROP_WORD = "far_drop";
constexpr char const* FAR_LOST_WORD = "far_lost";
constexpr float DROP_RANKED_BELOW = 0.0f;
constexpr float DROP_QUESTING_GROUP = 1.0f;
constexpr float DROP_OTHER = 2.0f;

inline void AddFarDropRow(std::vector<OptionRow>& rows, Goals::Ranked const& ranked, Goals::RoutePlan const& route,
                          std::uint8_t race, std::uint32_t level)
{
    Goals::RoutePlan const* plainBest = nullptr;
    std::uint32_t noNode = 0;
    std::uint32_t noWorth = 0;
    std::uint32_t destination = 0;
    for (Goals::RoutePlan const& candidate : route.farRoutes)
    {
        if (!plainBest || candidate.move.plainPerMinute > plainBest->move.plainPerMinute)
            plainBest = &candidate;
        if (candidate.orders.empty() || !candidate.orders.front().node)
            ++noNode;
        else if (candidate.move.perMinute <= 0.0f)
            ++noWorth;
        else if (!FarTaste::FarDestination(candidate.move.zone, race, level))
            ++destination;
    }
    if (!plainBest || !(plainBest->move.plainPerMinute > 0.0f))
        return;
    Goals::RoutePlan const* const kept = Goals::BestFarRoute(route, race, level);
    if (!kept)
    {
        rows.push_back({FAR_DROP_WORD,
                        static_cast<float>(route.farRoutes.size()),
                        {{"no_node", static_cast<float>(noNode)},
                         {"no_worth", static_cast<float>(noWorth)},
                         {"destination", static_cast<float>(destination)},
                         {"zone_factor", Safe(plainBest->move.zoneFactor)},
                         {"draw", Safe(plainBest->move.draw)}},
                        plainBest->move.zone});
        return;
    }
    std::uint32_t const node = kept->orders.front().node;
    auto const dropped = std::find_if(ranked.dropped.begin(), ranked.dropped.end(), [node](Goals::Dropped const& drop)
                                      { return drop.kind == Goals::GoalKind::Quest && drop.target == node; });
    float drop = DROP_RANKED_BELOW;
    if (dropped != ranked.dropped.end())
        drop = dropped->reason == Goals::QUESTING_GROUP_REASON ? DROP_QUESTING_GROUP : DROP_OTHER;
    rows.push_back({FAR_LOST_WORD,
                    Safe(kept->move.perMinute),
                    {{"zone_factor", Safe(kept->move.zoneFactor)}, {"draw", Safe(kept->move.draw)}, {"drop", drop}},
                    kept->move.zone});
}

inline std::vector<OptionRow> RouteOptionRows(Goals::Ranked const& ranked, Goals::RoutePlan const& route,
                                              std::uint8_t race, std::uint32_t level)
{
    std::vector<OptionRow> rows;
    bool nearShown = false;
    bool farShown = false;
    for (Goals::Option const& option : ranked.options)
    {
        if (option.targetType != Goals::TargetType::Route)
            continue;
        if (!option.target)
        {
            float plain = 0.0f;
            Goals::FarMove const* stand = nullptr;
            for (Goals::RoutePlan const& candidate : route.farRoutes)
            {
                plain = std::max(plain, candidate.move.plainPerMinute);
                if (!stand && candidate.move.standZone)
                    stand = &candidate.move;
            }
            rows.push_back({"near",
                            Safe(option.valuePerMinute),
                            {{"minutes", Safe(option.minutes)},
                             {"far_plain", Safe(plain)},
                             {"stand_bias", stand ? Safe(stand->standBias) : 1.0f}},
                            stand ? stand->standZone : 0});
            nearShown = true;
            continue;
        }
        for (Goals::RoutePlan const& candidate : route.farRoutes)
            if (!candidate.orders.empty() && candidate.orders.front().node == option.target)
            {
                rows.push_back({"far",
                                Safe(option.valuePerMinute),
                                {{"trip_min", Safe(candidate.move.countedTrip)},
                                 {"content_min", Safe(candidate.move.contentMinutes)},
                                 {"taste", Safe(candidate.move.taste)},
                                 {"zone_factor", Safe(candidate.move.zoneFactor)},
                                 {"draw", Safe(candidate.move.draw)}},
                                candidate.move.zone});
                farShown = true;
                break;
            }
    }
    if (nearShown && !farShown)
        AddFarDropRow(rows, ranked, route, race, level);
    return rows;
}
}  // namespace Planner::GoalLog

#endif
