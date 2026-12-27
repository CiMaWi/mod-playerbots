/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ERRANDTRIP_H
#define _PLAYERBOT_ERRANDTRIP_H

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

#include "CraftRules.h"
#include "ErrandRules.h"
#include "ErrandTasks.h"
#include "FailedAttemptRules.h"
#include "FarTaste.h"
#include "PlannerIndexes.h"
#include "RouteTypes.h"
#include "RuneRules.h"
#include "UpkeepIndex.h"
#include "UpkeepNeedRules.h"

// An errand trip from figures: the bot's map thread reads TripFigures (NewRpgErrandStart.cpp, ReadTrip), PlanErrands
// makes the trip from them. It reads no game state, so any thread may call it, and tests/errand-trips-selftest.cpp
// runs the same code. PlanErrandTrip (ErrandTrip.cpp) is PlanErrands with the vendors held to their road
namespace Planner
{
struct RouteCostInputs;  // PlannerRouteCost.h
}

namespace WorldTravel
{
// The selftest's wrong rules; outside its build TripRuleBroken is false at compile time
enum class TripMutant : uint8_t
{
    None,
    NeedStopPastCapLeftOut,
    DroppedVendorKept,
    OrderedStopNotFirst,
    RefusedPlaceKept,
    SickLeavesSafeArea,
    ForgeBesideStopForgotten,
    GoalRouteLeftOut,
    GoalGearLeftOut,
    GoalWorkLeftOut,
    TourPricedToFirstStop,
    NeedLeftToThePlan,
    TownByHubAt,
    TownlessStopNowhere,
    WantedLeavesTown,
    TownHandInsLeftOut,
    TownPastCapLost,
    PausedNeedPlanned,
    Count
};

#ifdef ERRAND_TASK_MUTANTS
inline TripMutant tripMutant = TripMutant::None;
inline bool TripRuleBroken(TripMutant which) { return tripMutant == which; }
#else
constexpr bool TripRuleBroken(TripMutant) { return false; }
#endif

constexpr float TOWNLESS_YARDS = 100.0f;  // round a group's stop that lies in no town

// CN.98: what takes a member out of the town is what the planner ranks as pressing: the stop's due errands, and the
// pet's and the guild master's, which a trip holds only when due
inline bool PressingOnTrip(TripTown const& town, ErrandKind kind)
{
    auto const bit = [](ErrandKind of) { return 1u << static_cast<uint32_t>(of); };
    uint32_t const own = bit(ErrandKind::Tame) | bit(ErrandKind::Stable) | bit(ErrandKind::Charter);
    return TripRuleBroken(TripMutant::WantedLeavesTown) || ((town.Pressing | own) & bit(kind));
}

// Where the bot stands and which services it may use
struct TripPlaces
{
    std::shared_ptr<Planner::PlannerIndexes const> Index;
    ErrandPlace Here;
    float RunSpeed = 0.0f;  // yards per second
    uint8_t Race = 0;
    uint32_t Level = 1;
    std::vector<uint32_t> Trades;  // the faction templates whose people trade with the bot, sorted
    std::optional<TripTown> Town;  // a member's trip at its group's stop

    // Whether the place is one of the town's; false without a town
    bool InTown(ErrandPlace const& place) const
    {
        if (!Town)
            return false;
        if (Town->Hub == Planner::NO_HUB)
            return !TripRuleBroken(TripMutant::TownlessStopNowhere) && Yards(Town->Stop, place) <= TOWNLESS_YARDS;
        return Town->Hub == (TripRuleBroken(TripMutant::TownByHubAt)
                                 ? Index->HubAt(place.MapId, place.X, place.Y, place.Z)
                                 : Index->TownAt(place.MapId, place.X, place.Y, place.Z));
    }

    float ReachYards() const { return ERRAND_MAX_WALK_MINUTES * 60.0f * RunSpeed; }
    // A mailbox, a vault or a station has no faction, only a zone
    bool Home(Planner::Service const& spot) const { return Planner::FarTaste::HomeService(spot.zoneId, Race, Level); }
    bool Usable(Planner::Service const& spot) const
    {
        return Home(spot) && std::binary_search(Trades.begin(), Trades.end(), spot.factionTemplate);
    }

