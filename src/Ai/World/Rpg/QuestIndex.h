/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTINDEX_H
#define _PLAYERBOT_QUESTINDEX_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "ClassQuestRules.h"
#include "PlannerIndexes.h"
#include "QuestActRules.h"
#include "QuestBringRules.h"
#include "QuestHandBrings.h"
#include "QuestSources.h"
#include "QuestTalkWay.h"
#include "QuestUseRules.h"

// The planner's quest index (travel plan WT13a, PLAN 3.9): every quest with its givers and enders, limits, objectives
// with their areas and chain links, built once on a worker from a copy the world thread gathered. No game header:
// tests/quest-index-selftest.cpp builds it from synthetic input.
// Hubs (WT12b review note b): quests use camps, their givers and enders clustered at CAMP_CELL_YARDS. The services
// hubs stay as WT12b built them; CampHub() joins a camp to a hub only inside the hub's core, so a wide city hub does
// not take the camps around it
namespace Planner
{
// quest_template.QuestInfoID values used here; PlannerQuests.cpp checks them against the core's QuestTypes
namespace QuestType
{
constexpr std::uint32_t ELITE = 1;
constexpr std::uint32_t PVP = 41;
constexpr std::uint32_t RAID = 62;
constexpr std::uint32_t DUNGEON = 81;
constexpr std::uint32_t HEROIC = 85;
constexpr std::uint32_t RAID_10 = 88;
constexpr std::uint32_t RAID_25 = 89;
}  // namespace QuestType

namespace QuestFlag
{
constexpr std::uint16_t ELITE = 0x0001;
constexpr std::uint16_t GROUP = 0x0002;  // more than one suggested player
constexpr std::uint16_t DUNGEON = 0x0004;
constexpr std::uint16_t RAID = 0x0008;
constexpr std::uint16_t PVP = 0x0010;
constexpr std::uint16_t DAILY = 0x0020;
constexpr std::uint16_t WEEKLY = 0x0040;
constexpr std::uint16_t REPEATABLE = 0x0080;
constexpr std::uint16_t SEASONAL = 0x0100;       // of a holiday that does not run this session
constexpr std::uint16_t DUNGEON_ENDER = 0x0200;  // every ender spawn lies on a dungeon's map (MarkDungeonEnders)
// Groups-guilds WS2a (plan 3.9 point 5): a holder can share it with its group (the core's QUEST_FLAGS_SHARABLE)
constexpr std::uint16_t SHAREABLE = 0x0400;
// Dungeons WD27 (WD.33): every worked objective lies on one dungeon's map (MarkDungeonObjectives)
constexpr std::uint16_t DUNGEON_OBJECTIVES = 0x0800;
// Profession coverage WPC7a: its reward teaches a profession's specialisation (ProfessionQuests.h)
constexpr std::uint16_t SPECIALISATION = 0x1000;
}  // namespace QuestFlag

enum class ObjectiveKind : std::uint8_t
{
    Kill,
    Item,
    Object,
    Explore,  // an area trigger
    Turnin,   // the turn-in POI
    Count
};
constexpr std::size_t OBJECTIVE_KINDS = static_cast<std::size_t>(ObjectiveKind::Count);
constexpr std::array<char const*, OBJECTIVE_KINDS> OBJECTIVE_NAMES = {"kill", "item", "object", "explore", "turnin"};

inline char const* ObjectiveName(ObjectiveKind kind) { return OBJECTIVE_NAMES[static_cast<std::size_t>(kind)]; }

constexpr std::uint32_t NO_CAMP = 0xFFFFFFFFu;
constexpr float CAMP_CELL_YARDS = 25.0f;        // givers and enders 25 to 70 yd apart share a camp
constexpr float HUB_CORE_YARDS = 150.0f;        // a camp joins a hub within its radius and at most this from its centre
constexpr std::size_t CAMP_HUB_CANDIDATES = 3;  // hubs tried by CampHub, nearest first
constexpr float AREA_CELL_YARDS = 200.0f;       // a target's spawns 200 to 560 yd apart share an area
constexpr std::size_t MAX_OBJECTIVE_AREAS = 4;  // an objective keeps its largest areas
constexpr float GIVER_CELL_YARDS = 200.0f;      // the GiversNear grid
constexpr std::int32_t POI_TURNIN = -1;         // quest_poi.ObjectiveIndex of the turn-in place
constexpr std::int32_t POI_FIRST_ITEM = 4;      // item objectives follow the 4 creature or object slots
constexpr std::int32_t POI_ITEM_SLOTS = 6;      // the core's required-item slots, from POI_FIRST_ITEM on
// after the item slots: a use's item of ItemDrop (QuestFetchRules.h)
constexpr std::int32_t POI_FIRST_FETCH = POI_FIRST_ITEM + POI_ITEM_SLOTS;
constexpr std::int32_t FETCH_SLOTS = 4;                              // ItemDrop1-4
constexpr std::int32_t POI_NONE = -2;                                // an objective without a POI slot (area triggers)
constexpr float NO_FLOOR = std::numeric_limits<float>::quiet_NaN();  // a POI point without a baked floor (WT33b)

// A spawn of a quest giver or ender
struct QuestPlace
{
    std::uint32_t mapId{0};
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
    std::uint32_t entry{0};  // creature or gameobject template
    bool isObject{false};
    std::uint32_t zoneId{0};  // 0 = unresolved at gather time (a map not loaded then, e.g. an instance)
    std::uint32_t areaId{0};
    std::uint32_t camp{NO_CAMP};
    std::uint8_t hostileTo{0};  // WT35h: 1 << team for each side the creature is hostile to (no hand-in for it)
    bool otherPhase{false};     // WT35h: spawned outside the default phase (no ender for a bot in it)
    std::uint32_t spawn{0};     // questing-2 QS25a: the spawn's guid, its key among the node targets
    // A place that a quest's state opens (QuestPlaceGate.h), so it counts as usable here and the bot's own quests
    // decide: the phases it stands in, and the faction hostile to `gateSides` until an aura of the area
    std::uint32_t gatePhase{0};
    std::uint32_t gateFaction{0};
    std::uint8_t gateSides{0};

    // Whether the bot's quests decide for a side (0 Alliance, 1 Horde) if the place serves it
    bool Gated(std::uint8_t team) const { return gatePhase || (gateSides & (1u << team)); }
};

// Where an objective is done: a group of spawns or a POI polygon's floored points, as the member nearest the group's
// centre (a bot walks to it) and the farthest member's distance from it (2D)
struct AreaPoint
{
    std::uint32_t mapId{0};
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};  // that member's own height: a spawn's, or a POI point's baked floor (WT33b, WT34 fix)
    float radius{0.0f};
    std::uint32_t points{0};  // spawns or POI points behind it
    // WT32b: what a bot needs to use the area, set on areas built from item sources only (the index is shared by
    // every bot, so the reader filters, AreaUsable)
    std::uint16_t need{
        0};  // a skill id the bot must have (skinning, herbalism, mining, engineering, lockpicking); 0 = none
    std::uint8_t notTeams{0};  // a bit per team (1 << Snapshot::team) the area is none for: its creatures are friendly
    // WT35h: a turn-in area's ender (its template and whether it is an object); 0 on every other area. Its notTeams
    // are the sides the ender is hostile to
    std::uint32_t ender{0};
    bool enderObject{false};
    // questing-2 QS24b: the area's keys among the quest targets per node (NodeTargets.h), set where no spawn entry
    // names the place: an Explore objective's area trigger, and every floored point of a POI area (a node may hold
    // one of them and not the area's own point)
    std::uint32_t trigger{0};
    std::vector<std::uint64_t> floors{};  // FloorKey per point
    std::uint16_t rank{0};                // the value of the skill `need` that opens its objects; 0: any
};

// An objective floor's key (NodeTargetKind::Floor): the quest, its POI's id and the point's index in it
inline std::uint64_t FloorKey(std::uint32_t quest, std::uint32_t poi, std::uint32_t point)
{
    return static_cast<std::uint64_t>(quest) * 100000 + static_cast<std::uint64_t>(poi) * 100 + point;
}

// Where an objective's places come from (PLAN 3.1's six); the census counts objectives by it
enum class PlaceFrom : std::uint8_t
{
    Target,   // the spawns of its kill or object target
    Sources,  // the spawns of its item's sources
    Trigger,  // its area trigger
    UseRule,  // the spawns of its use rule's targets (WT35b)
    Poi,      // a POI polygon's points with a baked floor (rule 5, WT33a/b)
    None,     // no place
    Count
};
constexpr std::size_t PLACE_FROMS = static_cast<std::size_t>(PlaceFrom::Count);
constexpr std::array<char const*, PLACE_FROMS> PLACE_FROM_NAMES = {"target", "sources", "trigger",
                                                                   "use",    "poi",     "none"};

inline char const* PlaceFromName(PlaceFrom from) { return PLACE_FROM_NAMES[static_cast<std::size_t>(from)]; }

// An item's source below this chance per loot is no place for the objective (a world drop: thousands of owners at a
// fraction of a percent). A tuning value, read from the census (WT32b)
constexpr float SOURCE_CHANCE_FLOOR = 0.02f;

// Whether a bot of this team that has these skills can use the area. `hasSkill(id, rank)` says whether the bot has the
// skill at the rank (1 or more)
template <typename HasSkill>
bool AreaUsable(AreaPoint const& area, std::uint8_t team, HasSkill hasSkill)
{
    return (!area.need || hasSkill(area.need, std::max<std::uint16_t>(area.rank, 1))) &&
           !(area.notTeams & (1u << (team & 1u)));
}

// The skills that a chest's lock is read for, the core's SkillType ids (PlannerQuests.cpp asserts them)
constexpr std::uint16_t LOCK_HERBALISM = 182;
constexpr std::uint16_t LOCK_MINING = 186;
constexpr std::uint16_t LOCK_LOCKPICKING = 633;

// A case of a chest's lock that is not LOCK_KEY_NONE
struct ChestLockCase
{
    bool skillCase{false};   // LOCK_KEY_SKILL; otherwise a key item or a spell
    std::uint16_t skill{0};  // the lock type's skill, 0: none (open, treasure)
    std::uint16_t rank{0};   // the value the case asks
};

// The skill that alone opens a chest (a herb, a vein, a locked box) and the value its lock asks; {0, 0} where the chest
// has another way in. A chest flagged locked (GO_FLAG_LOCKED) does not open by a case without a skill (as
// LootObject::IsLootPossible reads it), so only then does lockpicking keep a bot out
template <typename Cases>
std::pair<std::uint16_t, std::uint16_t> ChestSkill(Cases const& cases, bool flaggedLocked)
{
    std::pair<std::uint16_t, std::uint16_t> asked{0, 0};
    for (ChestLockCase const& way : cases)
    {
        if (flaggedLocked && way.skillCase && !way.skill)
            continue;
        bool const counts =
            way.skill == LOCK_HERBALISM || way.skill == LOCK_MINING || (flaggedLocked && way.skill == LOCK_LOCKPICKING);
        if (!way.skillCase || !counts)
            return {0, 0};
        asked = {way.skill, way.rank};
    }
    return asked;
}

// Whether the giver's scene gives a quest its event. An area trigger completes a trigger quest: the scene is then only
// talk, unless the giver starts an escort
inline bool SceneGivesEvent(bool triggerQuest, bool escort) { return !triggerQuest || escort; }

// WT35a: the source kinds of an item objective (a bit per SourceKind) and the creatures its seek looks for. Both
// take the sources a place is built from: above the chance floor, with spawns. The seek takes the corpses, the
// likeliest first, or the skinned creatures when the item has no corpse source; at most SEEK_ENTRIES
constexpr std::size_t SEEK_ENTRIES = 8;
constexpr std::uint8_t SourceBit(SourceKind kind)
{
    return static_cast<std::uint8_t>(1u << static_cast<unsigned>(kind));
}

inline bool PlaceSource(ItemSource const& source) { return source.chance >= SOURCE_CHANCE_FLOOR && source.spawns; }

inline std::uint8_t SourceKindsOf(std::vector<ItemSource> const& sources)
{
    std::uint8_t kinds = 0;
    for (ItemSource const& source : sources)
        if (PlaceSource(source))
            kinds |= SourceBit(source.kind);
    return kinds;
}

