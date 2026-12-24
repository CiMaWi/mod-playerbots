/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_RECIPEINDEX_H
#define _PLAYERBOT_RECIPEINDEX_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iomanip>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "ContentLocks.h"
#include "ProfessionQuests.h"
#include "ServerRates.h"

// The recipe index (professions plan WR3a, PLAN 3.5): what can be made, from what, at which skill, and how a recipe is
// learned. The server gathers plain rows from the core's stores on the world thread (PlannerRecipes.cpp), Build joins
// them on a planner worker, the result is immutable and published like the upkeep index. Header-only and free of core
// types, so tests/recipe-index-selftest.cpp checks the code the server runs and the dump a server wrote can be read
// back (WA's recipe graph, "what an item is made from", reads this index: family rule 17).
namespace Recipes
{
// The units a create-item effect yields on average: the core's CalcValue (SpellInfo.cpp) adds nothing for no die, 1 for
// a die of 1, else a roll of 1..dieSides (or dieSides..1) to the base points. The recipe row reads the mean rounded to
// whole units, so one roll of the die never decides what a recipe is worth (WPC27); at least 1
inline std::uint32_t MeanYield(std::int32_t basePoints, std::int32_t dieSides)
{
    double const roll = dieSides == 0 ? 0.0 : dieSides == 1 ? 1.0 : (1.0 + dieSides) / 2.0;
    double const mean = static_cast<double>(basePoints) + roll;
    return mean < 1.0 ? 1u : static_cast<std::uint32_t>(std::floor(mean + 0.5));
}

// What the first useful effect of a profession spell does
enum class Effect : std::uint8_t
{
    Other,    // gathering, fishing, passive and helper spells
    Make,     // creates an item
    Enchant,  // enchants an item
    Process   // disenchants, prospects or mills
};

enum class ProcessKind : std::uint8_t
{
    Disenchant,
    Prospect,
    Mill
};

// SkillLineAbility acquire methods (DBCEnums.h)
constexpr std::uint32_t ACQUIRE_ON_SKILL_VALUE = 1;  // learned at the recipe's minimum skill
constexpr std::uint32_t ACQUIRE_ON_SKILL_LEARN = 2;  // learned with the whole skill

// Prospecting and milling take five of the item, a disenchant one
constexpr std::uint32_t PROSPECT_MILL_COUNT = 5;

// The spell a processing kind casts on an item (Disenchant, Prospecting, Milling)
constexpr std::uint32_t ProcessSpell(ProcessKind kind)
{
    return kind == ProcessKind::Disenchant ? 13262u : kind == ProcessKind::Prospect ? 31252u : 51005u;
}

// Profession coverage WPC35: an enchant spell cast on a vellum makes the scroll its effect names (the core's
// EffectEnchantItemPerm). That use is a recipe of its own, derived from the enchant row (DerivedScrolls), with the same
// spell: it is keyed apart by the spell id with its top bit set, so every reader keyed by a recipe's spell (RecipeOf,
// a path step's id, a craft's spell) sees two recipes, the gear enchant and the scroll. Spell ids stay far below the
// bit. What casts, learns or asks whether the bot knows the spell takes CastSpell
constexpr std::uint32_t SCROLL_KEY_BIT = 0x80000000u;
constexpr std::uint32_t ScrollKey(std::uint32_t spell) { return spell | SCROLL_KEY_BIT; }
constexpr bool IsScrollKey(std::uint32_t key) { return (key & SCROLL_KEY_BIT) != 0; }
constexpr std::uint32_t CastSpell(std::uint32_t key) { return key & ~SCROLL_KEY_BIT; }

// A vellum: trade goods (item class 7) of the armor or the weapon enchantment subclass (ItemTemplate IsArmorVellum,
// IsWeaponVellum)
constexpr std::uint32_t ITEM_CLASS_TRADE_GOODS = 7;
constexpr std::uint32_t VELLUM_ARMOR = 14;
constexpr std::uint32_t VELLUM_WEAPON = 15;

struct ItemCount
{
    std::uint32_t item{0};
    std::uint32_t count{0};
};

struct Yield
{
    std::uint32_t item{0};
    double expected{0.0};  // items per cast at the server's rates (ExpectedYield)
};

// ---- the gather: plain rows, one list per core store ----
struct AbilityRow  // a SkillLineAbility row of one of the profession skill lines
{
    std::uint16_t skill{0};
    std::uint32_t spell{0};
    std::uint32_t raceMask{0};
    std::uint32_t classMask{0};
    std::uint32_t minRank{0};  // orange
    std::uint32_t yellow{0};   // TrivialSkillLineRankLow
    std::uint32_t grey{0};     // TrivialSkillLineRankHigh
    std::uint32_t acquire{0};
};

struct SpellRow
{
    std::uint32_t spell{0};
    std::string name;
    Effect effect{Effect::Other};
    std::uint32_t product{0};
    std::uint32_t productCount{0};
    std::uint32_t castMs{0};
    std::uint32_t focus{0};  // the station: a spell focus object (forge, anvil, ...)
    std::vector<ItemCount> reagents;
    std::vector<std::uint32_t> tools;           // item ids that must be in the bags
    std::vector<std::uint32_t> toolCategories;  // totem categories the bag must hold an item of
    std::uint32_t taught{0};                    // the spell a LEARN_SPELL effect teaches
    std::uint16_t rankSkill{0};                 // a rank spell: the skill and the cap it raises to
    std::uint32_t rankCap{0};
    std::uint32_t rankStep{0};
    // WPC35: a permanent enchant that names a scroll: the scroll, the vellum subclass the spell takes (VELLUM_ARMOR or
    // VELLUM_WEAPON; 0: none) and the least level the vellum must have (the spell's BaseLevel; 0 when it allows low
    // levels)
    std::uint32_t scroll{0};
    std::uint32_t vellumClass{0};
    std::uint32_t vellumLevel{0};
    // WPC40: the spell's wait (RecoveryTime), its category and the category's wait, in seconds
    std::uint32_t cooldownSeconds{0};
    std::uint32_t cooldownCategory{0};
    std::uint32_t categorySeconds{0};
    bool discovery{false};  // its mechanic is discovery: a cast may find a recipe (SkillDiscovery)
};

// WPC49: a side bit per team (1 << team) that a trainer or a vendor is not hostile to; a dump before v11 reads both
constexpr std::uint8_t BOTH_SIDE_BITS = 3;

struct TrainerRow
{
    std::uint32_t trainer{0};  // the first creature entry of the core's trainer
    std::uint32_t listed{0};   // the spell the trainer lists
    std::uint32_t taught{0};   // the spell it teaches (the listed one when it is not a learn spell)
    std::uint32_t copper{0};
    std::uint32_t reqSkill{0};
    std::uint32_t reqRank{0};
    std::uint32_t reqLevel{0};
    std::array<std::uint32_t, 3> reqAbility{};  // spells the learner must know (Trainer::Spell::ReqAbility, WR.27)
    std::uint8_t sides{BOTH_SIDE_BITS};         // WPC49: of every creature entry with this trainer
};

struct RecipeItemRow  // an item whose use teaches a spell
{
    std::uint32_t item{0};
    std::uint32_t taught{0};
    std::uint32_t vendors{0};  // creature entries that sell it
    std::uint32_t buyCopper{0};
    // WPC40: of those, the ones that ask gold alone (no extended cost), how many of them with a limited stock, and the
    // ones that ask tokens
    std::uint32_t goldVendors{0};
    std::uint32_t goldLimited{0};
    std::uint32_t tokenVendors{0};
    std::uint32_t standingFaction{0};  // the standing the item's use asks (its template); 0: none
    std::uint32_t standingRank{0};
    std::uint32_t ability{0};  // WPC43: the spell its user must know (its template), a specialisation; 0: none
    std::uint8_t goldSides{BOTH_SIDE_BITS};  // WPC49: of the gold vendors
    std::uint32_t rank{0};                   // WPC49: the item's RequiredSkillRank; 0: none
};

// Economy EC63: a recipe a cast can find (skill_discovery_template), from the caster's skill on
struct DiscoveryRow
{
    std::uint32_t research{0};  // the casting spell; 0: any discovery craft of the skill line without a pool of its own
    std::uint32_t taught{0};
    std::uint32_t reqSkill{0};
    float chance{0.0f};      // percent
    std::uint32_t skill{0};  // research 0: the skill line of the found recipe
};

struct Discovery
{
    std::uint32_t spell{0};
    std::uint32_t skill{0};  // the caster's skill it is found from
    float chance{0.0f};      // percent
};

// WPC46: a recipe item whose use spell has a pool (a book): opening it teaches one recipe of the pool at random. It
// teaches no spell of its own, so it is no RecipeItemRow
struct Book
{
    std::uint32_t item{0};
    std::uint32_t spell{0};         // the item's use spell
    std::uint32_t skill{0};         // the item's RequiredSkill
    std::uint32_t rank{0};          // and RequiredSkillRank
    std::vector<Discovery> pool{};  // filled by Build from the discovery rows
};

struct ProcessRow
{
    ProcessKind kind{ProcessKind::Disenchant};
    std::uint32_t source{0};  // the item (prospect, mill) or the disenchant loot id
    std::uint32_t skill{0};
    std::uint32_t rank{0};
    std::uint32_t minLevel{0};  // item levels of the items that share the source
    std::uint32_t maxLevel{0};
    std::uint32_t qualityMask{0};
    std::uint32_t consumed{1};
    std::vector<Yield> yields;
    std::uint32_t saleCopper{0};  // disenchant: the median vendor sale of the items that share the source
};

struct ItemFact
{
    std::uint32_t id{0};
    bool known{false};  // an item template exists
    std::string name;
    std::uint32_t itemClass{0};
    std::uint32_t subClass{0};
    std::uint32_t inventoryType{0};
    std::uint32_t quality{0};
    std::uint32_t itemLevel{0};
    std::uint32_t requiredLevel{0};
    std::uint32_t allowableClass{0};
    std::uint64_t stats{0};  // its stat profile: bit n set when the item carries a stat of type n (ItemModType, < 64)
    std::uint32_t stack{0};  // units per bag slot (WPC31: the other professions' bound); 0: not known
};

// A vendor price of a reagent or tool item (WR9b): the item's gold price per buy stack and how many vendors list it
// without a stock limit (they always have it) or with one (not counted on, PLAN 3.6)
struct VendorRow
{
    std::uint32_t item{0};
    std::uint32_t buyCopper{0};  // the price of one buy stack
    std::uint32_t buyCount{1};   // items per buy stack
    std::uint32_t stocked{0};    // vendors that always stock it
    std::uint32_t limited{0};    // vendors with a limited stock
};

// The nodes of one gameobject entry in one zone and what each node gives of one item (WR9b): a mining or herbalism
// node kind, the skill it needs, how many spawns, their mean distance to the nearest other spawn of the entry
struct NodeRow
{
    std::uint32_t zone{0};
    std::uint16_t skill{0};
    std::uint32_t reqSkill{0};
    std::uint32_t entry{0};
    std::uint32_t nodes{0};
    float spacing{0.0f};  // yards
    std::uint32_t item{0};
    double perNode{0.0};  // items one node is expected to give
};

// ---- drop rows (WR20a): creatures as sources of a material ----
enum class DropKind : std::uint8_t
{
    Corpse,  // looted from the corpse
    Skin     // skinned (or mined or picked) from the corpse
};

// One creature kind in one zone as a source of one item: its open-world spawn points and their spacing, the
// creatures' level range and elite share, the sides it is friendly to, the units one kill is expected to give and,
// for a skin, the skill line that takes it. Built once from questing's source index (SourcesOf, SpawnsOf: WR.9, family
// rule 17) and the core's creature templates and spawns; instance maps, creatures friendly to both sides and sources
// under the chance floor are left out
struct DropRow
{
    std::uint32_t zone{0};
    DropKind kind{DropKind::Corpse};
    std::uint32_t entry{0};  // the creature template
    std::uint32_t item{0};
    std::uint32_t spawns{0};
    float spacing{0.0f};  // yards: the mean distance from a spawn to the nearest other spawn of the kind in the zone
    std::uint32_t minLevel{0};
    std::uint32_t maxLevel{0};
    float eliteShare{0.0f};        // 0 to 1
    std::uint8_t friendlyTo{0};    // a bit per side (1 << team) that cannot attack it
    std::uint16_t skill{0};        // a skin: the skill line that takes it (the level it asks is the creature's)
    double perKill{0.0};           // units one kill is expected to give at the server's rates (DropSource::units)
    std::uint32_t respawnSecs{0};  // the spawns' mean respawn time
};

// The core's facts of a creature kind with loot (the world thread's gather)
struct DropCreature
{
    std::uint32_t entry{0};
    std::uint32_t minLevel{0};
    std::uint32_t maxLevel{0};
    bool elite{false};            // elite, rare elite or boss rank
    std::uint32_t lootId{0};      // creature_template.lootid: its corpse's loot template
    std::uint32_t skinLootId{0};  // creature_template.skinloot
};

// One open-world spawn point of a creature kind with loot, its zone resolved on the world thread. The rows' spawns
// stay beside the rows in the index for the farm circuits (WR20b/c), never in the dump; a stop is (creature, spawnId)
struct DropSpawn
{
    std::uint32_t spawnId{0};  // the creature table's guid
    std::uint32_t entry{0};
    std::uint32_t zone{0};
    std::uint32_t mapId{0};
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
    std::uint32_t respawnSecs{0};
};

struct DropWorld
{
    std::vector<DropCreature> creatures;
    std::vector<DropSpawn> spawns;            // normal phase, no game event spawns
    std::vector<std::uint32_t> instanceMaps;  // sorted: a spawn on one of them is no source (WR20a)
};

// One source of an item as the source index gives it (kind, creature, chance per loot, counts, quest-only) with the
// creature's skin skill and friendly sides from its spawns, and the units one loot gives at the server's rates
// (ExpectedYield of the creature's loot or skinning template, WR29)
struct DropSource
{
    DropKind kind{DropKind::Corpse};
    std::uint32_t entry{0};
    double units{0.0};   // units per loot at the server's rates; 0: none there (left out with the floor's)
    float chance{0.0f};  // 0 to 1 per loot
    std::uint8_t minCount{1};
    std::uint8_t maxCount{1};
    bool questOnly{false};
    std::uint16_t skill{0};
    std::uint8_t friendlyTo{0};
};

constexpr std::uint8_t DROP_BOTH_SIDES = 3;  // DropSource::friendlyTo of a creature friendly to both sides
constexpr float LONE_SPAWN_YARDS = 300.0f;   // [E] the spacing of a creature kind with one spawn in its zone

// What the drop build kept and left out, for the startup line
struct DropCounts
{
    std::uint32_t items{0};        // items with a row
    std::uint32_t creatures{0};    // creature kinds with a row
    std::uint32_t zones{0};        // zones with a row
    std::uint32_t underFloor{0};   // sources left out: under the chance floor or no units at the server's rates
    std::uint32_t questOnly{0};    // sources left out: drop only for a looter on the quest
    std::uint32_t bothSides{0};    // sources left out: friendly to both sides
    std::uint32_t noOpenSpawn{0};  // sources left out: no open-world spawn (instances, other phases, events)
};

struct DropBuild
{
    std::vector<DropRow> rows;
    std::vector<DropSpawn> spawns;  // the spawns of the rows' creature kinds
    DropCounts counts;
};

// The mean distance from each point to the nearest other point (LONE_SPAWN_YARDS for one point)
template <typename Point>
float MeanNearestYards(std::vector<Point const*> const& group)
{
    if (group.size() < 2)
        return LONE_SPAWN_YARDS;
    double sum = 0.0;
    for (Point const* point : group)
    {
        double nearest = -1.0;
        for (Point const* other : group)
            if (other != point)
            {
                double const dx = point->x - other->x;
                double const dy = point->y - other->y;
                double const dz = point->z - other->z;
                double const distance = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (nearest < 0.0 || distance < nearest)
                    nearest = distance;
            }
        sum += nearest;
    }
    return static_cast<float>(sum / static_cast<double>(group.size()));
}

// The drop rows of the items (WR20a). sourcesOf(item) gives the item's sources (no objects); a source is left out
// under the floor, quest-only, friendly to both sides or without an open-world spawn of its creature (a spawn on an
// instance map is none)
template <typename SourcesOf>
DropBuild BuildDrops(std::vector<std::uint32_t> items, SourcesOf const& sourcesOf, DropWorld const& world, float floor)
{
    DropBuild build;
    std::unordered_map<std::uint32_t, DropCreature const*> creatures;
    for (DropCreature const& creature : world.creatures)
        creatures[creature.entry] = &creature;
    // The spawns of a creature kind by zone, once per kind
    struct Place
    {
        std::uint32_t zone{0};
        std::uint32_t spawns{0};
        float spacing{0.0f};
        std::uint32_t respawnSecs{0};
    };
    std::unordered_map<std::uint32_t, std::vector<DropSpawn const*>> spawnsOf;
    for (DropSpawn const& spawn : world.spawns)
        if (!std::binary_search(world.instanceMaps.begin(), world.instanceMaps.end(), spawn.mapId))
            spawnsOf[spawn.entry].push_back(&spawn);
    std::unordered_map<std::uint32_t, std::vector<Place>> placesOf;
    auto const places = [&spawnsOf, &placesOf](std::uint32_t entry) -> std::vector<Place> const&
    {
        auto const [cached, added] = placesOf.try_emplace(entry);
        if (!added)
            return cached->second;
        auto const found = spawnsOf.find(entry);
        if (found == spawnsOf.end())
            return cached->second;
        std::map<std::uint32_t, std::vector<DropSpawn const*>> byZone;
        for (DropSpawn const* spawn : found->second)
            byZone[spawn->zone].push_back(spawn);
        for (auto const& [zone, group] : byZone)
        {
            double respawn = 0.0;
            for (DropSpawn const* spawn : group)
                respawn += spawn->respawnSecs;
            cached->second.push_back({zone, static_cast<std::uint32_t>(group.size()), MeanNearestYards(group),
                                      static_cast<std::uint32_t>(respawn / static_cast<double>(group.size()))});
        }
        return cached->second;
    };

    std::sort(items.begin(), items.end());
    items.erase(std::unique(items.begin(), items.end()), items.end());
    std::set<std::uint32_t> withRow;
    std::set<std::uint32_t> zones;
    std::set<std::uint32_t> kinds;
    for (std::uint32_t const item : items)
    {
        bool rowed = false;
        for (DropSource const& source : sourcesOf(item))
        {
            if (source.chance < floor || !(source.units > 0.0))
            {
                ++build.counts.underFloor;
                continue;
            }
            if (source.questOnly)
            {
                ++build.counts.questOnly;
                continue;
            }
            if ((source.friendlyTo & DROP_BOTH_SIDES) == DROP_BOTH_SIDES)
            {
                ++build.counts.bothSides;
                continue;
            }
            auto const creature = creatures.find(source.entry);
            std::vector<Place> const& at = places(source.entry);
            if (creature == creatures.end() || at.empty())
            {
                ++build.counts.noOpenSpawn;
                continue;
            }
            for (Place const& place : at)
            {
                DropRow row;
                row.zone = place.zone;
                row.kind = source.kind;
                row.entry = source.entry;
                row.item = item;
                row.spawns = place.spawns;
                row.spacing = place.spacing;
                row.minLevel = creature->second->minLevel;
                row.maxLevel = std::max(creature->second->minLevel, creature->second->maxLevel);
                row.eliteShare = creature->second->elite ? 1.0f : 0.0f;
                row.friendlyTo = source.friendlyTo;
                row.skill = source.kind == DropKind::Skin ? source.skill : std::uint16_t{0};
                row.perKill = source.units;
                row.respawnSecs = place.respawnSecs;
                build.rows.push_back(row);
                zones.insert(place.zone);
            }
            kinds.insert(source.entry);
            rowed = true;
        }
        if (rowed)
            withRow.insert(item);
    }
    for (std::uint32_t const entry : kinds)
        for (DropSpawn const* spawn : spawnsOf[entry])
            build.spawns.push_back(*spawn);
    build.counts.items = static_cast<std::uint32_t>(withRow.size());
    build.counts.creatures = static_cast<std::uint32_t>(kinds.size());
    build.counts.zones = static_cast<std::uint32_t>(zones.size());
    return build;
}

// WPC49: a disenchant group's skill, the lowest one that at least 5 % of its voting items ask (a few test and
// deprecated items must not pull a group down); 0 and below are no vote. None without a vote
inline std::optional<std::uint32_t> DisenchantSkill(std::vector<std::int32_t> asked)
{
    asked.erase(std::remove_if(asked.begin(), asked.end(), [](std::int32_t skill) { return skill <= 0; }), asked.end());
    std::sort(asked.begin(), asked.end());
    for (auto first = asked.begin(); first != asked.end();)
    {
        auto const next = std::upper_bound(first, asked.end(), *first);
        if (static_cast<std::size_t>(next - first) * 20 >= asked.size())
            return static_cast<std::uint32_t>(*first);
        first = next;
    }
    return std::nullopt;
}

struct Gather
{
    std::vector<AbilityRow> abilities;
    std::vector<SpellRow> spells;
    std::vector<TrainerRow> trainers;
    std::vector<RecipeItemRow> recipeItems;
    std::vector<DiscoveryRow> discoveries;
    std::vector<Book> books;  // WPC46, without their pools
    std::vector<ProcessRow> processes;
    std::vector<ItemFact> items;
    std::vector<VendorRow> vendors;
    std::vector<NodeRow> nodes;
    std::vector<QuestSource> quests;  // WPC7a: the quests that teach, and those before them
    std::uint32_t otherQuests{0};     // quests that teach something, but nothing of a profession
    std::vector<ExtraItem> extras;
    ServerRates rates;               // the yields above are at these (WR29)
    std::uint32_t unvotedGroups{0};  // WPC49: disenchant groups left out, no item of them votes on the skill
};

struct LockedLeftOut
{
    std::size_t abilities{0};
    std::size_t spells{0};
    std::size_t trainers{0};
    std::size_t recipeItems{0};
    std::size_t quests{0};  // WPC7a: quests that teach only locked spells
    std::size_t extras{0};