    // The nearest `most` services of the kind within the errand walk that keep(service) accepts
    template <typename Keep>
    std::vector<Planner::Service const*> Near(Planner::ServiceKind kind, std::size_t most, Keep const& keep) const
    {
        std::vector<Planner::Service const*> result;
        for (Planner::Nearby const& found :
             Index->NearestWhere(kind, Here.MapId, Here.X, Here.Y, Here.Z, most, keep, ReachYards()))
            result.push_back(&Index->services[found.index]);
        if (!Town || TripRuleBroken(TripMutant::TownPastCapLost))
            return result;
        // The town's own nearest join, however many nearer ones lie outside it
        auto const ofTown = [&](Planner::Service const& spot)
        { return keep(spot) && InTown({spot.mapId, spot.x, spot.y, spot.z}); };
        for (Planner::Nearby const& found :
             Index->NearestWhere(kind, Here.MapId, Here.X, Here.Y, Here.Z, most, ofTown, ReachYards()))
            if (std::find(result.begin(), result.end(), &Index->services[found.index]) == result.end())
                result.push_back(&Index->services[found.index]);
        return result;
    }
};

struct BankMailReading;  // NewRpgErrandStart.cpp: the start's, which acts on it

struct TripFigures
{
    TripPlaces Places;
    std::shared_ptr<Planner::UpkeepIndex const> Upkeep;    // null: not built yet
    std::shared_ptr<UpkeepNeeds::VisitNeeds const> Visit;  // the needs as computed; null without the index
    UpkeepNeeds::NeedList Needs;                           // the same, funded once for the whole trip
    NeedLevel Repair = NeedLevel::None;
    uint8_t Class = 0;
    bool BuysAtVendors = false;
    bool BankMailWaits = false;            // the mail or the bank is worth a trip on a map without a vendor
    ErrandSnapshot Bot;                    // what the providers read; the plan adds the needs' parts and the stops
    std::vector<ServiceStop> CraftSupply;  // the vendors of the lagging craft's reagents
    std::vector<uint32_t> PvpSellers;      // who sells the trip's PvP item
    std::optional<ErrandPlace> Work;       // where the bot goes on after the trip
    bool WorkOfPlan = false;               // no order runs: its work is the first order of the plan it holds
    bool RuneDue = false;                  // a worn weapon lacks its rune
    bool NoProfession = false;             // a test's constraints
    bool NoAuction = false;
    bool Sick = false;
    std::vector<ErrandPlace> SafePlaces;  // a sick bot's: those of PlacesToJudge its walk reaches safely
    FailedAttempts::Record Failures;
    uint32_t NowMs = 0;
    std::optional<TravelRoute::Snapshot> Route;  // the road search's view of the bot; none: straight distances
    bool FreeRides = false;
    // CN.101: whether the errand for the task's need waits in the book of failures (GoalApply::WaitingNeeds); empty:
    // none does, and for a group's stop or an order, which keep it (CN.67)
    std::function<bool(ErrandTask const&)> Waiting;
    std::shared_ptr<BankMailReading const> BankMail;  // what the bank and mail part of Bot was read from
};

// What the job of a goal adds to the figures its submit read (ReadTripAtSubmit)
struct GoalTripParts
{
    TravelRoute::Snapshot const& Route;    // the road search's view of the bot
    std::optional<ErrandPlace> FirstWork;  // the new plan's first order: the start finds that plan held
    uint32_t GearCopper = 0;               // the strength buy trip's claim on the auctioneer; 0: another trip
};

// The figures of a goal's trip, as the errand start's own reading would give them were nothing to change until then
inline TripFigures GoalTripFigures(TripFigures figures, GoalTripParts const& parts)
{
    if (!TripRuleBroken(TripMutant::GoalRouteLeftOut))
        figures.Route = parts.Route;
    if (figures.WorkOfPlan && !TripRuleBroken(TripMutant::GoalWorkLeftOut))
        figures.Work = parts.FirstWork;
    if (figures.Bot.Governed && !figures.NoAuction && !TripRuleBroken(TripMutant::GoalGearLeftOut))
        figures.Bot.AuctionGearWorth = parts.GearCopper;
    return figures;
}

// The needs that open or join a stop, one of each kind per trip
struct NeedPicks
{
    UpkeepNeeds::Need const* Training = nullptr;
    UpkeepNeeds::Need const* Riding = nullptr;      // the lowest rank the funded gold pays
    UpkeepNeeds::Need const* Weapon = nullptr;      // the first weapon skill the funded gold pays
    UpkeepNeeds::Need const* Pet = nullptr;         // a hunter's beast to tame, or its swap
    UpkeepNeeds::Need const* Pvp = nullptr;         // the item of the largest gain
    UpkeepNeeds::Need const* Profession = nullptr;  // a learn or a rank; a tool is a stock need
    bool TrainingDue = false;                       // it makes a trip of its own; else it joins a stop near its trainer
    bool ProfessionDue = false;
};

// The profession need: the first due one with a trainer, a funded one before an unfunded one
inline UpkeepNeeds::Need const* ProfessionErrand(UpkeepNeeds::NeedList const& needs, bool buysAtVendors)
{
    UpkeepNeeds::Need const* profession = nullptr;
    for (UpkeepNeeds::Need const& need : needs.needs)
        if (buysAtVendors && need.kind == UpkeepKind::Profession && need.step != UpkeepNeeds::ProfessionStep::Tool &&
            need.due && need.trainer && need.copper > 0 &&
            (!profession || (!UpkeepNeeds::ProfessionErrandDue(*profession) && UpkeepNeeds::ProfessionErrandDue(need))))
            profession = &need;
    return profession;
}

// A need whose share buys nothing puts no stop on the trip (UpkeepNeeds::StopBuys)
inline NeedPicks PicksOf(UpkeepNeeds::NeedList const& needs, bool buysAtVendors)
{
    NeedPicks picks;
    UpkeepNeeds::Need const* const learnable = ProfessionErrand(needs, buysAtVendors);
    picks.Profession = learnable && UpkeepNeeds::StopBuys(*learnable) ? learnable : nullptr;
    picks.ProfessionDue = picks.Profession && UpkeepNeeds::ProfessionErrandDue(*picks.Profession);
    for (UpkeepNeeds::Need const& need : needs.needs)
    {
        if (need.kind == UpkeepKind::TrainerSpell)
            picks.Training = UpkeepNeeds::StopBuys(need) ? &need : nullptr;
        else if (!picks.Riding && buysAtVendors && UpkeepNeeds::RidingErrandDue(need))
            picks.Riding = &need;
        else if (!picks.Weapon && buysAtVendors && UpkeepNeeds::WeaponErrandDue(need))
            picks.Weapon = &need;
        else if (!picks.Pet && buysAtVendors && UpkeepNeeds::PetErrandDue(need) && UpkeepNeeds::StopBuys(need))
            picks.Pet = &need;
        else if (!picks.Pvp && buysAtVendors && UpkeepNeeds::PvpErrandDue(need))
            picks.Pvp = &need;
    }
    picks.TrainingDue = picks.Training && UpkeepNeeds::TrainingLevel(*picks.Training) >= NeedLevel::Pressing;
    return picks;
}

// The vendors of the bot's map that trade with it
struct TripVendors
{
    struct Vendor
    {
        Planner::Service const* Spawn = nullptr;
        float Yards = 0.0f;
        Planner::StockMask Covers = 0;  // the payable stock kinds it answers (UpkeepNeeds::VendorCover)
        bool Repairs = false;
        bool InReach = false;  // within the errand walk
        bool InTown = false;   // of the trip's town (TripPlaces::InTown)
    };