inline std::vector<std::uint32_t> SeekEntries(std::vector<ItemSource> sources)
{
    SourceKind const kind =
        (SourceKindsOf(sources) & SourceBit(SourceKind::Corpse)) ? SourceKind::Corpse : SourceKind::Skin;
    std::stable_sort(sources.begin(), sources.end(),
                     [](ItemSource const& a, ItemSource const& b) { return a.chance > b.chance; });
    std::vector<std::uint32_t> entries;
    for (ItemSource const& source : sources)
    {
        if (!PlaceSource(source) || source.kind != kind ||
            std::find(entries.begin(), entries.end(), source.entry) != entries.end())
            continue;
        entries.push_back(source.entry);
        if (entries.size() == SEEK_ENTRIES)
            break;
    }
    return entries;
}

// WT35e: the containers a chest objective's seek looks for: the object sources a place is built from, the likeliest
// first, at most SEEK_ENTRIES (gameobject entries: a separate id space from SeekEntries' creatures)
inline std::vector<std::uint32_t> SeekObjects(std::vector<ItemSource> sources)
{
    std::stable_sort(sources.begin(), sources.end(),
                     [](ItemSource const& a, ItemSource const& b) { return a.chance > b.chance; });
    std::vector<std::uint32_t> entries;
    for (ItemSource const& source : sources)
    {
        if (!PlaceSource(source) || source.kind != SourceKind::Object ||
            std::find(entries.begin(), entries.end(), source.entry) != entries.end())
            continue;
        entries.push_back(source.entry);
        if (entries.size() == SEEK_ENTRIES)
            break;
    }
    return entries;
}

// WT35f: how a kill objective's creature gives its credit by talk: a SmartAI row of its gossip hello, or of the
// select of an option, credits the creature's own kill; Unknown: a gossip creature without such a row (a C++
// script's or an emote's credit), or one whose option no page of its talk leads to
enum class TalkHow : std::uint8_t
{
    None,
    Hello,
    Select,
    Unknown,
    // Questing-4 QU25 (QU.10): an event's giver that turns on the player taking the quest and credits the event when
    // beaten down (QuestRecord::eventUse; creature is the giver): taken, fought, handed in
    Beat,
    // WQC1 `escort`: an event's giver that starts a scene at the accept (creature is the giver): taken, guarded
    // (QuestGuardRules.h), handed in
    Guard
};

constexpr std::uint8_t ANY_SIDE = 3;  // TalkCredit::friendlyTo: both

// An event worked at its giver, by taking the quest there
constexpr bool AtGiver(TalkHow how) { return how == TalkHow::Beat || how == TalkHow::Guard; }

struct TalkCredit
{
    TalkHow how{TalkHow::None};
    std::uint32_t menu{0};  // Select: the gossip menu and its option (the list id a client's select sends)
    std::uint32_t option{0};
    std::uint8_t friendlyTo{0};  // 1 << team for each side the creature is friendly to (no talk with a foe)
    std::uint32_t creature{0};   // WT35g: the creature talked to when it is not the objective's (an event's talker)
    std::vector<TalkWay::Choice> way{};  // WQC1: the choices that lead through the talk's pages to `menu`
};

// An act a script credits (QuestActRules.h), with the talk that is part of it
struct QuestActFact
{
    ActRow row{};
    TalkCredit talk{};
};

struct QuestObjective
{
    ObjectiveKind kind{ObjectiveKind::Kill};
    std::uint32_t target{0};  // creature, gameobject or item entry; the area trigger for Explore; 0 for Turnin
    std::uint32_t count{0};
    std::int32_t poiIndex{POI_NONE};
    std::vector<AreaPoint> areas;  // largest first, at most MAX_OBJECTIVE_AREAS per class (skill, rank, side)
    PlaceFrom placeFrom{PlaceFrom::None};
    bool polygon{false};          // WT33b: its slot has a POI polygon, floored or not (the census, the poionly list)
    std::uint8_t sourceKinds{0};  // WT35a: an item objective's, SourceKindsOf
    std::vector<std::uint32_t> seek{};         // WT35a: an item objective's, SeekEntries; WT35g: an unspawned kill
                                               // objective's crediting creatures, an event use's summoned ones
    std::vector<std::uint32_t> seekObjects{};  // WT35e: an item objective's, SeekObjects
    TalkCredit talk{};                         // WT35f: a kill objective's, set by the gather (TalkOf); an item's
                                               // that a creature hands out in its talk
    UseHow use{UseHow::None};                  // WT35b: how its first use rule is done, and that rule's kind
    UseKind useKind{UseKind::UnitAlive};
    UseBrings brings{UseBrings::Credit};  // WT35g: a kill objective's creature its use rule brings forth (BringsFor)
    // WT36a: an item objective met when the quest is taken: the quest's start item, or a reward of a quest that must be
    // rewarded first (a delivery, a chain's carried item); the feed's capability refusal does not count it open
    bool given{false};
    bool trade{false};  // an item objective whose item only other players have (QuestTradeRules.h): no place of its own
    std::uint32_t partner{0};  // an item objective whose item this quest pays (QuestRecord::partnerOf): no place either
    // An item objective's whose sources no spawn holds: the act that brings them out; its `seek` and `seekObjects` are
    // those sources, its areas the act's places
    QuestBring bring{};
    QuestAct act{};                // a script credits this act; its places are the areas, its creature the talk's
    std::int32_t needs{POI_NONE};  // a use: the slot of its item where the world gives it (QuestFetchRules.h)

    // Whether its item comes without any work on the objective itself
    bool ComesElsewhere() const { return trade || partner; }
};

// Whether the reward of an earlier quest covers an item objective: it pays all its items, and one of its choices
inline bool RewardCovers(std::span<std::uint32_t const> items, std::span<std::uint32_t const> itemCounts,
                         std::span<std::uint32_t const> choices, std::span<std::uint32_t const> choiceCounts,
                         std::uint32_t item, std::uint32_t asked)
{
    std::uint32_t paid = 0;
    for (std::size_t i = 0; i < items.size(); ++i)
        paid += items[i] == item ? itemCounts[i] : 0;
    std::uint32_t chosen = 0;
    for (std::size_t i = 0; i < choices.size(); ++i)
        if (choices[i] == item)
            chosen = std::max(chosen, choiceCounts[i]);
    return paid + chosen >= asked;
}

// Whether the objective waits for the slot's item: a use's item, or a part of what it makes
inline bool NeedsSlot(QuestObjective const& objective, std::int32_t slot)
{
    return slot != POI_NONE &&
           (objective.needs == slot ||
            std::find(objective.bring.parts.begin(), objective.bring.parts.end(), slot) != objective.bring.parts.end());
}

// Whether a slot the objective waits for is open
template <typename Open>
bool WaitsForSlot(QuestObjective const& objective, Open open)
{
    return (objective.needs != POI_NONE && open(objective.needs)) ||
           std::any_of(objective.bring.parts.begin(), objective.bring.parts.end(), open);
}

// WT35a: what a quest's event is (QUEST_SPECIAL_FLAGS_EXPLORATION_OR_EVENT without an area trigger): an escort when
// a giver's SmartAI starts a path or a follow on the quest's accept, another script's otherwise
enum class QuestEvent : std::uint8_t
{
    None,
    Escort,
    Script
};

constexpr std::uint8_t SIDES = 2;  // Alliance 0, Horde 1, as TeamId

// Whether a bot of the team can use an ender or a giver: in the default phase and not hostile to the side (a team
// outside the two sides asks no hostility). The map is the caller's question
inline bool EnderUsable(QuestPlace const& place, std::uint8_t team)
{
    return !place.otherPhase && !(team < SIDES && (place.hostileTo & (1u << team)));
}

struct QuestRecord
{
    std::uint32_t id{0};
    std::int32_t level{0};  // -1 = the player's level
    std::uint32_t minLevel{0};
    std::uint32_t maxLevel{0};   // 0 = none
    std::uint32_t raceMask{0};   // 0 = any
    std::uint32_t classMask{0};  // 0 = any
    std::int32_t zoneOrSort{0};  // > 0 a zone, < 0 a quest sort
    std::uint32_t type{0};       // QuestType
    std::uint32_t suggestedPlayers{0};
    std::uint16_t flags{0};  // QuestFlag
    std::uint32_t xpBase{0};
    // A quest of a holiday that runs this session (NewRpgHelpers::HolidayRuns)
    bool holidayRuns{false};
    // Such a quest that pays an item: it counts as a quest without XP too (Counts)
    bool holidayPays{false};
    std::int32_t copperReward{0};  // negative: the quest takes money
    std::int32_t prev{0};          // > 0 must be rewarded first, < 0 must be active
    std::uint32_t next{0};         // the quest that needs this one
    std::uint32_t nextInChain{0};  // offered right after the reward
    std::int32_t exclusiveGroup{0};
    std::uint32_t breadcrumbFor{0};
    std::vector<std::uint32_t> givers;  // indices into QuestIndex::places, ascending
    std::vector<std::uint32_t> enders;
    std::vector<QuestObjective> objectives;
    // The core's prevQuests (PrevQuestId and every quest naming this one as its NextQuestId): one positive rewarded or
    // one negative active opens it (Player::SatisfyQuestPreviousQuest); empty in synthetic records, which give prev
    std::vector<std::int32_t> prevAny;
    QuestEvent event{QuestEvent::None};
    // The start item to use first (GatherWears), and its spell; 0: none. A disguise or a sight: the spell puts on the
    // aura that a talk option, an object or an area trigger asks for. A paper: the spell signs it into the talk's item
    std::uint32_t wearItem{0};
    std::uint32_t wearAura{0};
    // WT35b: a use rule that completes the quest (its event flag, POI_NONE), worked as an objective; use None: none
    QuestObjective eventUse{ObjectiveKind::Turnin, 0, 1, POI_NONE, {}};
    // WT36a: per side (0 Alliance, 1 Horde) the first work the executor refuses in the quest, as QuestExec::Work + 1;
    // 0: it does every objective. Set after the build by QuestExec::MarkRefusals (QuestExecRules.h), 0 in synthetic
    // records; Eligible reads it, so the planner's feed offers no quest the executor cannot do
    std::array<std::uint8_t, SIDES> refused{};
    // WQ38: the cause word of its row in playerbots_quest_impossible (read at startup); empty: not listed. A listed
    // quest gives no need and no take, and the readings leave it out
    std::string impossible;
    // WQ41a: whether its availability conditions read the world's events or states (CONDITION_ACTIVE_EVENT,
    // CONDITION_WORLD_STATE), which other threads write; set on the world thread at the gather. The map thread's take
    // set does not ask the game for it, so it is never in the answer (its givers are event spawns the index leaves out)
    bool worldState{false};
    // questing-4 QU6: the races (as raceMask) that may take it in another race's start zone, a class quest they have no
    // version of elsewhere; set once on the index's worker (ClassQuestJoin.h MarkAbroad)
    std::uint32_t abroadRaces{0};
    // Groups and guilds WS3a: the strongest creature its kill objectives name (EliteQuest::Stronger), its highest level
    // and its rank (AwarenessRules::Rank's number, Awareness::RankOf); level 0: none, EliteQuest::FoeOf reads the quest
    std::uint8_t foeLevel{0};
    std::uint8_t foeRank{0};
    // A repeatable quest open only while `partnerOf` is in the log, whose reward `partnerItem` that quest asks for, or
    // its dead ender (QuestCall::revives): it is taken for that item alone and as often as it takes
    // (PlannerQuestTrade.cpp ItemsInReach). 0: none
    std::uint32_t partnerOf{0};
    std::uint32_t partnerItem{0};
    // A repeatable quest whose reward `startItem` starts the class quest `starts` (planner-7 PX8a): it is taken for
    // that item, once (Take::StarterWanted, asked by PlannerQuestTrade.cpp ItemsInReach). 0: none
    std::uint32_t starts{0};
    std::uint32_t startItem{0};

