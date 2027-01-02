/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PLANNERSNAPSHOT_H
#define _PLAYERBOT_PLANNERSNAPSHOT_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "ClassReagentTypes.h"
#include "PlaceMemoryState.h"
#include "ProfessionRules.h"
#include "RecipeTermTypes.h"
#include "RouteRules.h"
#include "StrengthTypes.h"
#include "TraitRules.h"
#include "WorldTravelTypes.h"

// The bot as the planner sees it (PlannerPool.h): Planner::Snapshot and the plain types it holds. The
// snapshot contract: a step that gives the planner a new fact adds its field here.
namespace Planner
{
// A client's quest log. Only the route's room rules count with it, for a snapshot without noLogLimit (WQ40)
constexpr std::size_t QUEST_LOG_SLOTS = 25;
constexpr std::size_t QUEST_COUNTERS = 4;
constexpr std::size_t QUEST_ITEMS = 6;    // the core's item objectives per quest
constexpr std::size_t QUEST_FETCHES = 4;  // and the ItemDrop items a use waits for (QuestFetchRules.h)
constexpr std::size_t TAXI_WORDS = 14;    // PlayerTaxi's mask

struct Place
{
    std::uint32_t map{0};
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
};

struct QuestSlot
{
    std::uint32_t quest{0};
    std::uint32_t state{0};  // the quest log slot's state flags
    std::array<std::uint16_t, QUEST_COUNTERS> counters{};
    // held for the quest's item objectives (the quest status's counts), then for its fetches (1: nothing to fetch)
    std::array<std::uint16_t, QUEST_ITEMS + QUEST_FETCHES> items{};
    bool explored{false};  // the quest status's explore credit is done
};

struct Skill
{
    std::uint16_t id{0};
    std::uint16_t value{0};
    std::uint16_t max{0};
};

// The skills a snapshot carries (FillSnapshot reads exactly these, the core's SkillType ids): riding, the
// professions, then lockpicking (a locked quest chest asks it). One the snapshot lacks is at 0
constexpr std::array<std::uint16_t, 16> SNAPSHOT_SKILLS = {762, 129, 185, 356, 171, 164, 333, 202,
                                                           182, 773, 755, 165, 186, 393, 197, 633};

// One rung of a profession's rank ladder as the needs read it (RecipeIndex::Rung, the ones a trainer teaches)
struct ProfessionRung
{
    std::uint16_t skill{0};
    std::uint32_t spell{0};
    std::uint32_t cap{0};
    std::uint32_t copper{0};
    std::uint32_t reqSkill{0};
    std::uint32_t reqLevel{0};
};

// A profession material the bot holds (professions WR11, FillUpkeep): a trade good, reagent, gem, recipe item or a
// hand-in of a quest that teaches (WPC7e), its units in the bags and in the bank; a worn piece is none
struct MaterialHeld
{
    std::uint32_t item{0};
    std::uint32_t bags{0};
    std::uint32_t bank{0};
};

// A weapon the bot wields or carries, by the weapon skill line it needs (upkeep WU15a)
struct OwnedWeapon
{
    std::uint16_t skill{0};
    bool known{false};  // the skill's value is above 0: Player::CanUseItem's weapon test passes
};

// A carried item that counts for an upkeep stock kind (upkeep plan WU2, UpkeepIndex.h)
struct StockItem
{
    std::uint32_t item{0};
    std::uint32_t count{0};
    std::uint16_t kinds{0};    // a bit per UpkeepStock (StockMask)
    std::uint8_t diet{0};      // the pet food bit (FoodType - 1); 0 = no pet eats it
    std::uint8_t subClass{0};  // the item's subclass: ammo counts only the ranged weapon's (arrow 2, bullet 3)
    std::uint32_t damage{0};   // ammo: its damage x 1000 as the item usage compares it (UpkeepItemFacts::ammoDamage)
    std::uint32_t lot{1};      // the item's vendor lot (BuyCount): the stock rule keeps a lot less one above the target
};

struct Goal
{
    std::uint32_t kind{0};
    std::uint32_t target{0};
    std::uint32_t startedMs{0};
};

// The bot as the planner sees it (WT.11), filled on its map thread; plain data, a few KB
struct Snapshot
{
    std::uint64_t bot{0};  // the guid's raw value
    std::uint32_t stateVersion{0};
    std::uint32_t takenMs{0};
    std::uint8_t level{0};
    std::uint8_t race{0};
    std::uint8_t cls{0};
    std::uint8_t team{0};  // 0 Alliance, 1 Horde
    std::uint32_t xp{0};
    Place position;
    std::uint32_t zone{0};
    std::uint32_t area{0};
    std::uint32_t money{0};
    std::uint16_t bagSlots{0};  // general slots: the backpack and plain bags
    std::uint16_t bagFree{0};
    bool unarmed{false};  // no weapon in the main hand: no creature stop (WPC10)
    std::uint8_t durabilityPercent{100};
    std::uint8_t lowestDurabilityPercent{100};  // the most worn equipped item
    std::uint8_t brokenItems{0};                // equipped items at durability 0
    std::uint32_t repairCost{0};                // copper to repair every worn item, the core's formula, no discount
    std::uint32_t repairCheapest{0};            // copper for the cheapest worn item (RepairLevel's money test)
    std::vector<Skill> skills;                  // riding and the professions the bot has
    std::vector<QuestSlot> quests;
    bool noLogLimit{false};  // the log has no limit (questing WQ40, Player::HasUnlimitedQuestLog): no rule for room
    std::vector<std::uint32_t> rewardedQuests;  // sorted
    // The game's answer (questing WQ41a, decision WQ.47): the quests of the index the core's CanTakeQuest lets the
    // bot take now, sorted; filled by FillTakeable on the bot's map thread, empty in a snapshot built without it
    std::vector<std::uint32_t> takeable;
    // WPC44a: of takeable, the quests that ask only for items and whose items the bags hold (Take::Supplied), sorted;
    // filled by FillSupplied on the bot's map thread
    std::vector<std::uint32_t> supplied;
    // WPC45a: the quest the last plan's skill path does next, ready to be done (CraftQuestOf); 0: none. It counts as
    // yellow at every level (Take::ColourOf), and a quest that teaches a specialisation is taken as this one only
    std::uint32_t craftQuest{0};
    float craftMinutes{0.0f};  // WPC45b: the minutes it may still cost (SkillPath::PathQuest::minutes)
    // questing-2 QS5 (d): the quests of the log and of takeable whose best reward item closes lag on its slot, with
    // the lag in tenths of a weighted level (strength SG9, Strength::ClosedLag), sorted by quest; filled by
    // FillUpgrades on the bot's map thread (the planner's threads score no item), empty in a snapshot built without it
    std::vector<std::pair<std::uint32_t, std::uint32_t>> upgrades;
    // questing-4 QU12: the same quests whose chain pays an upgrade further on, with Take::ChainUpgrade's tenths, sorted
    // by quest; filled with upgrades
    std::vector<std::pair<std::uint32_t, std::uint32_t>> chainUpgrades;
    bool hasHearthstone{false};
    Place hearth;
    std::uint32_t hearthCooldownMs{0};
    std::array<std::uint32_t, TAXI_WORDS> taxiMask{};
    std::optional<TraitRules::BotTraits> traits;
    float runSpeed{0.0f};
    bool mounted{false};
    std::uint8_t groupSize{0};  // 0 = no group
    // Groups and guilds WS3a: the bot's learned worth in hundredths (Awareness::WorthHundredths; 0 unknown: the login
    // prior) and its health in percent, its fight strength's inputs (EliteQuest::Fighter)
    std::uint32_t worthHundredths{0};
    std::uint8_t healthPct{100};
    // The live group purpose the bot serves (groups and guilds WS1a: its group's, or its own as an asker alone): kind
    // and state as GroupPurposeRules' numbers; asked: the bot asked for it; its asker and meeting place (WS12d: a
    // Gathering purpose's own Join goes there)
    bool purpose{false};
    std::uint8_t purposeKind{0};
    std::uint8_t purposeState{0};
    bool purposeAsked{false};
    std::uint32_t purposeAsker{0};
    std::uint32_t purposeTarget{0};  // its kind's target (an objective's zone)
    Place purposePlace;
    // The own side's capital spots while the bot asks and its step is city (WS12e); empty otherwise
    std::vector<Place> cities;
    std::uint32_t sickMs{0};        // resurrection sickness left at takenMs (upkeep WU16); 0 = not sick
    bool sickErrandOpen{false};     // sick, and recover handed the bot over: restored on a clear point (NR3)
    std::optional<Place> sickRest;  // NR3: where a sick bot rests: a clear point (its own, or recover's FindSafePoint)
    Goal currentGoal;               // WT16 fills the goals
    // What the upkeep needs rules read (upkeep plan WU2, FillUpkeep in PlannerUpkeep.cpp)
    std::vector<StockItem> stock;  // the backpack and every bag, one entry per item id
    std::uint8_t petDiet{0};       // the hunter pet's diet (bit FoodType - 1); 0 = unknown
    // The hunter's pet (WU21b): a current pet, summoned or not (dismissed or dead: PetStable::CurrentPet), or the
    // unslotted one; any of them makes the core's Tame Beast tame nothing
    bool hasPet{false};
    std::uint8_t petFamily{0};  // its creature family; 0 = unknown
    std::uint8_t petLevel{0};
    bool knowsTameBeast{false};                       // Tame Beast (1515)
    bool tamesExotic{false};                          // Player::CanTameExoticPets: Beast Mastery's aura
    bool stableFree{false};                           // a bought stable slot is empty (WU21c)
    std::uint32_t stableSlotPrice{0};                 // the next slot's price; 0 = every slot bought
    std::uint8_t ammoSubClass{0};                     // the equipped ranged weapon's ammo: arrow 2, bullet 3; 0 = none
    std::uint32_t ammoDamage{0};                      // the equipped ammo's (PLAYER_AMMO_ID) damage x 1000; 0 = none
    std::uint32_t upkeepVersion{0};                   // the upkeep index the bit sets align to; 0 = none yet
    std::vector<std::uint64_t> knownClassSpells;      // bit i: the class trainer list's spell i is known
    std::vector<std::uint64_t> knownRidingSpells;     // the same over the riding trainer list
    std::vector<std::uint64_t> canLearnClassSpells;   // bit i: the class list's spell i fits the bot's class and race
    std::vector<std::uint64_t> canLearnRidingSpells;  // the same over the riding trainer list
    // Bit i: the abilities the class list's spell i needs that are on neither list (talents, racials, quest spells
    // such as Summon Warhorse) are all known
    std::vector<std::uint64_t> offListMetClassSpells;
    // The reagent items of the class spells the bot knows and pays reagents for, sorted
    // (ItemUsageValue::ClassSpellReagents)
    std::vector<std::uint32_t> knownReagents;
    // Economy 2 ED12: the stock kinds (StockMask) a vendor refused with the bags full (BankMail::RefusedKinds)
    std::uint16_t refusedStock{0};
    // Those of them the bot buys, each with the units of its dearest cast, sorted by item (ClassReagents.h)
    std::vector<ClassReagents::Purchase> boughtReagents;
    // The riding skill the bot's best known mount of each kind needs; a riding rank is complete with a mount of its
    // skill or better (WU14). The travel shares are no snapshot fields: the needs read them from the slot measure
    std::uint16_t groundMountSkill{0};
    std::uint16_t flyingMountSkill{0};
    // Copper guildmates gave the bot for its first riding rank and mount (GuildOrderRules::BotOrders)
    std::uint32_t mountGold{0};
    // The gear part of the bot's lag (strength SG3, StrengthRules.h), from the 19 equipment slots: level and gearLag
    // set, training and riding 0 (StrengthRead.h CompleteParts fills them from the needs list); the slots counted
    Strength::Parts strength;
    std::uint8_t strengthSlots{0};
    // The owned-weapon-skills field (WU15a): the main hand, off hand and ranged weapons and those in the bags, a
    // skill line once each, sorted
    std::vector<OwnedWeapon> ownedWeaponSkills;

