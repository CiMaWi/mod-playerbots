/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTBENCHFIXTURE_H
#define _PLAYERBOT_QUESTBENCHFIXTURE_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <vector>

#include "NodeTargets.h"
#include "QuestIndex.h"

// The planner's cost bench's fixture (questing-2 QS21, QS24d): the quest index's and the node targets' inputs as the
// world thread gathers them at startup (QuestGather after MarkImpossible, the field spawns, the node targets' build row
// and rows as playerbots_quest_node_build and _target hold them), written by `playerbots planner benchfixture` and read
// by tests/quest-route-bench-selftest.cpp, which builds the index and the node targets from them as the workers do. One
// field list per struct (Fields) serves both directions; a format version and the lists' counts head the file. Binary,
// in the writer's byte order and float bits (NO_FLOOR's NaN survives). Pure: no game header. A field added to one of
// these structs is added to its list and FORMAT raised; the bench's selftest fails while a struct has more members than
// its list
namespace Planner
{
namespace BenchFixture
{
constexpr std::uint32_t MAGIC = 0x46514250u;  // "PBQF"
constexpr std::uint32_t FORMAT = 20;          // 20: the rank that a source's lock and an area ask

template <typename S, typename T>
concept Is = std::is_same_v<std::remove_const_t<S>, T>;

// The field lists, in declaration order
template <typename Io, Is<QuestPlace> S>
void Fields(Io& io, S& s)
{
    io(s.mapId, s.x, s.y, s.z, s.entry, s.isObject, s.zoneId, s.areaId, s.camp, s.hostileTo, s.otherPhase, s.spawn,
       s.gatePhase, s.gateFaction, s.gateSides);
}

template <typename Io, Is<AreaPoint> S>
void Fields(Io& io, S& s)
{
    io(s.mapId, s.x, s.y, s.z, s.radius, s.points, s.need, s.notTeams, s.ender, s.enderObject, s.trigger, s.floors,
       s.rank);
}

template <typename Io, Is<TalkCredit> S>
void Fields(Io& io, S& s)
{
    io(s.how, s.menu, s.option, s.friendlyTo, s.creature, s.way);
}

template <typename Io, Is<QuestBring> S>
void Fields(Io& io, S& s)
{
    io(s.how, s.entries, s.reach, s.first, s.opens, s.key, s.parts);
}

template <typename Io, Is<MakePart> S>
void Fields(Io& io, S& s)
{
    io(s.slot, s.item, s.count);
}

template <typename Io, Is<MakeFact> S>
void Fields(Io& io, S& s)
{
    io(s.quest, s.item, s.via, s.opens, s.key, s.parts);
}

template <typename Io, Is<SellFact> S>
void Fields(Io& io, S& s)
{
    io(s.item, s.vendor, s.hostileTo);
}

template <typename Io, Is<HandBring> S>
void Fields(Io& io, S& s)
{
    io(s.quest, s.goal, s.item, s.foes, s.anchor);
}

template <typename Io, Is<QuestCall> S>
void Fields(Io& io, S& s)
{
    io(s.quest, s.item, s.person, s.isObject, s.ender);
}

template <typename Io, Is<QuestAct> S>
void Fields(Io& io, S& s)
{
    io(s.how, s.entries, s.foes, s.emote, s.yards, s.holdMs);
}

template <typename Io, Is<ActPlace> S>
void Fields(Io& io, S& s)
{
    io(s.mapId, s.x, s.y, s.z, s.radius, s.trigger);
}

template <typename Io, Is<ActRow> S>
void Fields(Io& io, S& s)
{
    io(s.questId, s.goal, s.act, s.creature, s.needs, s.places, s.byHand);
}

template <typename Io, Is<QuestActFact> S>
void Fields(Io& io, S& s)
{
    io(s.row, s.talk);
}

template <typename Io, Is<BringFact> S>
void Fields(Io& io, S& s)
{
    io(s.how, s.via, s.source, s.sourceObject, s.step, s.quest, s.friendlyTo, s.mapId, s.x, s.y, s.z, s.radius);
}

template <typename Io, Is<QuestObjective> S>
void Fields(Io& io, S& s)
{
    io(s.kind, s.target, s.count, s.poiIndex, s.areas, s.placeFrom, s.polygon, s.sourceKinds, s.seek, s.seekObjects,
       s.talk, s.use, s.useKind, s.brings, s.given, s.trade, s.partner, s.bring, s.act, s.needs);
}

template <typename Io, Is<QuestRecord> S>
void Fields(Io& io, S& s)
{
    io(s.id, s.level, s.minLevel, s.maxLevel, s.raceMask, s.classMask, s.zoneOrSort, s.type, s.suggestedPlayers,
       s.flags, s.xpBase, s.holidayRuns, s.holidayPays, s.copperReward, s.prev, s.next, s.nextInChain, s.exclusiveGroup,
       s.breadcrumbFor, s.givers, s.enders, s.objectives, s.prevAny, s.event, s.wearItem, s.wearAura, s.eventUse,
       s.refused, s.impossible, s.worldState, s.abroadRaces, s.foeLevel, s.foeRank, s.partnerOf, s.partnerItem,
       s.starts, s.startItem);
}

template <typename Io, Is<QuestRelation> S>
void Fields(Io& io, S& s)
{
    io(s.questId, s.entry, s.isObject, s.ender);
}

template <typename Io, Is<TargetSpawn> S>
void Fields(Io& io, S& s)
{
    io(s.entry, s.isObject, s.mapId, s.x, s.y, s.z);
}

template <typename Io, Is<PoiInput> S>
void Fields(Io& io, S& s)
{
    io(s.questId, s.objectiveIndex, s.mapId, s.points, s.floors, s.poiId);
}

template <typename Io, Is<TriggerInput> S>
void Fields(Io& io, S& s)
{
    io(s.questId, s.triggerId, s.mapId, s.x, s.y, s.z, s.radius);
}

template <typename Io, Is<UseEntry> S>
void Fields(Io& io, S& s)
{
    io(s.entry, s.isObject, s.dead);
}

template <typename Io, Is<UseSpell> S>
void Fields(Io& io, S& s)
{
    io(s.spellId, s.targets, s.requiresDead, s.classFamily, s.focusId, s.rangeYards, s.focusYards, s.named,
       s.focusObjects, s.summons, s.credits, s.creates, s.reagents, s.triggers, s.completes, s.explores, s.nearYards,
       s.weakOnly, s.blockers, s.minYards);
}

template <typename Io, Is<UseItem> S>
void Fields(Io& io, S& s)
{
    io(s.questId, s.itemId, s.spellId, s.lockObjects, s.slot, s.required);
}

template <typename Io, Is<SpellHit> S>
void Fields(Io& io, S& s)
{
    io(s.creature, s.spellId);
}

template <typename Io, Is<CreatorObject> S>
void Fields(Io& io, S& s)
{
    io(s.object, s.creature);
}

template <typename Io, Is<UseTransform> S>
void Fields(Io& io, S& s)
{
    io(s.creature, s.spellId, s.into);
}

template <typename Io, Is<KillCreditSource> S>
void Fields(Io& io, S& s)
{
    io(s.creature, s.credited);
}

template <typename Io, Is<HitCredit> S>
void Fields(Io& io, S& s)
{
    io(s.spellId, s.entry, s.isObject, s.dead, s.credited);
}

template <typename Io, Is<HandUse> S>
void Fields(Io& io, S& s)
{
    io(s.questId, s.goal, s.itemId, s.spellId, s.kind, s.entries, s.rangeYards, s.waitMs, s.step);
}

template <typename Io, Is<QuestUseGather> S>
void Fields(Io& io, S& s)
{
    io(s.spells, s.items, s.hits, s.creators, s.transforms, s.killCredits, s.hitCredits, s.handUses);
}

template <typename Io, Is<LootRow> S>
void Fields(Io& io, S& s)
{
    io(s.lootId, s.item, s.reference, s.chance, s.groupId, s.minCount, s.maxCount, s.questRequired);
}

template <typename Io, Is<LootOwner> S>
void Fields(Io& io, S& s)
{
    io(s.kind, s.lootId, s.entry);
}

template <typename Io, Is<SourceSpawn> S>
void Fields(Io& io, S& s)
{
    io(s.entry, s.isObject, s.mapId, s.x, s.y, s.z, s.skill, s.friendlyTo, s.rank);
}

template <typename Io, Is<SourceGather> S>
void Fields(Io& io, S& s)
{
    io(s.tables, s.references, s.owners, s.spawns);
}

template <typename Io, Is<QuestGather> S>
void Fields(Io& io, S& s)
{
    io(s.quests, s.relations, s.places, s.targets, s.pois, s.triggers, s.uses, s.sources, s.unresolved, s.brings,
       s.handBrings, s.acts, s.closed, s.calls, s.sells, s.makes, s.traded);
}

template <typename Io, Is<FieldSpawn> S>
void Fields(Io& io, S& s)
{
    io(s.kind, s.entry, s.mapId, s.x, s.y, s.z, s.respawnSecs, s.share, s.guid);
}

template <typename Io, Is<NodeTargetBuildRow> S>
void Fields(Io& io, S& s)
{
    io(s.build, s.navmesh, s.graphTag, s.graphNodes, s.worldFingerprint, s.reachYards, s.rowCount, s.creatureRows,
       s.objectRows, s.areatriggerRows, s.floorRows);
}

template <typename Io, Is<NodeTargetRow> S>
void Fields(Io& io, S& s)
{
    io(s.node, s.kind, s.key, s.walkedYards);
}

namespace Detail
{
template <typename T>
struct IsVector : std::false_type
{
};
template <typename T, typename A>
struct IsVector<std::vector<T, A>> : std::true_type
{
};
template <typename T>
struct IsSet : std::false_type
{
};
template <typename T>
struct IsSet<std::unordered_set<T>> : std::true_type
{
};
template <typename T>
struct IsArray : std::false_type
{
};
template <typename T, std::size_t N>
struct IsArray<std::array<T, N>> : std::true_type
{
};
template <typename T>
struct IsPair : std::false_type
{
};
template <typename A, typename B>
struct IsPair<std::pair<A, B>> : std::true_type
{
};
template <typename T>
constexpr bool SCALAR = std::is_arithmetic_v<T> || std::is_enum_v<T>;
}  // namespace Detail

class Writer
{
public:
    std::string bytes;