    bool Has(std::uint16_t flag) const { return (flags & flag) != 0; }
    // Whether it counts as a quest in the worth (Take::PartsOf)
    bool Counts() const { return xpBase || holidayPays || partnerOf || starts; }
    // questing-4 QU5: whether a bot of these races (Player::getRaceMask) may take it by the record's race mask, which
    // the index narrows for a class quest version to its home's races (ClassQuestJoin.h NarrowToHomes) where the
    // database allows more; the one test of the take set (FillTakeable) and the accept (OfferOf)
    bool AllowsRaces(std::uint32_t botRaceMask) const { return !raceMask || (raceMask & botRaceMask); }
};

// Whether a skill the bot lacks keeps it from an item goal: every place its side may use asks one. `hasSkill(id, rank)`
// as AreaUsable; `holds(item, count)` says whether the bot has the items already
template <typename HasSkill, typename Holds>
bool SkillBars(QuestRecord const& quest, std::uint8_t team, HasSkill hasSkill, Holds holds)
{
    auto const usable = [team](QuestObjective const& objective, auto const& skills)
    {
        return std::any_of(objective.areas.begin(), objective.areas.end(),
                           [team, &skills](AreaPoint const& area) { return AreaUsable(area, team, skills); });
    };
    auto const anySkill = [](std::uint16_t, std::uint16_t) { return true; };
    return std::any_of(quest.objectives.begin(), quest.objectives.end(),
                       [&](QuestObjective const& objective)
                       {
                           return objective.kind == ObjectiveKind::Item && !objective.given &&
                                  usable(objective, anySkill) && !usable(objective, hasSkill) &&
                                  !holds(objective.target, objective.count);
                       });
}

// Quest givers and enders standing together
struct QuestCamp
{
    std::uint32_t mapId{0};
    float x{0.0f};  // centroid
    float y{0.0f};
    float z{0.0f};
    float radius{0.0f};
    std::uint32_t zoneId{0};  // the places' most common resolved zone and area, 0 = none
    std::uint32_t areaId{0};
    std::vector<std::uint32_t> places;  // ascending
    std::vector<std::uint32_t> quests;  // given here, ascending
};

// The world thread's copy (GatherQuests)
struct QuestRelation
{
    std::uint32_t questId{0};
    std::uint32_t entry{0};
    bool isObject{false};
    bool ender{false};
};

struct TargetSpawn
{
    std::uint32_t entry{0};
    bool isObject{false};
    std::uint32_t mapId{0};
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
};

struct PoiInput
{
    std::uint32_t questId{0};
    std::int32_t objectiveIndex{0};
    std::uint32_t mapId{0};
    std::vector<std::pair<float, float>> points;
    std::vector<float> floors;  // WT33b: per point, the baked floor (NO_FLOOR or missing = none)
    std::uint32_t poiId{0};     // quest_poi.id
};

struct TriggerInput
{
    std::uint32_t questId{0};
    std::uint32_t triggerId{0};
    std::uint32_t mapId{0};
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
    float radius{0.0f};
};

// A person that no spawn holds and an item in the bags calls: the giver or ender of a quest that comes out at the
// item's use (questing-coverage, `ender_by_script`). One that a click on an object calls is no fact here: the object's
// own spawns are the quest's places then (Planner::GatherCalls)
struct QuestCall
{
    std::uint32_t quest{0};
    std::uint32_t item{0};
    std::uint32_t person{0};
    bool isObject{false};
    bool ender{false};
    // The ender has a spawn, but lies there without its quest flag until the item is used on it (RevivingSpells)
    bool revives{false};
};

constexpr std::uint32_t QUESTGIVER_FLAG = 0x2;  // UNIT_NPC_FLAG_QUESTGIVER

// What a creature's script does to its own npc flags, at its reset or when a spell hits it
struct NpcFlagStep
{
    enum class Do : std::uint8_t
    {
        Set,  // to these alone
        Add,
        Remove
    };

    std::uint32_t spell{0};  // that hits it; 0: its reset
    Do what{Do::Set};
    std::uint32_t flags{0};

    std::uint32_t On(std::uint32_t npcFlags) const
    {
        return what == Do::Set ? flags : what == Do::Add ? npcFlags | flags : npcFlags & ~flags;
    }
};

// The spells whose hit gives a creature its quest flag, where it lacks the flag once its reset is over
inline std::vector<std::uint32_t> RevivingSpells(std::uint32_t npcFlags, std::vector<NpcFlagStep> const& steps)
{
    for (NpcFlagStep const& step : steps)
        if (!step.spell)
            npcFlags = step.On(npcFlags);
    std::vector<std::uint32_t> spells;
    for (NpcFlagStep const& step : steps)
        if (!(npcFlags & QUESTGIVER_FLAG) && step.spell && (step.On(npcFlags) & QUESTGIVER_FLAG))
            spells.push_back(step.spell);
    return spells;
}

struct QuestGather
{
    std::vector<QuestRecord> quests;  // fields and objectives without areas, no givers or enders
    std::vector<QuestRelation> relations;
    std::vector<QuestPlace> places;  // the spawns of every related entry
    std::vector<TargetSpawn> targets;
    std::vector<PoiInput> pois;
    std::vector<TriggerInput> triggers;
    QuestUseGather uses;          // source items with an on-use spell and their targets (WU20b)
    SourceGather sources;         // loot rows, their owners and the owners' spawns (WT32a)
    std::uint32_t unresolved{0};  // places without a zone
    // the acts that bring a hidden source of a quest item out
    std::vector<BringFact> brings;
    std::vector<HandBring> handBrings;         // what a kill objective's item set down brings
    std::vector<QuestActFact> acts;            // the acts that a script credits
    std::unordered_set<std::uint32_t> closed;  // creatures that no player can attack as they stand
    std::vector<QuestCall> calls;              // the items that call a giver or an ender
    std::vector<SellFact> sells;               // the vendors of the quests' items
    std::vector<MakeFact> makes;               // the quests' items made in the bags
    std::unordered_set<std::uint32_t> traded;  // the quests' items that players can sell each other
};

// GP8: a point's zone (the engine's area lookup, world thread only; 0 = unknown, open)
using ZoneAt = std::function<std::uint32_t(std::uint32_t mapId, float x, float y, float z)>;

struct QuestLeftOut
{
    std::size_t places{0};
    std::size_t targets{0};
    std::size_t sources{0};
    std::size_t pois{0};
    std::size_t triggers{0};
};

// GP8: the quest places, targets, loot owners' spawns, POIs and area triggers in a place the tier keeps closed go
// before the build, so no quest leads there. A place carries its zone; the others ask zoneAt, only on a map with a
// closed zone, a POI by its first point (also for a closed area, GP41). A closed trigger goes wherever it is
inline QuestLeftOut LeaveOutClosed(QuestGather& input, ContentLocks::LockSet const& locks, ZoneAt const& zoneAt)
{
    QuestLeftOut left;
    auto const at = [&zoneAt](auto const& record) { return zoneAt(record.mapId, record.x, record.y, record.z); };
    left.places =
        ContentLocks::LeaveOutClosed(input.places, locks, [](QuestPlace const& place) { return place.zoneId; });
    left.targets = ContentLocks::LeaveOutClosed(input.targets, locks, at);
    left.sources = ContentLocks::LeaveOutClosed(input.sources.spawns, locks, at);
    left.pois = ContentLocks::LeaveOutClosed(
        input.pois, locks,
        [&zoneAt](PoiInput const& poi) -> std::uint32_t
        {
            if (poi.points.empty())
                return 0;
            float const z = poi.floors.empty() || std::isnan(poi.floors.front()) ? 0.0f : poi.floors.front();
            return zoneAt(poi.mapId, poi.points.front().first, poi.points.front().second, z);
        });
    if (!locks.areas.empty())
    {
        auto const inArea =
            std::remove_if(input.pois.begin(), input.pois.end(),
                           [&locks](PoiInput const& poi)
                           {
                               return !poi.points.empty() && locks.InClosedArea(poi.mapId, poi.points.front().first,
                                                                                poi.points.front().second);
                           });
        left.pois += static_cast<std::size_t>(input.pois.end() - inArea);
        input.pois.erase(inArea, input.pois.end());
    }
    auto const kept = std::remove_if(input.triggers.begin(), input.triggers.end(), [&locks](TriggerInput const& trigger)
                                     { return !locks.TriggerOpen(trigger.triggerId); });
    left.triggers = static_cast<std::size_t>(input.triggers.end() - kept);
    input.triggers.erase(kept, input.triggers.end());
    left.triggers += ContentLocks::LeaveOutClosed(input.triggers, locks, at);
    return left;
}

struct QuestIndexStats
{
    std::uint32_t quests{0};
    std::uint32_t places{0};
    std::uint32_t givers{0};  // places that give a quest
    std::uint32_t enders{0};  // places that take one
    std::uint32_t camps{0};
    std::uint32_t objectives{0};
    std::uint32_t withoutArea{0};
    std::uint32_t withoutGiver{0};  // quests no spawn gives (items, scripts, events)
    // WT32b census: objectives (turn-ins apart) by where their places come from, all and item objectives only; what
    // the item objectives were placed by before the sources (the POI polygon, or none)
    std::array<std::uint32_t, PLACE_FROMS> placeFrom{};
    std::array<std::uint32_t, PLACE_FROMS> itemPlaceFrom{};
    std::uint32_t turnins{0};
    std::uint32_t itemBeforePoi{0};
    std::uint32_t itemBeforeNone{0};
    std::uint32_t unresolved{0};
    std::uint64_t estimatedBytes{0};  // vectors' capacity x element size plus the hash nodes: an estimate
    std::uint32_t gatherMs{0};        // world thread
    std::uint32_t buildMs{0};         // worker
};

