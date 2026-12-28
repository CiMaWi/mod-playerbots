/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ERRANDTASKS_H
#define _PLAYERBOT_ERRANDTASKS_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <utility>
#include <vector>

#include "ErrandRules.h"
#include "ErrandTypes.h"
#include "VisitLifecycle.h"

// The tasks of a trip's stop: the list a planned stop gives, and what a finished task adds to it. Player-free: the
// errand visit (NewRpgErrandVisit.cpp) works the list, tests/errand-trips-selftest.cpp runs the same code
namespace WorldTravel
{
// The selftest's wrong rules; outside its build TaskRuleBroken is false at compile time
enum class TaskMutant : uint8_t
{
    None,
    HandInBeforeVendor,
    MailBeforeAuction,
    DepositBeforeCraft,
    PostUnplanned,
    NoMailAfterAuction,
    NoCraftAfterAuction,
    SaleNotPosted,
    NoPostAfterCraft,
    TownRunNotPosted,
    FollowUpTwice,
    GreenPosts,
    NoTameAfterStable,
    TameForgetsPet,
    UnreachedDone,
    CutCountsTried,
    EnderLeftBehind,
    TalkClosesOne,
    Count
};

#ifdef ERRAND_TASK_MUTANTS
inline TaskMutant taskMutant = TaskMutant::None;
inline bool TaskRuleBroken(TaskMutant which) { return taskMutant == which; }
#else
constexpr bool TaskRuleBroken(TaskMutant) { return false; }
#endif

// The place of a step in the stop's order: ErrandStep's own order
inline uint8_t StepRank(ErrandStep step)
{
    auto const swapped = [&step](TaskMutant mutant, ErrandStep a, ErrandStep b)
    {
        if (TaskRuleBroken(mutant) && (step == a || step == b))
            step = step == a ? b : a;
    };
    swapped(TaskMutant::HandInBeforeVendor, ErrandStep::Vendor, ErrandStep::TurnIn);
    swapped(TaskMutant::MailBeforeAuction, ErrandStep::Auction, ErrandStep::Mail);
    swapped(TaskMutant::DepositBeforeCraft, ErrandStep::Craft, ErrandStep::BankDeposit);
    return static_cast<uint8_t>(step);
}

// Puts a task in its place in the order. The tasks of a vendor visit keep the order they come in; the hand-ins are
// done from the plan's last to its first
inline void PutTask(std::vector<ErrandTask>& tasks, ErrandTask const& task)
{
    uint8_t const rank = StepRank(task.Step);
    bool const front = task.Step == ErrandStep::TurnIn;
    tasks.insert(std::find_if(tasks.begin(), tasks.end(), [rank, front](ErrandTask const& other)
                              { return StepRank(other.Step) > rank || (front && other.Step == ErrandStep::TurnIn); }),
                 task);
}

// Puts a task of a visit the stop makes once, unless it is still to do; the task then to do
inline ErrandTask& PutOnce(std::vector<ErrandTask>& tasks, ErrandTask const& task)
{
    auto const same = [&task](ErrandTask const& other)
    { return other.Step == task.Step && other.State == TaskState::ToDo; };
    auto const held = std::find_if(tasks.begin(), tasks.end(), same);
    if (held != tasks.end() && !TaskRuleBroken(TaskMutant::FollowUpTwice))
        return *held;
    PutTask(tasks, task);
    return *std::find_if(tasks.begin(), tasks.end(), same);
}

// The errands of the bank, the guild's bank, the mailbox and the auction house: a stop that takes these alone has no
// vendor visit (a mailbox beside a vendor does not send the bot to that vendor)
constexpr bool BoxErrand(ErrandKind kind)
{
    return kind == ErrandKind::BankWithdraw || kind == ErrandKind::BankDeposit || kind == ErrandKind::GuildBank ||
           kind == ErrandKind::Mail || kind == ErrandKind::Auction;
}

// The step that does an offer at a stop; none: the visit has no step for it (an inn's bind, a flight master)
constexpr std::optional<ErrandStep> StepOf(ErrandOffer const& offer)
{
    switch (offer.Kind)
    {
        case ErrandKind::BankWithdraw:
            return ErrandStep::BankWithdraw;
        case ErrandKind::GuildBank:
            return ErrandStep::GuildBank;
        case ErrandKind::Sell:
        case ErrandKind::Repair:
        case ErrandKind::BuyBag:
        case ErrandKind::Shop:
        case ErrandKind::PvpGear:
            return ErrandStep::Vendor;
        case ErrandKind::Ride:
            return offer.Service == SERVICE_MOUNT_VENDOR ? ErrandStep::Vendor : ErrandStep::Trainer;
        case ErrandKind::TurnIn:
            return ErrandStep::TurnIn;
        case ErrandKind::Train:
        case ErrandKind::Weapon:
        case ErrandKind::Profession:
            return ErrandStep::Trainer;
        case ErrandKind::Stable:
            return ErrandStep::Stable;
        case ErrandKind::Charter:
            return ErrandStep::GuildMaster;
        case ErrandKind::Tame:
            return ErrandStep::Tame;
        case ErrandKind::Auction:
            return ErrandStep::Auction;
        case ErrandKind::Mail:
            return ErrandStep::Mail;
        case ErrandKind::Craft:
            return ErrandStep::Craft;
        case ErrandKind::BankDeposit:
            return ErrandStep::BankDeposit;
        case ErrandKind::BindHearth:
        case ErrandKind::LearnFlight:
            break;
    }
    return std::nullopt;
}

// The one trainer of a stop: the class trainer at the stop that took the training errand, else a weapon master or a
// profession trainer at a stop that took its errand, else a riding trainer at each of its stops
inline std::optional<ErrandKind> TrainerKind(TripStop const& stop)
{
    auto const takes = [&stop](uint32_t service, ErrandKind kind)
    {
        return (stop.Services & service) &&
               std::any_of(stop.Errands.begin(), stop.Errands.end(),
                           [kind](ErrandOffer const& errand) { return errand.Kind == kind; });
    };
    if (takes(SERVICE_TRAINER, ErrandKind::Train))
        return ErrandKind::Train;
    if (takes(SERVICE_WEAPON_MASTER, ErrandKind::Weapon))
        return ErrandKind::Weapon;
    if (takes(SERVICE_PROFESSION_TRAINER, ErrandKind::Profession))
        return ErrandKind::Profession;
    if (stop.Services & SERVICE_RIDING_TRAINER)
        return ErrandKind::Ride;
    return std::nullopt;
}

// The tasks of a planned stop, in the order the bot does them. beast: where the beast stands that a stable's swap wants
inline std::vector<ErrandTask> TasksOf(TripStop const& stop, ErrandPlace const& beast)
{
    auto const takes = [&stop](ErrandKind kind)
    {
        return std::any_of(stop.Errands.begin(), stop.Errands.end(),
                           [kind](ErrandOffer const& errand) { return errand.Kind == kind; });
    };
    std::vector<ErrandTask> tasks;
    std::optional<ErrandKind> const trainer = TrainerKind(stop);
    bool const vendor = stop.Id && (stop.Services & SERVICE_VENDOR);
    bool passesVendor = false;  // an errand of the stop sends the bot to its vendor
    float training = 0.0f;
    uint32_t trainingId = 0;
    for (ErrandOffer const& errand : stop.Errands)
    {
        passesVendor = passesVendor || (vendor && !BoxErrand(errand.Kind));
        std::optional<ErrandStep> const step = StepOf(errand);
        if (!step)
            continue;
        ErrandTask task{.Step = *step, .Kind = errand.Kind, .Id = errand.Id, .WorthCopper = errand.WorthCopper};
        switch (*step)
        {
            case ErrandStep::Vendor:
                task.Entry = stop.Id;
                if (vendor)
                    PutTask(tasks, task);
                continue;
            case ErrandStep::TurnIn:
                task.Entry = errand.Target;
                task.IsObject = errand.TargetIsObject;
                PutTask(tasks, task);
                continue;
            case ErrandStep::Trainer:
                if (trainer == errand.Kind)
                {
                    training += errand.WorthCopper;
                    trainingId = errand.Id;
                }
                continue;
            case ErrandStep::Stable:
                task.Entry = stop.Id;
                task.Id = errand.Target;
                task.Beast = beast;
                break;
            case ErrandStep::GuildMaster:
                task.Entry = stop.Id;
                break;
            case ErrandStep::Tame:
                task.Entry = errand.Target;
                task.Id = 0;
                break;
            case ErrandStep::Craft:
                // The stop's auctioneer takes what the crafts make
                task.Posts = takes(ErrandKind::Auction) && !TaskRuleBroken(TaskMutant::PostUnplanned);
                break;
            case ErrandStep::BankDeposit:
                // The withdrawal's visit deposits too
                if (takes(ErrandKind::BankWithdraw))
                    continue;
                break;
            default:
                break;
        }
        PutOnce(tasks, task);
    }
    // A vendor the bot passes for another errand is visited too: it sells what it can
    if (passesVendor && !FindTask(tasks, ErrandStep::Vendor))
        PutTask(tasks, {.Step = ErrandStep::Vendor, .Kind = ErrandKind::Sell, .Entry = stop.Id, .Passing = true});
    if (uint32_t const entry = stop.Trainer ? stop.Trainer : stop.Id; trainer && entry)
        PutTask(
            tasks,
            {.Step = ErrandStep::Trainer, .Kind = *trainer, .Entry = entry, .Id = trainingId, .WorthCopper = training});
    return tasks;
}

// What an auction visit bought for this stop's crafts goes on here, whatever the trip planned: the mail that brings it
// and the crafts. saleCrafts: inputs bought to make for sale, whose products are listed after; greens: a green bought
// to disenchant. True when the crafts start anew
inline bool AddAfterAuction(std::vector<ErrandTask>& tasks, bool saleCrafts, bool greens)
{
    if (!saleCrafts && !greens)
        return false;
    if (!TaskRuleBroken(TaskMutant::NoMailAfterAuction))
        PutOnce(tasks, {.Step = ErrandStep::Mail, .Kind = ErrandKind::Mail});
    if (!TaskRuleBroken(TaskMutant::NoCraftAfterAuction))
    {
        ErrandTask& craft = PutOnce(tasks, {.Step = ErrandStep::Craft, .Kind = ErrandKind::Craft});
        craft.Posts = craft.Posts || (saleCrafts && !TaskRuleBroken(TaskMutant::SaleNotPosted)) ||
                      (greens && TaskRuleBroken(TaskMutant::GreenPosts));
    }
    return true;
}

// The state a stop's creature visit leaves its task: done once the kind acted; cut by a fight, teleport, reset, death
// or logout before it, not tried yet (CN.100); else tried, with nothing (a map change too: not tried would start the
// visit anew at every tick)
inline TaskState StateAfterVisit(BankMail::VisitEnd end)
{
    if (end == BankMail::VisitEnd::Done)
        return TaskState::Done;
    if (BankMail::IsInterruption(end) && end != BankMail::VisitEnd::MapChange)
        return TaskRuleBroken(TaskMutant::CutCountsTried) ? TaskState::Nothing : TaskState::ToDo;
    return TaskRuleBroken(TaskMutant::UnreachedDone) ? TaskState::Done : TaskState::Nothing;
}

// A stop's creature visit ended: its state on the running task. One vendor visit does all the stop's vendor tasks; an
// ender not there or not reached ends its other hand-ins too
inline void SettleVisit(std::vector<ErrandTask>& tasks, BankMail::VisitEnd end)
{
    auto const ran = std::find_if(tasks.begin(), tasks.end(),
                                  [](ErrandTask const& task) { return task.State == TaskState::Running; });
    if (ran == tasks.end())
        return;
    ErrandStep const step = ran->Step;
    uint32_t const entry = ran->Entry;
    bool const isObject = ran->IsObject;
    TaskState const state = StateAfterVisit(end);
    ran->State = state;
    if (step == ErrandStep::Vendor)
        for (ErrandTask& each : tasks)
            if (each.Step == step)
                each.State = state;
    if (step == ErrandStep::TurnIn && state == TaskState::Nothing && !TaskRuleBroken(TaskMutant::EnderLeftBehind))
        for (ErrandTask& each : tasks)
            if (each.Step == step && each.Entry == entry && each.IsObject == isObject && each.State == TaskState::ToDo)
                each.State = state;
}

// The hand-in talk at the ender ran: the hand-ins whose quest is no longer complete are done with it. The running one
// that is still complete waits for another talk where this one handed some in, else ends with nothing
template <typename StillComplete>
inline void SettleTalk(std::vector<ErrandTask>& tasks, StillComplete const& stillComplete)
{
    auto const ran = std::find_if(tasks.begin(), tasks.end(),
                                  [](ErrandTask const& task) { return task.State == TaskState::Running; });
    bool handedIn = false;
    for (ErrandTask& each : tasks)
    {
        bool const open = each.State == TaskState::ToDo || each.State == TaskState::Running;
        if (each.Step != ErrandStep::TurnIn || !open || stillComplete(each.Id))
            continue;
        each.State = TaskState::Done;
        handedIn = true;
        if (TaskRuleBroken(TaskMutant::TalkClosesOne))
            break;
    }
    if (ran != tasks.end() && ran->State == TaskState::Running)
        ran->State = handedIn ? TaskState::ToDo : TaskState::Nothing;
}

// The task whose box visit ended is done, and an auction visit adds what it bought. saleCrafts is asked of an auction
// visit alone. True when the stop's crafts start anew
template <typename SaleCrafts>
bool Settle(std::vector<ErrandTask>& tasks, SaleCrafts const& saleCrafts)
{
    auto const ran = std::find_if(tasks.begin(), tasks.end(),
                                  [](ErrandTask const& task) { return task.State == TaskState::Running; });
    if (ran == tasks.end())
        return false;
    ran->State = TaskState::Done;
    if (ran->Step != ErrandStep::Auction && ran->Step != ErrandStep::Post)
        return false;
    bool const greens = ran->Greens;
    return AddAfterAuction(tasks, saleCrafts(), greens);
}

// A craft visit of the stop began: what it makes is listed after the crafts, where the stop's craft task says so or
// the town run's own craft stands at an auctioneer (townRunPosts)
inline void AddAfterCraft(std::vector<ErrandTask>& tasks, bool townRunPosts)
{
    ErrandTask const* const craft = TaskToDo(tasks, ErrandStep::Craft);
    bool const posts = (craft && craft->Posts) || (townRunPosts && !TaskRuleBroken(TaskMutant::TownRunNotPosted));
    if (posts && !TaskRuleBroken(TaskMutant::NoPostAfterCraft))
        PutOnce(tasks, {.Step = ErrandStep::Post, .Kind = ErrandKind::Auction});
}

// The stable took the pet (its entry): the tame of the beast the swap wants, a stop of its own at stable.Beast. None:
// the swap names no beast
inline std::optional<ErrandTask> TameAfterStable(ErrandTask const& stable, uint32_t storedPet)
{
    if (!stable.Id || TaskRuleBroken(TaskMutant::NoTameAfterStable))
        return std::nullopt;
    return ErrandTask{.Step = ErrandStep::Tame,
                      .Kind = ErrandKind::Tame,
                      .Entry = stable.Id,
                      .Id = TaskRuleBroken(TaskMutant::TameForgetsPet) ? 0 : storedPet};
}

// NR12b: an auction visit is still ahead of a running trip from stop `from` on: the bank visit there finds the sale
// stock due for it. One that ran, or the post of what the crafts made, makes nothing due
template <typename Stop>
bool AuctionAhead(std::vector<Stop> const& stops, std::size_t from)
{
    for (std::size_t s = from; s < stops.size(); ++s)
        if (TaskToDo(stops[s].tasks, ErrandStep::Auction))
            return true;
    return false;
}

// NQ25: the trainer the planner ordered is the trip's first stop behind the `lead` hand-in stops (PN5), wherever it
// stands: no walk limit, no route limit, no worth test (the planner priced its journey, NQ.4 NQ.20). A stop of the trip
// that already has the trainer is moved to the front; else `ordered` is put there. No entry (an unordered trip), or
// none to add (`ordered` null: its spawn refused, NQ20) leaves the stops as they are. One class trainer a trip (NQL4a):
// the ordered one trains, so every other stop gives up its class trainer, and a stop left without a task goes
// (goal-train60-A: Stormwind's 914 trained, then the trip's own stop at 5480 beside it skipped train_short). A riding
// trainer, a weapon master and a profession trainer keep their stops. True when the trainer is the first stop
// afterwards. Stop needs `tasks`
template <typename Stop>
bool PutOrderedTrainerFirst(std::vector<Stop>& stops, uint32_t entry, Stop const* ordered, std::size_t lead = 0)
{
    if (!entry)
        return false;
    std::size_t at = std::min(lead, stops.size());
    auto const named = std::find_if(stops.begin(), stops.end(),
                                    [entry](Stop const& stop)
                                    {
                                        ErrandTask const* const trainer = FindTask(stop.tasks, ErrandStep::Trainer);
                                        return trainer && trainer->Entry == entry;
                                    });
    if (named != stops.end())
    {
        at = std::min(at, static_cast<std::size_t>(named - stops.begin()));
        std::rotate(stops.begin() + static_cast<std::ptrdiff_t>(at), named, named + 1);
    }
    else if (ordered)
        stops.insert(stops.begin() + static_cast<std::ptrdiff_t>(at), *ordered);
    else
        return false;
    for (std::size_t i = at + 1; i < stops.size();)
    {
        std::vector<ErrandTask>& tasks = stops[i].tasks;
        std::size_t const trained =
            std::erase_if(tasks, [](ErrandTask const& task) { return task.Kind == ErrandKind::Train; });
        if (trained && tasks.empty())
            stops.erase(stops.begin() + static_cast<std::ptrdiff_t>(i));
        else
            ++i;
    }
    return true;
}
}  // namespace WorldTravel

#endif