    bool Any() const { return abilities || spells || trainers || recipeItems || quests || extras; }
};

// GP41: the tier's locked profession spells go before the build, so no recipe, rank, trainer row or recipe item
// leads to one: the ladders end at the era's cap and no plan or bot creation chooses a locked recipe. A trainer row
// goes when the spell it lists or the one it teaches is locked. The empty set changes nothing
inline LockedLeftOut LeaveOutLocked(Gather& gather, ContentLocks::LockSet const& locks)
{
    LockedLeftOut left;
    if (locks.spells.empty())
        return left;
    auto const drop = [](auto& rows, auto const& locked)
    {
        auto const kept = std::remove_if(rows.begin(), rows.end(), locked);
        std::size_t const count = static_cast<std::size_t>(rows.end() - kept);
        rows.erase(kept, rows.end());
        return count;
    };
    left.abilities = drop(gather.abilities, [&locks](AbilityRow const& row) { return !locks.SpellOpen(row.spell); });
    left.spells = drop(gather.spells, [&locks](SpellRow const& row) { return !locks.SpellOpen(row.spell); });
    left.trainers = drop(gather.trainers, [&locks](TrainerRow const& row)
                         { return !locks.SpellOpen(row.listed) || !locks.SpellOpen(row.taught); });
    left.recipeItems =
        drop(gather.recipeItems, [&locks](RecipeItemRow const& row) { return !locks.SpellOpen(row.taught); });
    left.recipeItems += drop(gather.books, [&locks](Book const& row) { return !locks.SpellOpen(row.spell); });
    left.extras = drop(gather.extras, [&locks](ExtraItem const& row)
                       { return !locks.SpellOpen(row.recipe) || !locks.SpellOpen(row.specialisation); });
    // A quest that teaches nothing any more stays as a row: it may come before one that does
    for (QuestSource& quest : gather.quests)
        if (drop(quest.teaches, [&locks](QuestTeach const& teach) { return !locks.SpellOpen(teach.spell); }) &&
            quest.teaches.empty())
            ++left.quests;
    return left;
}

// GP43: a creature spawn in a place the tier keeps closed is no drop source and no farm or gather circuit stop; an
// instance spawn (zone 0) goes only with its closed map. The empty set changes nothing
inline std::size_t LeaveOutClosed(DropWorld& world, ContentLocks::LockSet const& locks)
{
    return ContentLocks::LeaveOutClosed(world.spawns, locks, [](DropSpawn const& spawn) { return spawn.zone; });
}

// ---- loot stores: the expected yield of a template ----
struct LootRow
{
    std::uint32_t item{0};
    std::int32_t reference{0};
    float chance{0.0f};  // percent
    std::uint32_t group{0};
    std::uint32_t minCount{1};
    std::uint32_t maxCount{1};
    std::uint8_t quality{1};  // the item's quality (ServerRates::QualityRate); unused on a reference row
};

using LootTable = std::unordered_map<std::uint32_t, std::vector<LootRow>>;

namespace Detail
{
constexpr int MAX_REFERENCE_DEPTH = 4;

// One processing of a template at the server's rates, as LootTemplate::Process rolls it (LootMgr.cpp; the rules of
// docs/economy-reference/evidence/craft_processing.md, WR29):
// - an ungrouped row at 100 % or more always comes; below, an item row's chance times its quality's rate and a
//   reference row's chance times the reference rate, at most certain;
// - a reference runs its template max count x the reference amount times (truncated: none below one), never at the
//   top level, so the groups inside it draw once;
// - a group draws one row: its explicit chances in order, each at most what the earlier ones left, the rest shared by
//   its zero-chance rows; at the top level it draws again, up to the group amount, while each draw gave an item (a
//   miss or a reference ends it).
// A reference names a template of the reference table, never of the table the row is in; a hand table without its
// own reference table passes itself
inline void Accumulate(LootTable const& table, LootTable const& references, std::uint32_t entry, double weight,
                       int depth, bool top, ServerRates const& rates, std::map<std::uint32_t, double>& out)
{
    auto const found = table.find(entry);
    if (found == table.end() || depth > MAX_REFERENCE_DEPTH)
        return;

    auto const add = [&](LootRow const& row, double share)
    {
        if (!(share > 0.0))
            return;
        if (row.reference > 0)
        {
            auto const runs =
                static_cast<std::uint32_t>(static_cast<float>(row.maxCount) * std::max(rates.referencedAmount, 0.0f));
            if (runs)
                Accumulate(references, references, static_cast<std::uint32_t>(row.reference), weight * share * runs,
                           depth + 1, false, rates, out);
        }
        else
            out[row.item] += weight * share * (row.minCount + row.maxCount) / 2.0;
    };

    std::map<std::uint32_t, std::vector<LootRow const*>> groups;
    for (LootRow const& row : found->second)
    {
        if (row.group)
        {
            groups[row.group].push_back(&row);
            continue;
        }
        if (row.chance >= 100.0f)
        {
            add(row, 1.0);
            continue;
        }
        float const rate = row.reference > 0 ? rates.referenced : rates.QualityRate(row.quality);
        add(row, std::min(1.0, static_cast<double>(row.chance) * std::max(rate, 0.0f) / 100.0));
    }

    for (auto const& [id, rows] : groups)
    {
        (void)id;
        std::vector<double> shares(rows.size(), 0.0);
        double left = 1.0;
        std::size_t equal = 0;
        for (std::size_t i = 0; i < rows.size(); ++i)
            if (rows[i]->chance > 0.0f)
            {
                shares[i] = rows[i]->chance >= 100.0f ? left : std::min(left, rows[i]->chance / 100.0);
                left -= shares[i];
            }
            else
                ++equal;
        double plain = 0.0;  // the chance that a draw gives an item (no reference): the group may draw again
        for (std::size_t i = 0; i < rows.size(); ++i)
        {
            if (!(rows[i]->chance > 0.0f))
                shares[i] = left / static_cast<double>(equal);
            if (rows[i]->reference <= 0)
                plain += shares[i];
        }
        std::uint32_t const amount =
            top ? std::max<std::uint32_t>(static_cast<std::uint32_t>(std::max(rates.groupAmount, 0.0f)), 1) : 1;
        double draws = 0.0;
        double reached = 1.0;
        for (std::uint32_t draw = 0; draw < amount; ++draw)
        {
            draws += reached;
            reached *= plain;
        }
        for (std::size_t i = 0; i < rows.size(); ++i)
            add(*rows[i], shares[i] * draws);
    }
}
}  // namespace Detail

// The items one processing of the template (a cast, a kill, an opened node, a catch) is expected to give at the
// server's rates, by item id: the one function every yield and drop row of the index is computed by (WR29)
inline std::vector<Yield> ExpectedYield(LootTable const& table, std::uint32_t entry, LootTable const* references,
                                        ServerRates const& rates)
{
    std::map<std::uint32_t, double> sums;
    Detail::Accumulate(table, references ? *references : table, entry, 1.0, 0, true, rates, sums);
    std::vector<Yield> yields;
    for (auto const& [item, expected] : sums)
        if (expected > 0.0)
            yields.push_back({item, expected});

    return yields;
}

// ---- the index ----
struct RecipeSource
{
    std::uint32_t item{0};
    std::uint32_t vendors{0};
    std::uint32_t buyCopper{0};
    // WPC40: how it is sold and what that asks (RecipeItemRow); a dump before v9 counts its vendors as gold alone
    std::uint32_t goldVendors{0};
    std::uint32_t goldLimited{0};
    std::uint32_t tokenVendors{0};
    std::uint32_t standingFaction{0};
    std::uint32_t standingRank{0};
    std::uint32_t ability{0};                // WPC43, dumped from v10
    std::uint8_t goldSides{BOTH_SIDE_BITS};  // WPC49, dumped from v11, as rank
    std::uint32_t rank{0};
};

struct Recipe
{
    std::uint16_t skill{0};
    std::uint32_t spell{0};
    std::string name;
    std::uint32_t minRank{0};  // orange: the skill the recipe is learnable or first craftable at
    std::uint32_t yellow{0};
    std::uint32_t grey{0};
    std::uint32_t raceMask{0};
    std::uint32_t classMask{0};
    std::uint32_t acquire{0};
    Effect effect{Effect::Other};
    std::uint32_t product{0};
    std::uint32_t productCount{0};
    std::uint32_t castMs{0};
    std::uint32_t focus{0};
    std::vector<ItemCount> reagents;
    std::vector<std::uint32_t> tools;
    std::vector<std::uint32_t> toolCategories;
    // How it is learned: the cheapest trainer row (trainers is how many list it) and the items that teach it
    std::uint32_t trainers{0};
    std::uint32_t trainerCopper{0};
    std::uint32_t trainerRank{0};
    std::uint32_t trainerLevel{0};
    std::uint8_t trainerSides{BOTH_SIDE_BITS};  // WPC49: the sides some trainer row of it takes; dumped from v11
    std::vector<RecipeSource> items;
    // The profession spells the trainer row asks the learner to know (a specialisation such as Gnomish Engineer,
    // WR.27); a trainer row without any wins. Rank spells (the ladder's) and spells off the profession lines (riding)
    // are not listed
    std::vector<std::uint32_t> trainerAbilities;
    // WPC35, an enchant row: the scroll its cast on a vellum makes, the vellum subclass and least level (SpellRow);
    // dumped from v8
    std::uint32_t scroll{0};
    std::uint32_t vellumClass{0};
    std::uint32_t vellumLevel{0};
    // A derived scroll row (IsScrollKey(spell)): the vellum it takes, also one of its reagents; never dumped
    std::uint32_t vellum{0};
    // Economy EC63, a research spell (a recipe without a product): the recipes one cast finds one of, each unknown one
    // the skill allows as likely
    std::vector<Discovery> discovers;
    // WPC40: the spell's wait (SpellRow)
    std::uint32_t cooldownSeconds{0};
    std::uint32_t cooldownCategory{0};
    std::uint32_t categorySeconds{0};
    // WPC40: what a cast of a recipe with a product may find besides: its own pool, or its skill's
    std::vector<Discovery> chanceFinds;
    bool discoversBySkill{false};  // its mechanic is discovery and it has no pool of its own

