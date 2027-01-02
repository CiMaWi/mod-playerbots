/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTFIELDS_H
#define _PLAYERBOT_QUESTFIELDS_H

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "FarTaste.h"
#include "NodeTargets.h"
#include "PlannerSnapshot.h"
#include "QuestExecRules.h"
#include "QuestIndex.h"
#include "QuestPlanTypes.h"
#include "QuestTakeRules.h"

// What the quest log needs (questing plan WQ14, PLAN 3.10 parts 2 and 3): one list of needs from the log and the two
// indexes, each credit with its worth and seconds. WQ17b: the quests the bot may take are needs too (TakeNeeds), and a
// quest's worth is split by step. NodeOffers.h reads what a node offers them.
// Pure: the quest index and the log's slots; no game object, no config.
// tests/quest-fields-selftest.cpp checks it over generated logs; `playerbots fields census` reads it over every quest
// the feed offers
namespace Planner
{
namespace QuestFields
{
constexpr std::uint32_t HAND_IN = 0xFFFFFFFFu;  // Need::objective of a ready quest's hand-in
constexpr std::uint32_t TAKE = 0xFFFFFFFEu;     // Need::objective of a quest the bot may take, at its givers
constexpr float SECONDS_PER_MINUTE = 60.0f;

// Questing-4 QU39 (QU.19): what a stop counts of a quest's worth. A hand-in counts it in full; field work the pull, the
// worth times the share of the quest's work a stop does, divided by the share still left before it (WorkLeft), the
// divisor not below PULL_FLOOR (a tuning value: the last quarter of a quest pulls as hard as finishing it); a take
// nothing by itself (the route judges it by the work it opens: NodeRoute::Detail::LookAhead)
constexpr float PULL_FLOOR = 0.25f;
constexpr float WHOLE_WORK = 0.9999f;  // below it a quest has credits (a whole quest's shares may sum just below 1)
constexpr float TAKE_SECONDS = QuestPlan::TURNIN_SECONDS;  // at a giver, as a hand-in at an ender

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
    // QC10: a place of an act or a trigger, which the node rows may not hold: the need then takes the node nearest it
    // (NodeRoute::NodesOfNeed). Not set on a spawn's own place, which a node holds or none reaches
    float z{0.0f};
    bool byNearestNode{false};
};

// questing-2 QS.24: an item from more source creature kinds than this is a wide need: it brings no place (no node's
// offer, no gap), but its kinds keep their value (KillValues.h)
constexpr std::size_t WIDE_SOURCES = 100;

constexpr std::uint32_t MEMBER_BITS = 8;  // groups-guilds WS2a: Need::members' bits, one per member of a group

struct Need
{
    std::uint32_t quest{0};
    std::uint32_t objective{HAND_IN};  // QuestExec::ObjectiveAt's index (the event's use after the objectives), or
                                       // HAND_IN, TAKE
    NeedKind kind{NeedKind::Kill};
    std::vector<NeedSource> sources;  // the spawns that give its credits
    std::uint32_t left{0};
    float worthPerCredit{0.0f};     // what one credit counts: field work's pull, a hand-in's worth, a take's 0
    float seconds{0.0f};            // per credit: the plan's fixed seconds (QuestPlanTypes.h)
    std::vector<NeedPlace> places;  // WQ17b: the objective's places, used when no node holds a source's spawn
    bool wide{false};               // QS.24: a loot need with more than WIDE_SOURCES source creatures
    // Questing-4 QU39: what the pull reads as the log stands (PullPerCredit): the quest's worth, the share of its work
    // one credit does (1 / (the objective's count x the quest's worked objectives); 0 for a hand-in or a take) and
    // the quest's work left
    float worth{0.0f};
    float workPerCredit{0.0f};
    float workLeft{0.0f};
    // Groups-guilds WS2a (plan 3.9 point 2): the members of a group's plan whose need it is, bit i for member i
    // (GroupRoute.h, MergeHolders); 0: the bot's own route's
    std::uint8_t members{0};
};

// questing-3 QT33: the route price's rough figures as tests/quest-route-bench-selftest.cpp varies them over the error
// they may have. Test inputs, not tuning values: no bot sets them, and the defaults are the price as built
struct RoughFigures
{
    float killSeconds{1.0f};    // times the seconds of a kill, a use on a creature and a looted item
    float objectSeconds{1.0f};  // times the seconds of an object's use
    float itemCeiling{Take::ITEM_CEILING_QUESTS};
};

// The factor RoughFigures puts on a need's seconds per credit: an object's on objects and chests, a kill's on the
// kinds a kill or a use on a creature gives
inline float SecondsFactor(RoughFigures const& rough, NeedKind kind)
{
    switch (kind)
    {
        case NeedKind::Object:
        case NeedKind::Chest:
            return rough.objectSeconds;
        case NeedKind::Kill:
        case NeedKind::Loot:
        case NeedKind::Use:
        case NeedKind::Cast:
            return rough.killSeconds;
        default:
            return 1.0f;
    }
}

// A bot's prices: the route's weights (RouteWeights; its defaults are neutral) and the class quests' unlock bonus
struct Pricing
{
    RouteWeights weights{};
    std::span<std::pair<std::uint32_t, float> const> unlockBonus{};  // (quest, bonus in quests), sorted
    std::uint8_t level{0};  // questing-2 QS.6: the bot's level, for the quests' colour; 0: no colour is asked
    std::uint8_t race{0};   // QS5: the bot's race and class, for the follow-ups it may work; 0: not asked
    std::uint8_t cls{0};
    // QS5 (d), SG9: (quest, tenths of a weighted level) of the quests whose reward item closes lag on its slot,
    // sorted (Snapshot::upgrades)
    std::span<std::pair<std::uint32_t, std::uint32_t> const> upgrades{};
    RoughFigures rough{};
    // Questing-3 QT45 (QT.35): the bot's taste for the zone of each quest's giver, one factor on the quest's worth
    // (TasteOf); null: none, every price today's. The planner job hands in none until QT3 (GoalRoute::Depth::taste)
    FarTaste::Numbers const* taste{nullptr};
    FarTaste::Bot tasteBot{};
    // questing-4 QU12: (quest, tenths) of the quests whose chain pays an upgrade further on (Snapshot::chainUpgrades)
    std::span<std::pair<std::uint32_t, std::uint32_t> const> chainUpgrades{};
    // strength SG9 (SG.5): the bot's gear part is behind or far behind: its upgrades count double
    bool gearBehind{false};
    // Groups and guilds WS3a: the fight strength of the party the route is for (the bot alone or its quest group): a
    // held or opened elite or group quest it holds against gives needs at any group size (EliteQuest::Allows), and the
    // takes get it as Take::Facts::party. size 0: none
    EliteQuest::Party party{};
    // WPC45a: the quest its skill path chose, yellow at every level (Snapshot::craftQuest)
    std::uint32_t craftQuest{0};
};

inline float UnlockBonusOf(Pricing const& pricing, std::uint32_t quest)
{
    auto const it = std::lower_bound(pricing.unlockBonus.begin(), pricing.unlockBonus.end(), quest,
                                     [](std::pair<std::uint32_t, float> const& entry, std::uint32_t id)
                                     { return entry.first < id; });
    return it != pricing.unlockBonus.end() && it->first == quest ? it->second : 0.0f;
}

// The quest's worth as the plan prices it (Take::Worth), in quests (questing-4 QU38): its colour's count with the class
// quest's bonus, a share of the follow-up its reward opens in `index` and its reward item's upgrade (QS5). Questing-3
// QT45: each part times the bot's taste for the zone of its giver (TasteOf), so the sum and every reading of the parts
// carry it
inline std::uint32_t GiverZone(QuestRecord const& quest, QuestIndex const& index);
inline float TasteOf(QuestRecord const& quest, Pricing const& pricing, QuestIndex const& index);

inline Take::WorthParts QuestParts(QuestRecord const& quest, Pricing const& pricing, QuestIndex const& index)
{
    Take::WorthParts parts = Take::PartsOf(
        &index, quest, pricing.level, pricing.craftQuest, pricing.race, pricing.cls,
        Take::UpgradeOf(pricing.upgrades, quest.id),
        [&pricing](std::uint32_t id) { return UnlockBonusOf(pricing, id); }, pricing.rough.itemCeiling,
        Take::UpgradeOf(pricing.chainUpgrades, quest.id), pricing.gearBehind);
    float const taste = TasteOf(quest, pricing, index);
    if (taste != 1.0f)
    {
        parts.count *= taste;
        parts.followUp *= taste;
        parts.item *= taste;
    }
    return parts;
}

// Questing-3 QT45: the zone of the quest's giver, the first of its givers whose zone is known; 0: none (a quest no
// spawn gives, a giver on a map unloaded at the gather)
inline std::uint32_t GiverZone(QuestRecord const& quest, QuestIndex const& index)
{
    for (std::uint32_t const at : quest.givers)
        if (at < index.places.size() && index.places[at].zoneId)
            return index.places[at].zoneId;
    return 0;
}

// Questing-3 QT45: the zone of the quest's first giver a bot of the team can use (EnderUsable, as TakeNeed) whose zone
// is known; 0: none
inline std::uint32_t UsableGiverZone(QuestRecord const& quest, QuestIndex const& index, std::uint8_t team)
{
    for (std::uint32_t const at : quest.givers)
        if (at < index.places.size() && index.places[at].zoneId && EnderUsable(index.places[at], team))
            return index.places[at].zoneId;
    return 0;
}

// Questing-3 QT45 (QT.35): the bot's taste for the quest, by the zone of its giver (FarTaste::Taste); 1 without a
// taste in the pricing or a giver's zone
inline float TasteOf(QuestRecord const& quest, Pricing const& pricing, QuestIndex const& index)
{
    return pricing.taste ? FarTaste::Taste(pricing.tasteBot, GiverZone(quest, index), *pricing.taste) : 1.0f;
}

inline float QuestWorth(QuestRecord const& quest, Pricing const& pricing, QuestIndex const& index)
{
    return QuestParts(quest, pricing, index).Sum();
}

namespace Detail
{
// An objective a need comes from: not the turn-in POI among the objectives, not an item the quest gives when taken,
// not one bought from other players or paid by a partner quest
inline bool Worked(QuestRecord const& quest, std::uint32_t at)
{
    QuestObjective const& objective = QuestExec::ObjectiveAt(quest, at);
    return !(at < quest.objectives.size() && objective.kind == ObjectiveKind::Turnin) && !objective.given &&
           !objective.ComesElsewhere();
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

// Kills and objects from the slot's counters, items at their count less those the bot holds (QS.25); an explored slot
// has no explore and no event left (one flag of the log for both, QuestRecord::eventUse); other explores, events and
// uses at their count
inline std::uint32_t LeftOf(QuestObjective const& objective, QuestSlot const& slot)
{
    if ((objective.kind == ObjectiveKind::Kill || objective.kind == ObjectiveKind::Object) && objective.poiIndex >= 0 &&
        objective.poiIndex < QuestPlan::KILL_SLOTS)
    {
        std::uint32_t const done = slot.counters[static_cast<std::size_t>(objective.poiIndex)];
        return done >= objective.count ? 0 : objective.count - done;
    }
    if (slot.explored && (objective.kind == ObjectiveKind::Explore || objective.poiIndex == POI_NONE))
        return 0;
    std::uint32_t const wanted = std::max<std::uint32_t>(objective.count, 1);
    std::int32_t const item = objective.poiIndex - POI_FIRST_ITEM;
    if (objective.kind != ObjectiveKind::Item || item < 0 || item >= static_cast<std::int32_t>(slot.items.size()))
        return wanted;
    std::uint32_t const held = slot.items[static_cast<std::size_t>(item)];
    return held >= wanted ? 0 : wanted - held;
}

// Whether a use waits for its item, which the world must give first (QuestObjective::needs)
inline bool Waits(QuestRecord const& quest, QuestObjective const& objective, QuestSlot const& slot)
{
    return std::any_of(quest.objectives.begin(), quest.objectives.end(), [&objective, &slot](QuestObjective const& item)
                       { return NeedsSlot(objective, item.poiIndex) && LeftOf(item, slot) > 0; });
}

inline float SecondsOf(QuestObjective const& objective)
{
    float const seconds = QuestPlan::ObjectiveSeconds(objective.kind);
    return seconds > 0.0f ? seconds : QuestPlan::OBJECT_SECONDS;  // the event's use (kind Turnin)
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
        case QuestExec::Work::Bring:  // the act that brings the source out
            return NeedKind::Use;
        case QuestExec::Work::Cast:
            return NeedKind::Cast;
        case QuestExec::Work::Explore:
            return NeedKind::Explore;
        case QuestExec::Work::Talk:
        case QuestExec::Work::Beat:    // questing-4 QU25: the giver beaten down
        case QuestExec::Work::Escort:  // WQC1: its scene guarded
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

// The use rule the index attached to the objective: a rule that credits first, else the first in table order, as
// QuestIndex's attach goes. A rule that attach left off its goal (QuestUseRule::follows) is not of the attached kind
inline QuestUseRule const* UseRuleOf(QuestIndex const& index, QuestRecord const& quest, std::uint32_t at)
{
    std::size_t const size = quest.objectives.size();
    QuestObjective const& attached = QuestExec::ObjectiveAt(quest, at);
    auto const fits = [&attached](QuestUseRule const& rule)
    { return HowOf(rule) == attached.use && rule.kind == attached.useKind; };
    for (auto [rule, last] = index.uses.RulesFor(quest.id); rule != last; ++rule)
        if (rule->credits && rule->objective < size && rule->objective == at && fits(*rule))
            return &*rule;
    for (auto [rule, last] = index.uses.RulesFor(quest.id); rule != last; ++rule)
    {
        if (!fits(*rule))
            continue;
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
    // What the act is done at, and the sources it brings out, which a look takes when they are in sight
    if (QuestBring const& bring = objective.bring; bring.how != BringHow::None)
    {
        if (BringsAtTarget(bring.how))
            for (std::uint32_t const entry : bring.entries)
                AddSource(sources, bring.how == BringHow::Object ? FieldKind::Object : FieldKind::Creature, entry,
                          1.0f);
        for (std::uint32_t const entry : objective.seek)
            AddSource(sources, FieldKind::Creature, entry, 1.0f);
        for (std::uint32_t const entry : objective.seekObjects)
            AddSource(sources, FieldKind::Object, entry, 1.0f);
        return sources;
    }
    switch (kind)
    {
        case NeedKind::Talk:
            // WQC1: a credit another creature's talk gives; an event's beaten giver (questing-4 QU25)
            if (objective.talk.creature)
            {
                AddSource(sources, FieldKind::Creature, objective.talk.creature, 1.0f);
                for (std::uint32_t const entry : objective.act.foes)
                    AddSource(sources, FieldKind::Creature, entry, 1.0f);
                break;
            }
            [[fallthrough]];
        case NeedKind::Kill:
            for (std::uint32_t const entry : QuestExec::KillEntries(objective))
                AddSource(sources, FieldKind::Creature, entry, 1.0f);
            break;
        case NeedKind::Loot:
        case NeedKind::Chest:
            sources = ItemSources(index, objective.target, kind == NeedKind::Chest);
            break;
        case NeedKind::Object:
            if (objective.act.how == ActHow::Click)
            {
                for (std::uint32_t const entry : objective.act.entries)
                    AddSource(sources, FieldKind::Object, entry, 1.0f);
                for (std::uint32_t const entry : objective.act.foes)
                    AddSource(sources, FieldKind::Creature, entry, 1.0f);
            }
            else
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
    bool const act =
        objective.bring.how != BringHow::None || objective.act.how != ActHow::None || objective.use != UseHow::None;
    for (AreaPoint const& area : objective.areas)
        if (team >= SIDES || !(area.notTeams & (1u << team)))
            places.push_back({area.mapId, area.x, area.y, area.radius, area.trigger, area.floors, area.z,
                              area.floors.empty() && (act || area.trigger)});
    return places;
}
}  // namespace Detail

// Questing-4 QU34 (QU39's wording): the share of a quest's work still open, the mean over its worked objectives of
// the credits open by the credits needed; 0 for a complete quest or one without a worked objective
inline float WorkLeft(QuestRecord const& quest, QuestSlot const& slot)
{
    if (slot.state & QuestPlan::SLOT_COMPLETE)
        return 0.0f;
    float sum = 0.0f;
    std::uint32_t worked = 0;
    for (std::uint32_t at = 0; at < QuestExec::ObjectiveCount(quest); ++at)
    {
        if (!Detail::Worked(quest, at))
            continue;
        QuestObjective const& objective = QuestExec::ObjectiveAt(quest, at);
        sum += static_cast<float>(Detail::LeftOf(objective, slot)) / std::max<std::uint32_t>(objective.count, 1);
        ++worked;
    }
    return worked ? sum / worked : 0.0f;
}

// Questing-4 QU39 (QU.19): what one credit of field work counts with the quest's work left at `workLeft`
inline float PullPerCredit(float worth, float workPerCredit, float workLeft)
{
    return worth * workPerCredit / std::max(workLeft, PULL_FLOOR);
}

// Questing-4 QU39: the quest's field work after its counts left changed (Route::Advance): its work left as the needs
// now hold it (WorkLeft's mean, from the needs' shares) and each credit's pull by it. Groups-guilds WS2a: in a group's
// log a member's work left is that of the needs it holds (Need::members), and a need several members hold
// (MergeHolders) reads the mean of its holders'; one member's log reads as the bot's own
inline void Repull(std::span<Need> needs, std::uint32_t quest)
{
    float workLeft = 0.0f;
    std::array<float, MEMBER_BITS> held{};  // by member: the work left of the needs it holds
    for (Need const& need : needs)
        if (need.quest == quest)
        {
            float const work = static_cast<float>(need.left) * need.workPerCredit;
            workLeft += work;
            for (std::uint32_t member = 0; member < held.size(); ++member)
                if (need.members & (1u << member))
                    held[member] += work;
        }
    for (Need& need : needs)
        if (need.quest == quest && need.workPerCredit > 0.0f)
        {
            float mine = workLeft;
            if (need.members)
            {
                float sum = 0.0f;
                for (std::uint32_t member = 0; member < held.size(); ++member)
                    if (need.members & (1u << member))
                        sum += held[member];
                mine = sum / static_cast<float>(std::popcount(need.members));
            }
            need.workLeft = mine;
            need.worthPerCredit = PullPerCredit(need.worth, need.workPerCredit, mine);
        }
}

// Whether a need several members hold is worked side by side as one (MergeHolders): a kill, a hand-in and a take, and
// since groups-guilds WS18c (WS.62) an item, an object, a use, a cast and an explore (a place mark). A talk and a work
// the executor refuses stay each member's
inline bool SideBySide(NeedKind kind) { return kind != NeedKind::Talk && kind != NeedKind::Other; }

// Whether its holders share the kills that give its credits, so its seconds per credit are divided by them: a kill,
// and an item from creatures (each holder rolls its own drop of each kill)
inline bool KillBound(NeedKind kind) { return kind == NeedKind::Kill || kind == NeedKind::Loot; }

// Groups-guilds WS2a (plan 3.9 point 2, WS.35), WS18c (plan 3.12 (2), WS.62): a group's needs as one log. A need of
// one quest and objective that members hold with the same sources is one need (SideBySide): its count the largest
// left, its worth the sum and its pull read anew (Repull); its seconds those of the holder slowest at its own count
// (the largest count times seconds, spread over the merged count, so it costs no more than that holder's own), and
// for a kill-bound need divided by its holders. A hand-in or a take is done side by side, once, with the summed worth.
// The needs of one member are never merged, so one member's log stays as it is. The order of the needs kept is kept
inline void MergeHolders(std::vector<Need>& needs)
{
    auto const sameSources = [](Need const& a, Need const& b)
    {
        return std::equal(a.sources.begin(), a.sources.end(), b.sources.begin(), b.sources.end(),
                          [](NeedSource const& x, NeedSource const& y)
                          { return x.kind == y.kind && x.entry == y.entry && x.chance == y.chance; });
    };
    std::vector<bool> gone(needs.size(), false);
    std::vector<std::uint32_t> merged;
    for (std::size_t i = 0; i < needs.size(); ++i)
    {
        Need& need = needs[i];
        if (gone[i] || !need.members || !SideBySide(need.kind))
            continue;
        std::uint8_t holders = need.members;
        float slowest = static_cast<float>(need.left) * need.seconds;
        float seconds = need.seconds;
        for (std::size_t j = i + 1; j < needs.size(); ++j)
        {
            Need const& other = needs[j];
            if (gone[j] || other.quest != need.quest || other.objective != need.objective || other.kind != need.kind ||
                (other.members & holders) || !other.members || !sameSources(need, other))
                continue;
            holders |= other.members;
            need.left = std::max(need.left, other.left);
            need.worth += other.worth;
            slowest = std::max(slowest, static_cast<float>(other.left) * other.seconds);
            seconds = std::max(seconds, other.seconds);
            if (need.kind == NeedKind::HandIn)
                need.worthPerCredit += other.worthPerCredit;
            gone[j] = true;
        }
        if (holders == need.members)
            continue;
        need.members = holders;
        need.seconds = need.left ? slowest / static_cast<float>(need.left) : seconds;
        if (KillBound(need.kind))
            need.seconds /= static_cast<float>(std::popcount(holders));
        if (need.kind != NeedKind::HandIn && need.kind != NeedKind::Take)
            merged.push_back(need.quest);
    }
    std::size_t kept = 0;
    for (std::size_t i = 0; i < needs.size(); ++i)
        if (!gone[i])
        {
            if (kept != i)
                needs[kept] = std::move(needs[i]);
            ++kept;
        }
    needs.resize(kept);
    std::sort(merged.begin(), merged.end());
    merged.erase(std::unique(merged.begin(), merged.end()), merged.end());
    for (std::uint32_t const quest : merged)
        Repull(needs, quest);
}

// What a held quest counts (WQ34, decision WQ.46; the log keeps it until it is grey): every open objective of the log
// as a need, each credit counting its quest's pull (PullPerCredit, questing-4 QU39), and a ready quest as its hand-in,
// counting the quest's worth in full. A given-up quest (givenUp, sorted: QuestLog::Record::givenUp, a failed
// hand-in too) gives none, its hand-in neither. A ready quest gives its hand-in, whatever its kind: a lone bot can hand
// in what it holds complete, unless every ender is inside a dungeon (questing-2 QS30). Of an open quest none: one the
// capability table refuses for the bot's side, a listed one (WQ38) and an elite, group or instance quest for a bot
// alone (groupSize 1 or less) unless the route's party holds against it (groups and guilds WS3a: pricing.party,
// EliteQuest::Allows). A slot of a quest the index lacks is passed over. A quest that is red for the bot
// (Take::ColourOf, pricing.level) gives none, its hand-in neither: it is held and waits for the bot's levels
// (questing-2 QS.6). `tried`: a test's ordered quest (CN.79), not passed over for being listed
inline std::vector<Need> Needs(QuestIndex const& index, std::span<QuestSlot const> log, std::uint8_t team,
                               Pricing const& pricing, std::uint32_t groupSize,
                               std::span<std::uint32_t const> givenUp = {}, std::uint32_t tried = 0)
{
    std::vector<Need> needs;
    for (QuestSlot const& slot : log)
    {
        QuestRecord const* quest = slot.quest ? index.Find(slot.quest) : nullptr;
        if (!quest || Take::Holds(givenUp, quest->id) || Take::IsRed(*quest, pricing.level, pricing.craftQuest))
            continue;
        float const worth = QuestWorth(*quest, pricing, index);
        if (slot.state & QuestPlan::SLOT_COMPLETE)
        {
            if (Take::EndsInDungeonAlone(*quest, groupSize))
                continue;
            Need need{quest->id, HAND_IN, NeedKind::HandIn, {}, 1, worth, QuestPlan::TURNIN_SECONDS, {}};
            need.worth = worth;
            for (std::uint32_t const at : quest->enders)
                if (at < index.places.size() && EnderUsable(index.places[at], team))
                    Detail::AddSource(need.sources, index.places[at].isObject ? FieldKind::Object : FieldKind::Creature,
                                      index.places[at].entry, 1.0f);
            if (!need.sources.empty())
                needs.push_back(std::move(need));
            continue;
        }
        if (RefusedFor(*quest, team) || (Listed(*quest) && quest->id != tried) ||
            ((quest->flags & (Take::GROUP_FLAGS | Take::INSTANCE_FLAGS)) && groupSize <= 1 &&
             !EliteQuest::Allows(*quest, pricing.party)))
            continue;
        float const workLeft = WorkLeft(*quest, slot);
        std::uint32_t worked = 0;
        for (std::uint32_t at = 0; at < QuestExec::ObjectiveCount(*quest); ++at)
            worked += Detail::Worked(*quest, at) ? 1 : 0;
        for (std::uint32_t at = 0; at < QuestExec::ObjectiveCount(*quest); ++at)
        {
            if (!Detail::Worked(*quest, at))
                continue;
            QuestObjective const& objective = QuestExec::ObjectiveAt(*quest, at);
            std::uint32_t const left = Detail::LeftOf(objective, slot);
            if (!left || Detail::Waits(*quest, objective, slot))
                continue;
            NeedKind const kind = Detail::KindOf(QuestExec::WorkOf(objective, team));
            std::vector<NeedSource> sources = Detail::SourcesOf(index, *quest, at, kind);
            bool const wide = kind == NeedKind::Loot && sources.size() > WIDE_SOURCES;
            float const workPerCredit = 1.0f / static_cast<float>(std::max<std::uint32_t>(objective.count, 1) * worked);
            needs.push_back({quest->id, at, kind, std::move(sources), left,
                             PullPerCredit(worth, workPerCredit, workLeft),
                             Detail::SecondsOf(objective) * SecondsFactor(pricing.rough, kind),
                             Detail::PlacesOf(objective, team), wide});
            needs.back().worth = worth;
            needs.back().workPerCredit = workPerCredit;
            needs.back().workLeft = workLeft;
        }
    }
    return needs;
}

// Needs-and-errands-4 NQ1 (plan 3.2): the quests of the log that call the bot back to a place: a usable hand-in, or a
// usable open objective area, on the place's map within `reach` yards (2D). A quest counts once. The route's filters
// hold (Needs): a given-up, red or refused quest, one whose hand-in only a group reaches, and a group quest of a lone
// bot whose strength (`party`) does not hold against it call it nowhere. `hasSkill(id, rank)` as AreaUsable
template <typename HasSkill>
std::uint32_t QuestsNear(QuestIndex const& index, std::span<QuestSlot const> log, std::uint8_t team, std::uint8_t level,
                         std::uint32_t craftQuest, std::uint32_t groupSize, EliteQuest::Party const& party,
                         std::span<std::uint32_t const> givenUp, Place const& place, float reach, HasSkill hasSkill)
{
    auto const within = [&place, reach](std::uint32_t map, float x, float y)
    { return map == place.map && (x - place.x) * (x - place.x) + (y - place.y) * (y - place.y) <= reach * reach; };
    std::uint32_t count = 0;
    for (QuestSlot const& slot : log)
    {
        QuestRecord const* quest = slot.quest ? index.Find(slot.quest) : nullptr;
        if (!quest || Take::Holds(givenUp, quest->id) || Take::IsRed(*quest, level, craftQuest))
            continue;
        bool calls = false;
        if (slot.state & QuestPlan::SLOT_COMPLETE)
        {
            if (!Take::EndsInDungeonAlone(*quest, groupSize))
                for (std::uint32_t const at : quest->enders)
                    if (at < index.places.size() && EnderUsable(index.places[at], team) &&
                        within(index.places[at].mapId, index.places[at].x, index.places[at].y))
                    {
                        calls = true;
                        break;
                    }
        }
        else if (!RefusedFor(*quest, team) && !Listed(*quest) &&
                 !((quest->flags & (Take::GROUP_FLAGS | Take::INSTANCE_FLAGS)) && groupSize <= 1 &&
                   !EliteQuest::Allows(*quest, party)))
            for (std::uint32_t at = 0; at < QuestExec::ObjectiveCount(*quest) && !calls; ++at)
            {
                QuestObjective const& objective = QuestExec::ObjectiveAt(*quest, at);
                if (!Detail::Worked(*quest, at) || !Detail::LeftOf(objective, slot))
                    continue;
                for (AreaPoint const& area : objective.areas)
                    if (AreaUsable(area, team, hasSkill) && within(area.mapId, area.x, area.y))
                    {
                        calls = true;
                        break;
                    }
            }
        count += calls ? 1 : 0;
    }
    return count;
}

// WQ17b: the take of a quest as a need at its givers (on that map, any map when none): one credit that counts nothing
// itself (questing-4 QU39). None for a quest that counts nothing (its work would count nothing), for one without a
// giver there (one only an item starts) or whose givers are hostile to the side or
// spawned outside the default phase. Not asked whether the bot may take it (TakeNeeds is). The givers are bounded to
// the zones where a bot of that race and level takes (FarTaste::TakesIn; race 0: any): a giver whose template the
// quest also names at a place outside them gives nothing, so any node the route picks for the take lies inside (as
// SafeVisits)
inline std::optional<Need> TakeNeed(QuestIndex const& index, QuestRecord const& quest, std::uint8_t team,
                                    Pricing const& pricing, std::optional<std::uint32_t> mapId = std::nullopt,
                                    std::uint8_t race = 0, std::uint32_t level = 0)
{
    float const worth = QuestWorth(quest, pricing, index);
    if (!(worth > 0.0f))
        return std::nullopt;
    Need need{quest.id, TAKE, NeedKind::Take, {}, 1, 0.0f, TAKE_SECONDS, {}};
    need.worth = worth;
    std::vector<std::uint32_t> outside;  // the templates the quest names at a usable giver where the bot takes nothing
    for (std::uint32_t const at : quest.givers)
    {
        if (at >= index.places.size())
            continue;
        QuestPlace const& place = index.places[at];
        if ((mapId && place.mapId != *mapId) || !EnderUsable(place, team))
            continue;
        bool const abroad = race && (quest.abroadRaces & (1u << (race - 1)));
        if (!FarTaste::TakesIn(place.zoneId, race, level, quest.classMask != 0, abroad, quest.holidayRuns))
            outside.push_back(place.entry);
        else
            Detail::AddSource(need.sources, place.isObject ? FieldKind::Object : FieldKind::Creature, place.entry,
                              1.0f);
    }
    if (!outside.empty())
        std::erase_if(need.sources, [&outside](NeedSource const& source)
                      { return std::find(outside.begin(), outside.end(), source.entry) != outside.end(); });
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
// quest, WQ.43 point 3, but one its party holds against: facts.party, groups and guilds WS3a) as a need at its givers
// on the map (on every map when none: questing-3 QT2, the far lane). A separate list from the log's Needs; a caller
// ranking both concatenates them. A take is only at the givers where the bot takes (FarTaste::TakesIn); held quests'
// needs are Needs'
inline std::vector<Need> TakeNeeds(QuestIndex const& index, Take::Facts const& facts,
                                   std::optional<std::uint32_t> mapId, std::span<std::uint32_t const> candidates,
                                   Pricing const& pricing)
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
        if (std::optional<Need> need = TakeNeed(index, *quest, team, pricing, mapId, facts.race, facts.level))
            needs.push_back(std::move(*need));
    }
    return needs;
}

// Questing-3 QT45: a worth in a zone
struct ZoneWorth
{
    std::uint32_t zone{0};
    float worth{0.0f};
};

// Questing-3 QT45 (PLAN 3.2 point 10): each zone's content for the bot, in worth: the quests the take rules allow it
// of the game's answer (Take::May with `facts`, as TakeNeeds; facts.takeable is the answer) by the zone of their first
// giver the bot's side can use (UsableGiverZone: the game's answer ignores a giver's hostility, TakeNeed does not),
// each at its worth by colour and taste (QuestWorth with `pricing`), and the worth of the needs it already holds there
// (`held`, the caller's, by the zones of the nodes that list them). Only what is takeable now: a chain's follow-up
// counts only as its opener's share. By zone ascending, each zone once; zone 0 (unknown) and nothing worth are left out
inline std::vector<ZoneWorth> ZoneContents(QuestIndex const& index, Take::Facts const& facts, Pricing const& pricing,
                                           std::span<ZoneWorth const> held = {})
{
    std::vector<ZoneWorth> contents;
    auto const add = [&contents](std::uint32_t zone, float worth)
    {
        if (zone && worth > 0.0f)
            contents.push_back({zone, worth});
    };
    std::vector<std::uint32_t> ids(facts.takeable.begin(), facts.takeable.end());
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    Take::Facts bot = facts;
    bot.eliteGroup = false;
    bot.takeable = ids;  // sorted, as the take rules read it
    std::uint8_t const team = SideOfRace(facts.race);
    for (std::uint32_t const id : ids)
        if (QuestRecord const* quest = index.Find(id))
            if (!Take::May(*quest, bot))
                add(UsableGiverZone(*quest, index, team), QuestWorth(*quest, pricing, index));
    for (ZoneWorth const& need : held)
        add(need.zone, need.worth);
    std::sort(contents.begin(), contents.end(), [](ZoneWorth const& a, ZoneWorth const& b) { return a.zone < b.zone; });
    std::vector<ZoneWorth> merged;
    for (ZoneWorth const& entry : contents)
        if (!merged.empty() && merged.back().zone == entry.zone)
            merged.back().worth += entry.worth;
        else
            merged.push_back(entry);
    return merged;
}

// Questing-3 QT45: the zone's content in ZoneContents' list; 0 for a zone not in it
inline float ContentOf(std::span<ZoneWorth const> contents, std::uint32_t zone)
{
    auto const it = std::lower_bound(contents.begin(), contents.end(), zone,
                                     [](ZoneWorth const& entry, std::uint32_t id) { return entry.zone < id; });
    return it != contents.end() && it->zone == zone ? it->worth : 0.0f;
}

// Questing-3 QT8: a place's test as the caller judges it (map, x, y, zone, area): a sick bot's safe walk
using PlaceTest = std::function<bool(std::uint32_t, float, float, std::uint32_t, std::uint32_t)>;

// Questing-3 QT8 (NR.4, the first plan's WQ52 c): what a sick bot does on its route: hand-ins and takes, each at the
// enders or givers `safe` passes; every other need goes. A source (an ender's or giver's template) stays when each
// usable place of it the quest names passes, so any node the route picks for it holds a safe spawn; a need with no
// source left goes
inline std::vector<Need> SafeVisits(QuestIndex const& index, std::vector<Need> needs, std::uint8_t team,
                                    PlaceTest const& safe)
{
    std::vector<Need> kept;
    for (Need& need : needs)
    {
        QuestRecord const* quest =
            need.kind == NeedKind::HandIn || need.kind == NeedKind::Take ? index.Find(need.quest) : nullptr;
        if (!quest)
            continue;
        std::vector<std::uint32_t> const& places = need.kind == NeedKind::HandIn ? quest->enders : quest->givers;
        auto const unsafe = [&](NeedSource const& source)
        {
            return std::any_of(places.begin(), places.end(),
                               [&](std::uint32_t at)
                               {
                                   if (at >= index.places.size())
                                       return false;
                                   QuestPlace const& place = index.places[at];
                                   FieldKind const kind = place.isObject ? FieldKind::Object : FieldKind::Creature;
                                   return kind == source.kind && place.entry == source.entry &&
                                          EnderUsable(place, team) &&
                                          !safe(place.mapId, place.x, place.y, place.zoneId, place.areaId);
                               });
        };
        need.sources.erase(std::remove_if(need.sources.begin(), need.sources.end(), unsafe), need.sources.end());
        if (!need.sources.empty())
            kept.push_back(std::move(need));
    }
    return kept;
}

}  // namespace QuestFields
}  // namespace Planner

#endif
