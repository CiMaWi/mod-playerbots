/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTFIELDS_H
#define _PLAYERBOT_QUESTFIELDS_H

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "FieldMap.h"
#include "GoalModel.h"
#include "PlannerSnapshot.h"
#include "QuestCircuit.h"
#include "QuestExecRules.h"
#include "QuestIndex.h"
#include "QuestTakeRules.h"

// What the quest log needs and what a field is worth (questing plan WQ14, PLAN 3.10 parts 2 and 3): one list of needs
// from the log and the two indexes, and per field (a cell of the field map with its eight neighbours) the credits a
// bot can expect in a stay, their worth per minute and the risk of the creatures there. WQ17b: the quests the bot may
// take are needs too (TakeNeeds), a quest's worth is split by step, a need no spawn places takes the index's places.
// Pure: the quest index, the field map and the log's slots; no game object, no config.
// tests/quest-fields-selftest.cpp checks it over generated logs; `playerbots fields census` reads it over every quest
// the feed offers
namespace Planner
{
namespace QuestFields
{
constexpr float FIELD_WALK_YARDS = 600.0f;      // WQ.37 (2): straight yards at run speed this far; a route beyond
constexpr std::uint32_t HAND_IN = 0xFFFFFFFFu;  // Need::objective of a ready quest's hand-in
constexpr std::uint32_t TAKE = 0xFFFFFFFEu;     // Need::objective of a quest the bot may take, at its givers
constexpr float SECONDS_PER_MINUTE = 60.0f;

// WQ17b (WQ.37 points 2 and 3): a quest's worth by step, tuning values. The reward comes at the hand-in, so it holds
// the largest share, more than the credits' whole share and so more than any one credit; the take, which only opens
// the rest, the smallest. A quest without a worked objective gives all but the take's share at its hand-in
constexpr float TAKE_SHARE = 0.1f;
constexpr float HAND_IN_SHARE = 0.5f;
constexpr float CREDITS_SHARE = 1.0f - TAKE_SHARE - HAND_IN_SHARE;
static_assert(HAND_IN_SHARE > CREDITS_SHARE && TAKE_SHARE < HAND_IN_SHARE && CREDITS_SHARE > 0.0f);
constexpr float TAKE_SECONDS = Circuit::TURNIN_SECONDS;  // at a giver, as a hand-in at an ender
// questing WQ44 (WQ.46 item 6), a tuning value: until the planner weighs bag space, bags full of quest items raise
// the worth of a hand-in and of a quest's only open objective by this share
constexpr float QUEST_ITEM_PULL = 1.0f;

enum class NeedKind : std::uint8_t
{
    Kill,
    Loot,    // an item from creatures' corpses or skins
    Chest,   // an item from objects
    Object,  // an object used
    Use,     // a quest item used on the rule's targets
    Cast,    // a class spell cast on them
    Explore,
    Talk,
    HandIn,
    Take,   // WQ17b: a quest the bot may take, at its givers
    Other,  // a work the executor refuses; only in a quest the capability table did not mark
    Count
};
constexpr std::size_t NEED_KINDS = static_cast<std::size_t>(NeedKind::Count);
constexpr std::array<char const*, NEED_KINDS> NEED_KIND_NAMES = {"kill",    "loot", "chest",  "object", "use",  "cast",
                                                                 "explore", "talk", "handin", "take",   "other"};

inline char const* NeedKindName(NeedKind kind) { return NEED_KIND_NAMES[static_cast<std::size_t>(kind)]; }

// Explore is done at an area trigger and talk at a friendly creature: neither is worked over a field of spawns. WQ17b:
// they are worked at the index's places for the objective (UsesPlaces)
inline bool Fieldless(NeedKind kind)
{
    return kind == NeedKind::Explore || kind == NeedKind::Talk || kind == NeedKind::Other;
}

// Why a need has no field, in the order they are told apart
enum class NoField : std::uint8_t
{
    Fieldless,    // explore, talk: needs no field, and the index has no place for it
    NoSource,     // no entry gives it: an item without a source above SOURCE_CHANCE_FLOOR, a quest without an ender
    NoCredit,     // its count left is 0, or its spawns stand no share of the time
    NoSpawn,      // its entries spawn nowhere on the field map
    OtherMap,     // they spawn, but not on this map
    OutOfRadius,  // not within the radius
    TooRisky,     // only in fields refused for risk, or at rows on ground awareness calls deadly for the bot
    Count
};
constexpr std::size_t NO_FIELDS = static_cast<std::size_t>(NoField::Count);
constexpr std::array<char const*, NO_FIELDS> NO_FIELD_NAMES = {
    "no_field_needed", "no_source", "no_credit", "no_spawn", "other_map", "out_of_radius", "too_risky"};

inline char const* NoFieldName(NoField why) { return NO_FIELD_NAMES[static_cast<std::size_t>(why)]; }

struct NeedSource
{
    FieldKind kind{FieldKind::Creature};
    std::uint32_t entry{0};
    float chance{1.0f};  // credits per target: an item's chance per loot, 1 otherwise
};

// WQ17b: where the index places an objective (an AreaPoint: a group of spawns or a POI's points)
struct NeedPlace
{
    std::uint32_t mapId{0};
    float x{0.0f};
    float y{0.0f};
    float radius{0.0f};
    // QS24b: the area's keys among the nodes' targets (AreaPoint's), by which a need no spawn places finds its nodes
    std::uint32_t trigger{0};
    std::vector<std::uint64_t> floors{};
};

// questing-2 QS.24: an item from more source creature kinds than this is a wide need: it brings no place (no node's
// offer, no gap), but its kinds keep their value (KillValues.h)
constexpr std::size_t WIDE_SOURCES = 100;

struct Need
{
    std::uint32_t quest{0};
    std::uint32_t objective{HAND_IN};  // QuestExec::ObjectiveAt's index (the event's use after the objectives), or
                                       // HAND_IN, TAKE
    NeedKind kind{NeedKind::Kill};
    std::vector<NeedSource> sources;  // the spawns that give its credits
    std::uint32_t left{0};
    float worthPerCredit{0.0f};     // the credits' share of the quest's worth over them; a hand-in's or take's share
    float seconds{0.0f};            // per credit: the circuit's fixed seconds
    std::vector<NeedPlace> places;  // WQ17b: the objective's places, used when no spawn places it (UsesPlaces)
    bool wide{false};               // QS.24: a loot need with more than WIDE_SOURCES source creatures
};

// A bot's prices: the circuit's weights (CircuitWeights; its defaults are neutral) and the class quests' unlock bonus
struct Pricing
{
    CircuitWeights weights{};
    std::span<std::pair<std::uint32_t, float> const> unlockBonus{};  // (quest, bonus XP), sorted
    float questItemShare{0.0f};  // questing WQ44: share of the general bag slots holding a quest item, 0 to 1
    std::uint8_t level{0};       // questing-2 QS.6: the bot's level, for the quests' colour; 0: no colour is asked
    std::uint8_t race{0};        // QS5: the bot's race and class, for the follow-ups it may work; 0: not asked
    std::uint8_t cls{0};
    // QS5 (d): (quest, copper) of the quests whose reward item is an upgrade for the bot, sorted (Snapshot::upgrades)
    std::span<std::pair<std::uint32_t, std::uint32_t> const> upgrades{};
};

inline float UnlockBonusOf(Pricing const& pricing, std::uint32_t quest)
{
    auto const it = std::lower_bound(pricing.unlockBonus.begin(), pricing.unlockBonus.end(), quest,
                                     [](std::pair<std::uint32_t, float> const& entry, std::uint32_t id)
                                     { return entry.first < id; });
    return it != pricing.unlockBonus.end() && it->first == quest ? it->second : 0.0f;
}

// The quest's worth as the circuit prices it (Take::Worth): its XP and money as the plan counts them for the bot
// (Take::RewardShare: the quest's size at the bot's level, by its colour; questing-2 QS.6), the class quest's bonus
// by its colour, a share of the follow-up its reward opens in `index` and its reward item's upgrade (QS5)
inline float QuestWorth(QuestRecord const& quest, Pricing const& pricing, QuestIndex const& index)
{
    return Take::Worth(&index, quest, pricing.level, pricing.race, pricing.cls, pricing.weights.xp,
                       pricing.weights.copper, Take::UpgradeOf(pricing.upgrades, quest.id),
                       [&pricing](std::uint32_t id) { return UnlockBonusOf(pricing, id); });
}

namespace Detail
{
// An objective a need comes from: not the turn-in POI among the objectives, not an item the quest gives when taken
inline bool Worked(QuestRecord const& quest, std::uint32_t at)
{
    QuestObjective const& objective = QuestExec::ObjectiveAt(quest, at);
    return !(at < quest.objectives.size() && objective.kind == ObjectiveKind::Turnin) && !objective.given;
}

// The quest's credits before the hand-in: each worked objective's count (at least 1)
inline std::uint32_t ObjectiveCredits(QuestRecord const& quest)
{
    std::uint32_t credits = 0;
    for (std::uint32_t at = 0; at < QuestExec::ObjectiveCount(quest); ++at)
        if (Worked(quest, at))
            credits += std::max<std::uint32_t>(QuestExec::ObjectiveAt(quest, at).count, 1);
    return credits;
}

// Kills and objects from the slot's counters, items at their count less those the bot holds (QS.25); explores and uses
// at their count
inline std::uint32_t LeftOf(QuestObjective const& objective, QuestSlot const& slot)
{
    if ((objective.kind == ObjectiveKind::Kill || objective.kind == ObjectiveKind::Object) && objective.poiIndex >= 0 &&
        objective.poiIndex < Circuit::KILL_SLOTS)
    {
        std::uint32_t const done = slot.counters[static_cast<std::size_t>(objective.poiIndex)];
        return done >= objective.count ? 0 : objective.count - done;
    }
    std::uint32_t const wanted = std::max<std::uint32_t>(objective.count, 1);
    std::int32_t const item = objective.poiIndex - POI_FIRST_ITEM;
    if (objective.kind != ObjectiveKind::Item || item < 0 || item >= static_cast<std::int32_t>(QUEST_ITEMS))
        return wanted;
    std::uint32_t const held = slot.items[static_cast<std::size_t>(item)];
    return held >= wanted ? 0 : wanted - held;
}

inline float SecondsOf(QuestObjective const& objective)
{
    float const seconds = Circuit::ObjectiveSeconds(objective.kind);
    return seconds > 0.0f ? seconds : Circuit::OBJECT_SECONDS;  // the event's use (kind Turnin)
}

inline NeedKind KindOf(QuestExec::Work work)
{
    switch (work)
    {
        case QuestExec::Work::Kill:
            return NeedKind::Kill;
        case QuestExec::Work::Loot:
            return NeedKind::Loot;
        case QuestExec::Work::Chest:
            return NeedKind::Chest;
        case QuestExec::Work::Object:
            return NeedKind::Object;
        case QuestExec::Work::Use:
            return NeedKind::Use;
        case QuestExec::Work::Cast:
            return NeedKind::Cast;
        case QuestExec::Work::Explore:
            return NeedKind::Explore;
        case QuestExec::Work::Talk:
            return NeedKind::Talk;
        default:
            return NeedKind::Other;
    }
}

inline void AddSource(std::vector<NeedSource>& sources, FieldKind kind, std::uint32_t entry, float chance)
{
    for (NeedSource& source : sources)
        if (source.kind == kind && source.entry == entry)
        {
            source.chance = std::max(source.chance, chance);
            return;
        }
    sources.push_back({kind, entry, chance});
}

// An item's sources above the chance floor, as the executor works it: the corpses, or the skins when no corpse
// drops it (SeekEntries' rule); a chest's objects
inline std::vector<NeedSource> ItemSources(QuestIndex const& index, std::uint32_t item, bool chest)
{
    std::vector<ItemSource> const all = index.SourcesOf(item);
    bool const corpses =
        std::any_of(all.begin(), all.end(), [](ItemSource const& source)
                    { return source.kind == SourceKind::Corpse && source.chance >= SOURCE_CHANCE_FLOOR; });
    SourceKind const wanted = chest ? SourceKind::Object : (corpses ? SourceKind::Corpse : SourceKind::Skin);
    std::vector<NeedSource> sources;
    for (ItemSource const& source : all)
        if (source.kind == wanted && source.chance >= SOURCE_CHANCE_FLOOR)
            AddSource(sources, chest ? FieldKind::Object : FieldKind::Creature, source.entry,
                      std::min(source.chance, 1.0f));
    return sources;
}

// The use rule the index attached to the objective (QuestIndex's attach: the first rule that fits, in table order)
inline QuestUseRule const* UseRuleOf(QuestIndex const& index, QuestRecord const& quest, std::uint32_t at)
{
    std::size_t const size = quest.objectives.size();
    for (auto [rule, last] = index.uses.RulesFor(quest.id); rule != last; ++rule)
    {
        if (rule->objective < size)
        {
            if (rule->objective == at)
                return &*rule;
            continue;
        }
        if (quest.event == QuestEvent::Script)
        {
            if (at == size)
                return &*rule;
            continue;
        }
        if (at >= size)
            continue;
        QuestObjective const& objective = quest.objectives[at];
        if ((objective.kind == ObjectiveKind::Kill || objective.kind == ObjectiveKind::Item) &&
            objective.placeFrom != PlaceFrom::Target && objective.placeFrom != PlaceFrom::Sources)
            return &*rule;
    }
    return nullptr;
}

inline std::vector<NeedSource> SourcesOf(QuestIndex const& index, QuestRecord const& quest, std::uint32_t at,
                                         NeedKind kind)
{
    QuestObjective const& objective = QuestExec::ObjectiveAt(quest, at);
    std::vector<NeedSource> sources;
    switch (kind)
    {
        case NeedKind::Kill:
        case NeedKind::Talk:
            for (std::uint32_t const entry : QuestExec::KillEntries(objective))
                AddSource(sources, FieldKind::Creature, entry, 1.0f);
            break;
        case NeedKind::Loot:
        case NeedKind::Chest:
            sources = ItemSources(index, objective.target, kind == NeedKind::Chest);
            break;
        case NeedKind::Object:
            AddSource(sources, FieldKind::Object, objective.target, 1.0f);
            break;
        case NeedKind::Use:
        case NeedKind::Cast:
            if (QuestUseRule const* rule = UseRuleOf(index, quest, at))
                for (std::uint32_t const entry : rule->entries)
                    AddSource(sources,
                              rule->kind == UseKind::Object || rule->kind == UseKind::Focus ? FieldKind::Object
                                                                                            : FieldKind::Creature,
                              entry, 1.0f);
            break;
        default:
            break;
    }
    return sources;
}

// The objective's places a bot of the side may use (AreaPoint::notTeams); the skill an area asks is not checked here
inline std::vector<NeedPlace> PlacesOf(QuestObjective const& objective, std::uint8_t team)
{
    std::vector<NeedPlace> places;
    for (AreaPoint const& area : objective.areas)
        if (team >= SIDES || !(area.notTeams & (1u << team)))
            places.push_back({area.mapId, area.x, area.y, area.radius, area.trigger, area.floors});
    return places;
}
}  // namespace Detail

// WQ17b: a quest's worth by step: the take's, each credit's (the credits' share spread evenly over them) and the
// hand-in's; they sum to QuestWorth
struct QuestShares
{
    float take{0.0f};
    float perCredit{0.0f};
    float handIn{0.0f};
    std::uint32_t credits{0};  // Detail::ObjectiveCredits
};

inline QuestShares SharesOf(QuestRecord const& quest, Pricing const& pricing, QuestIndex const& index)
{
    float const worth = QuestWorth(quest, pricing, index);
    QuestShares shares;
    shares.credits = Detail::ObjectiveCredits(quest);
    shares.take = worth * TAKE_SHARE;
    if (shares.credits)
    {
        shares.perCredit = worth * CREDITS_SHARE / static_cast<float>(shares.credits);
        shares.handIn = worth * HAND_IN_SHARE;
    }
    else
        shares.handIn = worth * (1.0f - TAKE_SHARE);
    return shares;
}

// Whether the need is worked at its places, not at a field of spawns: its kind needs no spawns, or none of its
// entries spawns on the field map. Places it has none of leave it a named gap
inline bool UsesPlaces(FieldMap const& map, Need const& need)
{
    if (need.places.empty())
        return false;
    if (Fieldless(need.kind))
        return true;
    return std::none_of(need.sources.begin(), need.sources.end(),
                        [&map](NeedSource const& source) { return !map.CellsOf(source.kind, source.entry).empty(); });
}

// What a held quest is worth (WQ34, decision WQ.46; the log keeps it until it is grey): every open objective of the log
// as a need, and a ready quest as its hand-in. A given-up quest (givenUp, sorted: QuestLog::Record::givenUp, a failed
// hand-in too) gives none, its hand-in neither. A ready quest gives its hand-in, whatever its kind: a lone bot can hand
// in what it holds complete, unless every ender is inside a dungeon (questing-2 QS30). Of an open quest none: one the
// capability table refuses for the bot's side, a listed one
// (WQ38) and an elite, group or instance quest for a bot alone (groupSize 1 or less). A slot of a quest the index
// lacks is passed over. The more quest items the bot carries, the more a hand-in and a quest's only open objective
// are worth (QUEST_ITEM_PULL, questing WQ44). A quest that is red for the bot (Take::ColourOf, pricing.level) gives
// none, its hand-in neither: it is held and waits for the bot's levels (questing-2 QS.6)
inline std::vector<Need> Needs(QuestIndex const& index, std::span<QuestSlot const> log, std::uint8_t team,
                               Pricing const& pricing, std::uint32_t groupSize,
                               std::span<std::uint32_t const> givenUp = {})
{
    std::vector<Need> needs;
    float const pull = 1.0f + QUEST_ITEM_PULL * pricing.questItemShare;
    for (QuestSlot const& slot : log)
    {
        QuestRecord const* quest = slot.quest ? index.Find(slot.quest) : nullptr;
        if (!quest || Take::Holds(givenUp, quest->id) || Take::IsRed(*quest, pricing.level))
            continue;
        QuestShares const shares = SharesOf(*quest, pricing, index);
        if (slot.state & Circuit::SLOT_COMPLETE)
        {
            if (Take::EndsInDungeonAlone(*quest, groupSize))
                continue;
            Need need{quest->id, HAND_IN, NeedKind::HandIn, {}, 1, shares.handIn * pull, Circuit::TURNIN_SECONDS, {}};
            for (std::uint32_t const at : quest->enders)
                if (at < index.places.size())
                    Detail::AddSource(need.sources, index.places[at].isObject ? FieldKind::Object : FieldKind::Creature,
                                      index.places[at].entry, 1.0f);
            needs.push_back(std::move(need));
            continue;
        }
        if (RefusedFor(*quest, team) || Listed(*quest) ||
            ((quest->flags & (Take::GROUP_FLAGS | Take::INSTANCE_FLAGS)) && groupSize <= 1))
            continue;
        std::size_t const first = needs.size();
        for (std::uint32_t at = 0; at < QuestExec::ObjectiveCount(*quest); ++at)
        {
            if (!Detail::Worked(*quest, at))
                continue;
            QuestObjective const& objective = QuestExec::ObjectiveAt(*quest, at);
            std::uint32_t const left = Detail::LeftOf(objective, slot);
            if (!left)
                continue;
            NeedKind const kind = Detail::KindOf(QuestExec::WorkOf(objective, team));
            std::vector<NeedSource> sources = Detail::SourcesOf(index, *quest, at, kind);
            bool const wide = kind == NeedKind::Loot && sources.size() > WIDE_SOURCES;
            needs.push_back({quest->id, at, kind, std::move(sources), left, shares.perCredit,
                             Detail::SecondsOf(objective), Detail::PlacesOf(objective, team), wide});
        }
        if (needs.size() == first + 1)  // one objective from complete
            needs.back().worthPerCredit *= pull;
    }
    return needs;
}

// WQ17b: the take of a quest as a need at its givers (on that map, any map when none): one credit worth the take's
// share. None for a quest without a giver there (one only an item starts) or whose givers are hostile to the side or
// spawned outside the default phase. Not asked whether the bot may take it (TakeNeeds is)
inline std::optional<Need> TakeNeed(QuestIndex const& index, QuestRecord const& quest, std::uint8_t team,
                                    Pricing const& pricing, std::optional<std::uint32_t> mapId = std::nullopt)
{
    Need need{quest.id, TAKE, NeedKind::Take, {}, 1, SharesOf(quest, pricing, index).take, TAKE_SECONDS, {}};
    for (std::uint32_t const at : quest.givers)
    {
        if (at >= index.places.size())
            continue;
        QuestPlace const& place = index.places[at];
        if ((mapId && place.mapId != *mapId) || place.otherPhase || (team < SIDES && (place.hostileTo & (1u << team))))
            continue;
        Detail::AddSource(need.sources, place.isObject ? FieldKind::Object : FieldKind::Creature, place.entry, 1.0f);
    }
    if (need.sources.empty())
        return std::nullopt;
    return need;
}

// WQ17b: the quests given on the map near a point (QuestIndex::GiversNear), ascending: the candidates for TakeNeeds,
// bounded by the givers of the bot's map, not by the quest table
inline std::vector<std::uint32_t> TakeCandidates(QuestIndex const& index, std::uint32_t mapId, float x, float y,
                                                 float yards)
{
    std::vector<std::uint32_t> ids;
    for (std::uint32_t const place : index.GiversNear(mapId, x, y, yards))
        for (std::uint32_t const quest : index.QuestsGivenAt(place))
            ids.push_back(quest);
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    return ids;
}

// WQ17b: every candidate quest the take rules allow the bot (Take::May with the game's answer, WQ41; no elite or group
// quest: WQ.43 point 3) as a need at its givers on the map. A separate list from the log's Needs; a caller ranking both
// concatenates them
inline std::vector<Need> TakeNeeds(QuestIndex const& index, Take::Facts const& facts, std::uint32_t mapId,
                                   std::span<std::uint32_t const> candidates, Pricing const& pricing)
{
    Take::Facts bot = facts;
    bot.eliteGroup = false;
    std::uint8_t const team = SideOfRace(facts.race);
    std::vector<std::uint32_t> ids(candidates.begin(), candidates.end());
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    std::vector<Need> needs;
    for (std::uint32_t const id : ids)
    {
        QuestRecord const* quest = index.Find(id);
        if (!quest || Take::May(*quest, bot))
            continue;
        if (std::optional<Need> need = TakeNeed(index, *quest, team, pricing, mapId))
            needs.push_back(std::move(*need));
    }
    return needs;
}

// questing WQ18b part 3: the takes a route walks far for. A route that prices far stops listed every quest given on
// the bot's map, and each of them is a need that every field of every stop is asked about: a goals job's cost grew
// with the map's quests (lab13, 2026-11-25: 65.8 ms a job against 3.8 ms without a route). Now, beyond the near
// radius: the quests of the giver places within the bot's reach, nearest place first, that the take rules allow the
// bot (TakeNeeds' test), at most FAR_TAKES of them: the next hubs, not the continent. Both are tuning values; a bot
// with nothing to take in reach has no far take, and without an order the circuit plans its move as before
constexpr float FAR_TAKE_YARDS = 3000.0f;  // about seven minutes' straight run: the bot's zone and its edges
constexpr std::size_t FAR_TAKES = 24;      // as many as a route's walk calls (QuestRoute.h WALK_BUDGET)

// `listed`: the near candidates, ascending (TakeCandidates within nearYards). The answer is ascending and holds none of
// them
inline std::vector<std::uint32_t> FarTakeCandidates(QuestIndex const& index, Take::Facts const& facts,
                                                    std::uint32_t mapId, float x, float y, float nearYards,
                                                    std::span<std::uint32_t const> listed, Pricing const& pricing)
{
    Take::Facts bot = facts;
    bot.eliteGroup = false;
    std::uint8_t const team = SideOfRace(facts.race);
    std::vector<std::uint32_t> ids;
    for (std::uint32_t const place : index.GiversNear(mapId, x, y, FAR_TAKE_YARDS))
    {
        if (ids.size() >= FAR_TAKES)
            break;
        if (place >= index.places.size() ||
            std::hypot(index.places[place].x - x, index.places[place].y - y) <= nearYards)
            continue;
        for (std::uint32_t const id : index.QuestsGivenAt(place))
        {
            if (ids.size() >= FAR_TAKES)
                break;
            if (std::binary_search(listed.begin(), listed.end(), id) ||
                std::find(ids.begin(), ids.end(), id) != ids.end())
                continue;
            QuestRecord const* quest = index.Find(id);
            if (!quest || Take::May(*quest, bot) || !TakeNeed(index, *quest, team, pricing, mapId))
                continue;
            ids.push_back(id);
        }
    }
    std::sort(ids.begin(), ids.end());
    return ids;
}

// Questing-2 QS21: where a route build's time goes, part by part, with the loop counts that explain it. The caller
// owns one per build (a local of the worker or the bench: no shared state) and hands it in through the asks; without
// one no clock is read. A part's time is a sum of laps: each lap runs from the end of the lap before to the end of its
// part, so the parts cover the build from Start to its last lap without a gap. Search time lies inside PRICE (the
// job's RouteCostCounts::micros tells it apart)
struct RouteMeter
{
    using Clock = std::chrono::steady_clock;
    enum Part : std::uint8_t
    {
        NEEDS,   // the log's needs and the takes listed (GoalRoute::Build)
        LIST,    // TopFields: the centres around the needs' cells
        OFFERS,  // TopFields: a FieldOffer per centre, the ranking; the first stop's risk
        PRICE,   // Route::Priced: the candidates, the far ones priced by the walk function
        CHOOSE,  // the candidates' order, the stop chosen, the log advanced; the plan handed on
        PARTS
    };