    [[nodiscard]] std::uint32_t Green() const { return (yellow + grey) / 2; }
};

// WPC42: a wait this long (seconds) makes a craft one cast per wait. Every craft with a wait has one of 4 hours or
// more; a shorter one is no craft's (Basic Campfire's five minutes, Lifeblood)
constexpr std::uint32_t LONG_WAIT_SECONDS = 3600;

// Whether a recipe is cast once per wait
inline bool Waits(Recipe const& recipe)
{
    return std::max(recipe.cooldownSeconds, recipe.categorySeconds) >= LONG_WAIT_SECONDS;
}

// The wait a cast of the recipe starts, equal for the recipes that share it: its category, else its spell; 0: none
inline std::uint64_t WaitKey(Recipe const& recipe)
{
    if (!Waits(recipe))
        return 0;
    if (recipe.cooldownCategory && recipe.categorySeconds >= LONG_WAIT_SECONDS)
        return (std::uint64_t(1) << 32) | recipe.cooldownCategory;
    return CastSpell(recipe.spell);
}

// WPC35: the vellum an enchant row's scroll is cast on: the core takes a vellum of the spell's subclass whose required
// level, or item level when that is 0, is at least the spell's BaseLevel (Spell::CheckCast, SPELL_FAILED_LOWLEVEL);
// the lowest such tier is the cheapest, the lowest id on a tie. 0: the spell takes none
inline std::uint32_t VellumFor(Recipe const& enchant, std::vector<ItemFact> const& items)
{
    if (enchant.effect != Effect::Enchant || !enchant.scroll || !enchant.vellumClass)
        return 0;
    std::uint32_t best = 0;
    std::uint32_t bestLevel = 0;
    for (ItemFact const& item : items)
    {
        if (item.itemClass != ITEM_CLASS_TRADE_GOODS || item.subClass != enchant.vellumClass)
            continue;
        std::uint32_t const level = item.requiredLevel ? item.requiredLevel : item.itemLevel;
        if (level < enchant.vellumLevel)
            continue;
        if (!best || std::tie(level, item.id) < std::tie(bestLevel, best))
        {
            best = item.id;
            bestLevel = level;
        }
    }
    return best;
}

// WPC35: the derived scroll rows of an index's recipes: for each enchant row that names a scroll and takes a vellum, a
// Make row keyed ScrollKey(spell) whose product is the scroll and whose reagents are the spell's plus that vellum. The
// skill-up, the learning and the cast time are the spell's (the core raises the skill when the scroll is made)
inline std::vector<Recipe> DerivedScrolls(std::vector<Recipe> const& recipes, std::vector<ItemFact> const& items)
{
    std::vector<Recipe> derived;
    for (Recipe const& enchant : recipes)
    {
        if (IsScrollKey(enchant.spell))
            continue;
        std::uint32_t const vellum = VellumFor(enchant, items);
        if (!vellum)
            continue;
        Recipe scroll = enchant;
        scroll.spell = ScrollKey(enchant.spell);
        scroll.effect = Effect::Make;
        scroll.product = enchant.scroll;
        scroll.productCount = 1;
        scroll.reagents.push_back({vellum, 1});
        scroll.vellum = vellum;
        derived.push_back(std::move(scroll));
    }
    return derived;
}

// WR.27: a trainer teaches the recipe only to a learner that knows every ability its row asks for; knows(spell) says
// whether the learner knows a profession spell
template <typename Knows>
bool TrainerTeaches(Recipe const& recipe, Knows const& knows)
{
    return std::all_of(recipe.trainerAbilities.begin(), recipe.trainerAbilities.end(),
                       [&knows](std::uint32_t ability) { return knows(ability); });
}

// One rung of a profession's rank ladder (Apprentice ... Grand Master)
struct Rung
{
    std::uint16_t skill{0};
    std::uint32_t spell{0};
    std::string name;
    std::uint32_t cap{0};
    std::uint32_t step{0};
    std::uint32_t trainers{0};
    std::uint32_t copper{0};
    std::uint32_t reqSkill{0};
    std::uint32_t reqRank{0};
    std::uint32_t reqLevel{0};
};

struct Process
{
    ProcessKind kind{ProcessKind::Disenchant};
    std::uint32_t source{0};
    std::uint32_t skill{0};
    std::uint32_t rank{0};
    std::uint32_t minLevel{0};
    std::uint32_t maxLevel{0};
    std::uint32_t qualityMask{0};
    std::uint32_t consumed{1};
    std::vector<Yield> yields;
    std::uint32_t saleCopper{0};  // disenchant: the median vendor sale of the items that share the source; 0: unknown
};

// How a recipe is learned, as a word: the skill itself, a trainer, an item (sold or found), or no way found
inline std::string_view HowLearned(Recipe const& recipe)
{
    if (recipe.acquire == ACQUIRE_ON_SKILL_LEARN)
        return "skill";
    if (recipe.acquire == ACQUIRE_ON_SKILL_VALUE && !recipe.trainers && recipe.items.empty())
        return "rank";
    if (recipe.trainers)
        return "trainer";
    if (!recipe.items.empty())
    {
        for (RecipeSource const& source : recipe.items)
            if (source.vendors)
                return "item-vendor";
        return "item-found";
    }

    return "none";
}

inline char const* EffectWord(Effect effect)
{
    switch (effect)
    {
        case Effect::Make:
            return "make";
        case Effect::Enchant:
            return "enchant";
        case Effect::Process:
            return "process";
        default:
            return "other";
    }
}

inline char const* ProcessWord(ProcessKind kind)
{
    return kind == ProcessKind::Disenchant ? "disenchant" : kind == ProcessKind::Prospect ? "prospect" : "mill";
}

class RecipeIndex
{
public:
    static RecipeIndex Build(Gather&& gather)
    {
        RecipeIndex index;
        std::unordered_map<std::uint32_t, SpellRow const*> spells;
        for (SpellRow const& spell : gather.spells)
            spells[spell.spell] = &spell;

        // The abilities a trainer row may ask for that a learner's profession spells answer: the profession lines'
        // spells that are no rank (WR.27)
        std::unordered_set<std::uint32_t> answerable;
        for (AbilityRow const& ability : gather.abilities)
            if (auto const found = spells.find(ability.spell); found != spells.end() && !found->second->rankSkill)
                answerable.insert(ability.spell);

        // The best trainer row per taught spell (a learn spell's trainer teaches the spell it learns): the fewest
        // abilities asked, then the cheapest
        struct Best
        {
            TrainerRow row;
            std::vector<std::uint32_t> abilities;
            std::uint32_t count{0};
            std::uint8_t sides{0};
        };
        std::set<std::uint32_t> specialisations;  // WPC7a: what a trainer row asks for or an extra item needs
        for (ExtraItem const& extra : gather.extras)
            specialisations.insert(extra.specialisation);
        std::unordered_map<std::uint32_t, Best> trainers;
        for (TrainerRow const& row : gather.trainers)
        {
            std::vector<std::uint32_t> abilities;
            for (std::uint32_t const ability : row.reqAbility)
                if (ability && answerable.count(ability))
                {
                    abilities.push_back(ability);
                    specialisations.insert(ability);
                }
            for (std::uint32_t const key : {row.taught, row.listed == row.taught ? 0u : row.listed})
            {
                if (!key)
                    continue;
                Best& best = trainers[key];
                if (!best.count || std::make_pair(abilities.size(), row.copper) <
                                       std::make_pair(best.abilities.size(), best.row.copper))
                {
                    best.row = row;
                    best.abilities = abilities;
                }
                ++best.count;
                best.sides |= row.sides;
            }
        }

        std::unordered_map<std::uint32_t, std::vector<RecipeSource>> items;
        for (RecipeItemRow const& row : gather.recipeItems)
            items[row.taught].push_back({row.item, row.vendors, row.buyCopper, row.goldVendors, row.goldLimited,
                                         row.tokenVendors, row.standingFaction, row.standingRank, row.ability,
                                         row.goldSides, row.rank});

        // A recipe the index leaves out (a locked one) stays in its pool: the core's cast can find it
        std::unordered_map<std::uint32_t, std::vector<Discovery>> pools;
        std::unordered_map<std::uint32_t, std::vector<Discovery>> skillPools;
        for (DiscoveryRow const& row : gather.discoveries)
            (row.research ? pools[row.research] : skillPools[row.skill])
                .push_back({row.taught, row.reqSkill, row.chance});

        for (AbilityRow const& ability : gather.abilities)
        {
            auto const found = spells.find(ability.spell);
            if (found == spells.end())
                continue;
            SpellRow const& spell = *found->second;
            Recipe recipe;
            recipe.skill = ability.skill;
            recipe.spell = ability.spell;
            recipe.name = spell.name;
            recipe.minRank = ability.minRank;
            recipe.yellow = ability.yellow;
            recipe.grey = ability.grey;
            recipe.raceMask = ability.raceMask;
            recipe.classMask = ability.classMask;
            recipe.acquire = ability.acquire;
            recipe.effect = spell.effect;
            recipe.product = spell.product;
            recipe.productCount = spell.productCount;
            recipe.castMs = spell.castMs;
            recipe.focus = spell.focus;
            recipe.reagents = spell.reagents;
            recipe.tools = spell.tools;
            recipe.toolCategories = spell.toolCategories;
            recipe.scroll = spell.scroll;
            recipe.vellumClass = spell.vellumClass;
            recipe.vellumLevel = spell.vellumLevel;
            recipe.cooldownSeconds = spell.cooldownSeconds;
            recipe.cooldownCategory = spell.cooldownCategory;
            recipe.categorySeconds = spell.categorySeconds;
            if (auto const trainer = trainers.find(recipe.spell); trainer != trainers.end())
            {
                recipe.trainers = trainer->second.count;
                recipe.trainerCopper = trainer->second.row.copper;
                recipe.trainerRank = trainer->second.row.reqRank;
                recipe.trainerLevel = trainer->second.row.reqLevel;
                recipe.trainerAbilities = trainer->second.abilities;
                recipe.trainerSides = trainer->second.sides;
            }
            if (auto const source = items.find(recipe.spell); source != items.end())
                recipe.items = source->second;
            // The core takes the spell's own pool, else its skill's (GetSkillDiscoverySpell)
            if (auto const pool = pools.find(recipe.spell); pool != pools.end())
                (recipe.product ? recipe.chanceFinds : recipe.discovers) = pool->second;
            else if (spell.discovery)
            {
                recipe.discoversBySkill = true;
                if (auto const skillPool = skillPools.find(ability.skill); skillPool != skillPools.end())
                    recipe.chanceFinds = skillPool->second;
            }
            index._recipes.push_back(std::move(recipe));
        }

        for (SpellRow const& spell : gather.spells)
        {
            if (!spell.rankSkill)
                continue;
            Rung rung;
            rung.skill = spell.rankSkill;
            rung.spell = spell.spell;
            rung.name = spell.name;
            rung.cap = spell.rankCap;
            rung.step = spell.rankStep;
            if (auto const trainer = trainers.find(rung.spell); trainer != trainers.end())
            {
                rung.trainers = trainer->second.count;
                rung.copper = trainer->second.row.copper;
                rung.reqSkill = trainer->second.row.reqSkill;
                rung.reqRank = trainer->second.row.reqRank;
                rung.reqLevel = trainer->second.row.reqLevel;
            }
            index._rungs.push_back(std::move(rung));
        }

        for (Book& book : gather.books)
            if (auto const pool = pools.find(book.spell); pool != pools.end())
            {
                book.pool = pool->second;
                index._books.push_back(std::move(book));
            }

        for (ProcessRow const& row : gather.processes)
            index._processes.push_back({row.kind, row.source, row.skill, row.rank, row.minLevel, row.maxLevel,
                                        row.qualityMask, row.consumed, row.yields, row.saleCopper});
        index._items = std::move(gather.items);
        index._vendors = std::move(gather.vendors);
        index._nodes = std::move(gather.nodes);
        index._rates = gather.rates;
        index._quests = std::move(gather.quests);
        index._otherQuests = gather.otherQuests;
        index._extras = std::move(gather.extras);
        std::unordered_map<std::uint32_t, std::uint16_t> skillOf;
        for (AbilityRow const& ability : gather.abilities)
            skillOf.emplace(ability.spell, ability.skill);
        for (std::uint32_t const spell : specialisations)
            if (auto const skill = skillOf.find(spell); skill != skillOf.end())
                index._specialisations.push_back(SpecialisationOfRules(spell, skill->second));
        index.Finish();
        return index;
    }