namespace Detail
{
inline std::uint64_t EntryKey(std::uint32_t entry, bool isObject)
{
    return (static_cast<std::uint64_t>(isObject) << 32) | entry;
}

inline bool PlaceLess(QuestPlace const& a, QuestPlace const& b)
{
    return std::tie(a.mapId, a.x, a.y, a.z, a.entry, a.isObject) <
           std::tie(b.mapId, b.x, b.y, b.z, b.entry, b.isObject);
}

inline void SortUnique(std::vector<std::uint32_t>& list)
{
    std::sort(list.begin(), list.end());
    list.erase(std::unique(list.begin(), list.end()), list.end());
    list.shrink_to_fit();
}

// A group's centroid and the farthest point's distance from it in the plane, for a camp's centre (a ranking and
// grouping point, nothing walks to it). pointOf(i) returns {x, y, z}
template <typename PointOf>
AreaPoint CentreOf(std::uint32_t mapId, std::vector<std::uint32_t> const& members, PointOf pointOf)
{
    AreaPoint area;
    area.mapId = mapId;
    area.points = static_cast<std::uint32_t>(members.size());
    if (members.empty())
        return area;
    double sx = 0.0;
    double sy = 0.0;
    double sz = 0.0;
    for (std::uint32_t const i : members)
    {
        auto const [x, y, z] = pointOf(i);
        sx += x;
        sy += y;
        sz += z;
    }
    double const n = static_cast<double>(members.size());
    area.x = static_cast<float>(sx / n);
    area.y = static_cast<float>(sy / n);
    area.z = static_cast<float>(sz / n);
    for (std::uint32_t const i : members)
    {
        auto const [x, y, z] = pointOf(i);
        area.radius = std::max(area.radius, std::hypot(x - area.x, y - area.y));
    }
    return area;
}

// One objective area from a group of points (WT34 fix): the member nearest the centroid in the plane (ties by
// position), at that member's own position and height, and the farthest member's distance from it. The centroid
// itself is no place: the mean of a camp outside and a cave's floors lies inside the rock, of a ring of spawns in the
// lake they stand around. pointOf(i) returns {x, y, z}
template <typename PointOf>
AreaPoint AreaOf(std::uint32_t mapId, std::vector<std::uint32_t> const& members, PointOf pointOf)
{
    AreaPoint area = CentreOf(mapId, members, pointOf);
    if (members.empty())
        return area;
    float const cx = area.x;
    float const cy = area.y;
    float bestYards = 0.0f;
    bool found = false;
    for (std::uint32_t const i : members)
    {
        auto const [x, y, z] = pointOf(i);
        float const yards = std::hypot(x - cx, y - cy);
        if (!found || std::tie(yards, x, y, z) < std::tie(bestYards, area.x, area.y, area.z))
        {
            found = true;
            bestYards = yards;
            area.x = x;
            area.y = y;
            area.z = z;
        }
    }
    area.radius = 0.0f;
    for (std::uint32_t const i : members)
    {
        auto const [x, y, z] = pointOf(i);
        area.radius = std::max(area.radius, std::hypot(x - area.x, y - area.y));
    }
    return area;
}

// Largest first, ties by position: the order does not depend on the input order
inline bool AreaFirst(AreaPoint const& a, AreaPoint const& b)
{
    return std::tie(b.points, a.mapId, a.x, a.y) < std::tie(a.points, b.mapId, b.x, b.y);
}

// Whether two areas are the same place for the same bots. Creatures that share their spawns give the same place each
inline bool SamePlace(AreaPoint const& a, AreaPoint const& b)
{
    return std::tie(a.mapId, a.x, a.y, a.z, a.need, a.rank, a.notTeams, a.ender, a.enderObject, a.trigger, a.floors) ==
           std::tie(b.mapId, b.x, b.y, b.z, b.need, b.rank, b.notTeams, b.ender, b.enderObject, b.trigger, b.floors);
}

// The largest places, each once
inline void KeepLargest(std::vector<AreaPoint>& areas)
{
    std::sort(areas.begin(), areas.end(), AreaFirst);
    std::vector<AreaPoint> kept;
    for (AreaPoint& area : areas)
    {
        auto const same =
            std::find_if(kept.begin(), kept.end(), [&area](AreaPoint const& held) { return SamePlace(held, area); });
        if (same != kept.end())
            same->radius = std::max(same->radius, area.radius);
        else if (kept.size() < MAX_OBJECTIVE_AREAS)
            kept.push_back(std::move(area));
        else
            break;
    }
    kept.shrink_to_fit();
    areas = std::move(kept);
}

// The acts of a quest among all of them, ascending by quest
struct ActOfQuest
{
    bool operator()(QuestActFact const& fact, std::uint32_t quest) const { return fact.row.questId < quest; }
    bool operator()(std::uint32_t quest, QuestActFact const& fact) const { return quest < fact.row.questId; }
};

// Whether nothing found for the objective so far works it: no use, no act, no talk that credits, no creature to kill
// that is open to players
inline bool FreeForAct(QuestObjective const& objective, bool closed)
{
    bool const nothingToKill =
        objective.placeFrom == PlaceFrom::Target ? closed : objective.placeFrom != PlaceFrom::Sources;
    return objective.use == UseHow::None && objective.bring.how == BringHow::None &&
           objective.act.how == ActHow::None &&
           (objective.talk.how == TalkHow::None || objective.talk.how == TalkHow::Unknown) &&
           (objective.kind == ObjectiveKind::Turnin || objective.talk.how == TalkHow::Unknown || nothingToKill);
}

inline std::vector<Nearby> NearestFirst(std::vector<Nearby> found, std::size_t k)
{
    std::sort(found.begin(), found.end(), [](Nearby const& a, Nearby const& b)
              { return a.distance < b.distance || (a.distance == b.distance && a.index < b.index); });
    if (found.size() > k)
        found.resize(k);
    return found;
}
}  // namespace Detail

// questing-2 QS30: marks the quests whose every ender spawn lies on a dungeon's map (QuestFlag::DUNGEON_ENDER), from
// the gather's ender relations and places. A quest without an ender spawn stays unmarked
template <typename IsDungeonMap>
void MarkDungeonEnders(QuestGather& gather, IsDungeonMap const& isDungeonMap)
{
    std::unordered_map<std::uint64_t, bool> entries;  // EntryKey: all its spawns are on dungeon maps
    for (QuestPlace const& place : gather.places)
    {
        bool& inside = entries.try_emplace(Detail::EntryKey(place.entry, place.isObject), true).first->second;
        inside = inside && isDungeonMap(place.mapId);
    }
    std::unordered_map<std::uint32_t, bool> quests;  // quest: all its enders' spawns are
    for (QuestRelation const& relation : gather.relations)
    {
        auto const entry =
            relation.ender ? entries.find(Detail::EntryKey(relation.entry, relation.isObject)) : entries.end();
        if (entry == entries.end())
            continue;
        bool& inside = quests.try_emplace(relation.questId, true).first->second;
        inside = inside && entry->second;
    }
    for (QuestRecord& quest : gather.quests)
        if (auto const it = quests.find(quest.id); it != quests.end() && it->second)
            quest.flags |= QuestFlag::DUNGEON_ENDER;
}

// Dungeons WD27 (WD.33): the one map every worked objective of the quest lies on (each objective but the turn-in and
// one met at the take has areas, all on that map); none for a quest without such an objective or with an area elsewhere
inline std::optional<std::uint32_t> ObjectivesMap(QuestRecord const& quest)
{
    std::optional<std::uint32_t> map;
    for (QuestObjective const& objective : quest.objectives)
    {
        if (objective.kind == ObjectiveKind::Turnin || objective.given || objective.ComesElsewhere())
            continue;
        if (objective.areas.empty())
            return std::nullopt;
        for (AreaPoint const& area : objective.areas)
        {
            if (map && *map != area.mapId)
                return std::nullopt;
            map = area.mapId;
        }
    }
    return map;
}

// Dungeons WD27: marks the quests whose worked objectives all lie on one dungeon's map (QuestFlag::DUNGEON_OBJECTIVES);
// after the index's build, which places the objectives, and before its publish
template <typename IsDungeonMap>
void MarkDungeonObjectives(std::vector<QuestRecord>& quests, IsDungeonMap const& isDungeonMap)
{
    for (QuestRecord& quest : quests)
        if (std::optional<std::uint32_t> const map = ObjectivesMap(quest); map && isDungeonMap(*map))
            quest.flags |= QuestFlag::DUNGEON_OBJECTIVES;
}

// Immutable once built. Readers on any thread hold a shared_ptr to it
class QuestIndex
{
public:
    std::vector<QuestRecord> quests;  // ascending id
    std::vector<QuestPlace> places;   // canonical order: map, position, entry
    std::vector<QuestCamp> camps;     // in the order of their first cell
    QuestUseTable uses;               // what to use where, per quest
    SourceTable sources;              // where an item comes from
    // WU38: the class-quest table joined with the records above (ClassQuestJoin.h JoinInto), set once on the build
    // worker after the refusals are marked, before the publish; empty for an index nothing joined
    ClassQuests::Rows classRows;
    std::vector<QuestCall> calls;  // the items that call a giver or an ender, a few dozen
    QuestIndexStats stats;

    static QuestIndex Build(QuestGather input)
    {
        QuestIndex index;
        index.stats.unresolved = input.unresolved;
        index.calls = std::move(input.calls);
        index.BuildQuests(std::move(input.quests));
        index.sources = SourceTable::Build(std::move(input.sources));  // before the objectives, which read it
        index.BuildPlaces(std::move(input.places), input.relations);
        index.BuildUses(std::move(input.uses));  // WT35b: before the objectives, which place the rules' targets
        index.BuildObjectives(std::move(input.targets), std::move(input.pois), std::move(input.triggers), input.brings,
                              input.handBrings, input.acts, input.closed, input.sells, input.makes, input.traded);
        index.BuildPartners();
        index.BuildCamps();
        index.BuildGiverGrid();
        index.BuildUnlocks();
        index.CountStats();
        index.stats.estimatedBytes = index.EstimateBytes();
        return index;
    }

    QuestRecord const* Find(std::uint32_t id) const
    {
        auto const it =
            std::lower_bound(quests.begin(), quests.end(), id,
                             [](QuestRecord const& quest, std::uint32_t value) { return quest.id < value; });
        return it != quests.end() && it->id == id ? &*it : nullptr;
    }

    // Whether the item brings an ender of the quest: it calls the ender or revives it
    bool CallsEnder(std::uint32_t quest, std::uint32_t item) const
    {
        return std::any_of(calls.begin(), calls.end(), [quest, item](QuestCall const& call)
                           { return call.ender && call.quest == quest && call.item == item; });
    }

    // Whether the quest's ender lies dead (QuestCall::revives) and the bot has no item to revive it: no hand-in yet
    template <typename Holds>
    bool LacksReviver(std::uint32_t quest, Holds const& holds) const
    {
        bool lies = false;
        for (QuestCall const& call : calls)
            if (call.revives && call.quest == quest)
            {
                if (holds(call.item))
                    return false;
                lies = true;
            }
        return lies;
    }

    // The creatures, skins and objects the item comes from, by kind and entry
    std::vector<ItemSource> SourcesOf(std::uint32_t item) const { return sources.SourcesOf(item); }

    // The quests the place gives (takes), ascending
    std::vector<std::uint32_t> const& QuestsGivenAt(std::uint32_t place) const
    {
        return place < _givenAt.size() ? _givenAt[place] : None();
    }

    std::vector<std::uint32_t> const& QuestsEndedAt(std::uint32_t place) const
    {
        return place < _endedAt.size() ? _endedAt[place] : None();
    }

    // The quests a camp's places give, ascending
    std::vector<std::uint32_t> const& QuestsOfGiverCluster(std::uint32_t camp) const
    {
        return camp < camps.size() ? camps[camp].quests : None();
    }

    // The quests this one opens: those naming it as their previous quest, its next quest and its next in chain
    std::vector<std::uint32_t> const& Unlocks(std::uint32_t id) const
    {
        auto const it = _unlocks.find(id);
        return it == _unlocks.end() ? None() : it->second;
    }

    // The places on the map that give a quest within yards of the point in the plane, nearest first (ties by index)
    std::vector<std::uint32_t> GiversNear(std::uint32_t mapId, float x, float y, float yards) const
    {
        std::vector<std::uint32_t> result;
        auto const bounds = _giverBounds.find(mapId);
        if (bounds == _giverBounds.end() || !(yards > 0.0f) || !Detail::Finite(x, y, yards))
            return result;
        CellRange const& b = bounds->second;
        std::int32_t const lowX = std::max(Detail::Cell(x - yards, GIVER_CELL_YARDS), b.minX);
        std::int32_t const highX = std::min(Detail::Cell(x + yards, GIVER_CELL_YARDS), b.maxX);
        std::int32_t const lowY = std::max(Detail::Cell(y - yards, GIVER_CELL_YARDS), b.minY);
        std::int32_t const highY = std::min(Detail::Cell(y + yards, GIVER_CELL_YARDS), b.maxY);
        std::vector<Nearby> found;
        for (std::int32_t cx = lowX; cx <= highX; ++cx)
            for (std::int32_t cy = lowY; cy <= highY; ++cy)
            {
                auto const cell = _giverCells.find(Detail::CellKey(mapId, cx, cy));
                if (cell == _giverCells.end())
                    continue;
                for (std::uint32_t const place : cell->second)
                {
                    float const d = std::hypot(places[place].x - x, places[place].y - y);
                    if (d <= yards)
                        found.push_back({place, d});
                }
            }
        std::size_t const all = found.size();
        found = Detail::NearestFirst(std::move(found), all);
        result.reserve(found.size());
        for (Nearby const& one : found)
            result.push_back(one.index);
        return result;
    }

    // Up to k camps on the map nearest to the point, nearest first; within maxYards when given
    std::vector<Nearby> NearestCamps(std::uint32_t mapId, float x, float y, float z, std::size_t k,
                                     float maxYards = 0.0f) const
    {
        auto const onMap = _campsByMap.find(mapId);
        if (!k || onMap == _campsByMap.end() || !Detail::Finite(x, y, z))
            return {};
        std::vector<Nearby> found;
        for (std::uint32_t const index : onMap->second)
        {
            QuestCamp const& camp = camps[index];
            float const d = Detail::Distance(x, y, z, camp.x, camp.y, camp.z);
            if (maxYards <= 0.0f || d <= maxYards)
                found.push_back({index, d});
        }
        return Detail::NearestFirst(std::move(found), k);
    }