    // What the bot knows of its mail and bank (BankMail::BotBankMail); the mail count is renewed with each snapshot
    std::uint16_t mailWaiting{0};
    std::uint32_t mailSeenCopper{0};
    std::uint32_t mailExpectedCopper{0};
    std::uint32_t bankKeptCount{0};
    std::uint32_t bankDueCount{0};
    std::uint32_t bankDueWorth{0};
    std::uint16_t bankFreeSlots{0};

    // What the professions read (professions plan WR1, FillUpkeep): the spells the bot knows of its profession skill
    // lines (recipes, gathering and conversion spells, not the rank spells that teach a profession), sorted; and the
    // profession tools it holds, equipped or in the bags (an item a cast asks for by its tool category, or a fishing
    // pole), item ids once each, sorted
    std::vector<std::uint32_t> knownRecipes;
    std::vector<std::uint32_t> toolsHeld;
    // WPC42: those of them cast once per wait (Recipes::Waits) whose wait runs, sorted
    std::vector<std::uint32_t> coolingRecipes;
    // The skill path's held materials (WR11): bags and bank, by item; the upkeep stock keeps only its own kinds
    std::vector<MaterialHeld> materials;
    // The items a held stack takes another of, the bags of their own kind included: what a lap may still take without
    // a free general slot (economy EC56)
    std::vector<std::uint32_t> partStacks;