    // Raw records back from a dump (RecipeIndex::Parse)
    static RecipeIndex FromRecords(std::vector<Recipe> recipes, std::vector<Rung> rungs, std::vector<Process> processes,
                                   std::vector<ItemFact> items, std::vector<VendorRow> vendors = {},
                                   std::vector<NodeRow> nodes = {}, std::vector<DropRow> drops = {},
                                   std::vector<Book> books = {})
    {
        RecipeIndex index;
        index._recipes = std::move(recipes);
        index._rungs = std::move(rungs);
        index._processes = std::move(processes);
        index._items = std::move(items);
        index._vendors = std::move(vendors);
        index._nodes = std::move(nodes);
        index._drops = std::move(drops);
        index._books = std::move(books);
        index.Finish();
        return index;
    }

    // The drop rows and their creatures' spawns, built once after the source index (WR20a's second stage): set on a
    // copy before it is published
    void SetDrops(std::vector<DropRow> drops, std::vector<DropSpawn> spawns)
    {
        _drops = std::move(drops);
        _dropSpawns = std::move(spawns);
        FinishDrops();
    }

    // The quests that teach and those before them, in place of the index's own
    void SetQuests(std::vector<QuestSource> quests)
    {
        _quests = std::move(quests);
        FinishLearning();
        FinishStandings();
    }