    std::uint64_t EstimateBytes() const
    {
        std::uint64_t bytes =
            sizeof(*this) + Detail::VectorBytes(quests) + Detail::VectorBytes(places) + Detail::VectorBytes(camps);
        for (QuestRecord const& quest : quests)
        {
            bytes += Detail::VectorBytes(quest.givers) + Detail::VectorBytes(quest.enders) +
                     Detail::VectorBytes(quest.objectives);
            for (QuestObjective const& objective : quest.objectives)
                bytes += Detail::VectorBytes(objective.areas);
        }
        for (QuestCamp const& camp : camps)
            bytes += Detail::VectorBytes(camp.places) + Detail::VectorBytes(camp.quests);
        bytes += Detail::VectorBytes(_givenAt) + Detail::VectorBytes(_endedAt);
        for (std::size_t i = 0; i < _givenAt.size(); ++i)
            bytes += Detail::VectorBytes(_givenAt[i]) + Detail::VectorBytes(_endedAt[i]);
        for (auto const& [id, list] : _unlocks)
            bytes += NODE_BYTES + Detail::VectorBytes(list);
        for (auto const& [key, list] : _giverCells)
            bytes += NODE_BYTES + Detail::VectorBytes(list);
        for (auto const& [map, list] : _campsByMap)
            bytes += NODE_BYTES + Detail::VectorBytes(list);
        bytes += _giverBounds.size() * NODE_BYTES;
        bytes += Detail::VectorBytes(uses.rules);
        for (QuestUseRule const& rule : uses.rules)
            bytes += Detail::VectorBytes(rule.entries);
        bytes += sources.EstimateBytes();
        return bytes;
    }

private:
    struct CellRange
    {
        std::int32_t minX{0};
        std::int32_t maxX{0};
        std::int32_t minY{0};
        std::int32_t maxY{0};
    };

    std::vector<std::vector<std::uint32_t>> _givenAt;  // per place
    std::vector<std::vector<std::uint32_t>> _endedAt;
    std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> _unlocks;
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> _giverCells;  // (map, cell) -> giver places
    std::unordered_map<std::uint32_t, CellRange> _giverBounds;                  // map -> occupied cell range
    std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> _campsByMap;

    static std::vector<std::uint32_t> const& None()
    {
        static std::vector<std::uint32_t> const none;
        return none;
    }

    QuestRecord* FindMutable(std::uint32_t id) { return const_cast<QuestRecord*>(Find(id)); }

    void BuildQuests(std::vector<QuestRecord> input)
    {
        quests = std::move(input);
        std::sort(quests.begin(), quests.end(), [](QuestRecord const& a, QuestRecord const& b) { return a.id < b.id; });
        quests.erase(std::unique(quests.begin(), quests.end(),
                                 [](QuestRecord const& a, QuestRecord const& b) { return a.id == b.id; }),
                     quests.end());
        quests.shrink_to_fit();
    }

    void BuildPlaces(std::vector<QuestPlace> input, std::vector<QuestRelation> const& relations)
    {
        std::sort(input.begin(), input.end(), Detail::PlaceLess);
        input.erase(std::unique(input.begin(), input.end(), [](QuestPlace const& a, QuestPlace const& b)
                                { return !Detail::PlaceLess(a, b) && !Detail::PlaceLess(b, a); }),
                    input.end());
        places = std::move(input);
        places.shrink_to_fit();
        std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> byEntry;
        for (std::uint32_t i = 0; i < places.size(); ++i)
            byEntry[Detail::EntryKey(places[i].entry, places[i].isObject)].push_back(i);
        _givenAt.assign(places.size(), {});
        _endedAt.assign(places.size(), {});
        for (QuestRelation const& relation : relations)
        {
            QuestRecord* quest = FindMutable(relation.questId);
            auto const spawns = byEntry.find(Detail::EntryKey(relation.entry, relation.isObject));
            if (!quest || spawns == byEntry.end())
                continue;
            std::vector<std::uint32_t>& list = relation.ender ? quest->enders : quest->givers;
            list.insert(list.end(), spawns->second.begin(), spawns->second.end());
            for (std::uint32_t const place : spawns->second)
                (relation.ender ? _endedAt : _givenAt)[place].push_back(relation.questId);
        }
        // A gated place serves only a side that has no other one for the quest: where a bot can always go, it goes
        // there
        auto const leaveGated = [this](std::vector<std::uint32_t>& list)
        {
            std::array<bool, SIDES> always{};
            for (std::uint32_t const at : list)
                for (std::uint8_t team = 0; team < SIDES; ++team)
                    always[team] = always[team] || (EnderUsable(places[at], team) && !places[at].Gated(team));
            std::erase_if(list,
                          [this, &always](std::uint32_t at)
                          {
                              QuestPlace const& place = places[at];
                              bool gated = false;
                              for (std::uint8_t team = 0; team < SIDES; ++team)
                                  if (EnderUsable(place, team))
                                  {
                                      if (!place.Gated(team) || !always[team])
                                          return false;
                                      gated = true;
                                  }
                              return gated;
                          });
        };
        for (QuestRecord& quest : quests)
        {
            Detail::SortUnique(quest.givers);
            Detail::SortUnique(quest.enders);
            leaveGated(quest.givers);
            leaveGated(quest.enders);
        }
        for (std::size_t i = 0; i < places.size(); ++i)
        {
            Detail::SortUnique(_givenAt[i]);
            Detail::SortUnique(_endedAt[i]);
        }
    }