    std::array<std::uint64_t, PARTS> nanos{};
    Clock::time_point last{};
    // The loop counts of one build (a bench sums them over builds)
    std::uint32_t logSlots{0};        // quests in the log
    std::uint32_t needs{0};           // needs the route starts from, the takes' among them
    std::uint32_t takeCandidates{0};  // quests whose takes were listed, near and far
    std::uint32_t passes{0};          // Route::Priced calls
    std::uint32_t centres{0};         // TopFields' centres, summed over the passes
    std::uint32_t offers{0};          // FieldOffer calls
    std::uint32_t candidates{0};      // ranked fields Priced looked at
    std::uint32_t priced{0};          // candidates Priced returned
    std::uint32_t stops{0};

    void Start() { last = Clock::now(); }

    void Lap(Part part)
    {
        Clock::time_point const now = Clock::now();
        nanos[part] += static_cast<std::uint64_t>(
            std::max<long long>(std::chrono::duration_cast<std::chrono::nanoseconds>(now - last).count(), 0));
        last = now;
    }

    std::uint64_t Micros(Part part) const { return nanos[part] / 1000; }
    // The stops' part: everything after the needs (PerfMonitor's "planner route stops")
    std::uint64_t StopsMicros() const { return (nanos[LIST] + nanos[OFFERS] + nanos[PRICE] + nanos[CHOOSE]) / 1000; }
};

// What a field is asked about: the bot (map, point, level, side, speed, caution, group), the stay and awareness's
// ground
struct FieldAsk
{
    std::uint32_t mapId{0};
    float x{0.0f};
    float y{0.0f};
    float radius{FIELD_WALK_YARDS};  // TopFields: centres within this many yards
    std::uint8_t level{1};
    std::uint8_t team{0};             // 0 Alliance, 1 Horde
    DeadlyAt const* deadly{nullptr};  // questing-2 QS16b: the ground at the rows; null: nothing is deadly
    float stayMinutes{10.0f};
    float runSpeed{0.0f};  // yards per second; 0: Circuit::DEFAULT_RUN_SPEED
    float caution{1.0f};   // the planner's caution weight; 1 is neutral
    std::uint8_t groupSize{0};
    float crowd{1.0f};           // PLAN 3.10 part 6 scales the worth by it later; 1 for now
    std::size_t limit{0};        // TopFields keeps the best this many; 0: all
    RouteMeter* meter{nullptr};  // QS21: TopFields laps LIST and OFFERS into it; null: no clock
};

struct NeedOffer
{
    std::uint32_t need{0};  // into the needs
    float targets{0.0f};    // what stands plus what respawns in the stay, times the chance, within reach
    float credits{0.0f};    // capped by the count left and by what one bot does in the stay
    bool deadly{false};     // a row of it was left out: awareness calls the row's place deadly for the bot
};

struct Offer
{
    std::uint64_t centre{0};
    float x{0.0f};  // the centre cell's middle
    float y{0.0f};
    std::vector<NeedOffer> needs;  // the needs with a row in the field
    float worth{0.0f};             // the credits times their worth per credit, over the stay
    float worthPerMinute{0.0f};    // worth x crowd over the stay's minutes, before risk and walk
    Goals::RiskInput risk{};
};

namespace Detail
{
// A row the bot is not sent to (questing-2 QS16b, DP.23): awareness calls the ground at its point deadly for the bot's
// level and side, at the row's own height (a wrong height would read quiet). Asked of every row, an ender's too: the
// ground is the place's, not the creature's level
inline bool DeadlyRow(FieldRow const& row, std::uint32_t mapId, FieldAsk const& ask)
{
    return Deadly(ask.deadly, {mapId, row.x, row.y, row.z}, ask.level, ask.team);
}

inline FieldRow const* FindRow(FieldMap const& map, std::uint64_t cell, FieldKind kind, std::uint32_t entry)
{
    std::span<FieldRow const> const rows = map.RowsOf(cell);
    auto const it = std::lower_bound(rows.begin(), rows.end(), std::make_pair(kind, entry),
                                     [](FieldRow const& row, std::pair<FieldKind, std::uint32_t> const& key)
                                     { return std::make_pair(row.kind, row.entry) < key; });
    return it != rows.end() && it->kind == kind && it->entry == entry ? &*it : nullptr;
}

inline float CentreOf(std::int32_t cell) { return (static_cast<float>(cell) + 0.5f) * FIELD_CELL_YARDS; }

// Whether one of the need's places lies in the field around the centre cell (its cell or a neighbour)
inline bool PlaceInField(Need const& need, std::uint32_t mapId, std::int32_t cellX, std::int32_t cellY)
{
    for (NeedPlace const& place : need.places)
    {
        if (place.mapId != mapId)
            continue;
        std::uint64_t const key = FieldCellKeyAt(place.mapId, place.x, place.y);
        if (std::abs(FieldCellXOf(key) - cellX) <= 1 && std::abs(FieldCellYOf(key) - cellY) <= 1)
            return true;
    }
    return false;
}
}  // namespace Detail

// The field around a centre cell for the needs and a stay: per need the targets of its entries there plus those that
// respawn in the stay, times the chance, capped by the count left and by the stay over the need's seconds (a need
// worked at its places: its count left when a place lies in the field); the worth per minute; and the risk input: the
// larger of the needed creatures' and the cells' hostiles' elite shares. Questing-2 QS16b (DP.23): a row on ground
// awareness calls deadly for the bot is left out; the level is no risk of its own (the quest's colour, QS.6, and
// awareness's ground judge it). A need worked at its places is not judged: its places have no height
inline Offer FieldOffer(FieldMap const& map, std::span<Need const> needs, std::uint64_t centre, FieldAsk const& ask)
{
    Offer offer;
    offer.centre = centre;
    std::uint32_t const mapId = FieldMapOf(centre);
    std::int32_t const cellX = FieldCellXOf(centre);
    std::int32_t const cellY = FieldCellYOf(centre);
    offer.x = Detail::CentreOf(cellX);
    offer.y = Detail::CentreOf(cellY);
    float const stay = ask.stayMinutes * SECONDS_PER_MINUTE;
    if (!(stay > 0.0f))
        return offer;
    std::array<FieldCell const*, 9> cells{};
    std::size_t cellCount = 0;
    for (std::int32_t dx = -1; dx <= 1; ++dx)
        for (std::int32_t dy = -1; dy <= 1; ++dy)
            if (FieldCell const* cell = map.Cell(FieldCellKey(mapId, cellX + dx, cellY + dy)))
                cells[cellCount++] = cell;
    float neededSpawns = 0.0f;
    float neededElites = 0.0f;
    for (std::uint32_t i = 0; i < needs.size(); ++i)
    {
        Need const& need = needs[i];
        float const byTime = need.seconds > 0.0f ? stay / need.seconds : static_cast<float>(need.left);
        if (UsesPlaces(map, need))
        {
            if (!Detail::PlaceInField(need, mapId, cellX, cellY))
                continue;
            NeedOffer one{i};
            one.targets = static_cast<float>(need.left);
            one.credits = std::min(one.targets, byTime);
            offer.worth += one.credits * need.worthPerCredit;
            offer.needs.push_back(one);
            continue;
        }
        if (Fieldless(need.kind))
            continue;
        NeedOffer one{i};
        bool found = false;
        bool const atNpc = need.kind == NeedKind::HandIn || need.kind == NeedKind::Take;  // a friendly giver, ender
        for (std::size_t c = 0; c < cellCount; ++c)
            for (NeedSource const& source : need.sources)
            {
                FieldRow const* row = Detail::FindRow(map, cells[c]->key, source.kind, source.entry);
                if (!row)
                    continue;
                found = true;
                if (Detail::DeadlyRow(*row, mapId, ask))
                {
                    one.deadly = true;
                    continue;
                }
                float const respawns = row->medianRespawn ? stay / static_cast<float>(row->medianRespawn) : 0.0f;
                one.targets += row->weight * (1.0f + respawns) * source.chance;
                if (row->kind == FieldKind::Creature && !atNpc && need.left)
                {
                    neededSpawns += static_cast<float>(row->spawns);
                    neededElites += static_cast<float>(row->elites);
                }
            }
        if (!found)
            continue;
        one.credits = std::min({one.targets, static_cast<float>(need.left), byTime});
        offer.worth += one.credits * need.worthPerCredit;
        offer.needs.push_back(one);
    }
    float hostiles = 0.0f;
    float hostileElites = 0.0f;
    for (std::size_t c = 0; c < cellCount; ++c)
    {
        hostiles += static_cast<float>(cells[c]->hostiles);
        hostileElites += static_cast<float>(cells[c]->hostileElites);
    }
    offer.risk.eliteShare = std::max(neededSpawns > 0.0f ? neededElites / neededSpawns : 0.0f,
                                     hostiles > 0.0f ? hostileElites / hostiles : 0.0f);
    offer.worthPerMinute = offer.worth * ask.crowd / ask.stayMinutes;
    return offer;
}

struct Ranked
{
    Offer offer;
    float walkMinutes{0.0f};
    float riskFactor{1.0f};  // 1 / (1 + weighted risk), as the planner's Add
    float value{0.0f};       // worth x risk factor x crowd over the walk's and the stay's minutes
};

struct Missing
{
    std::uint32_t need{0};
    NoField why{NoField::NoSource};
};

struct Ranking
{
    std::vector<Ranked> fields;         // best first; ties by centre cell
    std::vector<Missing> noField;       // every need no ranked field gives a credit, with why
    std::uint32_t considered{0};        // centres priced
    std::uint32_t refused{0};           // of them refused for risk
    std::vector<std::uint64_t> deadly;  // QS16b: the centres priced with a needed row left for deadly ground
};

// The fields whose centre lies within the radius of the bot, ranked by worth over walk plus stay (straight yards at run
// speed), scaled by the planner's risk term and refused above it, without the rows on deadly ground (FieldOffer); a
// need no ranked field gives a credit is in the list with its reason. Centres: the cells of every needed entry's rows
// on the map and their neighbours
inline Ranking TopFields(FieldMap const& map, std::span<Need const> needs, FieldAsk const& ask)
{
    Ranking ranking;
    std::vector<std::uint64_t> centres;
    std::vector<std::uint8_t> anyCell(needs.size(), 0);
    std::vector<std::uint8_t> onMap(needs.size(), 0);
    std::vector<std::uint8_t> inRadius(needs.size(), 0);
    std::vector<std::uint8_t> placed(needs.size(), 0);
    Circuit::Point const bot{ask.x, ask.y, 0.0f};
    auto const around = [&](std::uint32_t i, std::uint64_t key)
    {
        onMap[i] = 1;
        for (std::int32_t dx = -1; dx <= 1; ++dx)
            for (std::int32_t dy = -1; dy <= 1; ++dy)
            {
                std::int32_t const cellX = FieldCellXOf(key) + dx;
                std::int32_t const cellY = FieldCellYOf(key) + dy;
                if (Circuit::Yards(bot, {Detail::CentreOf(cellX), Detail::CentreOf(cellY), 0.0f}) > ask.radius)
                    continue;
                inRadius[i] = 1;
                centres.push_back(FieldCellKey(ask.mapId, cellX, cellY));
            }
    };
    for (std::uint32_t i = 0; i < needs.size(); ++i)
    {
        placed[i] = UsesPlaces(map, needs[i]) ? 1 : 0;
        if (!needs[i].left)
            continue;
        if (placed[i])
        {
            for (NeedPlace const& place : needs[i].places)
                if (place.mapId == ask.mapId)
                    around(i, FieldCellKeyAt(place.mapId, place.x, place.y));
            continue;
        }
        if (Fieldless(needs[i].kind))
            continue;
        for (NeedSource const& source : needs[i].sources)
            for (std::uint64_t const key : map.CellsOf(source.kind, source.entry))
            {
                anyCell[i] = 1;
                if (FieldMapOf(key) == ask.mapId)
                    around(i, key);
            }
    }
    std::sort(centres.begin(), centres.end());
    centres.erase(std::unique(centres.begin(), centres.end()), centres.end());
    if (ask.meter)
    {
        ask.meter->Lap(RouteMeter::LIST);
        ask.meter->centres += static_cast<std::uint32_t>(centres.size());
        ask.meter->offers += static_cast<std::uint32_t>(centres.size());
    }
    std::vector<std::uint8_t> covered(needs.size(), 0);
    std::vector<std::uint8_t> risky(needs.size(), 0);
    float const speed = ask.runSpeed > 0.0f ? ask.runSpeed : Circuit::DEFAULT_RUN_SPEED;
    for (std::uint64_t const centre : centres)
    {
        Offer offer = FieldOffer(map, needs, centre, ask);
        ++ranking.considered;
        bool deadly = false;
        for (NeedOffer const& one : offer.needs)
        {
            risky[one.need] |= one.deadly ? 1 : 0;
            deadly = deadly || one.deadly;
        }
        if (deadly)
            ranking.deadly.push_back(centre);
        if (!(offer.worth > 0.0f))
            continue;
        float const weighted = Goals::RawRisk(offer.risk, ask.groupSize) * ask.caution;
        if (weighted > Goals::RISK_REFUSE)
        {
            ++ranking.refused;
            for (NeedOffer const& one : offer.needs)
                risky[one.need] |= one.credits > 0.0f ? 1 : 0;
            continue;
        }
        Ranked field;
        field.walkMinutes = Circuit::Yards(bot, {offer.x, offer.y, 0.0f}) / speed / SECONDS_PER_MINUTE;
        field.riskFactor = 1.0f / (1.0f + weighted);
        field.value = offer.worth * field.riskFactor * ask.crowd / (field.walkMinutes + ask.stayMinutes);
        for (NeedOffer const& one : offer.needs)
            covered[one.need] |= one.credits > 0.0f ? 1 : 0;
        field.offer = std::move(offer);
        ranking.fields.push_back(std::move(field));
    }
    std::sort(ranking.fields.begin(), ranking.fields.end(), [](Ranked const& a, Ranked const& b)
              { return a.value != b.value ? a.value > b.value : a.offer.centre < b.offer.centre; });
    if (ask.limit && ranking.fields.size() > ask.limit)
        ranking.fields.resize(ask.limit);
    for (std::uint32_t i = 0; i < needs.size(); ++i)
    {
        if (covered[i])
            continue;
        Need const& need = needs[i];
        NoField const why = placed[i]              ? (!need.left     ? NoField::NoCredit
                                                      : !onMap[i]    ? NoField::OtherMap
                                                      : !inRadius[i] ? NoField::OutOfRadius
                                                      : risky[i]     ? NoField::TooRisky
                                                                     : NoField::NoCredit)
                            : Fieldless(need.kind) ? NoField::Fieldless
                            : need.sources.empty() ? NoField::NoSource
                            : !need.left           ? NoField::NoCredit
                            : !anyCell[i]          ? NoField::NoSpawn
                            : !onMap[i]            ? NoField::OtherMap
                            : !inRadius[i]         ? NoField::OutOfRadius
                            : risky[i]             ? NoField::TooRisky
                                                   : NoField::NoCredit;
        ranking.noField.push_back({i, why});
    }
    if (ask.meter)
        ask.meter->Lap(RouteMeter::OFFERS);
    return ranking;
}

// The census's question: whether the need has a field of its entries on one of these maps (any map when empty), and
// if not, why: none needed, no entry gives it, they spawn nowhere on the field map, or on other maps only. WQ17b: a
// need worked at its places has one when a place lies on those maps, else they are on other maps
inline std::optional<NoField> MapGap(FieldMap const& map, Need const& need, std::span<std::uint32_t const> maps)
{
    if (UsesPlaces(map, need))
    {
        for (NeedPlace const& place : need.places)
            if (maps.empty() || std::find(maps.begin(), maps.end(), place.mapId) != maps.end())
                return std::nullopt;
        return NoField::OtherMap;
    }
    if (Fieldless(need.kind))
        return NoField::Fieldless;
    if (need.sources.empty())
        return NoField::NoSource;
    bool spawned = false;
    for (NeedSource const& source : need.sources)
        for (std::uint64_t const key : map.CellsOf(source.kind, source.entry))
        {
            spawned = true;
            if (maps.empty() || std::find(maps.begin(), maps.end(), FieldMapOf(key)) != maps.end())
                return std::nullopt;
        }
    return spawned ? NoField::OtherMap : NoField::NoSpawn;
}
}  // namespace QuestFields
}  // namespace Planner

#endif
