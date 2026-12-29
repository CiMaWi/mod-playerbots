/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ERRANDTASKHARNESS_H
#define _PLAYERBOT_ERRANDTASKHARNESS_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ErrandHarness.h"
#include "ErrandTasks.h"

// A stop's tasks held to the rule they replace: FlagStop is a stop as a set of flags, worked by a fixed ladder, with
// the notes a visit left for the ladder's later rungs. Over generated trips with the same luck (what a visit buys,
// makes or is refused) both must make the same visits in the same order
namespace WorldTravel
{
namespace ErrandHarness
{
struct FlagTurnIn
{
    uint32_t quest = 0;
    uint32_t ender = 0;
    bool object = false;
};

struct FlagStop
{
    uint32_t vendor = 0;
    uint32_t trainer = 0;
    bool riding = false;
    bool weapon = false;
    bool profession = false;
    uint32_t mountRank = 0;
    uint32_t tame = 0;
    uint32_t tameStabled = 0;
    uint32_t stable = 0;
    uint32_t stableBeast = 0;
    uint32_t guildMaster = 0;
    std::vector<FlagTurnIn> turnIns;
    bool bankBefore = false;
    bool guildBank = false;
    bool bankAfter = false;
    bool mail = false;
    bool craft = false;
    uint8_t tried = 0;
    bool auction = false;
};

inline FlagStop FlagsOf(TripStop const& tripStop)
{
    FlagStop stop;
    bool other = false;
    for (ErrandOffer const& errand : tripStop.Errands)
    {
        switch (errand.Kind)
        {
            case ErrandKind::BankWithdraw:
                stop.bankBefore = true;
                continue;
            case ErrandKind::BankDeposit:
                stop.bankAfter = true;
                continue;
            case ErrandKind::GuildBank:
                stop.guildBank = true;
                continue;
            case ErrandKind::Mail:
                stop.mail = true;
                continue;
            case ErrandKind::Auction:
                stop.auction = true;
                continue;
            case ErrandKind::Craft:
                stop.craft = true;
                break;
            case ErrandKind::TurnIn:
                stop.turnIns.push_back({errand.Id, errand.Target, errand.TargetIsObject});
                break;
            case ErrandKind::Ride:
                if (errand.Service == SERVICE_MOUNT_VENDOR)
                    stop.mountRank = errand.Id;
                break;
            case ErrandKind::Tame:
                stop.tame = errand.Target;
                break;
            case ErrandKind::Stable:
                stop.stable = tripStop.Id;
                stop.stableBeast = errand.Target;
                break;
            case ErrandKind::Charter:
                stop.guildMaster = tripStop.Id;
                break;
            default:
                break;
        }
        other = true;
    }
    stop.bankAfter = stop.bankAfter && !stop.bankBefore;
    if (other && (tripStop.Services & SERVICE_VENDOR))
        stop.vendor = tripStop.Id;
    auto const takes = [&tripStop](uint32_t service, ErrandKind kind)
    { return (tripStop.Services & service) && HasErrand(tripStop, kind); };
    bool const classTrainer = takes(SERVICE_TRAINER, ErrandKind::Train);
    bool const weaponMaster = takes(SERVICE_WEAPON_MASTER, ErrandKind::Weapon);
    bool const professionTrainer = takes(SERVICE_PROFESSION_TRAINER, ErrandKind::Profession);
    if (classTrainer || weaponMaster || professionTrainer || (tripStop.Services & SERVICE_RIDING_TRAINER))
    {
        stop.trainer = tripStop.Trainer ? tripStop.Trainer : tripStop.Id;
        stop.profession = !classTrainer && !weaponMaster && professionTrainer;
        stop.riding = !classTrainer && !weaponMaster && !professionTrainer;
        stop.weapon = !classTrainer && weaponMaster;
    }
    return stop;
}

inline bool BareFlags(FlagStop const& stop)
{
    return !stop.vendor && !stop.trainer && !stop.mountRank && !stop.tame && !stop.stable && !stop.guildMaster &&
           stop.turnIns.empty() && !stop.bankBefore && !stop.bankAfter && !stop.guildBank && !stop.mail &&
           !stop.craft && !stop.auction;
}

inline void FlagTrainerFirst(std::vector<FlagStop>& stops, uint32_t entry, FlagStop const& ordered, std::size_t lead)
{
    std::size_t at = std::min(lead, stops.size());
    auto const named =
        std::find_if(stops.begin(), stops.end(), [entry](FlagStop const& stop) { return stop.trainer == entry; });
    if (named != stops.end())
    {
        at = std::min(at, static_cast<std::size_t>(named - stops.begin()));
        std::rotate(stops.begin() + static_cast<std::ptrdiff_t>(at), named, named + 1);
    }
    else
        stops.insert(stops.begin() + static_cast<std::ptrdiff_t>(at), ordered);
    std::vector<FlagStop> kept(stops.begin(), stops.begin() + static_cast<std::ptrdiff_t>(at) + 1);
    for (std::size_t i = at + 1; i < stops.size(); ++i)
    {
        FlagStop stop = stops[i];
        bool const classTrainer = stop.trainer && !stop.riding && !stop.weapon && !stop.profession;
        if (classTrainer)
            stop.trainer = 0;
        if (!classTrainer || !BareFlags(stop))
            kept.push_back(stop);
    }
    stops = kept;
}

// What happens on a trip, the same for both rules: an answer hangs on the question, the stop and how often it was asked
struct TripLuck
{
    uint64_t seed = 0;
    bool Chance(uint32_t question, std::size_t stop, uint32_t count, uint32_t percent) const
    {
        Rng rng(seed ^ (question * 0x9E3779B97F4A7C15ull) ^ (stop * 0xC2B2AE3D27D4EB4Full) ^
                (count * 0x165667B19E3779F9ull));
        rng.Next();
        return rng.Chance(percent);
    }
};

enum Question : uint32_t
{
    REFUSED = 1,  // 1 to 32: a visit is refused, by its step
    BUYS_INPUTS = 40,
    BUYS_GREEN,
    TALK_FAILS,
    PET_STORED,
    GUILD_ORDER,
    RUN_BEGINS,
    SALE_BEGINS,
    QUEUE_BEGINS,
    TAME_PLACE
};

enum class CraftBegins
{
    None,
    Visit,
    TownRun
};

// The crafts of a trip as BeginQueuedCraft starts them: guild orders, the town run's own craft once, the products
// inputs were bought for, the queue
struct TripCrafts
{
    bool run = false;       // the trip planned a town run
    bool runPosts = false;  // its craft stands at an auctioneer
    bool crafted = false;
    uint32_t orders = 0;
    uint32_t calls = 0;
    bool inputs = false;  // bought and not crafted yet
    bool placed = false;  // the stop took their crafts; no more are bought on the trip