    // Kill and object targets get their spawn areas (computed once per target), the rest and targets without spawns
    // their POIs; area triggers make Explore objectives and the turn-in POI a Turnin objective
    void BuildObjectives(std::vector<TargetSpawn> targets, std::vector<PoiInput> pois,
                         std::vector<TriggerInput> triggers, std::vector<BringFact> const& brings,
                         std::vector<HandBring> const& handBrings, std::vector<QuestActFact> const& acts,
                         std::unordered_set<std::uint32_t> const& closed, std::vector<SellFact> const& sells,
                         std::vector<MakeFact> const& makes, std::unordered_set<std::uint32_t> const& traded)
    {
        auto const targetLess = [](TargetSpawn const& a, TargetSpawn const& b)
        {
            return std::tie(a.isObject, a.entry, a.mapId, a.x, a.y, a.z) <
                   std::tie(b.isObject, b.entry, b.mapId, b.x, b.y, b.z);
        };
        std::sort(targets.begin(), targets.end(), targetLess);
        std::unordered_map<std::uint64_t, std::pair<std::size_t, std::size_t>> spawnRanges;  // target -> [first, last)
        for (std::size_t i = 0; i < targets.size();)
        {
            std::size_t j = i;
            while (j < targets.size() && targets[j].entry == targets[i].entry &&
                   targets[j].isObject == targets[i].isObject)
                ++j;
            spawnRanges[Detail::EntryKey(targets[i].entry, targets[i].isObject)] = {i, j};
            i = j;
        }
        std::unordered_map<std::uint64_t, std::vector<AreaPoint>> spawnAreas;
        auto const areasOfTarget = [&](std::uint32_t entry, bool isObject) -> std::vector<AreaPoint> const&
        {
            std::uint64_t const key = Detail::EntryKey(entry, isObject);
            auto const [cached, added] = spawnAreas.try_emplace(key);
            auto const range = spawnRanges.find(key);
            if (!added || range == spawnRanges.end())
                return cached->second;
            std::size_t const first = range->second.first;
            std::uint32_t const count = static_cast<std::uint32_t>(range->second.second - first);
            for (std::vector<std::uint32_t> const& group :
                 Detail::ClusterByCells(count, AREA_CELL_YARDS,
                                        [&targets, first](std::uint32_t i)
                                        {
                                            TargetSpawn const& t = targets[first + i];
                                            return std::make_tuple(t.mapId, t.x, t.y);
                                        }))
                cached->second.push_back(Detail::AreaOf(targets[first + group.front()].mapId, group,
                                                        [&targets, first](std::uint32_t i)
                                                        {
                                                            TargetSpawn const& t = targets[first + i];
                                                            return std::make_tuple(t.x, t.y, t.z);
                                                        }));
            Detail::KeepLargest(cached->second);
            return cached->second;
        };

        // WT32b: an item's places are the spawns of its sources above the chance floor, clustered per requirement
        // class (skill, rank, side) so a reader can drop the ones its bot cannot use. Friendly to both sides: no place
        struct Spot
        {
            std::uint16_t need;
            std::uint16_t rank;
            std::uint8_t notTeams;
            std::uint32_t mapId;
            float x;
            float y;
            float z;
        };
        std::unordered_map<std::uint32_t, std::vector<AreaPoint>> sourceAreas;
        auto const areasOfItem = [&](std::uint32_t item) -> std::vector<AreaPoint> const&
        {
            auto const [cached, added] = sourceAreas.try_emplace(item);
            if (!added)
                return cached->second;
            std::vector<Spot> spots;
            for (ItemSource const& source : sources.SourcesOf(item))
            {
                if (source.chance < SOURCE_CHANCE_FLOOR || !source.spawns)
                    continue;
                bool const isObject = source.kind == SourceKind::Object;
                auto const [first, last] = sources.SpawnsOf(source.entry, isObject);
                for (auto spawn = first; spawn != last; ++spawn)
                {
                    std::uint8_t const notTeams = isObject ? 0 : spawn->friendlyTo;
                    if (notTeams == TEAM_BOTH)
                        continue;
                    // A corpse gives its loot without the skill that skins it
                    bool const asks = source.kind != SourceKind::Corpse && spawn->skill;
                    spots.push_back({asks ? spawn->skill : std::uint16_t{0}, asks ? spawn->rank : std::uint16_t{0},
                                     notTeams, spawn->mapId, spawn->x, spawn->y, spawn->z});
                }
            }
            std::sort(spots.begin(), spots.end(),
                      [](Spot const& a, Spot const& b)
                      {
                          return std::tie(a.need, a.rank, a.notTeams, a.mapId, a.x, a.y, a.z) <
                                 std::tie(b.need, b.rank, b.notTeams, b.mapId, b.x, b.y, b.z);
                      });
            for (std::size_t i = 0; i < spots.size();)
            {
                std::size_t j = i;
                while (j < spots.size() && spots[j].need == spots[i].need && spots[j].rank == spots[i].rank &&
                       spots[j].notTeams == spots[i].notTeams)
                    ++j;
                std::vector<AreaPoint> klass;
                for (std::vector<std::uint32_t> const& group :
                     Detail::ClusterByCells(static_cast<std::uint32_t>(j - i), AREA_CELL_YARDS,
                                            [&spots, i](std::uint32_t k)
                                            {
                                                Spot const& t = spots[i + k];
                                                return std::make_tuple(t.mapId, t.x, t.y);
                                            }))
                {
                    AreaPoint area = Detail::AreaOf(spots[i + group.front()].mapId, group,
                                                    [&spots, i](std::uint32_t k)
                                                    {
                                                        Spot const& t = spots[i + k];
                                                        return std::make_tuple(t.x, t.y, t.z);
                                                    });
                    area.need = spots[i].need;
                    area.rank = spots[i].rank;
                    area.notTeams = spots[i].notTeams;
                    klass.push_back(area);
                }
                Detail::KeepLargest(klass);
                cached->second.insert(cached->second.end(), klass.begin(), klass.end());
                i = j;
            }
            std::sort(cached->second.begin(), cached->second.end(), Detail::AreaFirst);
            cached->second.shrink_to_fit();
            return cached->second;
        };

        std::sort(pois.begin(), pois.end(),
                  [](PoiInput const& a, PoiInput const& b)
                  {
                      return std::tie(a.questId, a.objectiveIndex, a.mapId, a.points) <
                             std::tie(b.questId, b.objectiveIndex, b.mapId, b.points);
                  });
        auto const poiRange = [&pois](std::uint32_t questId, std::int32_t objectiveIndex)
        {
            auto const first = std::lower_bound(
                pois.begin(), pois.end(), std::make_pair(questId, objectiveIndex),
                [](PoiInput const& poi, std::pair<std::uint32_t, std::int32_t> const& key)
                { return std::tie(poi.questId, poi.objectiveIndex) < std::tie(key.first, key.second); });
            auto last = first;
            while (last != pois.end() && last->questId == questId && last->objectiveIndex == objectiveIndex)
                ++last;
            return std::make_pair(first, last);
        };
        auto const hasPolygon = [&poiRange](std::uint32_t questId, std::int32_t objectiveIndex)
        {
            auto const [first, last] = poiRange(questId, objectiveIndex);
            return std::any_of(first, last, [](PoiInput const& poi) { return !poi.points.empty(); });
        };
        // WT33b: a POI is a place only through its points with a baked floor (WQ.10: a floor only where no spawn
        // gives a place); a polygon without one is no place (rule 6)
        auto const poiAreas = [&poiRange](std::uint32_t questId, std::int32_t objectiveIndex)
        {
            std::vector<AreaPoint> areas;
            auto const [first, last] = poiRange(questId, objectiveIndex);
            for (auto it = first; it != last; ++it)
            {
                std::vector<std::uint32_t> members;
                for (std::uint32_t i = 0; i < it->points.size() && i < it->floors.size(); ++i)
                    if (std::isfinite(it->floors[i]))
                        members.push_back(i);
                if (members.empty())
                    continue;
                PoiInput const& poi = *it;
                areas.push_back(Detail::AreaOf(
                    poi.mapId, members, [&poi](std::uint32_t i)
                    { return std::make_tuple(poi.points[i].first, poi.points[i].second, poi.floors[i]); }));
                for (std::uint32_t const i : members)
                    areas.back().floors.push_back(FloorKey(questId, poi.poiId, i));
            }
            Detail::KeepLargest(areas);
            return areas;
        };

        std::sort(triggers.begin(), triggers.end(), [](TriggerInput const& a, TriggerInput const& b)
                  { return std::tie(a.questId, a.triggerId) < std::tie(b.questId, b.triggerId); });
        for (TriggerInput const& trigger : triggers)
            if (QuestRecord* quest = FindMutable(trigger.questId))
            {
                quest->objectives.push_back({ObjectiveKind::Explore,
                                             trigger.triggerId,
                                             1,
                                             POI_NONE,
                                             {{trigger.mapId, trigger.x, trigger.y, trigger.z, trigger.radius, 1}}});
                quest->objectives.back().placeFrom = PlaceFrom::Trigger;
                quest->objectives.back().areas.front().trigger = trigger.triggerId;
                quest->event = QuestEvent::None;  // its event is the trigger's
            }

        // An item that no spawned source holds, or a creature to kill that no spawn is: the act that brings a source or
        // the creature out (QuestBringRules.h), at the act's places
        auto const placeBring = [&](std::uint32_t questId, QuestObjective& objective)
        {
            std::vector<HiddenSource> hidden;
            bool const kills = objective.kind == ObjectiveKind::Kill;
            if (kills)
                hidden.push_back({objective.target, false});
            for (ItemSource const& source : kills ? std::vector<ItemSource>{} : sources.SourcesOf(objective.target))
                if (source.chance >= SOURCE_CHANCE_FLOOR && !source.spawns && source.kind != SourceKind::Skin)
                    hidden.push_back({source.entry, source.kind == SourceKind::Object});
            if (hidden.empty())
                return;
            auto const placesOf = [&](BringFact const& fact)
            {
                std::vector<AreaPoint> found;
                if (fact.how == BringHow::Trigger)
                {
                    found.push_back({fact.mapId, fact.x, fact.y, fact.z, fact.radius, 1});
                    found.back().trigger = fact.via;
                    return found;
                }
                if (!BringsAtTarget(fact.how))
                    return objective.areas;
                for (AreaPoint area : areasOfTarget(fact.via, fact.how == BringHow::Object))
                    if (QuestBrings::AtPlace(fact, area.mapId, area.x, area.y))
                    {
                        area.notTeams = fact.friendlyTo;
                        found.push_back(area);
                    }
                return found;
            };
            std::vector<BringFact> const picked =
                QuestBrings::Pick(brings, questId, hidden,
                                  [&placesOf, kills](BringFact const& fact)
                                  {
                                      // A creature that the quest's accept brings is a scene's
                                      return !placesOf(fact).empty() && (!kills || fact.how != BringHow::Accept);
                                  });
            if (picked.empty())
                return;
            QuestBring& bring = objective.bring;
            bring.how = picked.front().how;
            std::vector<AreaPoint> areas;
            for (BringFact const& fact : picked)
            {
                QuestBrings::AddEntry(fact.sourceObject ? objective.seekObjects : objective.seek, fact.source);
                if (fact.step)
                    QuestBrings::AddEntry(objective.seek, fact.step);
                if (std::find(bring.entries.begin(), bring.entries.end(), fact.via) != bring.entries.end())
                    continue;
                QuestBrings::AddEntry(bring.entries, fact.via);
                std::vector<AreaPoint> const found = placesOf(fact);
                areas.insert(areas.end(), found.begin(), found.end());
            }
            Detail::KeepLargest(areas);
            std::tie(objective.areas, objective.placeFrom) = std::make_pair(std::move(areas), PlaceFrom::Sources);
        };
        // An object used for a creature that no spawn is (its rule names no spell): the click brings the creature out
        auto const clickBring = [this, &placeBring](QuestRecord const& quest, QuestObjective& objective)
        {
            objective.use = UseHow::None;
            placeBring(quest.id, objective);
            if (objective.bring.how != BringHow::None)
                return;
            objective.bring.how = BringHow::Object;
            objective.seek = {objective.target};
            std::size_t const own = static_cast<std::size_t>(&objective - quest.objectives.data());
            for (auto [rule, last] = uses.RulesFor(quest.id); rule != last; ++rule)
                if (rule->kind == UseKind::Object && !rule->spellId &&
                    (rule->objective == own || rule->objective >= quest.objectives.size()))
                    for (std::uint32_t const entry : rule->entries)
                        QuestBrings::AddEntry(objective.bring.entries, entry);
        };
        // Where an item objective's item comes from
        auto const placeItem = [this, &areasOfItem](QuestObjective& objective)
        {
            std::vector<ItemSource> const itemSources = sources.SourcesOf(objective.target);
            objective.sourceKinds = SourceKindsOf(itemSources);
            objective.seek = SeekEntries(itemSources);
            objective.seekObjects = SeekObjects(itemSources);
            objective.areas = areasOfItem(objective.target);
            if (!objective.areas.empty())
                objective.placeFrom = PlaceFrom::Sources;
        };
        // Questing-coverage: an item only vendors have, at the nearest of them to where the quest is taken and ended,
        // for each side
        auto const placeBuy = [&](QuestRecord const& quest, QuestObjective& objective)
        {
            struct Offer
            {
                std::uint32_t vendor;
                AreaPoint area;
                float yards;
            };
            std::vector<Offer> offers;
            for (SellFact const& sell : sells)
                if (sell.item == objective.target && sell.hostileTo != TEAM_BOTH)
                    for (AreaPoint area : areasOfTarget(sell.vendor, false))
                    {
                        area.notTeams = sell.hostileTo;
                        float yards = std::numeric_limits<float>::max();
                        for (std::vector<std::uint32_t> const* ends : {&quest.givers, &quest.enders})
                            for (std::uint32_t const at : *ends)
                                if (places[at].mapId == area.mapId)
                                    yards = std::min(yards, std::hypot(places[at].x - area.x, places[at].y - area.y));
                        offers.push_back({sell.vendor, std::move(area), yards});
                    }
            std::stable_sort(offers.begin(), offers.end(),
                             [](Offer const& a, Offer const& b) { return a.yards < b.yards; });
            std::vector<AreaPoint> areas;
            std::array<std::size_t, SIDES> kept{};
            for (Offer& offer : offers)
            {
                bool wanted = false;
                for (std::uint8_t team = 0; team < SIDES; ++team)
                    if (!(offer.area.notTeams & (1u << team)) && kept[team] < QuestBrings::VENDORS)
                    {
                        ++kept[team];
                        wanted = true;
                    }
                if (!wanted)
                    continue;
                QuestBrings::AddEntry(objective.bring.entries, offer.vendor);
                areas.push_back(std::move(offer.area));
            }
            if (areas.empty())
                return;
            objective.bring.how = BringHow::Buy;
            std::tie(objective.areas, objective.placeFrom) = std::make_pair(std::move(areas), PlaceFrom::Sources);
        };
        // Questing-coverage: an item made in the bags, where its parts come from (each an own objective before it,
        // QuestFetchRules.h), or where the quest is taken when that gives all of them. No place for a part: not made
        auto const placeMake =
            [&](QuestRecord const& quest, QuestObjective& objective, std::vector<QuestObjective>& fetches)
        {
            auto const fact = std::find_if(makes.begin(), makes.end(), [&](MakeFact const& make)
                                           { return make.quest == quest.id && make.item == objective.target; });
            if (fact == makes.end())
                return;
            std::vector<QuestObjective> added;
            std::vector<AreaPoint> areas;
            for (MakePart const& part : fact->parts)
            {
                auto const known = std::find_if(fetches.begin(), fetches.end(), [&part](QuestObjective const& fetch)
                                                { return fetch.poiIndex == part.slot; });
                if (known != fetches.end())
                {
                    known->count = std::max(known->count, part.count);
                    areas.insert(areas.end(), known->areas.begin(), known->areas.end());
                    continue;
                }
                QuestObjective fetch{ObjectiveKind::Item, part.item, part.count, part.slot, {}};
                placeItem(fetch);
                if (fetch.areas.empty())
                    return;
                areas.insert(areas.end(), fetch.areas.begin(), fetch.areas.end());
                added.push_back(std::move(fetch));
            }
            if (fact->parts.empty())
                for (std::vector<std::uint32_t> const* ends : {&quest.givers, &quest.enders})
                    for (std::uint32_t const at : *ends)
                        if (QuestPlace const& place = places[at]; areas.size() < QuestBrings::ENTRIES)
                            areas.push_back({place.mapId, place.x, place.y, place.z, 0.0f, 1, 0, place.hostileTo});
            Detail::KeepLargest(areas);
            if (areas.empty())
                return;
            fetches.insert(fetches.end(), added.begin(), added.end());
            objective.bring = {.how = BringHow::Make, .entries = {fact->via}, .opens = fact->opens, .key = fact->key};
            for (MakePart const& part : fact->parts)
                objective.bring.parts.push_back(part.slot);
            std::tie(objective.areas, objective.placeFrom) = std::make_pair(std::move(areas), PlaceFrom::Sources);
        };
        // Questing-coverage: a use's item that the quest lets the world's creatures or chests drop becomes an own
        // objective before the use (QuestFetchRules.h); one no place gives, or one the bot holds, is not waited for
        auto const addFetches = [this, &placeItem](QuestRecord& quest, std::vector<QuestObjective> fetches)
        {
            auto const waitsFor = [&](std::int32_t slot, std::int32_t own)
            {
                if (slot == POI_NONE || slot == own)
                    return false;
                for (std::vector<QuestObjective> const* list : {&quest.objectives, &fetches})
                    for (QuestObjective const& item : *list)
                        if (item.poiIndex == slot)
                            return !item.given && !item.areas.empty();
                if (slot < POI_FIRST_FETCH)
                    return false;
                QuestObjective fetch{ObjectiveKind::Item, uses.ItemAt(quest.id, slot), 1, slot, {}};
                placeItem(fetch);
                if (fetch.areas.empty())
                    return false;
                fetches.push_back(std::move(fetch));
                return true;
            };
            for (QuestObjective& objective : quest.objectives)
                if (!waitsFor(objective.needs, objective.poiIndex))
                    objective.needs = POI_NONE;
            if (!waitsFor(quest.eventUse.needs, POI_NONE))
                quest.eventUse.needs = POI_NONE;
            quest.objectives.insert(quest.objectives.end(), fetches.begin(), fetches.end());
        };

        // Questing-coverage: the act a script credits (QuestActRules.h), at the places of what it is done at. One the
        // gather found serves only an objective nothing else works; a row by hand wins
        auto const attachAct = [&areasOfTarget, &closed](QuestRecord& quest, QuestActFact const& fact)
        {
            ActRow const& row = fact.row;
            QuestObjective* objective = row.goal ? nullptr : &quest.eventUse;
            for (QuestObjective& own : quest.objectives)
                if (row.goal && own.kind == ObjectiveKind::Kill && own.target == row.goal)
                    objective = &own;
            if (!objective || (!row.goal && quest.event == QuestEvent::None) ||
                (!row.byHand && ((!row.goal && quest.event != QuestEvent::Script) ||
                                 !Detail::FreeForAct(*objective, closed.count(row.goal) != 0))))
                return;
            std::vector<AreaPoint> areas;
            for (ActPlace const& place : row.places)
            {
                areas.push_back({place.mapId, place.x, place.y, place.z, place.radius, 1});
                areas.back().trigger = place.trigger;
            }
            auto const add = [&areas, &areasOfTarget](std::uint32_t entry, bool isObject)
            {
                std::vector<AreaPoint> const& found = areasOfTarget(entry, isObject);
                areas.insert(areas.end(), found.begin(), found.end());
            };
            if (areas.empty() && row.creature)
                add(row.creature, false);
            else if (areas.empty())
                for (std::uint32_t const entry : row.act.entries)
                    add(entry, row.act.how == ActHow::Click);
            // A foe that a script brings out stands at no spawn: the quest's own points are its places
            if (areas.empty() && row.act.how == ActHow::Fight)
                areas = objective->areas;
            if (areas.empty())
                return;
            Detail::KeepLargest(areas);
            objective->use = UseHow::None;
            objective->brings = UseBrings::Credit;
            objective->bring = {};
            objective->needs = row.needs;
            objective->act = row.act;
            objective->talk = fact.talk;
            objective->areas = std::move(areas);
            objective->placeFrom = row.act.how == ActHow::Trigger ? PlaceFrom::Trigger : PlaceFrom::Target;
            if (!row.goal)
                quest.event = QuestEvent::Script;
        };

        // Questing-coverage: an item set down that gives a kill objective's credit (QuestHandBrings.h)
        auto const attachHandBring = [&areasOfTarget](QuestObjective& objective, HandBring const& row)
        {
            std::vector<AreaPoint> areas;
            for (std::uint32_t const entry : row.anchor ? std::vector<std::uint32_t>{row.anchor} : row.foes)
            {
                std::vector<AreaPoint> const& found = areasOfTarget(entry, false);
                areas.insert(areas.end(), found.begin(), found.end());
            }
            if (areas.empty())
                areas = objective.areas;
            if (areas.empty())
                return;
            Detail::KeepLargest(areas);
            objective.use = UseHow::None;
            objective.brings = UseBrings::Credit;
            objective.talk = {};
            objective.bring = {BringHow::Item, {row.item}, 0.0f, true};
            objective.seek = row.foes;
            objective.areas = std::move(areas);
            objective.placeFrom = PlaceFrom::Target;
        };

        for (QuestRecord& quest : quests)
        {
            std::vector<QuestObjective> parts;  // the fetches of what the quest makes
            for (QuestObjective& objective : quest.objectives)
            {
                // An Explore objective keeps its trigger's place (PlaceFrom::Trigger, set above)
                if (objective.kind == ObjectiveKind::Kill || objective.kind == ObjectiveKind::Object)
                {
                    // A friendly creature that only stands for the kills of others (q12978): no talk, their spawns
                    bool const standsFor = objective.kind == ObjectiveKind::Kill &&
                                           objective.talk.how == TalkHow::Unknown &&
                                           !uses.CreditsOf(objective.target).empty();
                    if (standsFor)
                        objective.talk = {};
                    else
                        objective.areas = areasOfTarget(objective.target, objective.kind == ObjectiveKind::Object);
                    if (!objective.areas.empty())
                        objective.placeFrom = PlaceFrom::Target;
                    else if (objective.kind == ObjectiveKind::Kill)
                    {
                        // WT35g: a kill objective no creature spawns as is done at the spawns of the creatures whose
                        // kill credits it (KillCredit1/2, a death script's credit), which the kill step seeks
                        objective.seek = uses.CreditsOf(objective.target);
                        for (std::uint32_t const entry : objective.seek)
                            for (AreaPoint const& area : areasOfTarget(entry, false))
                                objective.areas.push_back(area);
                        Detail::KeepLargest(objective.areas);
                        if (!objective.areas.empty())
                            objective.placeFrom = PlaceFrom::Sources;
                    }
                }
                objective.polygon = objective.poiIndex != POI_NONE && hasPolygon(quest.id, objective.poiIndex);
                if (objective.kind == ObjectiveKind::Item)
                {
                    // The sources first; the POI polygon only where no source gives a place. What the polygon alone
                    // would have given is the census's "before"
                    std::vector<AreaPoint> poi = objective.poiIndex != POI_NONE ? poiAreas(quest.id, objective.poiIndex)
                                                                                : std::vector<AreaPoint>{};
                    ++(objective.polygon ? stats.itemBeforePoi : stats.itemBeforeNone);
                    placeItem(objective);
                    if (objective.areas.empty() && !poi.empty())
                    {
                        objective.areas = std::move(poi);
                        objective.placeFrom = PlaceFrom::Poi;
                    }
                    if (!objective.sourceKinds && !objective.given)
                        placeBring(quest.id, objective);
                    if (objective.placeFrom != PlaceFrom::Sources && !objective.given)
                        placeMake(quest, objective, parts);
                }
                else if (objective.areas.empty() && objective.poiIndex != POI_NONE)
                {
                    objective.areas = poiAreas(quest.id, objective.poiIndex);
                    if (!objective.areas.empty())
                        objective.placeFrom = PlaceFrom::Poi;
                }
            }
            // WT35b: an objective with a use rule is done at the spawns of the rule's targets, creatures or objects
            // (place 4; without a spawn it keeps its places). A rule that completes the quest is its event's, else
            // that of each objective no spawn places (a credit the use gives: 9303's owlkin credit no creature has)
            auto const attach = [&](QuestUseRule const& rule, QuestObjective& objective)
            {
                // What brings a hidden source out has its own places; only an item's spell focus names a better one
                bool const brought = objective.bring.how != BringHow::None;
                if (objective.use != UseHow::None || (brought && objective.bring.how != BringHow::Item))
                    return;
                std::vector<AreaPoint> areas;
                for (std::uint32_t const entry : rule.entries)
                    for (AreaPoint const& area :
                         areasOfTarget(entry, rule.kind == UseKind::Object || rule.kind == UseKind::Focus))
                        areas.push_back(area);
                Detail::KeepLargest(areas);
                // A use that only leads to a goal the world holds is none where it has no place, where a chest holds
                // the item, or where many are to be killed: what a use calls is one
                bool const held = objective.placeFrom == PlaceFrom::Target || objective.placeFrom == PlaceFrom::Sources;
                bool const chest = (objective.sourceKinds & SourceBit(SourceKind::Object)) != 0;
                bool const many = objective.kind == ObjectiveKind::Kill && objective.count > 1;
                if (rule.follows && !brought && rule.brings == UseBrings::Credit && held &&
                    (areas.empty() || chest || many))
                    return;
                if (brought)
                    objective.bring.reach = rule.rangeYards;
                objective.use = HowOf(rule);
                objective.useKind = rule.kind;
                if (rule.itemId)
                    if (UseItem const* item = uses.ItemOf(quest.id, rule.itemId))
                        objective.needs = item->slot;
                if (objective.kind == ObjectiveKind::Kill)
                    objective.brings = BringsFor(rule, objective.target, objective.placeFrom == PlaceFrom::Target);
                // WT35g: an event's use that summons creatures (q6001's Lunaclaw) kills them after the use
                else if (UseSpell const* spell = uses.Spell(rule.spellId);
                         spell && objective.kind == ObjectiveKind::Turnin && !spell->summons.empty())
                {
                    objective.seek = spell->summons;
                    objective.brings = UseBrings::Summon;
                }
                if (!areas.empty())
                    std::tie(objective.areas, objective.placeFrom) = std::make_pair(areas, PlaceFrom::UseRule);
            };
            // A use that itself credits comes before one that only leads to the goal (q10723: the totems, not the trap)
            for (auto [rule, last] = uses.RulesFor(quest.id); rule != last; ++rule)
                if (rule->credits && rule->objective < quest.objectives.size())
                    attach(*rule, quest.objectives[rule->objective]);
            for (auto [rule, last] = uses.RulesFor(quest.id); rule != last; ++rule)
                if (rule->objective < quest.objectives.size())
                    attach(*rule, quest.objectives[rule->objective]);
                else if (quest.event == QuestEvent::Script)
                    attach(*rule, quest.eventUse);
                else
                    for (QuestObjective& objective : quest.objectives)
                        if ((objective.kind == ObjectiveKind::Kill || objective.kind == ObjectiveKind::Item) &&
                            objective.placeFrom != PlaceFrom::Target && objective.placeFrom != PlaceFrom::Sources)
                            attach(*rule, objective);
            // Questing-coverage: the use of an objective whose event script gives the quest's event too (q5056): the
            // event needs no work of its own
            if (quest.event == QuestEvent::Script && quest.eventUse.use == UseHow::None)
                for (auto [rule, last] = uses.RulesFor(quest.id); rule != last; ++rule)
                    if (UseSpell const* spell = uses.Spell(rule->spellId);
                        spell && spell->explores == quest.id && rule->objective < quest.objectives.size())
                        quest.event = QuestEvent::None;
            // An item that nothing above gives a place, or only a point of interest: bought from a vendor, else from
            // other players. A vendor too where the sources lie on no map the quest is taken or ended on (goods that
            // one dungeon's creatures drop and every supplier sells)
            auto const nearHome = [this, &quest](AreaPoint const& area)
            {
                auto const onMap = [this, &area](std::uint32_t at) { return places[at].mapId == area.mapId; };
                return std::any_of(quest.givers.begin(), quest.givers.end(), onMap) ||
                       std::any_of(quest.enders.begin(), quest.enders.end(), onMap);
            };
            for (QuestObjective& objective : quest.objectives)
            {
                if (objective.kind != ObjectiveKind::Item || objective.given || objective.use != UseHow::None ||
                    objective.bring.how != BringHow::None)
                    continue;
                if (!objective.sourceKinds || std::none_of(objective.areas.begin(), objective.areas.end(), nearHome))
                    placeBuy(quest, objective);
                objective.trade = !objective.sourceKinds && objective.bring.how == BringHow::None &&
                                  traded.count(objective.target) != 0;
            }
            addFetches(quest, std::move(parts));
            // WQC1: a credit another creature's talk gives is worked at that creature's spawns; without a spawn (a
            // scene's creature) there is no talk to go to, and an event stays refused. An item with another source is
            // not asked for
            auto const placeTalk = [&](QuestObjective& objective)
            {
                if (objective.use != UseHow::None || !objective.talk.creature || AtGiver(objective.talk.how))
                    return;
                std::vector<AreaPoint> const& areas = areasOfTarget(objective.talk.creature, false);
                bool const otherSource = objective.kind == ObjectiveKind::Item &&
                                         (objective.given || objective.sourceKinds || objective.trade ||
                                          objective.partner || objective.bring.how != BringHow::None);
                if (areas.empty() || otherSource)
                    objective.talk = {};
                else
                    std::tie(objective.areas, objective.placeFrom) = std::make_pair(areas, PlaceFrom::Target);
            };
            for (QuestObjective& objective : quest.objectives)
                placeTalk(objective);
            placeTalk(quest.eventUse);
            // Questing-4 QU25: an event beaten out of its giver is worked at the giver's spawns, one area each; WQC1:
            // so is a giver's scene, and the creature to kill it brings out (whose POI may lie elsewhere)
            auto const placeAtGiver = [&](QuestObjective& objective)
            {
                std::vector<AreaPoint> areas;
                for (std::uint32_t const giver : quest.givers)
                {
                    QuestPlace const& place = places[giver];
                    if (!place.otherPhase && !place.isObject && place.entry == objective.talk.creature)
                        areas.push_back({place.mapId, place.x, place.y, place.z, 0.0f, 1, 0, place.hostileTo,
                                         place.entry, place.isObject});
                }
                if (!areas.empty())
                    std::tie(objective.areas, objective.placeFrom) = std::make_pair(areas, PlaceFrom::Target);
            };
            for (QuestObjective& objective : quest.objectives)
                if (AtGiver(objective.talk.how) && objective.use == UseHow::None)
                    placeAtGiver(objective);
            if (quest.event == QuestEvent::Script && AtGiver(quest.eventUse.talk.how) && quest.eventUse.areas.empty())
                placeAtGiver(quest.eventUse);
            for (QuestObjective& objective : quest.objectives)
                if (objective.kind == ObjectiveKind::Kill && Detail::FreeForAct(objective, false))
                    placeBring(quest.id, objective);
                else if (objective.kind == ObjectiveKind::Kill && objective.use == UseHow::Object &&
                         areasOfTarget(objective.target, false).empty())
                    clickBring(quest, objective);
            for (HandBring const& row : handBrings)
                for (QuestObjective& objective : quest.objectives)
                    if (row.quest == quest.id && objective.kind == ObjectiveKind::Kill && objective.target == row.goal)
                        attachHandBring(objective, row);
            for (auto [fact, last] = std::equal_range(acts.begin(), acts.end(), quest.id, Detail::ActOfQuest{});
                 fact != last; ++fact)
                attachAct(quest, *fact);
            // WT33b: the turn-in is at its enders' spawns, one area each (an ender stands where it is: no centroid);
            // the turn-in POI with a baked floor only for a quest no spawn ends (rule 5 after rule 1). WT35h: a spawn
            // outside the default phase is no ender; an area keeps its ender and the sides it is hostile to
            std::vector<AreaPoint> turnin;
            for (std::uint32_t const ender : quest.enders)
            {
                QuestPlace const& place = places[ender];
                if (!place.otherPhase)
                    turnin.push_back({place.mapId, place.x, place.y, place.z, 0.0f, 1, 0, place.hostileTo, place.entry,
                                      place.isObject});
            }
            PlaceFrom const turninFrom = turnin.empty() ? PlaceFrom::Poi : PlaceFrom::Target;
            if (turnin.empty())
                turnin = poiAreas(quest.id, POI_TURNIN);
            if (!turnin.empty())
            {
                quest.objectives.push_back({ObjectiveKind::Turnin, 0, 1, POI_TURNIN, std::move(turnin)});
                quest.objectives.back().placeFrom = turninFrom;
                quest.objectives.back().polygon = hasPolygon(quest.id, POI_TURNIN);
            }
            quest.objectives.shrink_to_fit();
        }
    }