    template <typename... T>
    void operator()(T const&... values)
    {
        (One(values), ...);
    }

private:
    void Raw(void const* from, std::size_t size) { bytes.append(static_cast<char const*>(from), size); }

    void Count(std::size_t size)
    {
        std::uint64_t const count = size;
        Raw(&count, sizeof count);
    }

    template <typename T>
    void One(T const& value)
    {
        if constexpr (Detail::SCALAR<T>)
            Raw(&value, sizeof value);
        else if constexpr (std::is_same_v<T, std::string>)
        {
            Count(value.size());
            Raw(value.data(), value.size());
        }
        else if constexpr (Detail::IsVector<T>::value)
        {
            Count(value.size());
            if constexpr (Detail::SCALAR<typename T::value_type> && !std::is_same_v<typename T::value_type, bool>)
                Raw(value.data(), value.size() * sizeof(typename T::value_type));
            else
                for (auto const& element : value)
                    One(element);
        }
        else if constexpr (Detail::IsSet<T>::value)
        {
            // Sorted, so equal sets write equal bytes
            std::vector<typename T::value_type> sorted(value.begin(), value.end());
            std::sort(sorted.begin(), sorted.end());
            One(sorted);
        }
        else if constexpr (Detail::IsArray<T>::value)
        {
            for (auto const& element : value)
                One(element);
        }
        else if constexpr (Detail::IsPair<T>::value)
        {
            One(value.first);
            One(value.second);
        }
        else
            Fields(*this, value);
    }
};

class Reader
{
public:
    explicit Reader(std::string_view bytes) : _in(bytes) {}