    // The specialisations and the extra items, in place of the index's own
    void SetSpecialisations(std::vector<Specialisation> specialisations, std::vector<ExtraItem> extras)
    {
        _specialisations = std::move(specialisations);
        _extras = std::move(extras);
        FinishLearning();
    }

    // WPC7a: the quests whose work or hand-in stands in a dungeon (inDungeon(quest)), known only once the quest index
    // is built: set on a copy before it is published. Such a quest also closes the ones after it
    template <typename InDungeon>
    void LeaveOutDungeonQuests(InDungeon const& inDungeon)
    {
        for (QuestSource& quest : _quests)
            if ((quest.out == QuestOut::None || quest.out == QuestOut::NoWay) && inDungeon(quest.quest))
                quest.out = QuestOut::DungeonObjective;
        FinishLearning();
    }

    // The server's rates its yields are at (WR29); a hand index or a dump before v7: the stock values
    void SetRates(ServerRates const& rates) { _rates = rates; }
    [[nodiscard]] ServerRates const& Rates() const { return _rates; }

    [[nodiscard]] std::vector<Recipe> const& Recipes() const { return _recipes; }
    // WPC41: the factions its recipe items and the quests that teach ask a standing with, once each, sorted
    [[nodiscard]] std::vector<std::uint32_t> const& StandingFactions() const { return _standingFactions; }

    // WPC49: false for a recipe item no gold vendor of the side sells; true for one some does and for any other item
    [[nodiscard]] bool ShopsToSide(std::uint32_t item, std::uint8_t side) const
    {
        auto const found = _shopSides.find(item);
        return found == _shopSides.end() || (found->second & side);
    }
    // The recipe of a spell, or null (a hash lookup: a craft visit reads it at every step)
    [[nodiscard]] Recipe const* RecipeOf(std::uint32_t spell) const
    {
        auto const found = _recipeAt.find(spell);
        return found != _recipeAt.end() ? &_recipes[found->second] : nullptr;
    }
    // WPC35: the derived scroll recipe of an enchant spell, or null
    [[nodiscard]] Recipe const* ScrollOf(std::uint32_t spell) const { return RecipeOf(ScrollKey(spell)); }
    [[nodiscard]] std::vector<Rung> const& Rungs() const { return _rungs; }
    [[nodiscard]] std::vector<Process> const& Processes() const { return _processes; }
    // WPC46: the books (a handful), and the one that is the item or null
    [[nodiscard]] std::vector<Book> const& Books() const { return _books; }
    [[nodiscard]] Book const* BookOf(std::uint32_t item) const
    {
        for (Book const& book : _books)
            if (book.item == item)
                return &book;
        return nullptr;
    }
    [[nodiscard]] std::vector<ItemFact> const& Items() const { return _items; }
    [[nodiscard]] std::vector<VendorRow> const& Vendors() const { return _vendors; }
    [[nodiscard]] std::vector<NodeRow> const& Nodes() const { return _nodes; }
    [[nodiscard]] std::vector<DropRow> const& Drops() const { return _drops; }
    [[nodiscard]] std::vector<DropSpawn> const& DropSpawns() const { return _dropSpawns; }
    [[nodiscard]] std::size_t Records() const
    {
        // the derived scroll rows are no records: Finish makes them
        return _recipes.size() - _derived + _rungs.size() + _processes.size() + _items.size() + _vendors.size() +
               _nodes.size() + _drops.size() + _quests.size() + _specialisations.size() + _extras.size() +
               _books.size();
    }

    // ---- WPC7a: quests, specialisations, extra items ----
    // Every quest that teaches and every one before it, by quest id; also the ones left out (QuestSource::out)
    [[nodiscard]] std::vector<QuestSource> const& Quests() const { return _quests; }
    [[nodiscard]] QuestSource const* QuestOf(std::uint32_t quest) const
    {
        auto const found = _questAt.find(quest);
        return found == _questAt.end() ? nullptr : &_quests[found->second];
    }
    // WPC7e: one of those quests asks for the item (what the bot holds of it counts, whatever the item's class)
    [[nodiscard]] bool IsHandIn(std::uint32_t item) const
    {
        return std::binary_search(_handIns.begin(), _handIns.end(), item);
    }
    // WPC51: what a craft or a quest counts whatever its class: a recipe uses or makes it, or IsHandIn
    [[nodiscard]] bool IsMaterial(std::uint32_t item) const
    {
        return std::binary_search(_craftItems.begin(), _craftItems.end(), item) || IsHandIn(item);
    }
    // Positions in Quests() of the open quests that teach a spell (a recipe or a specialisation), itself or by an item
    [[nodiscard]] std::vector<std::size_t> const& QuestsTeaching(std::uint32_t spell) const
    {
        return Positions(_questsTeaching, spell);
    }
    [[nodiscard]] std::vector<Specialisation> const& Specialisations() const { return _specialisations; }
    [[nodiscard]] Specialisation const* SpecialisationOf(std::uint32_t spell) const
    {
        auto const found = _specialisationAt.find(spell);
        return found == _specialisationAt.end() ? nullptr : &_specialisations[found->second];
    }
    [[nodiscard]] std::vector<ExtraItem> const& Extras() const { return _extras; }
    // The extra items of a recipe's spell, or null
    [[nodiscard]] ExtraItem const* ExtraOf(std::uint32_t recipe) const
    {
        auto const found = _extraAt.find(recipe);
        return found == _extraAt.end() ? nullptr : &_extras[found->second];
    }

    // The quests that teach, the ones left out by reason, and the specialisations no open quest teaches by name
    [[nodiscard]] std::string QuestSummary() const
    {
        std::array<std::size_t, QUEST_OUTS> outs{};
        std::size_t earlier = 0;
        for (QuestSource const& quest : _quests)
            quest.teaches.empty() ? ++earlier : ++outs[static_cast<std::size_t>(quest.out)];
        std::ostringstream out;
        out << outs[0] << " quests teach a recipe or a specialisation, " << earlier << " come before them; left out:";
        for (std::size_t i = 1; i < QUEST_OUTS; ++i)
            out << ' ' << outs[i] << ' ' << QUEST_OUT_WORDS[i] << ',';
        out << ' ' << _otherQuests << " no profession; " << _specialisations.size() << " specialisations, "
            << _extras.size() << " recipes with extra items; no open quest teaches";
        std::size_t without = 0;
        for (Specialisation const& specialisation : _specialisations)
        {
            if (!QuestsTeaching(specialisation.spell).empty())
                continue;
            char const* why = "no quest";
            for (QuestSource const& quest : _quests)
                for (QuestTeach const& teach : quest.teaches)
                    if (teach.spell == specialisation.spell)
                        why = QUEST_OUT_WORDS[static_cast<std::size_t>(quest.out)];
            Recipe const* const named = RecipeOf(specialisation.spell);
            out << (without++ ? ", " : " ") << (named ? named->name : std::string("?")) << ' ' << specialisation.spell
                << " (" << why << ')';
        }
        if (!without)
            out << " none";
        return out.str();
    }

    // The vendor price of an item, or null when no vendor sells it for gold
    [[nodiscard]] VendorRow const* Vendor(std::uint32_t item) const
    {
        auto const found = _vendorAt.find(item);
        return found == _vendorAt.end() ? nullptr : &_vendors[found->second];
    }

    // Positions in Nodes() of the node rows that give an item
    [[nodiscard]] std::vector<std::size_t> const& NodesOf(std::uint32_t item) const
    {
        return Positions(_nodesOf, item);
    }

    // Positions in Drops() of the drop rows that give an item
    [[nodiscard]] std::vector<std::size_t> const& DropsOf(std::uint32_t item) const
    {
        return Positions(_dropsOf, item);
    }

    // The spawn points of a creature kind in a zone (by spawn id; empty on an index read from a dump)
    [[nodiscard]] std::span<DropSpawn const> DropSpawnsOf(std::uint32_t zone, std::uint32_t entry) const
    {
        DropSpawn key;
        key.zone = zone;
        key.entry = entry;
        auto const [first, last] =
            std::equal_range(_dropSpawns.begin(), _dropSpawns.end(), key, [](DropSpawn const& a, DropSpawn const& b)
                             { return std::tie(a.zone, a.entry) < std::tie(b.zone, b.entry); });
        return {first, last};
    }

    // Positions in Processes() of the processes that yield an item
    [[nodiscard]] std::vector<std::size_t> const& YieldedBy(std::uint32_t item) const
    {
        return Positions(_yieldedBy, item);
    }

    // The item facts of an id, or null when it is not in the index
    [[nodiscard]] ItemFact const* Item(std::uint32_t id) const
    {
        auto const found = _itemAt.find(id);
        return found == _itemAt.end() ? nullptr : &_items[found->second];
    }

    // The disenchant process of a disenchant loot id (an item template's DisenchantID), or null (professions WR12)
    [[nodiscard]] Process const* DisenchantOf(std::uint32_t lootId) const
    {
        auto const found = _disenchantAt.find(lootId);
        return found == _disenchantAt.end() ? nullptr : &_processes[found->second];
    }

    // Positions in Recipes() of the recipes that make an item (what an item is made from)
    [[nodiscard]] std::vector<std::size_t> const& MadeBy(std::uint32_t item) const { return Positions(_madeBy, item); }

    // A skill's rank ladder, lowest cap first
    [[nodiscard]] std::vector<Rung> Ladder(std::uint16_t skill) const
    {
        std::vector<Rung> ladder;
        for (Rung const& rung : _rungs)
            if (rung.skill == skill)
                ladder.push_back(rung);
        return ladder;
    }