    void BuildCamps()
    {
        std::vector<std::vector<std::uint32_t>> groups =
            Detail::ClusterByCells(static_cast<std::uint32_t>(places.size()), CAMP_CELL_YARDS, [this](std::uint32_t i)
                                   { return std::make_tuple(places[i].mapId, places[i].x, places[i].y); });
        camps.reserve(groups.size());
        for (std::vector<std::uint32_t>& members : groups)
        {
            std::uint32_t const campIndex = static_cast<std::uint32_t>(camps.size());
            AreaPoint const area = Detail::CentreOf(places[members.front()].mapId, members, [this](std::uint32_t i)
                                                    { return std::make_tuple(places[i].x, places[i].y, places[i].z); });
            QuestCamp camp;
            camp.mapId = area.mapId;
            camp.x = area.x;
            camp.y = area.y;
            camp.z = area.z;
            camp.radius = area.radius;
            std::map<std::uint32_t, std::uint32_t> zoneVotes;
            std::map<std::uint32_t, std::uint32_t> areaVotes;
            for (std::uint32_t const place : members)
            {
                places[place].camp = campIndex;
                if (places[place].zoneId)
                {
                    ++zoneVotes[places[place].zoneId];
                    ++areaVotes[places[place].areaId];
                }
                camp.quests.insert(camp.quests.end(), _givenAt[place].begin(), _givenAt[place].end());
            }
            auto const top = [](std::map<std::uint32_t, std::uint32_t> const& votes) -> std::uint32_t
            {
                auto const best = std::max_element(votes.begin(), votes.end(),
                                                   [](auto const& a, auto const& b) { return a.second < b.second; });
                return best == votes.end() ? 0 : best->first;
            };
            camp.zoneId = top(zoneVotes);
            camp.areaId = top(areaVotes);
            Detail::SortUnique(camp.quests);
            camp.places = std::move(members);
            camp.places.shrink_to_fit();
            _campsByMap[camp.mapId].push_back(campIndex);
            camps.push_back(std::move(camp));
        }
    }