    template <typename... T>
    void operator()(T&... values)
    {
        (One(values), ...);
    }

    bool Ok() const { return _ok; }
    bool Done() const { return _ok && _at == _in.size(); }

private:
    std::string_view _in;
    std::size_t _at{0};
    bool _ok{true};

    void Raw(void* to, std::size_t size)
    {
        if (!_ok || size > _in.size() - _at)
        {
            _ok = false;
            return;
        }
        std::memcpy(to, _in.data() + _at, size);
        _at += size;
    }

    // A list's count, refused when its elements (each at least `least` bytes) cannot fit in what is left
    std::size_t Count(std::size_t least)
    {
        std::uint64_t count = 0;
        Raw(&count, sizeof count);
        if (_ok && count > (_in.size() - _at) / least)
            _ok = false;
        return _ok ? static_cast<std::size_t>(count) : 0;
    }

    template <typename T>
    void One(T& value)
    {
        if (!_ok)
            return;
        if constexpr (Detail::SCALAR<T>)
            Raw(&value, sizeof value);
        else if constexpr (std::is_same_v<T, std::string>)
        {
            value.resize(Count(1));
            Raw(value.data(), value.size());
        }
        else if constexpr (Detail::IsVector<T>::value)
        {
            using Element = typename T::value_type;
            if constexpr (Detail::SCALAR<Element> && !std::is_same_v<Element, bool>)
            {
                value.resize(Count(sizeof(Element)));
                Raw(value.data(), value.size() * sizeof(Element));
            }
            else
            {
                value.resize(Count(1));
                for (auto& element : value)
                    One(element);
            }
        }
        else if constexpr (Detail::IsSet<T>::value)
        {
            std::vector<typename T::value_type> read;
            One(read);
            value = T(read.begin(), read.end());
        }
        else if constexpr (Detail::IsArray<T>::value)
        {
            for (auto& element : value)
                One(element);
        }
        else if constexpr (Detail::IsPair<T>::value)
        {
            One(value.first);
            One(value.second);
        }
        else
            Fields(*this, value);
    }
};

struct Fixture
{
    QuestGather gather;
    std::vector<FieldSpawn> fieldSpawns;
    NodeTargetBuildRow nodeBuild;
    std::vector<NodeTargetRow> nodeRows;
};

// The lists' counts as the startup line names them (PlannerQuests.cpp StartQuestIndex), then the field spawns and the
// node targets' rows
struct Count
{
    char const* name;
    std::uint64_t value;
};

inline std::vector<Count> CountsOf(Fixture const& fixture)
{
    QuestGather const& gather = fixture.gather;
    return {{"quests", gather.quests.size()},
            {"relations", gather.relations.size()},
            {"giver and ender spawns", gather.places.size()},
            {"target spawns", gather.targets.size()},
            {"POIs", gather.pois.size()},
            {"area triggers", gather.triggers.size()},
            {"spawns unresolved", gather.unresolved},
            {"source items with an on-use spell", gather.uses.items.size()},
            {"use spells", gather.uses.spells.size()},
            {"spell hits", gather.uses.hits.size()},
            {"creator objects", gather.uses.creators.size()},
            {"corpse loot rows", gather.sources.tables[0].size()},
            {"skin loot rows", gather.sources.tables[1].size()},
            {"object loot rows", gather.sources.tables[2].size()},
            {"reference loot rows", gather.sources.references.size()},
            {"loot owners", gather.sources.owners.size()},
            {"source spawns", gather.sources.spawns.size()},
            {"field spawns", fixture.fieldSpawns.size()},
            {"node rows", fixture.nodeRows.size()}};
}

inline std::vector<std::uint64_t> CountValues(Fixture const& fixture)
{
    std::vector<std::uint64_t> values;
    for (Count const& count : CountsOf(fixture))
        values.push_back(count.value);
    return values;
}

inline std::string Write(Fixture const& fixture)
{
    Writer writer;
    writer(MAGIC, FORMAT, CountValues(fixture), fixture.gather, fixture.fieldSpawns, fixture.nodeBuild,
           fixture.nodeRows);
    return std::move(writer.bytes);
}

// False with the reason for a file of another format, a cut or overlong one, or counts that differ from its lists
inline bool Read(std::string_view bytes, Fixture& fixture, std::string& error)
{
    Reader reader(bytes);
    std::uint32_t magic = 0;
    std::uint32_t format = 0;
    reader(magic, format);
    if (!reader.Ok() || magic != MAGIC)
    {
        error = "not a bench fixture";
        return false;
    }
    if (format != FORMAT)
    {
        error = "format " + std::to_string(format) + ", this reader takes " + std::to_string(FORMAT);
        return false;
    }
    std::vector<std::uint64_t> counts;
    reader(counts, fixture.gather, fixture.fieldSpawns, fixture.nodeBuild, fixture.nodeRows);
    if (!reader.Done())
    {
        error = reader.Ok() ? "bytes past the fixture's end" : "the file ends inside the fixture";
        return false;
    }
    if (counts != CountValues(fixture))
    {
        error = "the head's counts differ from the lists read";
        return false;
    }
    return true;
}
}  // namespace BenchFixture
}  // namespace Planner

#endif