    // One summary line per profession skill
    [[nodiscard]] std::string Summary(std::uint16_t skill, std::string_view name) const
    {
        std::size_t recipes = 0;
        std::size_t make = 0;
        std::size_t trainer = 0;
        std::size_t item = 0;
        std::size_t rank = 0;
        std::size_t withSkill = 0;
        std::size_t none = 0;
        for (Recipe const& recipe : _recipes)
        {
            if (recipe.skill != skill)
                continue;
            ++recipes;
            make += recipe.effect == Effect::Make;
            std::string_view const how = HowLearned(recipe);
            trainer += how == "trainer";
            item += how == "item-vendor" || how == "item-found";
            rank += how == "rank";
            withSkill += how == "skill";
            none += how == "none";
        }

        std::ostringstream out;
        out << name << " (" << skill << "): " << recipes << " spells, " << make << " make an item; learned: " << trainer
            << " trainer, " << item << " item, " << rank << " at rank, " << withSkill << " with the skill, " << none
            << " no source; ladder";
        for (Rung const& rung : Ladder(skill))
            out << ' ' << rung.name << '=' << rung.cap;
        return out.str();
    }

    // ---- the dump ----
    [[nodiscard]] std::string Dump(std::string const& moduleRev, std::string const& coreRev) const
    {
        std::ostringstream out;
        out << "# recipe-index-dump v11 module " << moduleRev << " core " << coreRev << " records " << Records()
            << '\n';
        out << "# rates " << RatesText(_rates) << '\n';  // v7: the server's rates the yields are at (WR29)
        out << "#R\tskill\tspell\tname\tminRank\tyellow\tgrey\traceMask\tclassMask\tacquire\teffect\tproduct\t"
               "productCount\tcastMs\tfocus\treagents\ttools\ttoolCategories\ttrainers\ttrainerCopper\ttrainerRank\t"
               "trainerLevel\titems\ttrainerAbilities\tscroll\tvellumClass\tvellumLevel\t"  // v8: these three
               "cooldownSeconds\tcooldownCategory\tcategorySeconds\tdiscovers\tchanceFinds\tdiscoversBySkill\n";  // v9
        out << "#B\titem\tspell\tskill\trank\tpool\n";  // WPC46
        out << "#L\tskill\tspell\tname\tcap\tstep\ttrainers\tcopper\treqSkill\treqRank\treqLevel\n";
        out << "#P\tkind\tsource\tskill\trank\tminLevel\tmaxLevel\tqualityMask\tconsumed\tyields\tsaleCopper\n";
        out << "#I\tid\tknown\tname\titemClass\tsubClass\tinventoryType\tquality\titemLevel\trequiredLevel\t"
               "allowableClass\tstats\n";
        out << "#V\titem\tbuyCopper\tbuyCount\tstocked\tlimited\n";
        out << "#N\tzone\tskill\treqSkill\tentry\tnodes\tspacing\titem\tperNode\n";
        out << "#D\tzone\tkind\tentry\titem\tspawns\tspacing\tminLevel\tmaxLevel\teliteShare\tfriendlyTo\tskill\t"
               "perKill\trespawnSecs\n";
        // v9: these three (WPC7a)
        out << "#Q\tquest\tout\tsides\traces\tclasses\tminLevel\tskill\tpoints\tstandingFaction\tstanding\tgroup\t"
               "before\tasks\tteaches\n";
        out << "#S\tspell\tskill\tparent\texcludes\n";
        out << "#E\trecipe\tspecialisation\tchance\tmost\n";
        for (Recipe const& r : _recipes)
        {
            if (IsScrollKey(r.spell))
                continue;
            out << "R\t" << r.skill << '\t' << r.spell << '\t' << Clean(r.name) << '\t' << r.minRank << '\t' << r.yellow
                << '\t' << r.grey << '\t' << r.raceMask << '\t' << r.classMask << '\t' << r.acquire << '\t'
                << static_cast<int>(r.effect) << '\t' << r.product << '\t' << r.productCount << '\t' << r.castMs << '\t'
                << r.focus << '\t';
            WriteList(out, r.reagents,
                      [](ItemCount const& c) { return std::to_string(c.item) + ":" + std::to_string(c.count); });
            out << '\t';
            WriteList(out, r.tools, [](std::uint32_t id) { return std::to_string(id); });
            out << '\t';
            WriteList(out, r.toolCategories, [](std::uint32_t id) { return std::to_string(id); });
            out << '\t' << r.trainers << '\t' << r.trainerCopper << '\t' << r.trainerRank << '\t' << r.trainerLevel
                << '\t';
            WriteList(out, r.items,
                      [](RecipeSource const& s)
                      {
                          return std::to_string(s.item) + ":" + std::to_string(s.vendors) + ":" +
                                 std::to_string(s.buyCopper) + ":" + std::to_string(s.goldVendors) + ":" +
                                 std::to_string(s.goldLimited) + ":" + std::to_string(s.tokenVendors) + ":" +
                                 std::to_string(s.standingFaction) + ":" + std::to_string(s.standingRank) + ":" +
                                 std::to_string(s.ability) + ":" +                            // v10
                                 std::to_string(s.goldSides) + ":" + std::to_string(s.rank);  // v11
                      });
            out << '\t';
            WriteList(out, r.trainerAbilities, [](std::uint32_t id) { return std::to_string(id); });
            out << '\t' << r.scroll << '\t' << r.vellumClass << '\t' << r.vellumLevel << '\t' << r.cooldownSeconds
                << '\t' << r.cooldownCategory << '\t' << r.categorySeconds << '\t';
            auto const found = [](Discovery const& d)
            {
                std::ostringstream one;
                one << d.spell << ':' << d.skill << ':' << d.chance;
                return one.str();
            };
            WriteList(out, r.discovers, found);
            out << '\t';
            WriteList(out, r.chanceFinds, found);
            out << '\t' << (r.discoversBySkill ? 1 : 0) << '\t' << static_cast<int>(r.trainerSides) << '\n';
        }
        for (Book const& book : _books)
        {
            out << "B\t" << book.item << '\t' << book.spell << '\t' << book.skill << '\t' << book.rank << '\t';
            WriteList(out, book.pool,
                      [](Discovery const& d)
                      {
                          std::ostringstream one;
                          one << d.spell << ':' << d.skill << ':' << d.chance;
                          return one.str();
                      });
            out << '\n';
        }
        for (Rung const& l : _rungs)
            out << "L\t" << l.skill << '\t' << l.spell << '\t' << Clean(l.name) << '\t' << l.cap << '\t' << l.step
                << '\t' << l.trainers << '\t' << l.copper << '\t' << l.reqSkill << '\t' << l.reqRank << '\t'
                << l.reqLevel << '\n';
        for (Process const& p : _processes)
        {
            out << "P\t" << static_cast<int>(p.kind) << '\t' << p.source << '\t' << p.skill << '\t' << p.rank << '\t'
                << p.minLevel << '\t' << p.maxLevel << '\t' << p.qualityMask << '\t' << p.consumed << '\t';
            WriteList(out, p.yields,
                      [](Yield const& y)
                      {
                          std::ostringstream one;
                          one << y.item << ':' << std::fixed << std::setprecision(4) << y.expected;
                          return one.str();
                      });
            out << '\t' << p.saleCopper << '\n';
        }
        for (ItemFact const& i : _items)
            out << "I\t" << i.id << '\t' << (i.known ? 1 : 0) << '\t' << Clean(i.name) << '\t' << i.itemClass << '\t'
                << i.subClass << '\t' << i.inventoryType << '\t' << i.quality << '\t' << i.itemLevel << '\t'
                << i.requiredLevel << '\t' << i.allowableClass << '\t' << i.stats << '\n';
        for (VendorRow const& v : _vendors)
            out << "V\t" << v.item << '\t' << v.buyCopper << '\t' << v.buyCount << '\t' << v.stocked << '\t'
                << v.limited << '\n';
        for (NodeRow const& n : _nodes)
        {
            std::ostringstream numbers;
            numbers << std::fixed << std::setprecision(2) << n.spacing << '\t' << n.item << '\t' << std::setprecision(4)
                    << n.perNode;
            out << "N\t" << n.zone << '\t' << n.skill << '\t' << n.reqSkill << '\t' << n.entry << '\t' << n.nodes
                << '\t' << numbers.str() << '\n';
        }
        for (DropRow const& d : _drops)
        {
            std::ostringstream numbers;
            numbers << std::fixed << std::setprecision(2) << d.spacing << '\t' << d.minLevel << '\t' << d.maxLevel
                    << '\t' << d.eliteShare << '\t' << static_cast<int>(d.friendlyTo) << '\t' << d.skill << '\t'
                    << std::setprecision(4) << d.perKill << '\t' << d.respawnSecs;
            out << "D\t" << d.zone << '\t' << static_cast<int>(d.kind) << '\t' << d.entry << '\t' << d.item << '\t'
                << d.spawns << '\t' << numbers.str() << '\n';
        }
        for (QuestSource const& q : _quests)
        {
            out << "Q\t" << q.quest << '\t' << static_cast<int>(q.out) << '\t' << static_cast<int>(q.sides) << '\t'
                << q.races << '\t' << q.classes << '\t' << q.minLevel << '\t' << q.skill << '\t' << q.points << '\t'
                << q.standingFaction << '\t' << q.standing << '\t' << q.group << '\t';
            WriteList(out, q.before, [](std::int32_t id) { return std::to_string(id); });
            out << '\t';
            WriteList(out, q.asks,
                      [](QuestAsk const& a)
                      {
                          return std::to_string(a.item) + ":" + std::to_string(a.count) + ":" +
                                 std::to_string(a.given ? 1 : 0);
                      });
            out << '\t';
            WriteList(out, q.teaches,
                      [](QuestTeach const& t)
                      {
                          return std::to_string(t.spell) + ":" + std::to_string(t.item) + ":" +
                                 std::to_string(t.choice ? 1 : 0);
                      });
            out << '\n';
        }
        for (Specialisation const& s : _specialisations)
        {
            out << "S\t" << s.spell << '\t' << s.skill << '\t' << s.parent << '\t';
            WriteList(out, s.excludes, [](std::uint32_t id) { return std::to_string(id); });
            out << '\n';
        }
        for (ExtraItem const& e : _extras)
            out << "E\t" << e.recipe << '\t' << e.specialisation << '\t' << e.chance << '\t' << e.most << '\n';
        return out.str();
    }