    void BuildGiverGrid()
    {
        for (std::uint32_t i = 0; i < places.size(); ++i)
        {
            if (_givenAt[i].empty())
                continue;
            QuestPlace const& place = places[i];
            std::int32_t const cx = Detail::Cell(place.x, GIVER_CELL_YARDS);
            std::int32_t const cy = Detail::Cell(place.y, GIVER_CELL_YARDS);
            _giverCells[Detail::CellKey(place.mapId, cx, cy)].push_back(i);
            auto const [it, added] = _giverBounds.try_emplace(place.mapId, CellRange{cx, cx, cy, cy});
            if (!added)
            {
                it->second.minX = std::min(it->second.minX, cx);
                it->second.maxX = std::max(it->second.maxX, cx);
                it->second.minY = std::min(it->second.minY, cy);
                it->second.maxY = std::max(it->second.maxY, cy);
            }
        }
    }

    // The items that a partner quest pays (QuestRecord::partnerOf), where nothing else gives them, or that revive its
    // quest's ender; a partner without such an item is an ordinary repeatable quest
    void BuildPartners()
    {
        for (QuestRecord& partner : quests)
        {
            if (!partner.partnerOf)
                continue;
            auto const quest =
                std::lower_bound(quests.begin(), quests.end(), partner.partnerOf,
                                 [](QuestRecord const& record, std::uint32_t id) { return record.id < id; });
            bool wanted = std::any_of(
                calls.begin(), calls.end(), [&partner](QuestCall const& call)
                { return call.revives && call.quest == partner.partnerOf && call.item == partner.partnerItem; });
            if (quest != quests.end() && quest->id == partner.partnerOf)
                for (QuestObjective& objective : quest->objectives)
                    if (objective.kind == ObjectiveKind::Item && objective.target == partner.partnerItem &&
                        !objective.given && !objective.sourceKinds && objective.use == UseHow::None &&
                        objective.bring.how == BringHow::None && objective.talk.how == TalkHow::None)
                    {
                        objective.partner = partner.id;
                        objective.trade = false;  // the partner pays it for sure, players may not
                        wanted = true;
                    }
            if (!wanted)
                partner.partnerOf = partner.partnerItem = 0;
        }
    }

    void BuildUnlocks()
    {
        for (QuestRecord const& quest : quests)
        {
            if (quest.prev > 0)
                _unlocks[static_cast<std::uint32_t>(quest.prev)].push_back(quest.id);
            for (std::int32_t const prev : quest.prevAny)
                if (prev > 0)
                    _unlocks[static_cast<std::uint32_t>(prev)].push_back(quest.id);
            if (quest.next)
                _unlocks[quest.id].push_back(quest.next);
            if (quest.nextInChain)
                _unlocks[quest.id].push_back(quest.nextInChain);
        }
        for (auto& [id, list] : _unlocks)
            Detail::SortUnique(list);
    }

    void BuildUses(QuestUseGather input)
    {
        std::vector<UseQuest> list;
        list.reserve(quests.size());
        for (QuestRecord const& quest : quests)
        {
            UseQuest use{quest.id, quest.classMask, {}, 0, false};
            for (QuestObjective const& objective : quest.objectives)
                use.goals.emplace_back(objective.kind == ObjectiveKind::Kill     ? UseGoalKind::Kill
                                       : objective.kind == ObjectiveKind::Object ? UseGoalKind::Object
                                       : objective.kind == ObjectiveKind::Item   ? UseGoalKind::Item
                                                                                 : UseGoalKind::Other,
                                       objective.target);
            for (std::uint32_t const giver : quest.givers)
                if (!places[giver].otherPhase)
                {
                    use.giver = places[giver].entry;
                    use.giverIsObject = places[giver].isObject;
                    break;
                }
            list.push_back(std::move(use));
        }
        uses = QuestUseTable::Build(std::move(input), list);
    }

    void CountStats()
    {
        stats.quests = static_cast<std::uint32_t>(quests.size());
        stats.places = static_cast<std::uint32_t>(places.size());
        stats.camps = static_cast<std::uint32_t>(camps.size());
        for (std::size_t i = 0; i < places.size(); ++i)
        {
            stats.givers += _givenAt[i].empty() ? 0 : 1;
            stats.enders += _endedAt[i].empty() ? 0 : 1;
        }
        for (QuestRecord const& quest : quests)
        {
            stats.withoutGiver += quest.givers.empty() ? 1 : 0;
            stats.objectives += static_cast<std::uint32_t>(quest.objectives.size());
            for (QuestObjective const& objective : quest.objectives)
            {
                stats.withoutArea += objective.areas.empty() ? 1 : 0;
                if (objective.kind == ObjectiveKind::Turnin)
                {
                    ++stats.turnins;
                    continue;
                }
                ++stats.placeFrom[static_cast<std::size_t>(objective.placeFrom)];
                if (objective.kind == ObjectiveKind::Item)
                    ++stats.itemPlaceFrom[static_cast<std::size_t>(objective.placeFrom)];
            }
        }
    }
};

// The races of each side (RACEMASK_ALLIANCE: human, dwarf, night elf, gnome, draenei; RACEMASK_HORDE: orc, undead,
// tauren, troll, blood elf)
constexpr std::array<std::uint32_t, SIDES> SIDE_RACE_MASKS = {0x44D, 0x2B2};

// WT36a: the side of a playable race, SIDES for any other (no side: no capability refusal applies)
inline std::uint8_t SideOfRace(std::uint8_t race)
{
    if (race < 1 || race > 32)
        return SIDES;
    std::uint32_t const bit = 1u << (race - 1);
    return (SIDE_RACE_MASKS[0] & bit) ? 0 : ((SIDE_RACE_MASKS[1] & bit) ? 1 : SIDES);
}

// WT36a: whether the executor refuses the quest for that side (QuestRecord::refused)
inline bool RefusedFor(QuestRecord const& quest, std::uint8_t side) { return side < SIDES && quest.refused[side]; }

// WQ38: whether the quest is on the list of quests known to be impossible (QuestRecord::impossible)
inline bool Listed(QuestRecord const& quest) { return !quest.impossible.empty(); }

// WPC44b (WPC.40): the cause word of a quest listed only for items a bot may bring from elsewhere (traded or bought)
constexpr char const* ITEMS_CAUSE = "items";

// WPC44b: Listed for a bot: a quest listed as `items` is open to it while it holds them. `supplied`: the quests whose
// items the bot holds (SuppliedOf, Snapshot::supplied), ascending
inline bool ListedFor(QuestRecord const& quest, std::span<std::uint32_t const> supplied)
{
    return Listed(quest) &&
           !(quest.impossible == ITEMS_CAUSE && std::binary_search(supplied.begin(), supplied.end(), quest.id));
}

// Whether a character of this race, class and level may take the quest (the template's limits; chain and
// reputation rules are not here). WT36a: and the executor does every objective of it for the race's side; WQ38: and
// it is not listed as impossible
inline bool Eligible(QuestRecord const& quest, std::uint8_t race, std::uint8_t classId, std::uint8_t level)
{
    auto const allows = [](std::uint32_t mask, std::uint8_t id)
    { return !mask || (id >= 1 && id <= 32 && (mask & (1u << (id - 1)))); };
    return allows(quest.raceMask, race) && allows(quest.classMask, classId) && level >= quest.minLevel &&
           (!quest.maxLevel || level <= quest.maxLevel) && !RefusedFor(quest, SideOfRace(race)) && !Listed(quest);
}

// The services hub a camp belongs to: the nearest hub whose core (its radius, at most HUB_CORE_YARDS from its
// centre) holds the camp's centre; none for a camp at the edge of a wide hub or outside every hub
inline std::optional<Nearby> CampHub(QuestCamp const& camp, PlannerIndexes const& indexes)
{
    for (Nearby const& hub :
         indexes.NearestHubs(camp.mapId, camp.x, camp.y, camp.z, CAMP_HUB_CANDIDATES, HUB_CORE_YARDS))
        if (hub.distance <= std::min(indexes.hubs[hub.index].radius, HUB_CORE_YARDS))
            return hub;
    return std::nullopt;
}

using QuestBook = SharedSlot<QuestIndex>;
}  // namespace Planner

#endif