    CraftBegins Begin(TripLuck const& luck, std::size_t stop, uint8_t& tried)
    {
        ++calls;
        if (orders < 2 && luck.Chance(GUILD_ORDER, stop, calls, 15))
        {
            ++orders;
            return CraftBegins::Visit;
        }
        if (!tried && run && !crafted && luck.Chance(RUN_BEGINS, stop, calls, 70))
        {
            crafted = true;
            return CraftBegins::TownRun;
        }
        if (inputs && placed && luck.Chance(SALE_BEGINS, stop, calls, 80))
        {
            inputs = false;
            return CraftBegins::Visit;
        }
        while (tried < 3)
        {
            ++tried;
            if (luck.Chance(QUEUE_BEGINS, stop, calls * 4 + tried, 30))
                return CraftBegins::Visit;
        }
        tried = 3;
        return CraftBegins::None;
    }
};

struct FollowUps
{
    uint32_t sales = 0;
    uint32_t greens = 0;
    uint32_t greensAtPost = 0;
    uint32_t posts = 0;
    uint32_t runPosts = 0;  // of those, only for the town run's own craft
    uint32_t tames = 0;
    uint32_t refused = 0;
};

inline std::string StepText(std::size_t stop, char const* step, uint32_t a = 0, uint32_t b = 0)
{
    return " " + std::to_string(stop) + ":" + step + (a ? "/" + std::to_string(a) : "") +
           (b ? "/" + std::to_string(b) : "");
}

inline std::size_t TamePlace(TripLuck const& luck, std::size_t stop, std::size_t rest)
{
    return rest && luck.Chance(TAME_PLACE, stop, 0, 50) ? rest : 0;
}

constexpr uint32_t STORED_PET = 77;

// The visits by the flags and the ladder
inline std::string FlagTrip(std::vector<FlagStop> stops, TripLuck const& luck, TripCrafts crafts, FollowUps& seen)
{
    std::string text;
    bool postDue = false;
    bool began = false;
    bool greenDue = false;
    bool runOnly = false;
    for (std::size_t at = 0; at < stops.size(); ++at)
    {
        uint32_t visits = 0;
        bool vendorDone = false;
        crafts.calls = 0;
        auto const starts = [&](uint32_t step)
        {
            bool const refused = luck.Chance(REFUSED + step, at, ++visits, 10);
            seen.refused += refused;
            text += refused ? "(no)" : "";
            return !refused;
        };
        auto const auctionVisit = [&](bool post)
        {
            text += StepText(at, post ? "post" : "auction");
            if (!starts(9))
                return;
            if (!crafts.placed && !crafts.inputs)
                crafts.inputs = luck.Chance(BUYS_INPUTS, at, visits, 25);
            greenDue = luck.Chance(BUYS_GREEN, at, visits, 25);
            seen.greens += greenDue;
            seen.greensAtPost += greenDue && post;
            seen.posts += post;
            seen.runPosts += post && runOnly;
        };
        for (;;)
        {
            FlagStop& stop = stops[at];
            if (stop.bankBefore)
            {
                stop.bankBefore = false;
                text += StepText(at, "withdraw");
                if (starts(0))
                    continue;
            }
            if (stop.guildBank)
            {
                stop.guildBank = false;
                text += StepText(at, "guild_bank");
                starts(1);
                continue;
            }
            if (stop.vendor && !vendorDone)
            {
                vendorDone = true;
                text += StepText(at, "vendor", stop.vendor, stop.mountRank);
                continue;
            }
            if (!stop.turnIns.empty())
            {
                FlagTurnIn const turnIn = stop.turnIns.back();
                text += StepText(at, turnIn.object ? "object" : "ender", turnIn.ender, turnIn.quest);
                if (luck.Chance(TALK_FAILS, at, turnIn.quest, 20))
                    stop.turnIns.pop_back();
                else
                    std::erase_if(stop.turnIns, [&](FlagTurnIn const& left) { return left.ender == turnIn.ender; });
                continue;
            }
            if (stop.trainer)
            {
                text += StepText(at,
                                 stop.riding       ? "ride"
                                 : stop.weapon     ? "weapon"
                                 : stop.profession ? "profession"
                                                   : "train",
                                 stop.trainer);
                stop.trainer = 0;
                continue;
            }
            if (stop.stable)
            {
                text += StepText(at, "stable", stop.stable, stop.stableBeast);
                FlagStop tame;
                bool const follows = luck.Chance(PET_STORED, at, 0, 60) && stop.stableBeast;
                if (follows)
                {
                    tame.tame = stop.stableBeast;
                    tame.tameStabled = STORED_PET;
                    ++seen.tames;
                }
                stop.stable = 0;
                if (follows)
                    stops.insert(stops.begin() +
                                     static_cast<std::ptrdiff_t>(at + 1 + TamePlace(luck, at, stops.size() - at - 1)),
                                 tame);
                continue;
            }
            if (stop.guildMaster)
            {
                text += StepText(at, "guild_master", stop.guildMaster);
                stop.guildMaster = 0;
                continue;
            }
            if (stop.tame)
            {
                text += StepText(at, "tame", stop.tame, stop.tameStabled);
                stop.tame = 0;
                continue;
            }
            if (stop.auction)
            {
                stop.auction = false;
                postDue = stop.craft;
                began = false;
                runOnly = false;
                auctionVisit(false);
                continue;
            }
            bool const saleCrafts = !crafts.placed && crafts.inputs;
            if (saleCrafts || greenDue)
            {
                stop.mail = stop.craft = true;
                stop.tried = 0;
                if (saleCrafts)
                {
                    postDue = true;
                    runOnly = false;
                    ++seen.sales;
                }
                crafts.placed = crafts.placed || saleCrafts;
                greenDue = began = false;
            }
            if (stop.mail)
            {
                stop.mail = false;
                text += StepText(at, "mail");
                starts(10);
                continue;
            }
            if (stop.craft)
            {
                CraftBegins const begins = crafts.Begin(luck, at, stop.tried);
                stop.craft = begins != CraftBegins::None;
                text += StepText(at, stop.craft ? "craft" : "craft_end");
                began = began || stop.craft;
                if (begins == CraftBegins::TownRun && crafts.runPosts)
                {
                    runOnly = !postDue;
                    postDue = true;
                }
                continue;
            }
            if (postDue)
            {
                postDue = false;
                if (began)
                    auctionVisit(true);
                began = false;
                continue;
            }
            if (stop.bankAfter)
            {
                stop.bankAfter = false;
                text += StepText(at, "deposit");
                starts(13);
                continue;
            }
            break;
        }
    }
    return text;
}

struct TaskStop
{
    std::vector<ErrandTask> tasks;
};

// The visits by the list, as NewRpgErrandsAction::Execute works it
inline std::string TaskTrip(std::vector<TaskStop> stops, TripLuck const& luck, TripCrafts crafts)
{
    std::string text;
    for (std::size_t at = 0; at < stops.size(); ++at)
    {
        uint32_t visits = 0;
        uint8_t tried = 0;
        crafts.calls = 0;
        // More visits than any rule makes: a wrong one goes round
        for (int turns = 0; turns < 200; ++turns)
        {
            std::vector<ErrandTask>& tasks = stops[at].tasks;
            if (Settle(tasks,
                       [&crafts]
                       {
                           bool const sale = !crafts.placed && crafts.inputs;
                           crafts.placed = crafts.placed || sale;
                           return sale;
                       }))
                tried = 0;
            ErrandTask* const task = NextTask(tasks);
            if (!task)
                break;
            auto const visit = [&](char const* name)
            {
                text += StepText(at, name);
                bool const refused =
                    luck.Chance(REFUSED + (task->Step == ErrandStep::Post ? 9 : static_cast<uint32_t>(task->Step)), at,
                                ++visits, 10);
                text += refused ? "(no)" : "";
                task->State = refused ? TaskState::Nothing : TaskState::Running;
                return !refused;
            };
            switch (task->Step)
            {
                case ErrandStep::BankWithdraw:
                    visit("withdraw");
                    break;
                case ErrandStep::GuildBank:
                    visit("guild_bank");
                    break;
                case ErrandStep::Vendor:
                {
                    uint32_t mountRank = 0;
                    uint32_t const entry = task->Entry;
                    for (ErrandTask& part : tasks)
                        if (part.Step == ErrandStep::Vendor)
                        {
                            part.State = TaskState::Done;
                            mountRank = part.Kind == ErrandKind::Ride ? part.Id : mountRank;
                        }
                    text += StepText(at, "vendor", entry, mountRank);
                    break;
                }
                case ErrandStep::TurnIn:
                {
                    ErrandTask const turnIn = *task;
                    text += StepText(at, turnIn.IsObject ? "object" : "ender", turnIn.Entry, turnIn.Id);
                    task->State = TaskState::Nothing;
                    if (!luck.Chance(TALK_FAILS, at, turnIn.Id, 20))
                        for (ErrandTask& left : tasks)
                            if (left.Step == ErrandStep::TurnIn && left.Entry == turnIn.Entry)
                                left.State = TaskState::Done;
                    break;
                }
                case ErrandStep::Trainer:
                    text += StepText(at, ErrandKindName(task->Kind), task->Entry);
                    task->State = TaskState::Done;
                    break;
                case ErrandStep::Rune:
                    task->State = TaskState::Done;
                    break;
                case ErrandStep::Stable:
                {
                    text += StepText(at, "stable", task->Entry, task->Id);
                    task->State = TaskState::Done;
                    std::optional<ErrandTask> const tame =
                        luck.Chance(PET_STORED, at, 0, 60) ? TameAfterStable(*task, STORED_PET) : std::nullopt;
                    if (tame)
                        stops.insert(stops.begin() + static_cast<std::ptrdiff_t>(
                                                         at + 1 + TamePlace(luck, at, stops.size() - at - 1)),
                                     TaskStop{{*tame}});
                    break;
                }
                case ErrandStep::GuildMaster:
                    text += StepText(at, "guild_master", task->Entry);
                    task->State = TaskState::Done;
                    break;
                case ErrandStep::Tame:
                    text += StepText(at, "tame", task->Entry, task->Id);
                    task->State = TaskState::Done;
                    break;
                case ErrandStep::Auction:
                case ErrandStep::Post:
                    if (!visit(task->Step == ErrandStep::Post ? "post" : "auction"))
                        break;
                    if (!crafts.placed && !crafts.inputs)
                        crafts.inputs = luck.Chance(BUYS_INPUTS, at, visits, 25);
                    task->Greens = luck.Chance(BUYS_GREEN, at, visits, 25);
                    break;
                case ErrandStep::Mail:
                    visit("mail");
                    break;
                case ErrandStep::Craft:
                {
                    CraftBegins const begins = crafts.Begin(luck, at, tried);
                    text += StepText(at, begins == CraftBegins::None ? "craft_end" : "craft");
                    if (begins == CraftBegins::None)
                        task->State = TaskState::Done;
                    else
                        AddAfterCraft(tasks, begins == CraftBegins::TownRun && crafts.runPosts);
                    break;
                }
                case ErrandStep::BankDeposit:
                    visit("deposit");
                    break;
            }
        }
    }
    return text;
}

// A stop with any mix of services and offers, in any order: more than a plan gives
inline TripStop RandomTaskStop(Rng& rng, uint32_t id)
{
    TripStop stop;
    stop.Id = id;
    stop.Place = RandomPlace(rng);
    if (rng.Chance(50))
        stop.Services |= SERVICE_VENDOR | (rng.Chance(20) ? SERVICE_MOUNT_VENDOR : 0u);
    if (rng.Chance(20))
        stop.Trainer = id + 1000;
    constexpr uint32_t TRAINERS[] = {SERVICE_TRAINER, SERVICE_WEAPON_MASTER, SERVICE_PROFESSION_TRAINER,
                                     SERVICE_RIDING_TRAINER};
    if (rng.Chance(50))
        stop.Services |= TRAINERS[rng.Below(4)];
    if (rng.Chance(50))
        stop.Services |= SERVICE_TOWN;
    for (uint8_t k = 0; k < ERRAND_KIND_COUNT; ++k)
    {
        ErrandKind const kind = static_cast<ErrandKind>(k);
        uint32_t const times = kind == ErrandKind::TurnIn ? rng.Below(4) : kind == ErrandKind::Mail ? 2 : 1;
        for (uint32_t i = 0; i < times; ++i)
        {
            if (kind != ErrandKind::TurnIn && !rng.Chance(25))
                continue;
            ErrandOffer offer;
            offer.Kind = kind;
            offer.Id = id * 100 + k * 5 + i;
            offer.Target = 5000 + rng.Below(3);
            offer.TargetIsObject = rng.Chance(20);
            offer.WorthCopper = 1.0f;
            if (kind == ErrandKind::Ride)
            {
                bool const mount = rng.Chance(50) && (stop.Services & SERVICE_VENDOR);
                offer.Service = mount ? SERVICE_MOUNT_VENDOR : SERVICE_RIDING_TRAINER;
            }
            stop.Errands.insert(stop.Errands.begin() + rng.Below(static_cast<uint32_t>(stop.Errands.size()) + 1),
                                offer);
        }
    }
    // One ender is a creature or an object, not both
    for (ErrandOffer& offer : stop.Errands)
        offer.TargetIsObject = offer.Kind == ErrandKind::TurnIn && offer.Target == 5000;
    return stop;
}

// The first trip the two rules work differently; empty: none
inline std::string TaskSearch(uint64_t seed, uint32_t iterations, FollowUps& seen, uint32_t& visits)
{
    constexpr uint32_t ORDERED = 9000;
    Rng rng(seed);
    for (uint32_t i = 0; i < iterations; ++i)
    {
        std::vector<TripStop> trip;
        if (i % 2)
        {
            ErrandSnapshot bot = CrowdedSnapshot(rng);
            bot.Completed = {{FAR_QUEST, ENDER, false, RandomPlace(rng)}};
            if (!bot.Stops.empty())
                bot.Completed.push_back({HUB_QUEST, ENDER + 1, false, bot.Stops.front().Place});
            trip = Plan(bot, Request(bot, RandomRoute(rng, bot)), TripProviders()).Stops;
        }
        else
            for (uint32_t id = 1 + rng.Below(4); id > 0; --id)
                trip.push_back(RandomTaskStop(rng, id));
        std::vector<FlagStop> flags;
        std::vector<TaskStop> lists;
        for (TripStop const& stop : trip)
        {
            flags.push_back(FlagsOf(stop));
            lists.push_back({TasksOf(stop, {})});
            ErrandTask const* const named = NamedTurnIn(lists.back().tasks);
            if ((named ? named->Id : 0) != (flags.back().turnIns.empty() ? 0 : flags.back().turnIns.front().quest))
                return "iteration " + std::to_string(i) + ": another hand-in is named";
        }
        if (rng.Chance(25))
        {
            uint32_t const entry = !flags.empty() && flags.back().trainer ? flags.back().trainer : ORDERED;
            std::size_t const lead = rng.Below(2);
            FlagStop ordered;
            ordered.trainer = entry;
            TaskStop const list{{{.Step = ErrandStep::Trainer, .Kind = ErrandKind::Train, .Entry = entry}}};
            FlagTrainerFirst(flags, entry, ordered, lead);
            PutOrderedTrainerFirst(lists, entry, &list, lead);
        }
        TripLuck const luck{rng.Next()};
        TripCrafts crafts;
        crafts.run = rng.Chance(50);
        crafts.runPosts = crafts.run && rng.Chance(60);
        std::string const before = FlagTrip(flags, luck, crafts, seen);
        std::string const now = TaskTrip(lists, luck, crafts);
        visits += static_cast<uint32_t>(std::count(before.begin(), before.end(), ':'));
        if (before != now)
            return "seed " + std::to_string(seed) + " iteration " + std::to_string(i) + ": flags" + before +
                   " | tasks" + now;
    }
    return "";
}

constexpr char const* TASK_MUTANTS[] = {
    "the hand-ins before the vendor",     "the mail before the auction",
    "the deposit before the craft",       "a planned craft beside the auction is not listed",
    "no mail after a purchase",           "no craft after a purchase",
    "a sale's products are not listed",   "no listing after a craft",
    "the town run's craft is not listed", "a follow-up twice",
    "a green's craft is listed",          "no tame after the stable",
    "the tame forgets the stabled pet",   "an unreached creature ends done",
    "a cut visit counts as tried",        "an unreached ender's other hand-ins wait",
    "a hand-in talk closes one task"};
static_assert(std::size(TASK_MUTANTS) + 1 == static_cast<std::size_t>(TaskMutant::Count), "a name for each wrong rule");

// The tasks of a stop after its creature visit ended each way; empty: each is right
inline std::string VisitEndFault()
{
    using BankMail::VisitEnd;
    struct Expected
    {
        VisitEnd end;
        TaskState state;
    };
    constexpr Expected EXPECTED[] = {
        {VisitEnd::Done, TaskState::Done},         {VisitEnd::Timeout, TaskState::Nothing},
        {VisitEnd::NoSpot, TaskState::Nothing},    {VisitEnd::Unreached, TaskState::Nothing},
        {VisitEnd::MapChange, TaskState::Nothing}, {VisitEnd::Combat, TaskState::ToDo},
        {VisitEnd::Teleport, TaskState::ToDo},     {VisitEnd::Reset, TaskState::ToDo},
        {VisitEnd::Death, TaskState::ToDo},        {VisitEnd::Logout, TaskState::ToDo}};
    for (Expected const& expected : EXPECTED)
    {
        // Two vendor tasks, one visit; a trainer task beside them waits
        std::vector<ErrandTask> tasks{{.Step = ErrandStep::Vendor, .State = TaskState::Running},
                                      {.Step = ErrandStep::Vendor},
                                      {.Step = ErrandStep::Trainer}};
        SettleVisit(tasks, expected.end);
        std::string const end = std::to_string(static_cast<uint32_t>(expected.end));
        if (tasks[0].State != expected.state || tasks[1].State != expected.state)
            return "vendor, end " + end;
        if (tasks[2].State != TaskState::ToDo)
            return "the trainer's task moved, end " + end;
        tasks = {{.Step = ErrandStep::Trainer, .State = TaskState::Running}};
        SettleVisit(tasks, expected.end);
        if (tasks[0].State != expected.state)
            return "trainer, end " + end;
    }
    return "";
}

// The hand-ins of a stop after a talk and after their ender was not there, and the stable's follow-up after its visit
inline std::string HandInFault()
{
    auto const tasks = []
    {
        return std::vector<ErrandTask>{{.Step = ErrandStep::TurnIn, .State = TaskState::Running, .Entry = 1, .Id = 10},
                                       {.Step = ErrandStep::TurnIn, .Entry = 1, .Id = 11},
                                       {.Step = ErrandStep::TurnIn, .Entry = 1, .Id = 12},
                                       {.Step = ErrandStep::TurnIn, .Entry = 2, .Id = 13}};
    };
    auto const states = [](std::vector<ErrandTask> const& list)
    {
        std::string out;
        for (ErrandTask const& task : list)
            out += std::to_string(static_cast<uint32_t>(task.State));
        return out;
    };
    auto const expect = [&states](std::vector<ErrandTask> const& list, std::initializer_list<TaskState> wanted)
    {
        std::string out;
        for (TaskState const state : wanted)
            out += std::to_string(static_cast<uint32_t>(state));
        return out == states(list);
    };
    using enum TaskState;
    std::vector<ErrandTask> list = tasks();
    SettleTalk(list, [](uint32_t quest) { return quest == 12; });
    if (!expect(list, {Done, Done, ToDo, Done}))
        return "a talk that closes several tasks: " + states(list);
    list = tasks();
    SettleTalk(list, [](uint32_t quest) { return quest == 10; });
    if (!expect(list, {ToDo, Done, Done, Done}))
        return "a talk that leaves the running hand-in open: " + states(list);
    list = tasks();
    SettleTalk(list, [](uint32_t) { return true; });
    if (!expect(list, {Nothing, ToDo, ToDo, ToDo}))
        return "a talk that hands in none: " + states(list);
    list = tasks();
    SettleVisit(list, BankMail::VisitEnd::Unreached);
    if (!expect(list, {Nothing, Nothing, Nothing, ToDo}))
        return "an ender not reached: " + states(list);
    list = tasks();
    SettleVisit(list, BankMail::VisitEnd::Combat);
    if (!expect(list, {ToDo, ToDo, ToDo, ToDo}))
        return "a hand-in visit cut: " + states(list);
    std::vector<ErrandTask> stable{{.Step = ErrandStep::Stable, .State = Running, .Id = 7}};
    SettleVisit(stable, BankMail::VisitEnd::Done);
    if (stable[0].State != Done || !TameAfterStable(stable[0], 3))
        return "no tame after the stable's visit";
    return "";
}

inline std::vector<Check> TaskChecks(uint64_t seed)
{
    std::vector<Check> checks;
    FollowUps seen;
    uint32_t visits = 0;
    std::string const wrong = TaskSearch(seed, SEARCH_ITERATIONS, seen, visits);
    Add(checks, "tasks: the list makes the same visits in the same order as the flags", wrong.empty(),
        std::to_string(SEARCH_ITERATIONS) + " trips, " + std::to_string(visits) + " visits; " + wrong);
    Add(checks, "tasks: the trips held every follow-up",
        seen.sales && seen.greens > seen.greensAtPost && seen.greensAtPost && seen.posts > seen.runPosts &&
            seen.runPosts && seen.tames && seen.refused,
        "inputs bought " + std::to_string(seen.sales) + ", greens " + std::to_string(seen.greens) + " (at the post " +
            std::to_string(seen.greensAtPost) + "), posts " + std::to_string(seen.posts) + " (the town run's alone " +
            std::to_string(seen.runPosts) + "), tames " + std::to_string(seen.tames) + ", refused visits " +
            std::to_string(seen.refused));
    std::string const ends = VisitEndFault();
    Add(checks, "tasks: an ended creature visit leaves the stop's tasks right", ends.empty(), ends);
    std::string const talks = HandInFault();
    Add(checks, "tasks: a hand-in talk and the stable's visit leave the stop's tasks right", talks.empty(), talks);
#ifdef ERRAND_TASK_MUTANTS
    for (std::size_t m = 0; m < std::size(TASK_MUTANTS); ++m)
    {
        taskMutant = static_cast<TaskMutant>(m + 1);
        FollowUps unused;
        uint32_t count = 0;
        std::string found = VisitEndFault();
        if (found.empty())
            found = HandInFault();
        if (found.empty())
            found = TaskSearch(seed, SEARCH_ITERATIONS, unused, count);
        Add(checks, std::string("tasks: refused: ") + TASK_MUTANTS[m], !found.empty(), found);
    }
    taskMutant = TaskMutant::None;
#endif
    return checks;
}
}  // namespace ErrandHarness
}  // namespace WorldTravel

#endif