    // Reads a dump back; false with the reason in error when a line is malformed
    static bool Parse(std::string const& text, RecipeIndex& index, std::string& error)
    {
        std::vector<Recipe> recipes;
        std::vector<Rung> rungs;
        std::vector<Process> processes;
        std::vector<Book> books;
        std::vector<ItemFact> items;
        std::vector<VendorRow> vendors;
        std::vector<NodeRow> nodes;
        std::vector<DropRow> drops;
        std::vector<QuestSource> quests;  // a dump before WPC7a: none of these three
        std::vector<Specialisation> specialisations;
        std::vector<ExtraItem> extras;
        ServerRates rates;  // a dump before v7: the stock values
        std::istringstream in(text);
        std::string line;
        std::size_t number = 0;
        std::size_t declared = 0;
        bool header = false;
        while (std::getline(in, line))
        {
            ++number;
            if (line.empty())
                continue;
            if (line[0] == '#')
            {
                if (line.rfind("# recipe-index-dump v2", 0) == 0 || line.rfind("# recipe-index-dump v3", 0) == 0 ||
                    line.rfind("# recipe-index-dump v4", 0) == 0 || line.rfind("# recipe-index-dump v5", 0) == 0 ||
                    line.rfind("# recipe-index-dump v6", 0) == 0 || line.rfind("# recipe-index-dump v7", 0) == 0 ||
                    line.rfind("# recipe-index-dump v8", 0) == 0 || line.rfind("# recipe-index-dump v9", 0) == 0 ||
                    line.rfind("# recipe-index-dump v10", 0) == 0 || line.rfind("# recipe-index-dump v11", 0) == 0)
                {
                    header = true;
                    std::size_t const at = line.rfind("records ");
                    declared = at == std::string::npos ? 0 : std::stoul(line.substr(at + 8));
                }
                else if (line.rfind("# rates ", 0) == 0 && !ParseRates(line.substr(8), rates))
                {
                    error = "line " + std::to_string(number) + ": malformed rates";
                    return false;
                }
                continue;
            }
            std::vector<std::string> const f = Split(line, '\t');
            try
            {
                // v6 adds the trainer's abilities, v8 the scroll, the vellum class and level (WPC35), v9 the waits and
                // the pools (WPC40)
                if (f[0] == "R" &&
                    (f.size() == 23 || f.size() == 24 || f.size() == 27 || f.size() == 33 || f.size() == 34))
                {
                    Recipe r;
                    r.skill = static_cast<std::uint16_t>(U(f[1]));
                    r.spell = U(f[2]);
                    r.name = f[3];
                    r.minRank = U(f[4]);
                    r.yellow = U(f[5]);
                    r.grey = U(f[6]);
                    r.raceMask = U(f[7]);
                    r.classMask = U(f[8]);
                    r.acquire = U(f[9]);
                    r.effect = static_cast<Effect>(U(f[10]));
                    r.product = U(f[11]);
                    r.productCount = U(f[12]);
                    r.castMs = U(f[13]);
                    r.focus = U(f[14]);
                    for (std::string const& part : Split(f[15], ','))
                        if (!part.empty())
                        {
                            std::vector<std::string> const c = Split(part, ':');
                            r.reagents.push_back({U(c.at(0)), U(c.at(1))});
                        }
                    for (std::string const& part : Split(f[16], ','))
                        if (!part.empty())
                            r.tools.push_back(U(part));
                    for (std::string const& part : Split(f[17], ','))
                        if (!part.empty())
                            r.toolCategories.push_back(U(part));
                    r.trainers = U(f[18]);
                    r.trainerCopper = U(f[19]);
                    r.trainerRank = U(f[20]);
                    r.trainerLevel = U(f[21]);
                    for (std::string const& part : Split(f[22], ','))
                        if (!part.empty())
                        {
                            std::vector<std::string> const c = Split(part, ':');
                            RecipeSource s{U(c.at(0)), U(c.at(1)), U(c.at(2))};
                            if (c.size() == 3)  // before v9: every vendor counts as gold alone
                                s.goldVendors = s.vendors;
                            else
                            {
                                s.goldVendors = U(c.at(3));
                                s.goldLimited = U(c.at(4));
                                s.tokenVendors = U(c.at(5));
                                s.standingFaction = U(c.at(6));
                                s.standingRank = U(c.at(7));
                                s.ability = c.size() > 8 ? U(c.at(8)) : 0;
                                if (c.size() > 10)  // v11
                                {
                                    s.goldSides = static_cast<std::uint8_t>(U(c.at(9)));
                                    s.rank = U(c.at(10));
                                }
                            }
                            r.items.push_back(s);
                        }
                    if (f.size() >= 24)
                        for (std::string const& part : Split(f[23], ','))
                            if (!part.empty())
                                r.trainerAbilities.push_back(U(part));
                    if (f.size() >= 27)
                    {
                        r.scroll = U(f[24]);
                        r.vellumClass = U(f[25]);
                        r.vellumLevel = U(f[26]);
                    }
                    if (f.size() == 34)
                        r.trainerSides = static_cast<std::uint8_t>(U(f[33]));
                    if (f.size() >= 33)
                    {
                        r.cooldownSeconds = U(f[27]);
                        r.cooldownCategory = U(f[28]);
                        r.categorySeconds = U(f[29]);
                        auto const read = [](std::string const& list, std::vector<Discovery>& pool)
                        {
                            for (std::string const& part : Split(list, ','))
                                if (!part.empty())
                                {
                                    std::vector<std::string> const c = Split(part, ':');
                                    pool.push_back({U(c.at(0)), U(c.at(1)), std::stof(c.at(2))});
                                }
                        };
                        read(f[30], r.discovers);
                        read(f[31], r.chanceFinds);
                        r.discoversBySkill = U(f[32]) != 0;
                    }
                    recipes.push_back(std::move(r));
                }
                else if (f[0] == "B" && f.size() == 6)
                {
                    Book book{U(f[1]), U(f[2]), U(f[3]), U(f[4])};
                    for (std::string const& part : Split(f[5], ','))
                        if (!part.empty())
                        {
                            std::vector<std::string> const c = Split(part, ':');
                            book.pool.push_back({U(c.at(0)), U(c.at(1)), std::stof(c.at(2))});
                        }
                    books.push_back(std::move(book));
                }
                else if (f[0] == "L" && f.size() == 11)
                {
                    Rung l;
                    l.skill = static_cast<std::uint16_t>(U(f[1]));
                    l.spell = U(f[2]);
                    l.name = f[3];
                    l.cap = U(f[4]);
                    l.step = U(f[5]);
                    l.trainers = U(f[6]);
                    l.copper = U(f[7]);
                    l.reqSkill = U(f[8]);
                    l.reqRank = U(f[9]);
                    l.reqLevel = U(f[10]);
                    rungs.push_back(std::move(l));
                }
                else if (f[0] == "P" && (f.size() == 10 || f.size() == 11))  // v5 adds the sale
                {
                    Process p;
                    p.kind = static_cast<ProcessKind>(U(f[1]));
                    p.source = U(f[2]);
                    p.skill = U(f[3]);
                    p.rank = U(f[4]);
                    p.minLevel = U(f[5]);
                    p.maxLevel = U(f[6]);
                    p.qualityMask = U(f[7]);
                    p.consumed = U(f[8]);
                    for (std::string const& part : Split(f[9], ','))
                        if (!part.empty())
                        {
                            std::vector<std::string> const c = Split(part, ':');
                            p.yields.push_back({U(c.at(0)), std::stod(c.at(1))});
                        }
                    p.saleCopper = f.size() == 11 ? U(f[10]) : 0u;
                    processes.push_back(std::move(p));
                }
                else if (f[0] == "I" && f.size() == 12)
                {
                    ItemFact i;
                    i.id = U(f[1]);
                    i.known = U(f[2]) != 0;
                    i.name = f[3];
                    i.itemClass = U(f[4]);
                    i.subClass = U(f[5]);
                    i.inventoryType = U(f[6]);
                    i.quality = U(f[7]);
                    i.itemLevel = U(f[8]);
                    i.requiredLevel = U(f[9]);
                    i.allowableClass = U(f[10]);
                    i.stats = std::stoull(f[11]);
                    items.push_back(std::move(i));
                }
                else if (f[0] == "V" && f.size() == 6)
                    vendors.push_back({U(f[1]), U(f[2]), U(f[3]), U(f[4]), U(f[5])});
                else if (f[0] == "N" && f.size() == 9)
                    nodes.push_back({U(f[1]), static_cast<std::uint16_t>(U(f[2])), U(f[3]), U(f[4]), U(f[5]),
                                     std::stof(f[6]), U(f[7]), std::stod(f[8])});
                else if (f[0] == "D" && f.size() == 14)
                {
                    DropRow d;
                    d.zone = U(f[1]);
                    d.kind = U(f[2]) ? DropKind::Skin : DropKind::Corpse;
                    d.entry = U(f[3]);
                    d.item = U(f[4]);
                    d.spawns = U(f[5]);
                    d.spacing = std::stof(f[6]);
                    d.minLevel = U(f[7]);
                    d.maxLevel = U(f[8]);
                    d.eliteShare = std::stof(f[9]);
                    d.friendlyTo = static_cast<std::uint8_t>(U(f[10]));
                    d.skill = static_cast<std::uint16_t>(U(f[11]));
                    d.perKill = std::stod(f[12]);
                    d.respawnSecs = U(f[13]);
                    drops.push_back(d);
                }
                else if (f[0] == "Q" && f.size() == 15 && U(f[2]) < QUEST_OUTS)
                {
                    QuestSource q;
                    q.quest = U(f[1]);
                    q.out = static_cast<QuestOut>(U(f[2]));  // f[3], the sides, follow from the rows
                    q.races = U(f[4]);
                    q.classes = U(f[5]);
                    q.minLevel = U(f[6]);
                    q.skill = static_cast<std::uint16_t>(U(f[7]));
                    q.points = U(f[8]);
                    q.standingFaction = U(f[9]);
                    q.standing = std::stoi(f[10]);
                    q.group = std::stoi(f[11]);
                    for (std::string const& part : Split(f[12], ','))
                        if (!part.empty())
                            q.before.push_back(std::stoi(part));
                    for (std::string const& part : Split(f[13], ','))
                        if (!part.empty())
                        {
                            std::vector<std::string> const c = Split(part, ':');
                            q.asks.push_back({U(c.at(0)), U(c.at(1)), U(c.at(2)) != 0});
                        }
                    for (std::string const& part : Split(f[14], ','))
                        if (!part.empty())
                        {
                            std::vector<std::string> const c = Split(part, ':');
                            q.teaches.push_back({U(c.at(0)), U(c.at(1)), U(c.at(2)) != 0});
                        }
                    quests.push_back(std::move(q));
                }
                else if (f[0] == "S" && f.size() == 5)
                {
                    Specialisation s{U(f[1]), static_cast<std::uint16_t>(U(f[2])), U(f[3]), {}};
                    for (std::string const& part : Split(f[4], ','))
                        if (!part.empty())
                            s.excludes.push_back(U(part));
                    specialisations.push_back(std::move(s));
                }
                else if (f[0] == "E" && f.size() == 5)
                    extras.push_back({U(f[1]), U(f[2]), std::stof(f[3]), U(f[4])});
                else
                {
                    error = "line " + std::to_string(number) + ": unknown record or field count";
                    return false;
                }
            }
            catch (std::exception const& e)
            {
                error = "line " + std::to_string(number) + ": " + e.what();
                return false;
            }
        }

        std::size_t const total = recipes.size() + rungs.size() + processes.size() + items.size() + vendors.size() +
                                  nodes.size() + drops.size() + quests.size() + specialisations.size() + extras.size() +
                                  books.size();
        if (!header || total != declared)
        {
            error = header ? "record count " + std::to_string(total) + " differs from the header's " +
                                 std::to_string(declared)
                           : "no recipe-index-dump v2 to v11 header";
            return false;
        }
        index = FromRecords(std::move(recipes), std::move(rungs), std::move(processes), std::move(items),
                            std::move(vendors), std::move(nodes), std::move(drops), std::move(books));
        index._rates = rates;
        index._quests = std::move(quests);
        index._specialisations = std::move(specialisations);
        index._extras = std::move(extras);
        index.FinishLearning();
        index.FinishStandings();
        return true;
    }

private:
    static std::string Clean(std::string text)
    {
        std::replace_if(text.begin(), text.end(), [](char c) { return c == '\t' || c == '\n' || c == '\r'; }, ' ');
        return text;
    }

