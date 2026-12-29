/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_UPKEEPINDEX_H
#define _PLAYERBOT_UPKEEPINDEX_H

// The upkeep index (upkeep plan WU2, PLAN 3.3): what a bot buys and from whom, at the game's prices. Built once after
// startup on a planner worker from plain copies of the core's trainer and vendor stores (PlannerUpkeep.cpp gathers
// them on the world thread), immutable afterwards. Trainer spells per trainer type and requirement (the class for
// class trainers), each list sorted by spell id so a snapshot's known spells are a bit set over its positions; vendor
// offers per stock kind. Places come from PlannerIndexes' services by creature entry. Std only, so
// tests/upkeep-index-selftest.cpp builds it.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Planner
{
// The core's item classes and fields the stock rules read (static_asserts in PlannerUpkeep.cpp)
namespace UpkeepItem
{
constexpr std::uint32_t CLASS_CONSUMABLE = 0;
constexpr std::uint32_t CLASS_PROJECTILE = 6;
constexpr std::uint32_t CLASS_MISC = 15;
constexpr std::uint32_t SUBCLASS_CONSUMABLE = 0;
constexpr std::uint32_t SUBCLASS_FOOD = 5;
constexpr std::uint32_t SUBCLASS_CONSUMABLE_OTHER = 8;  // rogue poisons
constexpr std::uint32_t SUBCLASS_POTION = 1;            // the use items' subclasses (item use WI9b)
constexpr std::uint32_t SUBCLASS_ELIXIR = 2;
constexpr std::uint32_t SUBCLASS_FLASK = 3;
constexpr std::uint32_t SUBCLASS_SCROLL = 4;
constexpr std::uint32_t SUBCLASS_BANDAGE = 7;
constexpr std::uint32_t SUBCLASS_ARROW = 2;
constexpr std::uint32_t SUBCLASS_BULLET = 3;
constexpr std::uint32_t SUBCLASS_WEAPON_BOW = 2;  // of the weapon class: the ranged weapons that fire ammo
constexpr std::uint32_t SUBCLASS_WEAPON_GUN = 3;
constexpr std::uint32_t SUBCLASS_WEAPON_CROSSBOW = 18;
constexpr std::uint32_t SUBCLASS_MOUNT = 5;  // of CLASS_MISC
constexpr std::uint32_t CATEGORY_FOOD = 11;  // Spells[0].SpellCategory, as UseItemAction reads it
constexpr std::uint32_t CATEGORY_DRINK = 59;
constexpr std::uint32_t FOOD_TYPE_MAX = 8;  // FoodType 1..8; a pet eats it when its diet has bit FoodType - 1
constexpr std::uint32_t CLASS_MASK_ROGUE = 1u << 3;
constexpr std::uint32_t CLASS_MASK_PLAYABLE = 0x5FF;  // CLASSMASK_ALL_PLAYABLE
}  // namespace UpkeepItem

// The ammo a ranged weapon fires: bows and crossbows arrows, guns bullets; 0 for none (thrown weapons, wands, none)
constexpr std::uint8_t AmmoFor(std::uint32_t weaponSubClass)
{
    using namespace UpkeepItem;
    if (weaponSubClass == SUBCLASS_WEAPON_BOW || weaponSubClass == SUBCLASS_WEAPON_CROSSBOW)
        return static_cast<std::uint8_t>(SUBCLASS_ARROW);
    return weaponSubClass == SUBCLASS_WEAPON_GUN ? static_cast<std::uint8_t>(SUBCLASS_BULLET) : 0;
}

constexpr std::size_t UPKEEP_CLASS_SLOTS = 12;  // class ids 1..11 (MAX_CLASSES)
constexpr std::size_t UPKEEP_RACE_SLOTS = 12;   // race ids 1..11 (RACE_DRAENEI + 1)

enum class UpkeepStock : std::uint8_t
{
    Food,
    Water,
    Ammo,
    Reagent,
    Poison,
    PetFood,
    Mount,
    Use,   // item use WI9b: potions, elixirs, flasks, scrolls and bandages demand lines (vendor offers only)
    Tool,  // professions WR5b: the profession tools vendors sell (UpkeepItemFacts::tool; vendor offers only)
    Count
};
constexpr std::size_t UPKEEP_STOCK_COUNT = static_cast<std::size_t>(UpkeepStock::Count);
constexpr std::array<std::string_view, UPKEEP_STOCK_COUNT> UPKEEP_STOCK_NAMES = {
    "food", "water", "ammo", "reagents", "poisons", "pet food", "mounts", "use items", "tools"};

// A bit per UpkeepStock (Count has none)
using StockMask = std::uint16_t;
static_assert(UPKEEP_STOCK_COUNT <= 16, "a stock mask holds every kind");

constexpr StockMask StockBit(UpkeepStock kind)
{
    return kind < UpkeepStock::Count ? static_cast<StockMask>(1u << static_cast<unsigned>(kind)) : StockMask(0);
}

// The core's Trainer::Type, in its order
enum class TrainerKind : std::uint8_t
{
    Class,
    Mount,
    Tradeskill,
    Pet,
    Count
};
constexpr std::size_t TRAINER_KIND_COUNT = static_cast<std::size_t>(TrainerKind::Count);
constexpr std::array<std::string_view, TRAINER_KIND_COUNT> TRAINER_KIND_NAMES = {"class", "mount", "tradeskill", "pet"};

// An item as the stock rules see it: an ItemTemplate's plain fields
struct UpkeepItemFacts
{
    std::uint32_t item{0};
    std::uint32_t itemClass{0};
    std::uint32_t subClass{0};
    std::uint32_t spellCategory{0};  // of Spells[0]
    std::uint32_t foodType{0};
    std::uint32_t allowableClass{0};
    std::uint32_t allowableRace{0};
    std::uint32_t buyPrice{0};  // copper for buyCount items
    std::uint32_t buyCount{1};
    std::uint32_t requiredLevel{0};
    std::uint32_t itemLevel{0};
    std::uint32_t requiredSkill{0};
    std::uint32_t requiredSkillRank{0};
    std::uint32_t requiredFaction{0};
    std::uint32_t requiredFactionRank{0};
    std::uint32_t ammoDamage{0};  // projectiles: AmmoDamageOf, as ItemUsageValue compares ammo
    bool tool{false};             // a profession tool (ProfessionRules::TOOLS, set by the gather): UpkeepStock::Tool
    bool recipe{false};           // of the tools, a profession's recipe item (class recipe, WR14b)
    bool restores{true};          // a food or drink restores health or mana (ItemUse::Restores, NE8a): a wine does not
};

// Ammo damage x 1000 as the stock and the item usage compare it: (Damage[0] min + max) x 1000 / 2, truncated
inline std::uint32_t AmmoDamageOf(float damageMin, float damageMax)
{
    return static_cast<std::uint32_t>((damageMin + damageMax) * 1000 / 2);
}

constexpr std::uint8_t DietBit(std::uint32_t foodType)
{
    return foodType && foodType <= UpkeepItem::FOOD_TYPE_MAX ? static_cast<std::uint8_t>(1u << (foodType - 1)) : 0;
}

// The stock kinds an item counts for, a bit per UpkeepStock; Reagent needs the class reagent list
// (UpkeepIndex::KindsOf). Food and water only when the item restores something (NE8a: a wine is no water)
constexpr StockMask StockKinds(UpkeepItemFacts const& item)
{
    using namespace UpkeepItem;
    StockMask kinds = 0;
    bool const consumable = item.itemClass == CLASS_CONSUMABLE;
    if (consumable && (item.subClass == SUBCLASS_FOOD || item.subClass == SUBCLASS_CONSUMABLE))
    {
        if (item.spellCategory == CATEGORY_FOOD && item.restores)
            kinds |= StockBit(UpkeepStock::Food);
        else if (item.spellCategory == CATEGORY_DRINK && item.restores)
            kinds |= StockBit(UpkeepStock::Water);
    }
    if (DietBit(item.foodType))
        kinds |= StockBit(UpkeepStock::PetFood);
    if (item.itemClass == CLASS_PROJECTILE && (item.subClass == SUBCLASS_ARROW || item.subClass == SUBCLASS_BULLET))
        kinds |= StockBit(UpkeepStock::Ammo);
    if (consumable && item.subClass == SUBCLASS_CONSUMABLE_OTHER &&
        (item.allowableClass & CLASS_MASK_PLAYABLE) == CLASS_MASK_ROGUE)
        kinds |= StockBit(UpkeepStock::Poison);
    if (item.itemClass == CLASS_MISC && item.subClass == SUBCLASS_MOUNT)
        kinds |= StockBit(UpkeepStock::Mount);
    return kinds;
}

// A vendor item demand may buy (item use WI9b): a potion, elixir, flask, scroll or bandage. Offers only: the
// snapshot's stock and StockKinds never count it (demand counts what the bags hold)
constexpr bool UseItemOffer(UpkeepItemFacts const& item)
{
    using namespace UpkeepItem;
    return item.itemClass == CLASS_CONSUMABLE &&
           (item.subClass == SUBCLASS_POTION || item.subClass == SUBCLASS_ELIXIR || item.subClass == SUBCLASS_FLASK ||
            item.subClass == SUBCLASS_SCROLL || item.subClass == SUBCLASS_BANDAGE);
}

// A Trainer::Spell's plain fields
struct TrainerSpell
{
    std::uint32_t spellId{0};
    std::uint32_t moneyCost{0};  // copper, the game's price
    std::uint32_t reqSkillLine{0};
    std::uint32_t reqSkillRank{0};
    std::array<std::uint32_t, 3> reqAbility{};
    std::uint8_t reqLevel{0};
    std::array<std::uint32_t, 3> teaches{};    // the spells its learn-spell effects teach (Judgement 10321 -> 20271)
    std::array<std::uint32_t, 3> reqSpells{};  // its spell_required rows (the bear spells -> Bear Form 5487)

    // Every spell the trainer wants the bot to know first (0 = an empty slot)
    std::array<std::uint32_t, 6> Required() const
    {
        return {reqAbility[0], reqAbility[1], reqAbility[2], reqSpells[0], reqSpells[1], reqSpells[2]};
    }

    bool operator==(TrainerSpell const& other) const = default;
};

// The class and race test of a trainer spell: a class mount's learn spell (13820) names no race of its own, only the
// mount it teaches (13819) does
template <typename Fits>
bool FitsTrainerSpell(TrainerSpell const& spell, Fits const& fits)
{
    return fits(spell.spellId) && std::all_of(spell.teaches.begin(), spell.teaches.end(),
                                              [&fits](std::uint32_t taught) { return !taught || fits(taught); });
}

// The core's test of a spell a trainer asks about (Trainer::GetDefaultSpellState): the bot has it or a higher rank of
// it. A bot given only the top rank of a talent ability has the lower ones too, and no trainer sells them to it
template <typename HasSpell, typename NextRank>
bool HasSpellOrHigherRank(std::uint32_t spellId, HasSpell const& hasSpell, NextRank const& nextRank)
{
    for (; spellId; spellId = nextRank(spellId))
        if (hasSpell(spellId))
            return true;
    return false;
}

// The core's Known state of a trainer spell (Trainer::GetDefaultSpellState): the bot has the spell itself, or it
// teaches spells and the bot has every one of them; the bot never has a learn spell, only what it teaches
template <typename HasSpell>
bool KnowsTrainerSpell(TrainerSpell const& spell, HasSpell const& hasSpell)
{
    if (hasSpell(spell.spellId))
        return true;
    bool teaches = false;
    for (std::uint32_t const taught : spell.teaches)
    {
        if (!taught)
            continue;
        if (!hasSpell(taught))
            return false;
        teaches = true;
    }
    return teaches;
}

// One core trainer (many creature entries share one); key = the lowest creature entry that uses it
struct TrainerFacts
{
    std::uint32_t key{0};
    TrainerKind kind{TrainerKind::Class};
    std::uint32_t requirement{0};  // the class for class trainers, the race (0 = any) for riding trainers
    std::vector<TrainerSpell> spells;
};

struct VendorItemFacts
{
    std::uint32_t vendorEntry{0};
    std::uint32_t item{0};
    std::uint32_t maxCount{0};  // 0 = unlimited
    std::uint32_t incrTime{0};
    std::uint32_t extendedCost{0};
    bool goldRequired{true};  // VendorItem::IsGoldRequired; false = sold for currency only
};

// The races that may learn a class or riding trainer spell, per class: FitsTrainerSpell over
// Player::IsSpellFitByClassAndRace (Player.cpp) for each race, taken at the gather; a class trainer's spell carries its
// own class only
struct SpellFit
{
    TrainerKind kind{TrainerKind::Class};
    std::uint32_t requirement{0};
    std::uint32_t spellId{0};
    std::array<std::uint32_t, UPKEEP_CLASS_SLOTS> races{};  // by class id: a bit per race id - 1
};

// A trainer spell that teaches a weapon skill line (WU15a: its learn-skill effect names a skill line of the weapon
// category), with the races per class that may learn it: Player::IsSpellFitByClassAndRace and the skill line's
// SkillRaceClassInfo, taken at the gather
struct WeaponSkillFacts
{
    std::uint32_t skill{0};
    std::uint32_t spellId{0};
    std::array<std::uint32_t, UPKEEP_CLASS_SLOTS> races{};  // by class id: a bit per race id - 1
};

struct ReagentUse
{
    std::uint32_t item{0};
    std::uint8_t cls{0};  // a class with a spell that uses it
};

// A spawn of a tameable beast (WU21b, §3.11): a creature template the core lets a hunter tame
// (CreatureTemplate::IsTameable(true)), of normal rank, whose own spells do not break the channel
// (Planner::BreaksTameChannel), spawned on a random-bot map outside a game event; the pet
// need names the nearest one of a wanted family at or below the hunter's level
struct TameableSpawn
{
    std::uint32_t map{0};
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
    std::uint32_t entry{0};
    std::uint8_t family{0};
    std::uint8_t maxLevel{0};
    bool exotic{false};  // Beast Mastery's aura tames it (CREATURE_TYPE_FLAG_TAMEABLE_EXOTIC)
};

// Plain copies of the core's stores, taken on the world thread; the worker reads only these
struct UpkeepGather
{
    std::vector<TrainerFacts> trainers;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> trainerEntries;  // creature entry, trainer key
    std::vector<VendorItemFacts> vendorItems;
    std::vector<UpkeepItemFacts> items;  // the vendors' items, once each
    std::vector<ReagentUse> reagents;
    std::vector<SpellFit> fits;                  // the class and riding trainers' spells
    std::vector<WeaponSkillFacts> weaponSkills;  // the tradeskill trainers' weapon skill spells
    std::vector<TameableSpawn> tameable;
    std::uint32_t emptyVendors{0};
    std::uint32_t missingItems{0};  // vendor rows whose item has no template
};

// The union of one trainer type and requirement's spells, sorted by spell id; a spell's position is its bit
struct TrainerList
{
    static constexpr std::size_t NOT_FOUND = std::numeric_limits<std::size_t>::max();

    TrainerKind kind{TrainerKind::Class};
    std::uint32_t requirement{0};
    std::vector<TrainerSpell> spells;
    // (taught spell, the position of a list spell that teaches it), sorted: a required ability such as Felsteed 5784
    // (Dreadsteed's) is taught by list spell 1710, so the rules read 1710's bit
    std::vector<std::pair<std::uint32_t, std::uint32_t>> taughtBy;
    // By position, then class id: a bit per race id - 1 that may learn the spell (class and riding lists only)
    std::vector<std::array<std::uint32_t, UPKEEP_CLASS_SLOTS>> fitRaces;
    // (position, required ability) for each ability neither on nor taught by the list, so a snapshot looks up only
    // these
    std::vector<std::pair<std::uint32_t, std::uint32_t>> offList;

    std::size_t Find(std::uint32_t spellId) const
    {
        auto const it =
            std::lower_bound(spells.begin(), spells.end(), spellId,
                             [](TrainerSpell const& spell, std::uint32_t id) { return spell.spellId < id; });
        return it != spells.end() && it->spellId == spellId ? static_cast<std::size_t>(it - spells.begin()) : NOT_FOUND;
    }

    // The position of the lowest list spell that teaches this spell, else NOT_FOUND
    std::size_t Teacher(std::uint32_t spellId) const
    {
        auto const it = std::lower_bound(taughtBy.begin(), taughtBy.end(), std::make_pair(spellId, std::uint32_t{0}));
        return it != taughtBy.end() && it->first == spellId ? static_cast<std::size_t>(it->second) : NOT_FOUND;
    }

    // FitsTrainerSpell for a player of this class and race (race and original race the same)
    bool Fits(std::size_t position, std::uint8_t cls, std::uint8_t race) const
    {
        return position < fitRaces.size() && cls < UPKEEP_CLASS_SLOTS && race && race < UPKEEP_RACE_SLOTS &&
               ((fitRaces[position][cls] >> (race - 1)) & 1u);
    }
};

struct UpkeepTrainer
{
    std::uint32_t key{0};
    TrainerKind kind{TrainerKind::Class};
    std::uint32_t requirement{0};
    std::uint32_t list{0};               // into UpkeepIndex::lists
    std::vector<std::uint32_t> entries;  // the creature entries that teach it, sorted
    std::vector<std::uint16_t> spells;   // the positions in its list it teaches, sorted
};

// A weapon skill the weapon masters teach (WU15a). Weapon masters are tradeskill trainers (the core's Trainer::Type, as
// every profession trainer): a trainer of that kind is one when it teaches a weapon skill spell, so a profession
// trainer's spells, merged into the same list, never become a weapon need
struct WeaponSkill
{
    std::uint32_t skill{0};  // the skill line
    std::uint32_t spellId{0};
    std::uint32_t moneyCost{0};  // copper, the game's price (the first master's terms)
    std::uint8_t reqLevel{0};
    std::array<std::uint32_t, UPKEEP_CLASS_SLOTS> races{};  // by class id: a bit per race id - 1 that may learn it
    std::vector<std::uint32_t> trainers;                    // the keys of the weapon masters that teach it, sorted

    bool Fits(std::uint8_t cls, std::uint8_t race) const
    {
        return cls < UPKEEP_CLASS_SLOTS && race && race < UPKEEP_RACE_SLOTS && ((races[cls] >> (race - 1)) & 1u);
    }
};

// One item at one vendor for one stock kind
struct VendorOffer
{
    std::uint32_t vendorEntry{0};
    std::uint32_t item{0};
    std::uint32_t buyPrice{0};  // copper per buyCount items, the game's price
    std::uint32_t buyCount{1};
    std::uint32_t requiredLevel{0};
    std::uint32_t itemLevel{0};
    std::uint32_t classMask{0};  // reagents: the classes whose spells use it; else the item's AllowableClass
    std::uint32_t raceMask{0};   // AllowableRace (mounts by race and faction)
    std::uint32_t requiredSkill{0};
    std::uint32_t requiredSkillRank{0};  // mounts: the riding rank
    std::uint32_t requiredFaction{0};
    std::uint32_t requiredFactionRank{0};
    std::uint32_t extendedCost{0};  // the vendor row's ItemExtendedCost: 0 = gold only, else currency on top
    std::uint8_t diet{0};           // pet food: its diet bit
    std::uint8_t subClass{0};       // the item's subclass (ammo: arrow 2, bullet 3)
    std::uint32_t damage{0};        // ammo: UpkeepItemFacts::ammoDamage
    bool recipe{false};             // a recipe item (UpkeepItemFacts::recipe): its standing is asked, not refused
    bool limited{false};            // the vendor restocks it (maxcount); stock is not tracked here

    // Payable in gold alone; the needs rules price only these (UpkeepNeedRules.h)
    bool GoldOnly() const { return extendedCost == 0; }

    // The copper for at least `units` items: whole lots of buyCount
    std::uint64_t PriceFor(std::uint32_t units) const
    {
        std::uint32_t const lot = std::max<std::uint32_t>(buyCount, 1);
        return static_cast<std::uint64_t>((units + lot - 1) / lot) * buyPrice;
    }
};

struct UpkeepStats
{
    std::array<std::uint32_t, TRAINER_KIND_COUNT> trainers{};
    std::array<std::uint32_t, TRAINER_KIND_COUNT> trainerSpells{};  // over the kind's lists
    std::array<std::uint32_t, UPKEEP_CLASS_SLOTS> classSpells{};    // the class list's size per class id
    std::array<std::uint32_t, UPKEEP_STOCK_COUNT> vendors{};        // distinct vendor entries per kind
    std::array<std::uint32_t, UPKEEP_STOCK_COUNT> items{};          // distinct items per kind
    std::array<std::uint32_t, UPKEEP_STOCK_COUNT> offers{};
    std::uint32_t trainerEntries{0};
    std::uint32_t duplicateTrainers{0};
    std::uint32_t orphanEntries{0};   // creature entries naming no gathered trainer
    std::uint32_t spellConflicts{0};  // a spell two trainers of one list teach at different terms; the first is kept
    std::uint32_t reagentItems{0};
    std::uint32_t weaponSkills{0};
    std::uint32_t weaponMasters{0};  // tradeskill trainers that teach a weapon skill
    std::uint32_t tameableSpawns{0};
    std::uint32_t tameableEntries{0};
    std::uint32_t currencyOnly{0};  // vendor rows sold for currency only: skipped
    std::uint32_t unknownItems{0};
    std::uint32_t emptyVendors{0};
    std::uint32_t missingItems{0};
    std::uint32_t gatherMs{0};
    std::uint32_t buildMs{0};
    std::size_t estimatedBytes{0};
};

class UpkeepIndex
{
public:
    std::uint32_t version{0};             // set by the publisher; a snapshot's bit sets name the index they align to
    std::vector<TrainerList> lists;       // by kind, then requirement
    std::vector<UpkeepTrainer> trainers;  // by key
    std::array<std::vector<VendorOffer>, UPKEEP_STOCK_COUNT> offers;      // by required level, item, vendor
    std::vector<std::pair<std::uint32_t, std::uint32_t>> reagentClasses;  // item, class mask; by item
    std::vector<WeaponSkill> weaponSkills;                                // by skill line
    // (spell, trainer key) of every tradeskill trainer's spell, sorted: who teaches a profession's rank or recipe
    std::vector<std::pair<std::uint32_t, std::uint32_t>> tradeskillTeachers;
    // (taught spell, the tradeskill list spell that teaches it), sorted: a rank is sold as a learn spell (Apprentice
    // Alchemy 2259 as 2275)
    std::vector<std::pair<std::uint32_t, std::uint32_t>> tradeskillTaught;
    std::vector<TameableSpawn> tameable;  // by map, entry and place
    UpkeepStats stats;

    static UpkeepIndex Build(UpkeepGather&& input)
    {
        UpkeepIndex index;
        index.stats.emptyVendors = input.emptyVendors;
        index.stats.missingItems = input.missingItems;
        index.BuildTrainers(input);
        index.BuildWeapons(input);
        index.BuildFits(input);
        index.BuildReagents(input);
        index.BuildOffers(input);
        index.BuildTameable(input);
        index.stats.estimatedBytes = index.ApproxBytes();
        return index;
    }

    TrainerList const* List(TrainerKind kind, std::uint32_t requirement) const
    {
        auto const it = std::lower_bound(lists.begin(), lists.end(), std::make_pair(kind, requirement),
                                         [](TrainerList const& list, std::pair<TrainerKind, std::uint32_t> const& key)
                                         { return std::make_pair(list.kind, list.requirement) < key; });
        return it != lists.end() && it->kind == kind && it->requirement == requirement ? &*it : nullptr;
    }

    TrainerList const* ClassList(std::uint8_t cls) const { return List(TrainerKind::Class, cls); }

    // Riding trainers name a race or none (any race)
    TrainerList const* RidingList(std::uint8_t race) const
    {
        TrainerList const* list = List(TrainerKind::Mount, race);
        return list ? list : List(TrainerKind::Mount, 0);
    }

    // The tameable spawns on a map, as a range of tameable
    std::pair<std::vector<TameableSpawn>::const_iterator, std::vector<TameableSpawn>::const_iterator> TameableOn(
        std::uint32_t map) const
    {
        auto const first =
            std::lower_bound(tameable.begin(), tameable.end(), map,
                             [](TameableSpawn const& spawn, std::uint32_t id) { return spawn.map < id; });
        auto const last = std::upper_bound(first, tameable.end(), map,
                                           [](std::uint32_t id, TameableSpawn const& spawn) { return id < spawn.map; });
        return {first, last};
    }

    // A tame target (WU21d): an entry the index keeps on that map (normal rank, no spell that breaks the channel,
    // several spawns), as the tame stop picks a live beast
    bool TameTarget(std::uint32_t map, std::uint32_t entry) const
    {
        auto const [first, last] = TameableOn(map);
        auto const it = std::lower_bound(first, last, entry,
                                         [](TameableSpawn const& spawn, std::uint32_t id) { return spawn.entry < id; });
        return it != last && it->entry == entry;
    }

    WeaponSkill const* Weapon(std::uint32_t skill) const
    {
        auto const it = std::lower_bound(weaponSkills.begin(), weaponSkills.end(), skill,
                                         [](WeaponSkill const& weapon, std::uint32_t id) { return weapon.skill < id; });
        return it != weaponSkills.end() && it->skill == skill ? &*it : nullptr;
    }

    // The lowest tradeskill trainer key that teaches the spell (a profession's rank spell, found by the skill line
    // ladder), 0 when none does
    std::uint32_t TradeskillTrainer(std::uint32_t spellId) const
    {
        auto const it = std::lower_bound(tradeskillTeachers.begin(), tradeskillTeachers.end(),
                                         std::make_pair(spellId, std::uint32_t{0}));
        return it != tradeskillTeachers.end() && it->first == spellId ? it->second : 0;
    }

    // The tradeskill trainer spell that gives this spell: itself when a trainer lists it, else the lowest list spell
    // that teaches it; 0 when no tradeskill trainer gives it
    std::uint32_t TradeskillSpell(std::uint32_t spellId) const
    {
        if (TradeskillTrainer(spellId))
            return spellId;
        auto const it = std::lower_bound(tradeskillTaught.begin(), tradeskillTaught.end(),
                                         std::make_pair(spellId, std::uint32_t{0}));
        return it != tradeskillTaught.end() && it->first == spellId ? it->second : 0;
    }

    // The skill rank the lowest tradeskill trainer's row for this spell asks of the learner (its ReqSkillRank), 0 when
    // no tradeskill trainer lists the spell or the row asks none
    std::uint32_t TradeskillRank(std::uint32_t spellId) const
    {
        std::uint32_t const key = TradeskillTrainer(spellId);
        if (!key)
            return 0;
        auto const trainer =
            std::lower_bound(trainers.begin(), trainers.end(), key,
                             [](UpkeepTrainer const& entry, std::uint32_t id) { return entry.key < id; });
        if (trainer == trainers.end() || trainer->key != key || trainer->list >= lists.size())
            return 0;
        TrainerList const& list = lists[trainer->list];
        std::size_t const position = list.Find(spellId);
        return position != TrainerList::NOT_FOUND ? list.spells[position].reqSkillRank : 0;
    }

    // A trainer key that teaches a weapon skill: a weapon master, not a profession trainer
    bool WeaponMaster(std::uint32_t key) const
    {
        for (WeaponSkill const& weapon : weaponSkills)
            if (std::binary_search(weapon.trainers.begin(), weapon.trainers.end(), key))
                return true;
        return false;
    }

    std::uint32_t ReagentClassMask(std::uint32_t item) const
    {
        auto const it = std::lower_bound(reagentClasses.begin(), reagentClasses.end(), item,
                                         [](std::pair<std::uint32_t, std::uint32_t> const& entry, std::uint32_t id)
                                         { return entry.first < id; });
        return it != reagentClasses.end() && it->first == item ? it->second : 0;
    }

    // StockKinds plus Reagent when a spell of the class uses the item
    StockMask KindsOf(UpkeepItemFacts const& item, std::uint8_t cls) const
    {
        StockMask kinds = StockKinds(item);
        if (cls && (ReagentClassMask(item.item) & ClassBit(cls)))
            kinds |= StockBit(UpkeepStock::Reagent);
        return kinds;
    }

    std::vector<VendorOffer> const& Offers(UpkeepStock kind) const { return offers[static_cast<std::size_t>(kind)]; }

    std::size_t ApproxBytes() const
    {
        std::size_t bytes = sizeof(UpkeepIndex) + lists.capacity() * sizeof(TrainerList) +
                            trainers.capacity() * sizeof(UpkeepTrainer) +
                            reagentClasses.capacity() * sizeof(std::pair<std::uint32_t, std::uint32_t>) +
                            (tradeskillTeachers.capacity() + tradeskillTaught.capacity()) *
                                sizeof(std::pair<std::uint32_t, std::uint32_t>);
        for (TrainerList const& list : lists)
            bytes +=
                list.spells.capacity() * sizeof(TrainerSpell) +
                (list.taughtBy.capacity() + list.offList.capacity()) * sizeof(std::pair<std::uint32_t, std::uint32_t>) +
                list.fitRaces.capacity() * sizeof(std::array<std::uint32_t, UPKEEP_CLASS_SLOTS>);
        for (UpkeepTrainer const& trainer : trainers)
            bytes +=
                trainer.entries.capacity() * sizeof(std::uint32_t) + trainer.spells.capacity() * sizeof(std::uint16_t);
        for (std::vector<VendorOffer> const& kind : offers)
            bytes += kind.capacity() * sizeof(VendorOffer);
        bytes += weaponSkills.capacity() * sizeof(WeaponSkill);
        for (WeaponSkill const& weapon : weaponSkills)
            bytes += weapon.trainers.capacity() * sizeof(std::uint32_t);
        bytes += tameable.capacity() * sizeof(TameableSpawn);
        return bytes;
    }

    static constexpr std::uint32_t ClassBit(std::uint8_t cls) { return cls ? 1u << (cls - 1) : 0; }

private:
    void BuildTrainers(UpkeepGather& input)
    {
        std::stable_sort(input.trainers.begin(), input.trainers.end(),
                         [](TrainerFacts const& a, TrainerFacts const& b) { return a.key < b.key; });
        std::vector<TrainerFacts> unique;
        unique.reserve(input.trainers.size());
        for (TrainerFacts& facts : input.trainers)
        {
            if (!unique.empty() && unique.back().key == facts.key)
            {
                ++stats.duplicateTrainers;
                continue;
            }
            if (facts.kind < TrainerKind::Count)
                unique.push_back(std::move(facts));
        }

        // The lists: every spell of the type and requirement, the first trainer's terms kept (trainers by key)
        std::vector<std::pair<std::pair<TrainerKind, std::uint32_t>, TrainerSpell>> all;
        for (TrainerFacts const& facts : unique)
            for (TrainerSpell const& spell : facts.spells)
                all.push_back({{facts.kind, facts.requirement}, spell});
        std::stable_sort(all.begin(), all.end(), [](auto const& a, auto const& b)
                         { return std::tie(a.first, a.second.spellId) < std::tie(b.first, b.second.spellId); });
        for (std::size_t i = 0; i < all.size(); ++i)
        {
            if (lists.empty() || lists.back().kind != all[i].first.first ||
                lists.back().requirement != all[i].first.second)
                lists.push_back({all[i].first.first, all[i].first.second, {}, {}, {}, {}});
            std::vector<TrainerSpell>& spells = lists.back().spells;
            if (!spells.empty() && spells.back().spellId == all[i].second.spellId)
            {
                if (!(spells.back() == all[i].second))
                    ++stats.spellConflicts;
                continue;
            }
            spells.push_back(all[i].second);
        }
        for (TrainerList& list : lists)
        {
            list.spells.shrink_to_fit();
            for (std::size_t position = 0; position < list.spells.size(); ++position)
                for (std::uint32_t const taught : list.spells[position].teaches)
                    if (taught)
                        list.taughtBy.emplace_back(taught, static_cast<std::uint32_t>(position));
            std::sort(list.taughtBy.begin(), list.taughtBy.end());
            list.taughtBy.shrink_to_fit();
            for (std::size_t position = 0; position < list.spells.size(); ++position)
                for (std::uint32_t const ability : list.spells[position].Required())
                    if (ability && list.Find(ability) == TrainerList::NOT_FOUND &&
                        list.Teacher(ability) == TrainerList::NOT_FOUND)
                        list.offList.emplace_back(static_cast<std::uint32_t>(position), ability);
            list.offList.shrink_to_fit();
            stats.trainerSpells[static_cast<std::size_t>(list.kind)] += static_cast<std::uint32_t>(list.spells.size());
            if (list.kind == TrainerKind::Class && list.requirement < UPKEEP_CLASS_SLOTS)
                stats.classSpells[list.requirement] = static_cast<std::uint32_t>(list.spells.size());
        }

        std::sort(input.trainerEntries.begin(), input.trainerEntries.end(), [](auto const& a, auto const& b)
                  { return std::tie(a.second, a.first) < std::tie(b.second, b.first); });
        input.trainerEntries.erase(std::unique(input.trainerEntries.begin(), input.trainerEntries.end()),
                                   input.trainerEntries.end());
        std::size_t next = 0;
        trainers.reserve(unique.size());
        for (TrainerFacts const& facts : unique)
        {
            UpkeepTrainer trainer;
            trainer.key = facts.key;
            trainer.kind = facts.kind;
            trainer.requirement = facts.requirement;
            TrainerList const* list = List(facts.kind, facts.requirement);
            trainer.list = list ? static_cast<std::uint32_t>(list - lists.data()) : 0;
            for (TrainerSpell const& spell : facts.spells)
                if (std::size_t const position = list ? list->Find(spell.spellId) : TrainerList::NOT_FOUND;
                    position != TrainerList::NOT_FOUND)
                    trainer.spells.push_back(static_cast<std::uint16_t>(position));
            std::sort(trainer.spells.begin(), trainer.spells.end());
            trainer.spells.erase(std::unique(trainer.spells.begin(), trainer.spells.end()), trainer.spells.end());
            while (next < input.trainerEntries.size() && input.trainerEntries[next].second < facts.key)
            {
                ++stats.orphanEntries;
                ++next;
            }
            for (; next < input.trainerEntries.size() && input.trainerEntries[next].second == facts.key; ++next)
                trainer.entries.push_back(input.trainerEntries[next].first);
            std::sort(trainer.entries.begin(), trainer.entries.end());
            stats.trainerEntries += static_cast<std::uint32_t>(trainer.entries.size());
            if (trainer.kind == TrainerKind::Tradeskill && list)
                for (std::uint16_t const position : trainer.spells)
                {
                    TrainerSpell const& sold = list->spells[position];
                    tradeskillTeachers.emplace_back(sold.spellId, trainer.key);
                    for (std::uint32_t const taught : sold.teaches)
                        if (taught)
                            tradeskillTaught.emplace_back(taught, sold.spellId);
                }
            ++stats.trainers[static_cast<std::size_t>(trainer.kind)];
            trainers.push_back(std::move(trainer));
        }
        std::sort(tradeskillTeachers.begin(), tradeskillTeachers.end());
        tradeskillTeachers.shrink_to_fit();
        std::sort(tradeskillTaught.begin(), tradeskillTaught.end());
        tradeskillTaught.erase(std::unique(tradeskillTaught.begin(), tradeskillTaught.end()), tradeskillTaught.end());
        tradeskillTaught.shrink_to_fit();
        stats.orphanEntries += static_cast<std::uint32_t>(input.trainerEntries.size() - next);
    }

    // The weapon skills (built after the trainers): each gathered weapon spell, once per skill line (the lowest spell),
    // with every tradeskill trainer whose list position of it the trainer teaches; a spell no trainer teaches is none
    void BuildWeapons(UpkeepGather& input)
    {
        std::sort(input.weaponSkills.begin(), input.weaponSkills.end(),
                  [](WeaponSkillFacts const& a, WeaponSkillFacts const& b)
                  { return std::tie(a.skill, a.spellId) < std::tie(b.skill, b.spellId); });
        std::vector<std::uint32_t> masters;
        for (WeaponSkillFacts const& facts : input.weaponSkills)
        {
            if (!facts.skill || (!weaponSkills.empty() && weaponSkills.back().skill == facts.skill))
                continue;
            WeaponSkill weapon;
            weapon.skill = facts.skill;
            weapon.spellId = facts.spellId;
            weapon.races = facts.races;
            for (UpkeepTrainer const& trainer : trainers)
            {
                if (trainer.kind != TrainerKind::Tradeskill || trainer.list >= lists.size())
                    continue;
                TrainerList const& list = lists[trainer.list];
                std::size_t const position = list.Find(facts.spellId);
                if (position == TrainerList::NOT_FOUND ||
                    !std::binary_search(trainer.spells.begin(), trainer.spells.end(),
                                        static_cast<std::uint16_t>(position)))
                    continue;
                if (weapon.trainers.empty())
                {
                    weapon.moneyCost = list.spells[position].moneyCost;
                    weapon.reqLevel = list.spells[position].reqLevel;
                }
                weapon.trainers.push_back(trainer.key);
                masters.push_back(trainer.key);
            }
            if (weapon.trainers.empty())
                continue;
            std::sort(weapon.trainers.begin(), weapon.trainers.end());
            weaponSkills.push_back(std::move(weapon));
        }
        std::sort(masters.begin(), masters.end());
        masters.erase(std::unique(masters.begin(), masters.end()), masters.end());
        stats.weaponSkills = static_cast<std::uint32_t>(weaponSkills.size());
        stats.weaponMasters = static_cast<std::uint32_t>(masters.size());
    }

    // The tameable spawns by map, entry and place (TameableOn), each spawn once
    void BuildTameable(UpkeepGather& input)
    {
        auto const key = [](TameableSpawn const& s) { return std::tie(s.map, s.entry, s.x, s.y, s.z); };
        std::sort(input.tameable.begin(), input.tameable.end(),
                  [&key](TameableSpawn const& a, TameableSpawn const& b) { return key(a) < key(b); });
        input.tameable.erase(
            std::unique(input.tameable.begin(), input.tameable.end(),
                        [&key](TameableSpawn const& a, TameableSpawn const& b) { return key(a) == key(b); }),
            input.tameable.end());
        tameable = std::move(input.tameable);
        std::vector<std::uint32_t> entries;
        entries.reserve(tameable.size());
        for (TameableSpawn const& spawn : tameable)
            entries.push_back(spawn.entry);
        std::sort(entries.begin(), entries.end());
        stats.tameableSpawns = static_cast<std::uint32_t>(tameable.size());
        stats.tameableEntries =
            static_cast<std::uint32_t>(std::unique(entries.begin(), entries.end()) - entries.begin());
    }

    // Each list spell's fit from the gather; a list without fits (tradeskill, pet) keeps none
    void BuildFits(UpkeepGather& input)
    {
        auto const key = [](SpellFit const& fit) { return std::tie(fit.kind, fit.requirement, fit.spellId); };
        auto const less = [&key](SpellFit const& a, SpellFit const& b) { return key(a) < key(b); };
        std::sort(input.fits.begin(), input.fits.end(), less);
        for (TrainerList& list : lists)
            for (std::size_t position = 0; position < list.spells.size(); ++position)
            {
                SpellFit const probe{list.kind, list.requirement, list.spells[position].spellId, {}};
                auto const it = std::lower_bound(input.fits.begin(), input.fits.end(), probe, less);
                if (it == input.fits.end() || key(*it) != key(probe))
                    continue;
                if (list.fitRaces.empty())
                    list.fitRaces.resize(list.spells.size());
                list.fitRaces[position] = it->races;
            }
    }

    void BuildReagents(UpkeepGather const& input)
    {
        std::vector<std::pair<std::uint32_t, std::uint32_t>> uses;
        uses.reserve(input.reagents.size());
        for (ReagentUse const& use : input.reagents)
            if (use.item && use.cls && use.cls < UPKEEP_CLASS_SLOTS)
                uses.push_back({use.item, ClassBit(use.cls)});
        std::sort(uses.begin(), uses.end());
        for (auto const& [item, mask] : uses)
            if (!reagentClasses.empty() && reagentClasses.back().first == item)
                reagentClasses.back().second |= mask;
            else
                reagentClasses.push_back({item, mask});
        reagentClasses.shrink_to_fit();
        stats.reagentItems = static_cast<std::uint32_t>(reagentClasses.size());
    }

    void BuildOffers(UpkeepGather const& input)
    {
        std::unordered_map<std::uint32_t, UpkeepItemFacts const*> items;
        items.reserve(input.items.size());
        for (UpkeepItemFacts const& item : input.items)
            items.emplace(item.item, &item);
        for (VendorItemFacts const& sold : input.vendorItems)
        {
            auto const found = items.find(sold.item);
            if (found == items.end())
            {
                ++stats.unknownItems;
                continue;
            }
            UpkeepItemFacts const& item = *found->second;
            std::uint32_t const reagentMask = ReagentClassMask(item.item);
            StockMask kinds = StockKinds(item);
            if (reagentMask)
                kinds |= StockBit(UpkeepStock::Reagent);
            if (UseItemOffer(item))
                kinds |= StockBit(UpkeepStock::Use);
            if (item.tool)
                kinds |= StockBit(UpkeepStock::Tool);
            if (!kinds)
                continue;
            if (!sold.goldRequired)
            {
                ++stats.currencyOnly;
                continue;
            }
            for (std::size_t kind = 0; kind < UPKEEP_STOCK_COUNT; ++kind)
            {
                if (!(kinds & StockBit(static_cast<UpkeepStock>(kind))))
                    continue;
                VendorOffer offer;
                offer.vendorEntry = sold.vendorEntry;
                offer.item = item.item;
                offer.buyPrice = item.buyPrice;
                offer.buyCount = std::max<std::uint32_t>(item.buyCount, 1);
                offer.requiredLevel = item.requiredLevel;
                offer.itemLevel = item.itemLevel;
                offer.classMask =
                    static_cast<UpkeepStock>(kind) == UpkeepStock::Reagent ? reagentMask : item.allowableClass;
                offer.raceMask = item.allowableRace;
                offer.requiredSkill = item.requiredSkill;
                offer.requiredSkillRank = item.requiredSkillRank;
                offer.requiredFaction = item.requiredFaction;
                offer.requiredFactionRank = item.requiredFactionRank;
                offer.diet = DietBit(item.foodType);
                offer.subClass = static_cast<std::uint8_t>(item.subClass);
                offer.damage = item.ammoDamage;
                offer.recipe = item.recipe;
                offer.limited = sold.maxCount != 0;
                offer.extendedCost = sold.extendedCost;
                offers[kind].push_back(offer);
            }
        }
        for (std::size_t kind = 0; kind < UPKEEP_STOCK_COUNT; ++kind)
        {
            std::vector<VendorOffer>& list = offers[kind];
            auto const order = [](VendorOffer const& offer)
            { return std::make_tuple(offer.requiredLevel, offer.item, offer.vendorEntry); };
            std::stable_sort(list.begin(), list.end(),
                             [&order](VendorOffer const& a, VendorOffer const& b) { return order(a) < order(b); });
            list.erase(std::unique(list.begin(), list.end(), [](VendorOffer const& a, VendorOffer const& b)
                                   { return a.item == b.item && a.vendorEntry == b.vendorEntry; }),
                       list.end());
            list.shrink_to_fit();
            std::vector<std::uint32_t> vendors;
            std::vector<std::uint32_t> itemIds;
            for (VendorOffer const& offer : list)
            {
                vendors.push_back(offer.vendorEntry);
                itemIds.push_back(offer.item);
            }
            for (std::vector<std::uint32_t>* ids : {&vendors, &itemIds})
            {
                std::sort(ids->begin(), ids->end());
                ids->erase(std::unique(ids->begin(), ids->end()), ids->end());
            }
            stats.vendors[kind] = static_cast<std::uint32_t>(vendors.size());
            stats.items[kind] = static_cast<std::uint32_t>(itemIds.size());
            stats.offers[kind] = static_cast<std::uint32_t>(list.size());
        }
    }
};

// Bit sets over a trainer list's positions (Snapshot::knownClassSpells, knownRidingSpells)
constexpr std::size_t BITS_PER_WORD = 64;

inline std::vector<std::uint64_t> SpellBits(std::size_t spells)
{
    return std::vector<std::uint64_t>((spells + BITS_PER_WORD - 1) / BITS_PER_WORD, 0);
}

inline void SetSpellBit(std::vector<std::uint64_t>& bits, std::size_t position)
{
    if (position / BITS_PER_WORD < bits.size())
        bits[position / BITS_PER_WORD] |= std::uint64_t{1} << (position % BITS_PER_WORD);
}

inline bool HasSpellBit(std::vector<std::uint64_t> const& bits, std::size_t position)
{
    return position / BITS_PER_WORD < bits.size() &&
           (bits[position / BITS_PER_WORD] >> (position % BITS_PER_WORD)) & 1u;
}

// Snapshot::offListMetClassSpells over a class list: bit i when every ability spell i needs that is neither on nor
// taught by the list nor on the riding list is known; only the list's precomputed off-list abilities are looked up
template <typename HasSpell>
std::vector<std::uint64_t> OffListMet(TrainerList const& list, TrainerList const* riding, HasSpell const& hasSpell)
{
    std::vector<std::uint64_t> unmet = SpellBits(list.spells.size());
    for (auto const& [position, ability] : list.offList)
        if ((!riding || riding->Find(ability) == TrainerList::NOT_FOUND) && !hasSpell(ability))
            SetSpellBit(unmet, position);
    std::vector<std::uint64_t> met = SpellBits(list.spells.size());
    for (std::size_t position = 0; position < list.spells.size(); ++position)
        if (!HasSpellBit(unmet, position))
            SetSpellBit(met, position);
    return met;
}
}  // namespace Planner

#endif