    std::vector<Vendor> Known;  // nearest first
    std::size_t Unusable = 0;   // those that do not trade with it
};

inline TripVendors VendorsOf(TripFigures const& figures, Planner::StockMask dueKinds, Planner::StockMask otherKinds)
{
    TripPlaces const& places = figures.Places;
    std::unordered_map<uint32_t, Planner::StockMask> cover;
    if (figures.Visit && figures.Upkeep && (dueKinds | otherKinds))
        cover = UpkeepNeeds::VendorCover(*figures.Upkeep, figures.Visit->snapshot, figures.Needs,
                                         static_cast<Planner::StockMask>(dueKinds | otherKinds));
    TripVendors vendors;
    for (Planner::Nearby const& found : places.Index->NearestAll(Planner::ServiceKind::Vendor, places.Here.MapId,
                                                                 places.Here.X, places.Here.Y, places.Here.Z))
    {
        Planner::Service const& spawn = places.Index->services[found.index];
        if (!places.Usable(spawn))
        {
            ++vendors.Unusable;
            continue;
        }
        auto const covered = cover.find(spawn.entry);
        vendors.Known.push_back(
            {&spawn, found.distance, covered != cover.end() ? covered->second : Planner::StockMask(0),
             (spawn.npcFlags & Planner::NpcFlag::REPAIR) != 0, found.distance <= places.ReachYards(),
             places.InTown({spawn.mapId, spawn.x, spawn.y, spawn.z})});
    }
    return vendors;
}

// A due stock no vendor in reach sells: too far, or on no vendor of this map
struct NeedSkip
{
    std::size_t Need = 0;  // into TripFigures::Needs
    char const* Reason = "";
};

struct PlannedStop
{
    ErrandPlace Place;
    std::vector<ErrandTask> tasks;  // named as NewRpgInfo::ErrandStop's, which the rules over stops read
};

struct PlannedErrands
{
    std::shared_ptr<TripFigures const> Read;  // a goal's trip: the figures it was planned from
    // Why there is no trip: no_vendor (none known, and nothing else to go for), no_stop (the order's could not be
    // placed), place_refused, not_worth; null: Stops is the trip
    char const* NoTrip = nullptr;
    bool Unplanned = false;            // refused before any stop was weighed
    char const* RepairSkip = nullptr;  // a pressing repair with no repairer (no_repairer) or none in reach (too_far)
    bool KnownRepairer = false;        // the map has one that trades with the bot
    std::vector<NeedSkip> Skips;
    uint32_t NearestVendor = 0;  // the entry of the map's nearest vendor that trades with the bot; 0: none
    ErrandPlace NearestPlace;
    float NearestYards = 0.0f;
    std::size_t KnownVendors = 0;
    std::size_t UnusableVendors = 0;
    ErrandSnapshot Bot;  // the providers' view the trip was planned from
    TripRequest Request;
    TripPlan Plan;
    std::vector<DroppedVendor> Dropped;  // left out for their road
    std::vector<Refusal> PlaceRefused;   // left out by the record of failed attempts
    std::vector<ErrandTask> Waiting;     // left out because their need's errand waits
    std::vector<PlannedStop> Stops;
    bool OrderLost = false;  // no_stop: a trip without the order's stop is none
    bool Ordered = false;    // the order's stop was put in its place, not only moved there
    bool Sells = false;      // the trip visits a vendor
    bool Learns = false;     // it visits a trainer
    float Minutes = 0.0f;    // a goal's trip: what the planner priced it at (TripMinutes)
};

inline ErrandPlace PlaceOf(Planner::Service const& spawn) { return {spawn.mapId, spawn.x, spawn.y, spawn.z}; }

inline void AddSpawnStops(std::vector<Planner::Service const*> const& spawns, uint32_t service,
                          std::vector<ServiceStop>& stops)
{
    for (Planner::Service const* spawn : spawns)
        stops.push_back({spawn->entry, PlaceOf(*spawn), service});
}

constexpr std::size_t PERSON_STOPS = 3;  // the spawns of one trainer, stable master or guild master a trip knows

inline void AddTrainerStops(TripPlaces const& places, Planner::UpkeepTrainer const& trainer, uint32_t service,
                            std::vector<ServiceStop>& stops)
{
    if (!trainer.key)
        return;
    AddSpawnStops(places.Near(Planner::ServiceKind::Trainer, PERSON_STOPS,
                              [&](Planner::Service const& spawn)
                              {
                                  return std::binary_search(trainer.entries.begin(), trainer.entries.end(),
                                                            spawn.entry) &&
                                         places.Usable(spawn);
                              }),
                  service, stops);
}

// A vendor stop within STOP_JOIN_YARDS of a trainer takes it too; each trainer's own spawns are stops as well
inline void JoinAndAddTrainers(std::vector<ServiceStop>& stops, std::vector<ServiceStop> const& trainers,
                               uint32_t service)
{
    JoinTrainers(stops, trainers, service);
    stops.insert(stops.end(), trainers.begin(), trainers.end());
}

// The nearest stations of a focus; a stop within STOP_JOIN_YARDS of one takes the station too
inline void AddStationStops(TripPlaces const& places, uint32_t focus, std::vector<ServiceStop>& stops)
{
    constexpr std::size_t STATION_STOPS = 3;
    std::vector<ServiceStop> stations;
    AddSpawnStops(places.Near(Planner::ServiceKind::Station, STATION_STOPS,
                              [&](Planner::Service const& spot) { return spot.focus == focus && places.Home(spot); }),
                  SERVICE_STATION, stations);
    MergeServiceStops(stops, stations);
}

// The town run's stops: its stations, then the supply vendors by their entry: a merge by distance would put the supply
// on another vendor's stop, which the visit uses in its place
inline void AddCraftLineStops(TripPlaces const& places, std::vector<ServiceStop> const& supply, ErrandSnapshot& bot)
{
    CraftLine const& line = bot.Craft.Line;
    if (line.Focus && !line.Carried)
        AddStationStops(places, line.Focus, bot.Stops);
    for (ServiceStop const& vendor : supply)
    {
        auto const same =
            std::find_if(bot.Stops.begin(), bot.Stops.end(), [&vendor](ServiceStop const& stop)
                         { return stop.Id == vendor.Id && Yards(stop.Place, vendor.Place) <= STOP_JOIN_YARDS; });
        if (same != bot.Stops.end())
            same->Services |= vendor.Services;
        else
            bot.Stops.push_back(vendor);
    }
}

// The mailboxes, vaults, bankers and auctioneers the bot has something to do at (each kind's nearest few): on the
// vendor stops within STOP_JOIN_YARDS, else stops of their own. noAuction: a test's bot buys and lists nothing
inline void AddBankMailStops(TripPlaces const& places, bool noAuction, ErrandSnapshot& bot)
{
    constexpr std::size_t BANK_MAIL_STOPS = 4;
    if (!bot.Governed)
        return;
    bool const mail = bot.MailWaiting || bot.MailSeenCopper || bot.MailExpectedCopper || bot.OrderMail;
    bool const bank = bot.BankDueCount || bot.BankDepositSlots || bot.BankStockWorth;
    bool const auction = bot.AuctionStockWorth || bot.AuctionWantedWorth || bot.AuctionGearWorth || bot.BankStockWorth;
    // A lagging line's town run needs a stop with an auctioneer and a mailbox (SERVICE_TOWN), and the banker when its
    // reagents lie in the bank
    CraftLine const& line = bot.Craft.Line;
    bool const run = line.LagPoints && line.Recipe && KnownOnTrip(bot);
    bool const town = run && !noAuction;
    bool const townBank = run && std::any_of(line.Reagents.begin(), line.Reagents.end(),
                                             [](CraftReagent const& unit) { return unit.Bank > 0; });
    if (!mail && !bank && !auction && !town && !townBank && !bot.GuildBankOpen)
        return;

    auto const home = [&places](Planner::Service const& spot) { return places.Home(spot); };
    auto const usable = [&places](Planner::Service const& spot) { return places.Usable(spot); };
    std::vector<ServiceStop> extras;
    auto const push = [&extras](Planner::Service const& spot, uint32_t service)
    { extras.push_back({spot.IsObject() ? 0 : spot.entry, PlaceOf(spot), service}); };
    if (mail)
        for (Planner::Service const* spot : places.Near(Planner::ServiceKind::Mailbox, BANK_MAIL_STOPS, home))
            push(*spot, SERVICE_MAILBOX);
    if (bot.GuildBankOpen)
        for (Planner::Service const* spot : places.Near(Planner::ServiceKind::GuildBank, BANK_MAIL_STOPS, home))
            push(*spot, SERVICE_GUILD_BANK);
    if (bank || townBank)
        for (Planner::Service const* spot : places.Near(Planner::ServiceKind::Banker, BANK_MAIL_STOPS, usable))
            push(*spot, SERVICE_BANKER);
    if (auction || town)
    {
        // A town run's auctioneer brings the mailbox nearest it within STOP_JOIN_YARDS, whatever mailboxes lie nearest
        // the bot. With a town run only such auctioneers are offered, so the purchase falls where its mail is taken;
        // with none of them the nearest serve the auction errand alone
        std::vector<Planner::Service const*> const auctioneers =
            places.Near(Planner::ServiceKind::Auctioneer, BANK_MAIL_STOPS, usable);
        std::vector<Planner::Service const*> joined;
        if (town)
            for (Planner::Service const* spot : auctioneers)
            {
                std::vector<Planner::Nearby> const box = places.Index->NearestWhere(
                    Planner::ServiceKind::Mailbox, spot->mapId, spot->x, spot->y, spot->z, 1, home, STOP_JOIN_YARDS);
                if (box.empty())
                    continue;
                push(places.Index->services[box.front().index], SERVICE_MAILBOX);
                joined.push_back(spot);
            }
        for (Planner::Service const* spot : joined.empty() ? auctioneers : joined)
            push(*spot, SERVICE_AUCTIONEER);
    }
    MergeServiceStops(bot.Stops, extras);
}

// The nearest vendors in reach, and as many more of those that answer a need; past that cap a stop still joins when it
// answers what no nearer stop does (a city's many food and tool vendors do not crowd out its one poison or reagent
// vendor)
inline void AddVendorStops(TripVendors const& vendors, Planner::StockMask dueKinds, bool repairing, ErrandSnapshot& bot)
{
    constexpr std::size_t VENDOR_STOPS = 8;
    std::size_t plainStops[2] = {};  // outside the trip's town and in it: the cap is each's own
    std::size_t needStops[2] = {};
    Planner::StockMask dueTaken = 0;
    bool repairTaken = false;
    bool mountTaken = false;
    bool pvpTaken = false;
    for (TripVendors::Vendor const& vendor : vendors.Known)
    {
        if (!vendor.InReach)
            continue;
        uint32_t const entry = vendor.Spawn->entry;
        bool const repairStop = repairing && vendor.Repairs;
        bool const mountStop = bot.Riding.MountVendor && entry == bot.Riding.MountVendor;
        bool const pvpStop = bot.Pvp.Vendor && entry == bot.Pvp.Vendor;
        bool const answers = (vendor.Covers & dueKinds) || repairStop || mountStop || pvpStop;
        bool const answersNew = (vendor.Covers & dueKinds & ~dueTaken) || (repairStop && !repairTaken) ||
                                (mountStop && !mountTaken) || (pvpStop && !pvpTaken);
        bool const ofTown = vendor.InTown && !TripRuleBroken(TripMutant::TownPastCapLost);
        std::size_t& count = answers ? needStops[ofTown] : plainStops[ofTown];
        if (count >= VENDOR_STOPS && (!answersNew || TripRuleBroken(TripMutant::NeedStopPastCapLeftOut)))
            continue;
        dueTaken |= static_cast<Planner::StockMask>(vendor.Covers & dueKinds);
        repairTaken = repairTaken || repairStop;
        mountTaken = mountTaken || mountStop;
        pvpTaken = pvpTaken || pvpStop;
        ++count;
        bot.Stops.push_back({entry, PlaceOf(*vendor.Spawn), VendorServices(bot, entry, vendor.Repairs, vendor.Covers)});
    }
}

// The needs' parts of the providers' view
inline void AddNeeds(TripFigures const& figures, NeedPicks const& picks, TripVendors const& vendors,
                     ErrandSnapshot& bot)
{
    if (picks.Training)
        bot.Training = {picks.Training->units, picks.Training->levelsBehind, picks.TrainingDue, picks.Training->item};
    if (UpkeepNeeds::Need const* const riding = picks.Riding)
    {
        // The mount at the nearest vendor in reach that sells one for the rank at its price (each race's vendor sells
        // its own mounts at the one price; the need names the vendor its pricing met first)
        uint32_t mountVendor = riding->vendor;
        UpkeepNeeds::RankValue const* const rank = UpkeepNeeds::BoughtRank(figures.Needs, riding->item);
        if (figures.Upkeep && rank && riding->vendor)
            for (TripVendors::Vendor const& vendor : vendors.Known)
                if (vendor.InReach && UpkeepNeeds::MountSoldBy(*figures.Upkeep, figures.Places.Race, figures.Class,
                                                               *rank, vendor.Spawn->entry))
                {
                    mountVendor = vendor.Spawn->entry;
                    break;
                }
        bot.Riding = {riding->item, mountVendor, riding->trainer != 0};
    }
    if (picks.Pvp)
    {
        // The nearest vendor in reach that sells it, else the pick's (the nearest spawn when the needs were read)
        uint32_t pvpVendor = picks.Pvp->vendor;
        for (TripVendors::Vendor const& vendor : vendors.Known)
            if (vendor.InReach && std::find(figures.PvpSellers.begin(), figures.PvpSellers.end(),
                                            vendor.Spawn->entry) != figures.PvpSellers.end())
            {
                pvpVendor = vendor.Spawn->entry;
                break;
            }
        bot.Pvp = {picks.Pvp->item, pvpVendor};
    }
    if (picks.Weapon)
        bot.Weapon = {picks.Weapon->item};
    if (picks.Profession)
        bot.Profession = {picks.Profession->item, picks.ProfessionDue};
    if (UpkeepNeeds::Need const* const pet = picks.Pet)
    {
        ErrandPlace const at{pet->beastAt.map, pet->beastAt.x, pet->beastAt.y, pet->beastAt.z};
        if (pet->swap)
            bot.Stable = {pet->beast, at};
        else
            bot.Pet = {pet->beast, at};
    }
}

// The people the needs ask for: trainers, stable masters, guild masters
inline void AddPeopleStops(TripFigures const& figures, NeedPicks const& picks, ErrandSnapshot& bot)
{
    TripPlaces const& places = figures.Places;
    if (Planner::UpkeepIndex const* const index = figures.Upkeep.get())
    {
        if (picks.Training)
        {
            // Every class trainer that serves the lesson; a starter trainer that teaches only the first levels is none
            std::vector<ServiceStop> trainers;
            for (Planner::UpkeepTrainer const& trainer : index->trainers)
                if (UpkeepNeeds::Serves(*index, trainer, figures.Class,
                                        {picks.Training->trainer, picks.Training->lastSpell}))
                    AddTrainerStops(places, trainer, SERVICE_TRAINER, trainers);
            JoinAndAddTrainers(bot.Stops, trainers, SERVICE_TRAINER);
        }
        // Each race's riding trainer is a trainer of its own
        if (picks.Riding && picks.Riding->trainer)
            for (Planner::UpkeepTrainer const& trainer : index->trainers)
                if (trainer.kind == Planner::TrainerKind::Mount &&
                    UpkeepNeeds::Teaches(*index, trainer, picks.Riding->item))
                    AddTrainerStops(places, trainer, SERVICE_RIDING_TRAINER, bot.Stops);
        if (picks.Weapon)
        {
            std::vector<ServiceStop> masters;
            for (Planner::WeaponSkill const& skill : index->weaponSkills)
                if (skill.spellId == picks.Weapon->item)
                    for (uint32_t const key : skill.trainers)
                    {
                        auto const trainer =
                            std::find_if(index->trainers.begin(), index->trainers.end(),
                                         [key](Planner::UpkeepTrainer const& known) { return known.key == key; });
                        if (trainer != index->trainers.end())
                            AddTrainerStops(places, *trainer, SERVICE_WEAPON_MASTER, masters);
                    }
            JoinAndAddTrainers(bot.Stops, masters, SERVICE_WEAPON_MASTER);
        }
        if (picks.Profession)
        {
            std::vector<ServiceStop> teachers;
            for (Planner::UpkeepTrainer const& trainer : index->trainers)
                if (trainer.kind == Planner::TrainerKind::Tradeskill &&
                    UpkeepNeeds::Teaches(*index, trainer, picks.Profession->item))
                    AddTrainerStops(places, trainer, SERVICE_PROFESSION_TRAINER, teachers);
            JoinAndAddTrainers(bot.Stops, teachers, SERVICE_PROFESSION_TRAINER);
        }
    }
    auto const usable = [&places](Planner::Service const& spot) { return places.Usable(spot); };
    if (picks.Pet && picks.Pet->swap)
        AddSpawnStops(places.Near(Planner::ServiceKind::StableMaster, PERSON_STOPS, usable), SERVICE_STABLE_MASTER,
                      bot.Stops);
    if (bot.MasterTask)
        AddSpawnStops(places.Near(Planner::ServiceKind::GuildMaster, PERSON_STOPS, usable), SERVICE_GUILD_MASTER,
                      bot.Stops);
}

// The stops known and the errands offered, before any is left out
struct TripView
{
    NeedPicks Picks;
    TripVendors Vendors;
    char const* RepairSkip = nullptr;
    std::vector<NeedSkip> Skips;
    ErrandSnapshot Bot;
    std::vector<ErrandOffer> Offers;
};

inline TripView ViewOf(TripFigures const& figures)
{
    TripView view;
    // The trip's plan funds its needs once: its stops spend what that gives them
    Planner::StockMask const dueKinds = UpkeepNeeds::PayableKinds(figures.Needs, true);
    Planner::StockMask const otherKinds = UpkeepNeeds::PayableKinds(figures.Needs, false);
    view.Picks = PicksOf(figures.Needs, figures.BuysAtVendors);
    view.Vendors = VendorsOf(figures, dueKinds, otherKinds);
    std::vector<TripVendors::Vendor> const& known = view.Vendors.Known;

    NeedLevel repair = figures.Repair;
    if (repair != NeedLevel::None)
    {
        bool const pressing = repair >= NeedLevel::Pressing;
        auto const repairer =
            std::find_if(known.begin(), known.end(), [](TripVendors::Vendor const& vendor) { return vendor.Repairs; });
        if (repairer == known.end() || WalkMinutes(repairer->Yards, figures.Places.RunSpeed) > ERRAND_MAX_WALK_MINUTES)
        {
            if (pressing)
                view.RepairSkip = repairer == known.end() ? "no_repairer" : "too_far";
            repair = NeedLevel::None;
        }
    }

    Planner::StockMask dueInReach = 0;
    Planner::StockMask covered = 0;
    for (TripVendors::Vendor const& vendor : known)
    {
        covered |= vendor.Covers;
        if (WalkMinutes(vendor.Yards, figures.Places.RunSpeed) <= ERRAND_MAX_WALK_MINUTES)
            dueInReach |= static_cast<Planner::StockMask>(vendor.Covers & dueKinds);
    }
    for (std::size_t i = 0; i < figures.Needs.needs.size(); ++i)
    {
        UpkeepNeeds::Need const& need = figures.Needs.needs[i];
        Planner::StockMask const bit = Planner::StockBit(need.stock);
        if (need.due && UpkeepNeeds::StockPayable(need) && !(dueInReach & bit))
            view.Skips.push_back({i, covered & bit ? "too_far" : "no_vendor"});
    }

    view.Bot = figures.Bot;
    view.Bot.Repair = repair;
    view.Bot.DueStock = dueKinds;
    view.Bot.OtherStock = otherKinds;
    AddNeeds(figures, view.Picks, view.Vendors, view.Bot);
    AddVendorStops(view.Vendors, dueKinds, repair >= NeedLevel::Pressing, view.Bot);
    AddPeopleStops(figures, view.Picks, view.Bot);
    // The town run's stops before the bank and mail part, which adds its town
    AddCraftLineStops(figures.Places, figures.CraftSupply, view.Bot);
    AddBankMailStops(figures.Places, figures.NoAuction, view.Bot);
    if (view.Bot.Craft.Focus)
        AddStationStops(figures.Places, view.Bot.Craft.Focus, view.Bot.Stops);

    view.Offers = CollectOffers(view.Bot, TripProviders());
    if (figures.NoProfession)
        std::erase_if(
            view.Offers,
            [](ErrandOffer const& offer)
            {
                return offer.Kind == ErrandKind::Profession ||
                       (offer.Kind == ErrandKind::Shop && offer.Id == Planner::StockBit(Planner::UpkeepStock::Tool));
            });
    if (figures.NoAuction)
        DropAuctionOffers(view.Offers);
    return view;
}

// The places a sick bot's trip may come to: the reader asks the game which of them its walk reaches inside its safe
// area (TripFigures::SafePlaces), as the zone of a place is the map's to say
inline std::vector<ErrandPlace> PlacesToJudge(TripFigures const& figures)
{
    TripView const view = ViewOf(figures);
    std::vector<ErrandPlace> places;
    for (ServiceStop const& stop : view.Bot.Stops)
        places.push_back(stop.Place);
    for (ErrandOffer const& offer : view.Offers)
        if (offer.Placed && !ErrandStartsFight(offer.Kind))
            places.push_back(offer.Place);
    return places;
}

inline bool SamePlace(ErrandPlace const& a, ErrandPlace const& b)
{
    return a.MapId == b.MapId && a.X == b.X && a.Y == b.Y && a.Z == b.Z;
}

// A sick bot keeps to the safe area it stands in
inline bool SickMayGo(TripFigures const& figures, ErrandPlace const& place)
{
    return TripRuleBroken(TripMutant::SickLeavesSafeArea) ||
           std::any_of(figures.SafePlaces.begin(), figures.SafePlaces.end(),
                       [&place](ErrandPlace const& safe) { return SamePlace(safe, place); });
}

// The record of failed attempts refuses the place
inline bool PlaceRefused(TripFigures const& figures, ErrandPlace const& place)
{
    return !FailedAttempts::PickRefusedBy(figures.Failures, SightPoint{place.MapId, place.X, place.Y, place.Z},
                                          figures.NowMs)
                .empty();
}

// A member's trip at its group's stop (CN.85): no service stop and no placed errand outside the town, but for a
// pressing need (`pressing(kind)`) no place of the town serves: then the places that do stay
template <typename InTown, typename Pressing>
inline void KeepTownErrands(std::vector<ServiceStop>& stops, std::vector<ErrandOffer>& offers, InTown const& inTown,
                            Pressing const& pressing)
{
    auto const takes = [](ServiceStop const& stop, ErrandOffer const& offer)
    { return StopTakes({stop.Place, stop.Services, stop.Id, stop.Trainer, false, 0.0f, {}}, offer); };
    std::vector<ErrandOffer> away;
    for (ErrandOffer const& offer : offers)
        if (pressing(offer.Kind) &&
            (offer.Placed ? !inTown(offer.Place)
                          : std::none_of(stops.begin(), stops.end(), [&](ServiceStop const& stop)
                                         { return inTown(stop.Place) && takes(stop, offer); })))
            away.push_back(offer);
    std::erase_if(stops,
                  [&](ServiceStop const& stop)
                  {
                      return !inTown(stop.Place) && std::none_of(away.begin(), away.end(), [&](ErrandOffer const& offer)
                                                                 { return takes(stop, offer); });
                  });
    if (TripRuleBroken(TripMutant::TownHandInsLeftOut))
        return;
    std::erase_if(offers, [&](ErrandOffer const& offer)
                  { return offer.Placed && !pressing(offer.Kind) && !inTown(offer.Place); });
}

inline PlannedStop OneTaskStop(ErrandPlace const& place, ErrandStep step, ErrandKind kind, uint32_t entry)
{
    return {place, {{.Step = step, .Kind = kind, .Entry = entry}}};
}

// The nearest vendor in reach that serves the order and whose road fits, at a place neither refused nor, for a sick
// bot, outside its safe area
inline std::optional<PlannedStop> OrderedVendor(TripFigures const& figures, TripOrder const& order,
                                                TripVendors const& vendors, VendorsByRoad& roads)
{
    auto const serves = [&order](TripVendors::Vendor const& vendor)
    {
        if (order.VendorNeed)
            return *order.VendorNeed != ErrandKind::Repair || vendor.Repairs;
        return std::find(order.Vendors.begin(), order.Vendors.end(), vendor.Spawn->entry) != order.Vendors.end();
    };
    for (TripVendors::Vendor const& vendor : vendors.Known)
    {
        ErrandPlace const at = PlaceOf(*vendor.Spawn);
        if (vendor.InReach && serves(vendor) && !PlaceRefused(figures, at) &&
            (!figures.Sick || SickMayGo(figures, at)) && roads.Fits(vendor.Spawn->entry, at))
            return OneTaskStop(at, ErrandStep::Vendor, order.VendorNeed.value_or(ErrandKind::Sell),
                               vendor.Spawn->entry);
    }
    return std::nullopt;
}

// The order's trainer or runeforge wherever it stands, held to neither the walk nor the road limit; none for an order
// without one or a refused place
inline std::optional<PlannedStop> OrderedPerson(TripFigures const& figures, TripOrder const& order)
{
    if (order.Trainer && !PlaceRefused(figures, order.TrainerPlace))
        return OneTaskStop(order.TrainerPlace, ErrandStep::Trainer, ErrandKind::Train, order.Trainer);
    if (order.Forge && !order.Trainer && !PlaceRefused(figures, order.ForgePlace))
        return OneTaskStop(order.ForgePlace, ErrandStep::Rune, ErrandKind::Craft, 0);
    return std::nullopt;
}

// Another vendor that serves the need and that the trip stops at for something else, when it stops at the need's own
// vendor (`bound`) for nothing else
inline std::optional<PlannedStop> VendorOnTheWay(TripPlan const& plan, ErrandKind need, ErrandPlace const& bound)
{
    std::optional<PlannedStop> other;
    for (TripStop const& stop : plan.Stops)
    {
        bool const busy =
            stop.OnRoute || std::any_of(stop.Errands.begin(), stop.Errands.end(),
                                        [need](ErrandOffer const& errand) { return errand.Kind != need; });
        if (!busy)
            continue;
        if (Yards(stop.Place, bound) <= STOP_JOIN_YARDS)
            return std::nullopt;
        if (!other && stop.Id && (stop.Services & SERVICE_VENDOR) &&
            (need != ErrandKind::Repair || (stop.Services & SERVICE_REPAIR)))
            other = OneTaskStop(stop.Place, ErrandStep::Vendor, need, stop.Id);
    }
    return other;
}

// Makes the order's stop the trip's first behind the `lead` hand-in stops: the trip's own stop of that entry, else
// `spot`. True when it is that stop (the trainer), or was added (the vendor). The order's vendor is the trip's purpose:
// behind a far stop its sale or its bag would wait minutes beside it
inline bool PutOrderedStop(TripOrder const& order, std::optional<PlannedStop> const& spot, std::size_t lead,
                           std::vector<PlannedStop>& stops)
{
    if (order.Trainer)
        return PutOrderedTrainerFirst(stops, order.Trainer, spot ? &*spot : nullptr, lead);
    if (order.Forge || !spot)
        return false;
    auto const first = stops.begin() + static_cast<std::ptrdiff_t>(TripRuleBroken(TripMutant::OrderedStopNotFirst)
                                                                       ? stops.size()
                                                                       : std::min(lead, stops.size()));
    auto const named = std::find_if(stops.begin(), stops.end(),
                                    [&spot](PlannedStop const& stop)
                                    {
                                        ErrandTask const* const vendor = FindTask(stop.tasks, ErrandStep::Vendor);
                                        return vendor && vendor->Entry == spot->tasks.front().Entry;
                                    });
    if (named != stops.end())
    {
        if (named > first)
            std::rotate(first, named, named + 1);
        return false;
    }
    stops.insert(first, *spot);
    return true;
}

// The runeforge's stop for a bot whose weapons lack a rune (RuneRules::PlaceForge): the order's forge, else one beside
// a stop of the trip. An ordered forge takes the class trainer beside it along when `training` buys there. True when
// the trip has it
inline bool PlaceForgeStop(TripFigures const& figures, UpkeepNeeds::Need const* training,
                           std::optional<PlannedStop> const& ordered, std::size_t lead, std::vector<PlannedStop>& stops)
{
    if (!ordered && (!figures.RuneDue || TripRuleBroken(TripMutant::ForgeBesideStopForgotten)))
        return false;
    TripPlaces const& places = figures.Places;
    PlannedStop forge;
    if (ordered)
    {
        forge = *ordered;
        auto const teaches = [&](Planner::Service const& spawn)
        {
            return places.Usable(spawn) && !PlaceRefused(figures, PlaceOf(spawn)) &&
                   UpkeepNeeds::EntryServes(*figures.Upkeep, spawn.entry, figures.Class,
                                            {training->trainer, training->lastSpell});
        };
        if (figures.Upkeep && training)
            for (Planner::Nearby const& found :
                 places.Index->NearestWhere(Planner::ServiceKind::Trainer, forge.Place.MapId, forge.Place.X,
                                            forge.Place.Y, forge.Place.Z, 1, teaches, RuneRules::JOIN_YARDS))
            {
                Planner::Service const& spawn = places.Index->services[found.index];
                PlannedStop const trainer =
                    OneTaskStop(PlaceOf(spawn), ErrandStep::Trainer, ErrandKind::Train, spawn.entry);
                PutOrderedTrainerFirst(stops, spawn.entry, &trainer, lead);
            }
    }
    else
    {
        for (auto stop = stops.rbegin(); stop != stops.rend() && forge.tasks.empty(); ++stop)
            for (Planner::Nearby const& found :
                 places.Index->StationNearest(CraftRules::Focus::RUNEFORGE, stop->Place.MapId, stop->Place.X,
                                              stop->Place.Y, stop->Place.Z, 1, RuneRules::JOIN_YARDS))
                if (ErrandPlace const at = PlaceOf(places.Index->services[found.index]); !PlaceRefused(figures, at))
                    forge = OneTaskStop(at, ErrandStep::Rune, ErrandKind::Craft, 0);
        if (forge.tasks.empty())
            return false;
    }
    return RuneRules::PlaceForge(stops, forge, ordered.has_value(), lead, [&forge](PlannedStop const& stop)
                                 { return Yards(stop.Place, forge.Place) <= RuneRules::JOIN_YARDS; });
}

// The trip the figures give, or why there is none. Without routeSeconds the straight distance decides which vendors
// are in reach
inline PlannedErrands PlanErrands(TripFigures const& figures, TripOrder const& order, RouteSeconds const& routeSeconds)
{
    PlannedErrands trip;
    TripView view = ViewOf(figures);
    NeedPicks const& picks = view.Picks;
    trip.RepairSkip = view.RepairSkip;
    trip.KnownRepairer = std::any_of(view.Vendors.Known.begin(), view.Vendors.Known.end(),
                                     [](TripVendors::Vendor const& vendor) { return vendor.Repairs; });
    trip.Skips = std::move(view.Skips);
    trip.KnownVendors = view.Vendors.Known.size();
    trip.UnusableVendors = view.Vendors.Unusable;
    if (trip.KnownVendors)
    {
        TripVendors::Vendor const& nearest = view.Vendors.Known.front();
        trip.NearestVendor = nearest.Spawn->entry;
        trip.NearestPlace = PlaceOf(*nearest.Spawn);
        trip.NearestYards = nearest.Yards;
    }
    trip.Bot = std::move(view.Bot);

    // A map without a vendor that trades with the bot still has its trainers, its mail and its bank
    bool const trainerWanted = order.Forge || (figures.Upkeep && ((picks.TrainingDue && picks.Training->trainer) ||
                                                                  (picks.Riding && picks.Riding->trainer) ||
                                                                  (picks.Weapon && picks.Weapon->trainer) ||
                                                                  (picks.ProfessionDue && picks.Profession->trainer)));
    if (!ErrandCheckPlans(trip.KnownVendors != 0,
                          trainerWanted || figures.BankMailWaits || picks.Pet || trip.Bot.MasterTask))
    {
        trip.Unplanned = true;
        trip.NoTrip = "no_vendor";
        return trip;
    }

    trip.Request.Start = figures.Places.Here;
    trip.Request.YardsPerSecond = figures.Places.RunSpeed;
    trip.Request.Rates = trip.Bot.Rates;
    if (figures.Work)
    {
        trip.Request.HasWork = true;
        trip.Request.Work = *figures.Work;
    }
    // A sick bot's trip starts no fight and keeps to the safe area it stands in
    if (figures.Sick)
        KeepSickErrands(trip.Bot.Stops, view.Offers,
                        [&figures](ErrandPlace const& place) { return SickMayGo(figures, place); });
    // A member at its group's stop stays in the town, but for a pressing need no place of the town serves
    if (figures.Places.Town)
        KeepTownErrands(
            trip.Bot.Stops, view.Offers, [&figures](ErrandPlace const& place) { return figures.Places.InTown(place); },
            [&figures](ErrandKind kind) { return PressingOnTrip(*figures.Places.Town, kind); });
    // No stop at a refused place: the next one that serves is planned instead
    if (figures.Failures.count && !TripRuleBroken(TripMutant::RefusedPlaceKept))
        trip.PlaceRefused = KeepUnrefusedErrands(
            trip.Bot.Stops, view.Offers, [&figures](ErrandPlace const& place) { return PlaceRefused(figures, place); });
    VendorsByRoad roads(TripRuleBroken(TripMutant::DroppedVendorKept) ? RouteSeconds{} : routeSeconds, trip.Bot.Stops,
                        view.Offers);
    // The plan places its hand-ins on the trip with the order's stop first
    std::optional<PlannedStop> spot = order.Trainer || order.Forge ? OrderedPerson(figures, order)
                                                                   : OrderedVendor(figures, order, view.Vendors, roads);
    auto const plan = [&]
    {
        if (spot)
        {
            trip.Request.OrderedEntry = order.Trainer ? order.Trainer
                                        : order.Forge ? order.Forge
                                                      : spot->tasks[0].Entry;
            trip.Request.OrderedPlace = spot->Place;
            if (order.VendorNeed && !TripRuleBroken(TripMutant::NeedLeftToThePlan))
                roads.Bind(*order.VendorNeed, spot->tasks[0].Entry);
        }
        trip.Plan = roads.Plan(trip.Request);
    };
    plan();
    // Any vendor serves a need: the nearest, but for one the trip stops at anyway. The plan alone would take one beside
    // the bot's next order, a minute's walk with broken gear past a repairer at hand
    if (order.VendorNeed && spot)
        if (std::optional<PlannedStop> other = VendorOnTheWay(trip.Plan, *order.VendorNeed, spot->Place);
            other && roads.Fits(other->tasks[0].Entry, other->Place))
        {
            spot = std::move(other);
            plan();
        }
    trip.Dropped = roads.Dropped();
    // Nor does a place outside the town come on the trip for anything but a pressing need
    if (figures.Places.Town)
        for (std::size_t i = trip.Plan.Stops.size(); i-- > 0;)
        {
            TripStop const& stop = trip.Plan.Stops[i];
            if (figures.Places.InTown(stop.Place) ||
                std::any_of(stop.Errands.begin(), stop.Errands.end(), [&figures](ErrandOffer const& errand)
                            { return PressingOnTrip(*figures.Places.Town, errand.Kind); }))
                continue;
            trip.Plan.Stops.erase(trip.Plan.Stops.begin() + static_cast<std::ptrdiff_t>(i));
            trip.Plan.BeforeOrdered -= i < trip.Plan.BeforeOrdered;
        }

    for (TripStop const& stop : trip.Plan.Stops)
    {
        PlannedStop planned{stop.Place, TasksOf(stop, trip.Bot.Stable.Place)};
        trip.Sells = trip.Sells || FindTask(planned.tasks, ErrandStep::Vendor);
        trip.Learns = trip.Learns || FindTask(planned.tasks, ErrandStep::Trainer);
        trip.Stops.push_back(std::move(planned));
    }
    std::size_t const lead = trip.Plan.BeforeOrdered;
    trip.Ordered = PutOrderedStop(order, spot, lead, trip.Stops);
    // A weapon without its rune: the order's forge, else one beside a stop (the ordered trainer's among them)
    if (!order.Forge || spot)
    {
        bool const placed =
            PlaceForgeStop(figures, picks.Training, order.Forge ? spot : std::nullopt, lead, trip.Stops);
        trip.Ordered = (placed && order.Forge) || trip.Ordered;
    }
    trip.Sells = trip.Sells || (trip.Ordered && !order.Trainer && !order.Forge);
    trip.Learns = trip.Learns || (trip.Ordered && order.Trainer);
    // A need whose errand waits stays off the trip
    if (figures.Waiting && !TripRuleBroken(TripMutant::PausedNeedPlanned))
    {
        for (PlannedStop& stop : trip.Stops)
        {
            for (ErrandTask const& task : stop.tasks)
                if (figures.Waiting(task))
                    trip.Waiting.push_back(task);
            std::erase_if(stop.tasks, figures.Waiting);
        }
        if (!trip.Waiting.empty())
        {
            std::erase_if(trip.Stops, [](PlannedStop const& stop) { return stop.tasks.empty(); });
            auto const visits = [&trip](ErrandStep step)
            {
                return std::any_of(trip.Stops.begin(), trip.Stops.end(),
                                   [step](PlannedStop const& stop) { return FindTask(stop.tasks, step); });
            };
            trip.Sells = visits(ErrandStep::Vendor);
            trip.Learns = visits(ErrandStep::Trainer);
        }
    }
    // The planner named a class trainer or a runeforge: no trip without it, its own fallback follows
    if ((order.Trainer || order.Forge) && !trip.Ordered)
    {
        trip.OrderLost = true;
        trip.NoTrip = "no_stop";
    }
    else if (trip.Stops.empty())
        trip.NoTrip = !trip.Waiting.empty()                                     ? "waits"
                      : !trip.NearestVendor                                     ? "no_vendor"
                      : !trip.PlaceRefused.empty() && trip.Plan.Refused.empty() ? PLACE_REFUSED
                                                                                : "not_worth";
    return trip;
}

// The whole tour's minutes: the walk along its stops and a visit at each (CN.90, CN.97). journey: the minutes to the
// order's trainer or runeforge, which no straight line tells; a leg to or from there takes at least these
inline float TripMinutes(PlannedErrands const& trip, float runSpeed, TripOrder const& order, float journey)
{
    auto const journeysEnd = [&order](ErrandPlace const& place)
    {
        return (order.Trainer && SamePlace(place, order.TrainerPlace)) ||
               (order.Forge && SamePlace(place, order.ForgePlace));
    };
    float minutes = 0.0f;
    ErrandPlace at = trip.Request.Start;
    for (PlannedStop const& stop : trip.Stops)
    {
        float const yards = TripRuleBroken(TripMutant::TourPricedToFirstStop) && &stop != &trip.Stops.front()
                                ? 0.0f
                                : Yards(at, stop.Place);
        bool const journeys = journeysEnd(at) || journeysEnd(stop.Place);
        float const walk = journeys && !std::isfinite(yards) ? journey : WalkMinutes(yards, runSpeed);
        minutes += (journeys ? std::max(walk, journey) : walk) + STOP_VISIT_MINUTES;
        at = stop.Place;
    }
    return minutes;
}

// The road's seconds to the vendors asked so far, for trips from the same place
using VendorRoads = std::vector<std::pair<ErrandPlace, float>>;

// PlanErrands over the travel graph (ErrandTrip.cpp). Any thread: `route` is taken on the world or map thread
// (Planner::RouteCostInputsNow). known: kept between the trips of one job, which each ask the same roads
PlannedErrands PlanErrandTrip(TripFigures const& figures, TripOrder const& order, Planner::RouteCostInputs const& route,
                              VendorRoads* known = nullptr);
}  // namespace WorldTravel

#endif
