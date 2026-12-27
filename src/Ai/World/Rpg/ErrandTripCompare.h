/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ERRANDTRIPCOMPARE_H
#define _PLAYERBOT_ERRANDTRIPCOMPARE_H

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "ErrandTrip.h"

// How the trip a goal's plan holds and the one its start builds differ, for the rows the errand start writes
namespace WorldTravel
{
struct TripDifference
{
    // plan_none (the goal holds no trip), plan_empty (the plan found no trip, the start has one), start_empty (the
    // other way round), empty_why (neither has one, for different reasons); a task: task_gone (the plan's alone),
    // task_new (the start's alone), task_with (the same visit to someone else), task_at (the same person elsewhere);
    // order (the same tasks in another order)
    char const* What = "";
    char const* Why = "";      // the NoTrip word, or the task's need (ErrandKindName)
    uint32_t Entry = 0;        // the start's, for task_gone the plan's
    uint32_t PlanEntry = 0;    // task_with: the plan's
    float WorthCopper = 0.0f;  // the task's
};

inline std::vector<TripDifference> CompareTrips(PlannedErrands const* planned, PlannedErrands const& started)
{
    if (!planned)
        return {{"plan_none", started.NoTrip ? started.NoTrip : ""}};
    if (planned->NoTrip && started.NoTrip)
        return std::string_view(planned->NoTrip) == started.NoTrip
                   ? std::vector<TripDifference>{}
                   : std::vector<TripDifference>{{"empty_why", started.NoTrip}};
    if (planned->NoTrip)
        return {{"plan_empty", planned->NoTrip}};
    if (started.NoTrip)
        return {{"start_empty", started.NoTrip}};

    struct Visit
    {
        ErrandPlace Place;
        ErrandTask Task;
        bool Matched = false;
    };
    auto const visitsOf = [](PlannedErrands const& trip)
    {
        std::vector<Visit> visits;
        for (PlannedStop const& stop : trip.Stops)
            for (ErrandTask const& task : stop.tasks)
                visits.push_back({stop.Place, task});
        return visits;
    };
    auto const samePlace = [](Visit const& a, Visit const& b) { return SamePlace(a.Place, b.Place); };
    auto const sameEntry = [](Visit const& a, Visit const& b) { return a.Task.Entry == b.Task.Entry; };
    std::vector<Visit> plan = visitsOf(*planned);
    std::vector<Visit> start = visitsOf(started);
    std::vector<TripDifference> differences;
    bool inOrder = plan.size() == start.size();
    // The closest match first: the same task, then the same person elsewhere, then someone else for the same need
    auto const match = [&](char const* what, auto const& same)
    {
        for (std::size_t i = 0; i < plan.size(); ++i)
            for (std::size_t j = 0; j < start.size() && !plan[i].Matched; ++j)
                if (!start[j].Matched && plan[i].Task.Step == start[j].Task.Step &&
                    plan[i].Task.Kind == start[j].Task.Kind && same(plan[i], start[j]))
                {
                    plan[i].Matched = start[j].Matched = true;
                    inOrder = inOrder && i == j;
                    if (what)
                        differences.push_back({what, ErrandKindName(start[j].Task.Kind), start[j].Task.Entry,
                                               plan[i].Task.Entry, start[j].Task.WorthCopper});
                }
    };
    match(nullptr, [&](Visit const& a, Visit const& b) { return samePlace(a, b) && sameEntry(a, b); });
    match("task_at", sameEntry);
    match("task_with", [](Visit const&, Visit const&) { return true; });
    for (Visit const& visit : plan)
        if (!visit.Matched)
            differences.push_back(
                {"task_gone", ErrandKindName(visit.Task.Kind), visit.Task.Entry, 0, visit.Task.WorthCopper});
    for (Visit const& visit : start)
        if (!visit.Matched)
            differences.push_back(
                {"task_new", ErrandKindName(visit.Task.Kind), visit.Task.Entry, 0, visit.Task.WorthCopper});
    if (differences.empty() && !inOrder)
        differences.push_back({"order", ""});
    return differences;
}

// The needs of two lists that are not the same: place by place in the fixed order
inline uint32_t NeedsApart(UpkeepNeeds::NeedList const& a, UpkeepNeeds::NeedList const& b)
{
    auto const key = [](UpkeepNeeds::Need const& need)
    {
        return std::make_tuple(need.kind, need.stock, need.item, need.vendor, need.trainer, need.copper, need.funded,
                               need.due, need.units, need.target, need.useItems);
    };
    std::size_t const both = std::min(a.needs.size(), b.needs.size());
    std::size_t apart = std::max(a.needs.size(), b.needs.size()) - both;
    for (std::size_t i = 0; i < both; ++i)
        apart += key(a.needs[i]) != key(b.needs[i]);
    return static_cast<uint32_t>(apart);
}

// The figures the start read otherwise than the plan did, by a word each; "none": all the same
inline std::string FiguresApart(TripFigures const& plan, TripFigures const& start)
{
    std::string words;
    auto const say = [&words](char const* word, bool apart)
    {
        if (apart)
            words += (words.empty() ? "" : "+") + std::string(word);
    };
    ErrandSnapshot const& a = plan.Bot;
    ErrandSnapshot const& b = start.Bot;
    say("speed", plan.Places.RunSpeed != start.Places.RunSpeed);
    say("place", Yards(plan.Places.Here, start.Places.Here) > 1.0f);
    say("trades", plan.Places.Trades != start.Places.Trades);
    say("money", a.Money != b.Money);
    say("slots", std::tie(a.FreeSlots, a.SellableSlots) != std::tie(b.FreeSlots, b.SellableSlots));
    say("needs", NeedsApart(plan.Needs, start.Needs) != 0);
    say("repair", plan.Repair != start.Repair);
    auto const rates = [](SlotRates const& of)
    { return std::tie(of.LootSlotsPerHour, of.TripMinutes, of.LostCopperPerHour, of.EarnCopperPerMinute); };
    say("rates", rates(a.Rates) != rates(b.Rates));
    auto const craft = [](CraftAt const& of) { return std::tie(of.Spell, of.WorthCopper, of.Line.Recipe, of.Slots); };
    say("craft", craft(a.Craft) != craft(b.Craft) || a.Profession.Spell != b.Profession.Spell);
    auto const mail = [](ErrandSnapshot const& of)
    { return std::tie(of.MailWaiting, of.MailSeenCopper, of.MailExpectedCopper, of.OrderMail); };
    auto const bank = [](ErrandSnapshot const& of)
    {
        return std::tie(of.BankDueCount, of.BankDueWorth, of.BankDepositSlots, of.BankStockWorth, of.GuildBankOpen,
                        of.GuildBankTrip);
    };
    auto const house = [](ErrandSnapshot const& of)
    { return std::tie(of.AuctionStockWorth, of.AuctionWantedWorth, of.AuctionGearWorth); };
    say("mail", mail(a) != mail(b));
    say("bank", bank(a) != bank(b));
    say("house", house(a) != house(b));
    say("quests", !std::equal(a.Completed.begin(), a.Completed.end(), b.Completed.begin(), b.Completed.end(),
                              [](CompletedQuest const& one, CompletedQuest const& other)
                              { return one.QuestId == other.QuestId && SamePlace(one.Place, other.Place); }));
    say("work", plan.Work.has_value() != start.Work.has_value() ||
                    (plan.Work && Yards(*plan.Work, *start.Work) > STOP_JOIN_YARDS));
    say("failures", plan.Failures.count != start.Failures.count);
    say("rune", plan.RuneDue != start.RuneDue);
    say("sick", plan.Sick != start.Sick);
    say("road", plan.Route.has_value() != start.Route.has_value());
    return words.empty() ? "none" : words;
}
}  // namespace WorldTravel

#endif