    template <typename List, typename Format>
    static void WriteList(std::ostringstream& out, List const& list, Format format)
    {
        bool first = true;
        for (auto const& each : list)
        {
            out << (first ? "" : ",") << format(each);
            first = false;
        }
    }

    static std::vector<std::string> Split(std::string const& text, char separator)
    {
        std::vector<std::string> parts;
        std::size_t start = 0;
        while (true)
        {
            std::size_t const at = text.find(separator, start);
            if (at == std::string::npos)
            {
                parts.push_back(text.substr(start));
                break;
            }
            parts.push_back(text.substr(start, at - start));
            start = at + 1;
        }
        return parts;
    }

    static std::uint32_t U(std::string const& text) { return static_cast<std::uint32_t>(std::stoul(text)); }

    static std::vector<std::size_t> const& Positions(
        std::unordered_map<std::uint32_t, std::vector<std::size_t>> const& map, std::uint32_t item)
    {
        static std::vector<std::size_t> const none;
        auto const found = map.find(item);
        return found == map.end() ? none : found->second;
    }

    void Finish()
    {
        // WPC35: the derived scroll rows anew from the items' vellums (a copy of Recipes() brings its own)
        std::sort(_items.begin(), _items.end(), [](ItemFact const& a, ItemFact const& b) { return a.id < b.id; });
        _recipes.erase(std::remove_if(_recipes.begin(), _recipes.end(),
                                      [](Recipe const& recipe) { return IsScrollKey(recipe.spell); }),
                       _recipes.end());
        std::vector<Recipe> scrolls = DerivedScrolls(_recipes, _items);
        _derived = scrolls.size();
        for (Recipe& scroll : scrolls)
            _recipes.push_back(std::move(scroll));
        // a spell can have a row for each group of classes: the greater class mask first, so that "the first of a
        // spell" below is the same row with every standard library (std::sort leaves equal keys in any order)
        std::sort(_recipes.begin(), _recipes.end(),
                  [](Recipe const& a, Recipe const& b)
                  {
                      return std::tie(a.skill, a.minRank, a.spell, b.classMask) <
                             std::tie(b.skill, b.minRank, b.spell, a.classMask);
                  });
        std::sort(_rungs.begin(), _rungs.end(), [](Rung const& a, Rung const& b)
                  { return std::tie(a.skill, a.cap, a.spell) < std::tie(b.skill, b.cap, b.spell); });
        std::sort(_processes.begin(), _processes.end(), [](Process const& a, Process const& b)
                  { return std::tie(a.kind, a.source) < std::tie(b.kind, b.source); });
        _itemAt.clear();
        for (std::size_t i = 0; i < _items.size(); ++i)
            _itemAt[_items[i].id] = i;
        _madeBy.clear();
        _recipeAt.clear();
        for (std::size_t i = 0; i < _recipes.size(); ++i)
        {
            _recipeAt.emplace(_recipes[i].spell, i);  // the first of a spell; a scroll row has its own key
            if (_recipes[i].effect == Effect::Make && _recipes[i].product)
                _madeBy[_recipes[i].product].push_back(i);
        }
        FinishStandings();
        FinishShops();
        std::sort(_vendors.begin(), _vendors.end(),
                  [](VendorRow const& a, VendorRow const& b) { return a.item < b.item; });
        _vendorAt.clear();
        for (std::size_t i = 0; i < _vendors.size(); ++i)
            _vendorAt[_vendors[i].item] = i;
        std::sort(_nodes.begin(), _nodes.end(), [](NodeRow const& a, NodeRow const& b)
                  { return std::tie(a.item, a.zone, a.entry) < std::tie(b.item, b.zone, b.entry); });
        _nodesOf.clear();
        for (std::size_t i = 0; i < _nodes.size(); ++i)
            _nodesOf[_nodes[i].item].push_back(i);
        _yieldedBy.clear();
        _disenchantAt.clear();
        for (std::size_t i = 0; i < _processes.size(); ++i)
        {
            for (Yield const& yield : _processes[i].yields)
                _yieldedBy[yield.item].push_back(i);
            if (_processes[i].kind == ProcessKind::Disenchant)
                _disenchantAt.emplace(_processes[i].source, i);
        }
        FinishDrops();
        FinishLearning();
    }

    void FinishShops()
    {
        _shopSides.clear();
        for (Recipe const& recipe : _recipes)
            for (RecipeSource const& source : recipe.items)
                _shopSides[source.item] |= source.goldVendors ? source.goldSides : 0;
        for (Book const& book : _books)  // the house's alone (WPC46)
            _shopSides[book.item] |= 0;
    }

    void FinishStandings()
    {
        _standingFactions.clear();
        for (Recipe const& recipe : _recipes)
            for (RecipeSource const& source : recipe.items)
                if (source.standingFaction)
                    _standingFactions.push_back(source.standingFaction);
        for (QuestSource const& quest : _quests)
            if (quest.standingFaction)
                _standingFactions.push_back(quest.standingFaction);
        std::sort(_standingFactions.begin(), _standingFactions.end());
        _standingFactions.erase(std::unique(_standingFactions.begin(), _standingFactions.end()),
                                _standingFactions.end());
    }

    void FinishLearning()
    {
        FinishQuests(_quests);
        _questAt.clear();
        _questsTeaching.clear();
        _handIns.clear();
        for (std::size_t i = 0; i < _quests.size(); ++i)
        {
            _questAt[_quests[i].quest] = i;
            for (QuestAsk const& ask : _quests[i].asks)
                if (!ask.given)
                    _handIns.push_back(ask.item);
            if (!_quests[i].Open())
                continue;
            for (QuestTeach const& teach : _quests[i].teaches)
            {
                std::vector<std::size_t>& teaching = _questsTeaching[teach.spell];
                if (teaching.empty() || teaching.back() != i)
                    teaching.push_back(i);
            }
        }
        std::sort(_handIns.begin(), _handIns.end());
        _handIns.erase(std::unique(_handIns.begin(), _handIns.end()), _handIns.end());
        _craftItems.clear();
        for (Recipe const& recipe : _recipes)
        {
            if (recipe.product)
                _craftItems.push_back(recipe.product);
            for (ItemCount const& reagent : recipe.reagents)
                _craftItems.push_back(reagent.item);
        }
        std::sort(_craftItems.begin(), _craftItems.end());
        _craftItems.erase(std::unique(_craftItems.begin(), _craftItems.end()), _craftItems.end());
        std::sort(_specialisations.begin(), _specialisations.end(), [](Specialisation const& a, Specialisation const& b)
                  { return std::tie(a.skill, a.spell) < std::tie(b.skill, b.spell); });
        _specialisationAt.clear();
        for (std::size_t i = 0; i < _specialisations.size(); ++i)
            _specialisationAt[_specialisations[i].spell] = i;
        std::sort(_extras.begin(), _extras.end(),
                  [](ExtraItem const& a, ExtraItem const& b) { return a.recipe < b.recipe; });
        _extraAt.clear();
        for (std::size_t i = 0; i < _extras.size(); ++i)
            _extraAt[_extras[i].recipe] = i;
    }

    void FinishDrops()
    {
        std::sort(_drops.begin(), _drops.end(), [](DropRow const& a, DropRow const& b)
                  { return std::tie(a.item, a.zone, a.kind, a.entry) < std::tie(b.item, b.zone, b.kind, b.entry); });
        _dropsOf.clear();
        for (std::size_t i = 0; i < _drops.size(); ++i)
            _dropsOf[_drops[i].item].push_back(i);
        std::sort(_dropSpawns.begin(), _dropSpawns.end(), [](DropSpawn const& a, DropSpawn const& b)
                  { return std::tie(a.zone, a.entry, a.spawnId) < std::tie(b.zone, b.entry, b.spawnId); });
    }

    std::vector<Recipe> _recipes;
    std::size_t _derived{0};  // of them, the derived scroll rows (WPC35)
    std::vector<std::uint32_t> _standingFactions;
    std::vector<Rung> _rungs;
    std::vector<Process> _processes;
    std::vector<Book> _books;
    std::vector<ItemFact> _items;
    std::unordered_map<std::uint32_t, std::size_t> _itemAt;
    std::unordered_map<std::uint32_t, std::uint8_t> _shopSides;  // per recipe item: the sides a gold vendor serves
    std::vector<VendorRow> _vendors;
    std::vector<NodeRow> _nodes;
    std::vector<DropRow> _drops;
    std::vector<DropSpawn> _dropSpawns;  // not in the dump
    std::vector<QuestSource> _quests;
    std::vector<std::uint32_t> _handIns;     // sorted
    std::vector<std::uint32_t> _craftItems;  // every recipe's reagents and products, sorted (WPC51)
    std::uint32_t _otherQuests{0};           // not in the dump
    std::vector<Specialisation> _specialisations;
    std::vector<ExtraItem> _extras;
    std::unordered_map<std::uint32_t, std::size_t> _questAt;
    std::unordered_map<std::uint32_t, std::vector<std::size_t>> _questsTeaching;
    std::unordered_map<std::uint32_t, std::size_t> _specialisationAt;
    std::unordered_map<std::uint32_t, std::size_t> _extraAt;
    ServerRates _rates;
    std::unordered_map<std::uint32_t, std::vector<std::size_t>> _madeBy;
    std::unordered_map<std::uint32_t, std::size_t> _recipeAt;
    std::unordered_map<std::uint32_t, std::size_t> _vendorAt;
    std::unordered_map<std::uint32_t, std::vector<std::size_t>> _nodesOf;
    std::unordered_map<std::uint32_t, std::vector<std::size_t>> _dropsOf;
    std::unordered_map<std::uint32_t, std::vector<std::size_t>> _yieldedBy;
    std::unordered_map<std::uint32_t, std::size_t> _disenchantAt;
};

// Whether the snapshot records a held item as a material (WR11): the core's item classes gem (3), reagent (5), trade
// goods (7) and recipe (9), and of another class what the index counts (IsMaterial, WPC51); no index: the classes alone
inline bool HeldAsMaterial(std::uint32_t itemClass, std::uint32_t item, RecipeIndex const* index)
{
    return itemClass == 3 || itemClass == 5 || itemClass == 7 || itemClass == 9 || (index && index->IsMaterial(item));
}

// WPC43: the units a cast makes on average for a crafter: the recipe's own, and the extra items of its specialisation
// (the core multiplies the cast's units by one more for each); knows(spell): the crafter knows the specialisation
template <class Knows>
double UnitsPerCast(RecipeIndex const& index, Recipe const& recipe, Knows const& knows)
{
    double const own = std::max<std::uint32_t>(recipe.productCount, 1);
    ExtraItem const* const extra = index.ExtraOf(recipe.spell);
    return extra && knows(extra->specialisation) ? own * (1.0 + extra->Mean()) : own;
}
}  // namespace Recipes

#endif