    // The professions the needs read (WR4a, FillUpkeep): the bot's person, the rank ladder of each of its professions
    // (the rungs a trainer teaches, by skill then cap); the tools' vendors are the upkeep index's Tool offers (WR5b)
    std::optional<ProfessionRules::BotProfessions> person;
    std::vector<ProfessionRung> ladders;
    // WPC41: the bot's rank with each faction a recipe item names (RecipeIndex::StandingFactions), sorted by faction
    std::vector<Recipes::Standing> standings;

    // What a gatherer knows of its zone's spawn points (WR13d, GatherLive.cpp FillGatherSight; a herbalist or miner
    // only): those within its sight (the map's visibility range) that hold a node, and those within it that hold none
    // or that it took or found empty within their respawn (Gather::Memory); spawn ids, sorted. The circuit counts
    // the first as up and leaves the second out (Gather::ApplySight)
    std::vector<std::uint32_t> gatherUp;
    std::vector<std::uint32_t> gatherDown;
    // The places the record of failed attempts refuses as the bot plans (Gather::RefusedPlaces): no stop of a gather
    // circuit is within them (Gather::DropRefused, professions WPC9)
    std::vector<WorldTravel::SightPoint> gatherRefused;
    // The middles of the grounds the bot gave up because of a player (world PvP WP68, FailedAttempts::Kind::Area): no
    // option, order or circuit stop lies in one. Empty for a bot in a person's company: that person picks the places
    std::vector<WorldTravel::SightPoint> leftAreas;
    // The book of failures refuses this zone's gathering, a status here ended for danger: no circuit (WPC27c)
    bool gatherStalled{false};
    // A greedy bot's memory of the places that paid (economy EC36b, GatherLive.cpp OfferPlaces)
    GatherPlaces::View places;

