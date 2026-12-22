/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_CLASSQUESTJOIN_H
#define _PLAYERBOT_CLASSQUESTJOIN_H

#include <algorithm>
#include <cstdint>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "ClassQuestRules.h"
#include "FarTaste.h"
#include "QuestIndex.h"

// Upkeep 3.11 (WU38): the class-quest table on the quest index. The table keeps its own columns; the limits, the
// predecessors and the executor's refusal per side are joined once per index on its worker, after MarkRefusals, into
// QuestIndex::classRows, which the planner job reads (WU39: the chains' steps are the index's too). No DB read, nothing
// per tick.
namespace Planner::ClassQuests
{
// The class quests' rows and their chains' steps, sorted by quest (WU39: the steps are the index's, walked back from
// each class quest through its predecessors to MAX_CHAIN deep). The predecessors are the record's prevAny (the core's
// prevQuests: its own PrevQuestId and every NextQuestId naming it), the record's prev where prevAny is empty
// (synthetic records); a positive one must be rewarded first, a negative one active. A predecessor without a record
// gets a row without one (it fits no bot: the chain is broken for the rules, the command lists it)
inline Row RowOf(QuestIndex const& index, std::uint32_t quest)
{
    Row row;
    row.id = quest;
    row.own = FindEntry(quest);
    if (QuestRecord const* record = index.Find(quest))
    {
        row.inIndex = true;
        row.classMask = record->classMask;
        row.raceMask = record->raceMask;
        row.minLevel = record->minLevel;
        std::vector<std::int32_t> prevs = record->prevAny;
        if (prevs.empty() && record->prev)
            prevs.push_back(record->prev);
        for (std::int32_t const prev : prevs)
            (prev > 0 ? row.prev : row.active).push_back(static_cast<std::uint32_t>(prev > 0 ? prev : -prev));
        std::sort(row.prev.begin(), row.prev.end());
        row.prev.erase(std::unique(row.prev.begin(), row.prev.end()), row.prev.end());
        std::sort(row.active.begin(), row.active.end());
        row.active.erase(std::unique(row.active.begin(), row.active.end()), row.active.end());
        for (std::size_t side = 0; side < SIDES; ++side)
            row.refused[side] = record->refused[side] != 0;
        row.giverIndexed = !record->givers.empty();
    }
    return row;
}

inline Rows Join(QuestIndex const& index)
{
    static_assert(SIDES == 2 && SIDE_RACES[0] == SIDE_RACE_MASKS[0] && SIDE_RACES[1] == SIDE_RACE_MASKS[1],
                  "ClassQuestRules.h SIDE_RACES are the quest index's sides");
    Rows rows;
    std::set<std::uint32_t> seen;
    std::deque<std::pair<std::uint32_t, int>> open;  // quest, depth below its class quest
    for (Entry const& entry : TABLE)
    {
        seen.insert(entry.quest);
        rows.push_back(RowOf(index, entry.quest));
        for (std::uint32_t const prev : rows.back().prev)
            open.emplace_back(prev, 1);
    }
    while (!open.empty())
    {
        auto const [quest, depth] = open.front();
        open.pop_front();
        if (!seen.insert(quest).second)
            continue;
        rows.push_back(RowOf(index, quest));
        if (depth < MAX_CHAIN)
            for (std::uint32_t const prev : rows.back().prev)
                open.emplace_back(prev, depth + 1);
    }
    std::sort(rows.begin(), rows.end(), [](Row const& a, Row const& b) { return a.quest() < b.quest(); });
    return rows;
}

// questing-4 QU5: a version's chain, its class quest and every predecessor the rows walk back to (alternatives too)
inline std::vector<std::uint32_t> ChainQuests(Rows const& rows, Row const& classQuest)
{
    std::vector<std::uint32_t> chain{classQuest.quest()};
    std::deque<std::pair<Row const*, int>> open{{&classQuest, 0}};
    while (!open.empty())
    {
        auto const [row, depth] = open.front();
        open.pop_front();
        if (depth >= MAX_CHAIN)
            continue;
        for (std::uint32_t const prev : row->prev)
            if (Row const* back = Find(rows, prev); back && std::find(chain.begin(), chain.end(), prev) == chain.end())
            {
                chain.push_back(prev);
                open.emplace_back(back, depth + 1);
            }
    }
    return chain;
}

// questing-4 QU5 (QU.2): the records of every class quest version and its chain keep only the races of the version's
// home (ClassQuestRules.h HomeRaces); a step several versions share keeps the union. Once per index on its worker,
// after MarkRefusals and before JoinInto, whose rows copy the masks. The number of records narrowed
inline std::uint32_t NarrowToHomes(QuestIndex& index)
{
    Rows const rows = Join(index);                                                      // the database's masks
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::vector<Row const*>> groups;  // (spell, class): versions
    for (Row const& row : rows)
        if (IsClassQuest(row) && row.inIndex)
            groups[{row.own->learns, row.classMask}].push_back(&row);
    std::map<std::uint32_t, std::uint32_t> allowed;  // quest: the races of the versions whose chain holds it
    for (auto const& [group, classQuests] : groups)
    {
        std::vector<Version> versions;
        std::vector<std::vector<std::uint32_t>> chains;
        for (Row const* classQuest : classQuests)
        {
            chains.push_back(ChainQuests(rows, *classQuest));
            std::vector<std::uint32_t> const& chain = chains.back();
            Version version{.quest = classQuest->quest(), .raceMask = classQuest->raceMask, .starts = {}};
            for (std::uint32_t const quest : chain)
            {
                Row const* step = Find(rows, quest);
                bool const first = std::none_of(step->prev.begin(), step->prev.end(), [&chain](std::uint32_t prev)
                                                { return std::find(chain.begin(), chain.end(), prev) != chain.end(); });
                QuestRecord const* record = first ? index.Find(quest) : nullptr;
                for (std::uint32_t const giver : record ? record->givers : std::vector<std::uint32_t>{})
                {
                    QuestPlace const& place = index.places[giver];
                    version.starts.push_back({place.mapId, place.x, place.y, place.zoneId});
                }
            }
            versions.push_back(std::move(version));
        }
        std::vector<std::uint32_t> const kept = HomeRaces(versions);
        for (std::size_t i = 0; i < chains.size(); ++i)
            for (std::uint32_t const quest : chains[i])
                allowed[quest] |= kept[i];
    }
    std::uint32_t narrowed = 0;
    for (QuestRecord& record : index.quests)
        if (auto const it = allowed.find(record.id); it != allowed.end())
        {
            std::uint32_t const mask = NarrowedMask(record.raceMask, it->second);
            narrowed += mask != record.raceMask ? 1 : 0;
            record.raceMask = mask;
        }
    return narrowed;
}

constexpr std::uint8_t LAST_RACE = 11;  // draenei

// questing-4 QU6 (QU.5, its exception): a class quest given in another race's start zone is still taken there by a race
// that has no version of it elsewhere. The versions of a step are the quest itself and the database's alternatives to
// it (its positive exclusive group) that the race and the class may take; NarrowToHomes' masks leave another home's
// version out. A breadcrumb is no step (the quest it leads to is taken without it) and is never marked. Sets
// QuestRecord::abroadRaces, once per index on its worker after NarrowToHomes; the quests marked, with those races
inline std::vector<std::pair<std::uint32_t, std::uint32_t>> MarkAbroad(QuestIndex& index)
{
    std::map<std::int32_t, std::vector<QuestRecord const*>> alternatives;
    for (QuestRecord const& record : index.quests)
        if (record.classMask && record.exclusiveGroup > 0)
            alternatives[record.exclusiveGroup].push_back(&record);
    // Whether a giver the race can use stands in another's start zone (abroad), or outside every such zone (not)
    auto const given = [&index](QuestRecord const& record, std::uint8_t race, bool abroad)
    {
        return std::any_of(record.givers.begin(), record.givers.end(),
                           [&](std::uint32_t at)
                           {
                               return at < index.places.size() && EnderUsable(index.places[at], SideOfRace(race)) &&
                                      FarTaste::OtherStartZone(index.places[at].zoneId, race) == abroad;
                           });
    };
    std::vector<std::pair<std::uint32_t, std::uint32_t>> marked;
    for (QuestRecord& record : index.quests)
    {
        if (!record.classMask || record.breadcrumbFor)
            continue;
        for (std::uint8_t race = 1; race <= LAST_RACE; ++race)
        {
            std::uint32_t const bit = 1u << (race - 1);
            if (!FarTaste::StartZoneOf(race) || !record.AllowsRaces(bit) || !given(record, race, true) ||
                given(record, race, false))
                continue;
            auto const group = alternatives.find(record.exclusiveGroup);
            if (group != alternatives.end() && std::any_of(group->second.begin(), group->second.end(),
                                                           [&](QuestRecord const* other)
                                                           {
                                                               return (other->classMask & record.classMask) &&
                                                                      other->AllowsRaces(bit) &&
                                                                      given(*other, race, false);
                                                           }))
                continue;
            record.abroadRaces |= bit;
        }
        if (record.abroadRaces)
            marked.emplace_back(record.id, record.abroadRaces);
    }
    return marked;
}

// Join and keep the rows with the index; before the index is published (its worker), after MarkRefusals and
// NarrowToHomes
inline void JoinInto(QuestIndex& index) { index.classRows = Join(index); }

// A build for a harness or test: the index joined at once
inline QuestIndex Joined(QuestIndex index)
{
    JoinInto(index);
    return index;
}

struct JoinCounts
{
    std::uint32_t classQuests{0};
    std::uint32_t steps{0};
    std::uint32_t refused{0};  // rows (class quests and steps) the executor refuses on some side
    std::uint32_t missing{0};  // rows whose quest is not in the index
};

inline JoinCounts CountsOf(Rows const& rows)
{
    JoinCounts counts;
    for (Row const& row : rows)
    {
        (IsClassQuest(row) ? counts.classQuests : counts.steps)++;
        counts.refused += (row.refused[0] || row.refused[1]) ? 1 : 0;
        counts.missing += row.inIndex ? 0 : 1;
    }
    return counts;
}

// The chain of a class quest for a bot of this race (and the class its mask names), from the first step to the quest:
// the walk WalkChain takes with nothing rewarded. A predecessor past the join's walk ends it
inline std::vector<Row const*> ChainOf(Rows const& rows, Row const& classQuest, std::uint32_t race)
{
    BotFacts bot;
    bot.race = race;
    for (std::uint32_t cls = 1; cls <= 32 && classQuest.classMask; ++cls)
        if ((classQuest.classMask >> (cls - 1)) & 1u)
        {
            bot.cls = cls;
            break;
        }
    std::vector<Row const*> chain{&classQuest};
    for (int depth = 0; depth < MAX_CHAIN; ++depth)
    {
        Row const* back = nullptr;
        for (std::uint32_t const prev : chain.back()->prev)
        {
            Row const* row = Find(rows, prev);
            if (row && !back && Fits(*row, bot))
                back = row;
        }
        if (!back)
            break;
        chain.push_back(back);
    }
    std::reverse(chain.begin(), chain.end());
    return chain;
}
}  // namespace Planner::ClassQuests

#endif
