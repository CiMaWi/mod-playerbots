/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ERRANDTYPES_H
#define _PLAYERBOT_ERRANDTYPES_H

#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

// The errands' plain types, light enough for a bot's state to hold; the rules over them are ErrandRules.h's
namespace WorldTravel
{
// Append-only: the upkeep needs (WU) shop, train and ride; later plans add mail and the bank (WB), the auction house
// (WA) and town visits (WC)
enum class ErrandKind : uint8_t
{
    TurnIn,
    Sell,
    Repair,
    BuyBag,
    BindHearth,
    LearnFlight,
    Shop,
    Train,
    Ride,
    Weapon,        // a weapon skill at a weapon master (WU15a)
    Mail,          // the bank-mail plan (WB8)
    BankWithdraw,  // due items from the bank
    BankDeposit,   // kept items into the bank
    Tame,          // a hunter without a pet tames a beast at its spawn (upkeep WU21b)
    Stable,        // a hunter stores an unwanted pet at a stable master, then tames a wanted one (upkeep WU21c)
    Profession,    // a profession, its next rank or a recipe at a profession trainer (professions plan)
    Craft,         // a craft at a station: an anvil, a forge or a fire (professions plan)
    Auction,       // listing and buying at an auctioneer (auction plan)
    PvpGear,       // a PvP item bought at a PvP vendor into the PvP set (loadouts WLO6b)
    Charter,       // a guild charter bought or turned in, or an emblem bought, at a guild master (guilds WGU1c)
    GuildBank      // things into and out of the guild's bank (guilds WGU2b)
};
constexpr uint8_t ERRAND_KIND_COUNT = 21;
static_assert(static_cast<uint8_t>(ErrandKind::GuildBank) + 1 == ERRAND_KIND_COUNT, "a count for every errand kind");

struct ErrandPlace
{
    uint32_t MapId = 0;
    float X = 0.0f;
    float Y = 0.0f;
    float Z = 0.0f;
};

// What the trip is ordered to hold. Its vendor, trainer or runeforge is never refused by worth; the vendor is by its
// road, and the next one that serves takes its place
struct TripOrder
{
    std::vector<uint32_t> Vendors;         // creature entries, each of which serves
    std::optional<ErrandKind> VendorNeed;  // Sell or Repair: any vendor that can, the one the trip has anyway first
    uint32_t Trainer = 0;                  // the class trainer's creature entry
    ErrandPlace TrainerPlace;              // its spawn, on any map
    uint32_t Forge = 0;                    // the runeforge's object entry
    ErrandPlace ForgePlace;                // its spawn, on any map
};

// The town a group's stop lies in: a member's trip there keeps to it (CN.85, CN.93)
struct TripTown
{
    uint32_t Hub = 0xFFFFFFFFu;  // PlannerIndexes::TownAt of the stop; Planner::NO_HUB: the stop lies in none
    ErrandPlace Stop;
    uint32_t Pressing = 0;  // the stop's due errands, a bit per ErrandKind
};

// The visits of a trip's stop, in the order the bot makes them. A vendor visit answers several needs, each a task of
// its own; every other visit but the hand-ins is one task
enum class ErrandStep : uint8_t
{
    BankWithdraw,  // first: it may bring gear, things to sell or a craft's units; it deposits in the same visit
    GuildBank,     // before the vendor, which would buy what a guildmate could use
    Vendor,        // sells, repairs and buys; before the hand-ins, whose rewards need room
    TurnIn,
    Trainer,
    Rune,  // after the trainer that may have taught one
    Stable,
    GuildMaster,
    Tame,
    Auction,
    Mail,   // after the auction, whose purchases arrive at once
    Craft,  // after the mail that brings its units
    Post,   // a second auction visit, which lists what the crafts made
    BankDeposit
};

enum class TaskState : uint8_t
{
    ToDo,
    Running,  // its visit runs under its own action; settled when the trip goes on (Settle)
    Done,     // its visit ran; what it brought is not judged here
    Nothing   // it brought nothing: no one there, not reached, or the visit was refused
};

// One task of a stop: what to do, with whom, for which need, and how it went
struct ErrandTask
{
    ErrandStep Step = ErrandStep::Vendor;
    ErrandKind Kind = ErrandKind::Sell;  // the need; a rune counts as a craft
    TaskState State = TaskState::ToDo;
    bool IsObject = false;  // Entry is a game object
    bool Posts = false;     // a craft: what it makes is listed at this stop after it
    bool Greens = false;    // an auction visit: a green it bought to disenchant waits in the mail
    uint32_t Entry = 0;     // the creature or object to go to; 0: the visit looks for its box or person itself
    uint32_t Id = 0;        // the offer's id (quest, item, riding rank); a stable's wanted beast; a tame's stabled pet
    float WorthCopper = 0.0f;  // what the trip's plan weighed
    ErrandPlace Beast{};       // a stable: where the wanted beast stands
    bool Passing = false;      // a sale at a vendor the bot passes for another errand: no need of the trip
};

// The task the stop works next: the first one to do; null: the stop is done
inline ErrandTask* NextTask(std::vector<ErrandTask>& tasks)
{
    auto const next =
        std::find_if(tasks.begin(), tasks.end(), [](ErrandTask const& task) { return task.State == TaskState::ToDo; });
    return next == tasks.end() ? nullptr : &*next;
}

// The first task of the step, whatever its state; null: none
inline ErrandTask const* FindTask(std::vector<ErrandTask> const& tasks, ErrandStep step)
{
    auto const found =
        std::find_if(tasks.begin(), tasks.end(), [step](ErrandTask const& task) { return task.Step == step; });
    return found == tasks.end() ? nullptr : &*found;
}

// The first task of the step still to do; null: none
inline ErrandTask const* TaskToDo(std::vector<ErrandTask> const& tasks, ErrandStep step)
{
    auto const found = std::find_if(tasks.begin(), tasks.end(), [step](ErrandTask const& task)
                                    { return task.Step == step && task.State == TaskState::ToDo; });
    return found == tasks.end() ? nullptr : &*found;
}

// The hand-in the trip names (its row, the watch): the plan's first, which the bot does last; null: none left
inline ErrandTask const* NamedTurnIn(std::vector<ErrandTask> const& tasks)
{
    auto const found = std::find_if(tasks.rbegin(), tasks.rend(), [](ErrandTask const& task)
                                    { return task.Step == ErrandStep::TurnIn && task.State == TaskState::ToDo; });
    return found == tasks.rend() ? nullptr : &*found;
}
}  // namespace WorldTravel

#endif