    // The route search's own view of the bot as a trip asks it (planning WN1a, PlannerRouteCost.h): filled on the map
    // thread with the rest, transports on and the test constraints applied; its points and taxi mask are its own copy
    TravelRoute::Snapshot route;

    std::uint32_t StockCount(std::uint16_t kindBit) const
    {
        std::uint32_t total = 0;
        for (StockItem const& entry : stock)
            if (entry.kinds & kindBit)
                total += entry.count;
        return total;
    }

    std::size_t ApproxBytes() const
    {
        return sizeof(Snapshot) + skills.capacity() * sizeof(Skill) + quests.capacity() * sizeof(QuestSlot) +
               (rewardedQuests.capacity() + takeable.capacity() + supplied.capacity()) * sizeof(std::uint32_t) +
               stock.capacity() * sizeof(StockItem) +
               (upgrades.capacity() + chainUpgrades.capacity()) * sizeof(upgrades[0]) +
               ownedWeaponSkills.capacity() * sizeof(OwnedWeapon) +
               (knownReagents.capacity() + knownRecipes.capacity() + toolsHeld.capacity() + gatherUp.capacity() +
                gatherDown.capacity()) *
                   sizeof(std::uint32_t) +
               boughtReagents.capacity() * sizeof(ClassReagents::Purchase) +
               (gatherRefused.capacity() + leftAreas.capacity()) * sizeof(WorldTravel::SightPoint) +
               places.memory.places.capacity() * sizeof(GatherPlaces::Place) +
               places.memory.waiting.capacity() * sizeof(GatherPlaces::Waiting) +
               coolingRecipes.capacity() * sizeof(std::uint32_t) + standings.capacity() * sizeof(Recipes::Standing) +
               ladders.capacity() * sizeof(ProfessionRung) + materials.capacity() * sizeof(MaterialHeld) +
               (knownClassSpells.capacity() + knownRidingSpells.capacity() + canLearnClassSpells.capacity() +
                canLearnRidingSpells.capacity() + offListMetClassSpells.capacity()) *
                   sizeof(std::uint64_t);
    }
};
}  // namespace Planner

#endif
