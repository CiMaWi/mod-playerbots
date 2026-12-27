/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ERRANDTRIPHARNESS_H
#define _PLAYERBOT_ERRANDTRIPHARNESS_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "ErrandHarness.h"
#include "ErrandTrip.h"
#include "GoalTrip.h"
#include "GoalTripStart.h"

// PlanErrands (ErrandTrip.h) held to the trip the errand start assembled itself, written out below as it stood (one
// function with the game's reads replaced by the figures), on random worlds: the same stops at the same places with the
// same tasks, the same refusals, drops and skips. Wrong rules (TripMutant) must differ
namespace WorldTravel
{
namespace ErrandHarness
{
namespace TripWorld
{
constexpr uint8_t CLASS = 1;
constexpr uint32_t FACTIONS = 6;
constexpr uint32_t VENDORS = 40;  // entries 1000..; the last few sell mounts or PvP gear
constexpr uint32_t MOUNT_SELLERS = 1036;
constexpr uint32_t PVP_SELLERS = 1038;
constexpr uint32_t TRAINERS = 2000;
constexpr uint32_t WEAPON_KEY = 21;
constexpr uint32_t LESSON = 700;
constexpr uint32_t TRADE_SPELL = 720;
constexpr uint32_t WEAPON_SKILL_SPELL = 740;
constexpr uint32_t PVP_GEAR = 9100;
constexpr uint32_t MOUNT_ITEM = 9200;
constexpr uint32_t ANVIL = 1;
constexpr uint32_t FORGE_OBJECT = 3900;

struct World
{
    TripFigures Figures;
    TripOrder Order;
    std::vector<ErrandPlace> Unroaded;  // no road there
    std::vector<ErrandPlace> LongRoad;  // the road is over the limit
};

inline float Side(Rng& rng) { return rng.Chance(75) ? rng.Range(-900.0f, 900.0f) : rng.Range(-6000.0f, 6000.0f); }

inline Planner::SpawnRecord Spawn(Rng& rng, uint32_t entry, uint32_t flags)
{
    constexpr std::array<uint32_t, 4> ZONES = {12, 14, 40, 1519};
    Planner::SpawnRecord spawn;
    spawn.mapId = rng.Chance(95) ? MAP : MAP + 1;
    spawn.x = Side(rng);
    spawn.y = Side(rng);
    spawn.entry = entry;
    spawn.npcFlags = flags;
    spawn.factionTemplate = 1 + rng.Below(FACTIONS);
    spawn.zoneId = ZONES[rng.Below(static_cast<uint32_t>(ZONES.size()))];
    return spawn;
}

// Beside another spawn, so that stops join
inline void Beside(Rng& rng, std::vector<Planner::SpawnRecord> const& spawns, Planner::SpawnRecord& spawn)
{
    if (spawns.empty() || !rng.Chance(50))
        return;
    Planner::SpawnRecord const& other = spawns[rng.Below(static_cast<uint32_t>(spawns.size()))];
    spawn.mapId = other.mapId;
    spawn.x = other.x + rng.Range(-20.0f, 20.0f);
    spawn.y = other.y + rng.Range(-20.0f, 20.0f);
}

inline std::shared_ptr<Planner::PlannerIndexes const> Services(Rng& rng)
{
    using namespace Planner;
    std::vector<SpawnRecord> spawns;
    auto const add = [&](uint32_t entry, uint32_t flags)
    {
        SpawnRecord spawn = Spawn(rng, entry, flags);
        Beside(rng, spawns, spawn);
        spawns.push_back(spawn);
    };
    auto const object = [&](uint32_t entry, bool mailbox, uint32_t focus)
    {
        SpawnRecord spawn = Spawn(rng, entry, 0);
        Beside(rng, spawns, spawn);
        spawn.factionTemplate = 0;
        spawn.mailbox = mailbox;
        spawn.focus = focus;
        spawn.guildBank = !mailbox && !focus;
        spawns.push_back(spawn);
    };
    if (!rng.Chance(8))
        for (uint32_t i = 5 + rng.Below(60); i > 0; --i)
            add(1000 + rng.Below(VENDORS), NpcFlag::VENDOR | (rng.Chance(20) ? NpcFlag::REPAIR : 0));
    for (uint32_t i = 6 + rng.Below(20); i > 0; --i)
        add(TRAINERS + rng.Below(14), NpcFlag::TRAINER);
    for (uint32_t i = rng.Below(6); i > 0; --i)
        add(3000 + i, NpcFlag::STABLEMASTER);
    for (uint32_t i = rng.Below(5); i > 0; --i)
        add(3100 + i, NpcFlag::GUILDMASTER);
    for (uint32_t i = rng.Below(7); i > 0; --i)
        add(3200 + i, NpcFlag::BANKER);
    for (uint32_t i = rng.Below(7); i > 0; --i)
        add(3300 + i, NpcFlag::AUCTIONEER);
    for (uint32_t i = rng.Below(9); i > 0; --i)
        object(3400 + i, true, 0);
    for (uint32_t i = rng.Below(3); i > 0; --i)
        object(3500 + i, false, 0);
    for (uint32_t i = rng.Below(6); i > 0; --i)
        object(3600 + i, false, ANVIL);
    for (uint32_t i = rng.Below(6); i > 0; --i)
        object(FORGE_OBJECT, false, CraftRules::Focus::RUNEFORGE);
    GatherInput input;
    input.spawns = std::move(spawns);
    return std::make_shared<PlannerIndexes const>(PlannerIndexes::Build(std::move(input)));
}

inline std::shared_ptr<Planner::UpkeepIndex const> Sellers(Rng& rng)
{
    using namespace Planner;
    auto index = std::make_shared<UpkeepIndex>();
    auto const offer = [&](UpkeepStock kind, uint32_t vendor, uint32_t item, uint32_t price)
    {
        VendorOffer sold;
        sold.vendorEntry = vendor;
        sold.item = item;
        sold.buyPrice = price;
        index->offers[static_cast<std::size_t>(kind)].push_back(sold);
    };
    for (UpkeepStock const kind : {UpkeepStock::Food, UpkeepStock::Water, UpkeepStock::Reagent, UpkeepStock::Tool})
        for (uint32_t i = 1 + rng.Below(8); i > 0; --i)
            offer(kind, 1000 + rng.Below(MOUNT_SELLERS - 1000), 8000 + static_cast<uint32_t>(kind),
                  20 + rng.Below(100));
    for (uint32_t vendor = MOUNT_SELLERS; vendor < PVP_SELLERS; ++vendor)
    {
        offer(UpkeepStock::Mount, vendor, MOUNT_ITEM + vendor, 500);
        VendorOffer& mount = index->offers[static_cast<std::size_t>(UpkeepStock::Mount)].back();
        mount.requiredSkill = UpkeepNeeds::SKILL_RIDING;
        mount.requiredSkillRank = 75;
    }

    // One list per kind; each trainer teaches a part of its list
    auto const list = [&](Planner::TrainerKind kind, uint32_t requirement, std::vector<uint32_t> const& spells)
    {
        TrainerList taught;
        taught.kind = kind;
        taught.requirement = requirement;
        for (uint32_t const spell : spells)
        {
            TrainerSpell row;
            row.spellId = spell;
            taught.spells.push_back(row);
        }
        index->lists.push_back(taught);
    };
    list(Planner::TrainerKind::Class, CLASS, {LESSON, LESSON + 1});
    list(Planner::TrainerKind::Mount, 0, {UpkeepNeeds::RIDING_RANKS[0].spellId});
    list(Planner::TrainerKind::Tradeskill, 0, {TRADE_SPELL, WEAPON_SKILL_SPELL});
    auto const trainer = [&](uint32_t key, Planner::TrainerKind kind, uint32_t requirement, uint32_t at,
                             std::vector<uint32_t> entries, std::vector<uint16_t> spells)
    {
        UpkeepTrainer row;
        row.key = key;
        row.kind = kind;
        row.requirement = requirement;
        row.list = at;
        row.entries = std::move(entries);
        row.spells = std::move(spells);
        index->trainers.push_back(row);
    };
    trainer(11, Planner::TrainerKind::Class, CLASS, 0, {2000, 2001, 2002}, {0, 1});
    trainer(12, Planner::TrainerKind::Class, CLASS, 0, {2003}, {0});  // a starter trainer: not the lesson
    trainer(13, Planner::TrainerKind::Class, CLASS + 1, 0, {2004}, {0, 1});
    trainer(14, Planner::TrainerKind::Mount, 0, 1, {2005, 2006}, {0});
    trainer(15, Planner::TrainerKind::Mount, 0, 1, {2007}, {0});
    trainer(16, Planner::TrainerKind::Tradeskill, 0, 2, {2008, 2009}, {0});
    trainer(WEAPON_KEY, Planner::TrainerKind::Tradeskill, 0, 2, {2010, 2011}, {1});
    WeaponSkill skill;
    skill.spellId = WEAPON_SKILL_SPELL;
    skill.trainers = {WEAPON_KEY};
    index->weaponSkills.push_back(skill);
    return index;
}

inline UpkeepNeeds::NeedList Needs(Rng& rng)
{
    using namespace UpkeepNeeds;
    using Planner::UpkeepStock;
    NeedList list;
    auto const add = [&](UpkeepKind kind, uint32_t copper) -> Need&
    {
        Need need;
        need.order = NeedOrder::Training;
        need.kind = kind;
        need.copper = copper;
        need.funded = rng.Chance(80) ? copper : copper / 3;
        need.due = rng.Chance(70);
        need.units = 1 + rng.Below(6);
        list.needs.push_back(need);
        return list.needs.back();
    };
    for (UpkeepStock const kind : {UpkeepStock::Food, UpkeepStock::Water, UpkeepStock::Reagent, UpkeepStock::Tool})
        if (rng.Chance(45))
        {
            Need& need = add(kind == UpkeepStock::Tool ? UpkeepKind::Profession : UpkeepKind::Consumable, 100);
            need.stock = kind;
            need.lotPrice = 20 + rng.Below(60);
            need.item = 8000 + static_cast<uint32_t>(kind);
            if (kind == UpkeepStock::Tool)
            {
                need.step = ProfessionStep::Tool;
                need.useItems = {need.item};
            }
        }
    if (rng.Chance(45))
    {
        Need& need = add(UpkeepKind::TrainerSpell, 300);
        need.cheapest = 100;
        need.trainer = rng.Chance(90) ? 11 : 0;
        need.item = need.lastSpell = LESSON + 1;
        need.levelsBehind = rng.Below(5);
    }
    if (rng.Chance(30))
    {
        Need& need = add(UpkeepKind::Riding, 1000);
        need.item = RIDING_RANKS[0].spellId;
        need.trainer = rng.Chance(70) ? 14 : 0;
        need.vendor = rng.Chance(90) ? MOUNT_SELLERS : 0;
        RankValue rank;
        rank.rank = RIDING_RANKS[0];
        rank.mount = 500;
        rank.mountItem = MOUNT_ITEM;
        rank.bought = rng.Chance(90);
        list.ranks.push_back(rank);
    }
    if (rng.Chance(30))
    {
        Need& need = add(UpkeepKind::WeaponSkill, 1000);
        need.item = WEAPON_SKILL_SPELL;
        need.trainer = WEAPON_KEY;
    }
    if (rng.Chance(30))
    {
        Need& need = add(UpkeepKind::Pet, 0);
        need.beast = 299;
        need.beastAt = {MAP, rng.Range(-900.0f, 900.0f), rng.Range(-900.0f, 900.0f), 0.0f};
        need.swap = rng.Chance(50);
    }
    if (rng.Chance(30))
    {
        Need& need = add(UpkeepKind::Consumable, 50);
        need.order = NeedOrder::PvpGear;
        need.item = PVP_GEAR;
        need.vendor = PVP_SELLERS;
    }
    for (uint32_t i = rng.Below(3); i > 0; --i)
    {
        Need& need = add(UpkeepKind::Profession, 200);
        need.step = ProfessionStep::Learn;
        need.item = TRADE_SPELL;
        need.trainer = 16;
    }
    return list;
}

inline ErrandPlace SpawnPlace(Rng& rng, Planner::PlannerIndexes const& index, uint32_t first, uint32_t last,
                              uint32_t& entry)
{
    std::vector<Planner::Service const*> found;
    for (Planner::Service const& spot : index.services)
        if (spot.entry >= first && spot.entry <= last)
            found.push_back(&spot);
    if (found.empty())
        return {};
    Planner::Service const& pick = *found[rng.Below(static_cast<uint32_t>(found.size()))];
    entry = pick.entry;
    return PlaceOf(pick);
}

// A full bag and the one vendor of its map, where trips failed: nothing else to go for
inline World LoneVendor(Rng& rng)
{
    World world;
    TripFigures& figures = world.Figures;
    Planner::GatherInput input;
    Planner::SpawnRecord vendor;
    vendor.mapId = MAP;
    vendor.x = rng.Range(-900.0f, 900.0f);
    vendor.entry = 1000;
    vendor.npcFlags = Planner::NpcFlag::VENDOR;
    vendor.factionTemplate = 1;
    vendor.zoneId = 40;
    input.spawns.push_back(vendor);
    figures.Places.Index =
        std::make_shared<Planner::PlannerIndexes const>(Planner::PlannerIndexes::Build(std::move(input)));
    figures.Places.Here = At(0.0f, 0.0f);
    figures.Places.RunSpeed = RUN_YARDS_PER_SECOND;
    figures.Places.Race = RACE_HUMAN;
    figures.Places.Level = BAND_LEVEL;
    figures.Places.Trades = {1};
    figures.Bot = Bot(0, 20);
    figures.NowMs = 1000000;
    if (rng.Chance(70))
    {
        FailedAttempts::Entry& entry = figures.Failures.entries[figures.Failures.count++];
        entry.key.from = {MAP, vendor.x, 0.0f, 0.0f};
        entry.cause = "no_route";
        entry.lastMs = figures.NowMs - 1000;
        entry.liveMs = 600000;
    }
    return world;
}

inline World RandomWorld(Rng& rng)
{
    if (rng.Chance(3))
        return LoneVendor(rng);
    World world;
    TripFigures& figures = world.Figures;
    figures.Places.Index = Services(rng);
    Planner::PlannerIndexes const& index = *figures.Places.Index;
    figures.Places.Here = At(rng.Range(-300.0f, 300.0f), rng.Range(-300.0f, 300.0f));
    figures.Places.RunSpeed = RUN_YARDS_PER_SECOND;
    figures.Places.Race = RACE_HUMAN;
    for (uint32_t faction = 1; faction <= FACTIONS; ++faction)
        if (rng.Chance(75))
            figures.Places.Trades.push_back(faction);
    figures.Class = CLASS;
    figures.NowMs = 1000000;
    figures.Repair = static_cast<NeedLevel>(rng.Below(static_cast<uint32_t>(NeedLevel::Pressing) + 1));
    figures.BuysAtVendors = rng.Chance(90);
    figures.BankMailWaits = rng.Chance(30);

    ErrandSnapshot& bot = figures.Bot;
    bot = CrowdedSnapshot(rng);
    bot.Stops.clear();
    bot.Profession = {};
    bot.Governed = rng.Chance(80);
    if (!bot.Governed)
        bot.AuctionStockWorth = bot.BankStockWorth = 0;
    figures.Places.Level = bot.Level;
    bot.MasterTask = rng.Chance(15) ? 1 : 0;
    bot.GuildBankOpen = bot.Governed && rng.Chance(20);
    bot.GuildBankTrip = bot.GuildBankOpen && rng.Chance(50);
    bot.Craft.Focus = bot.Craft.Focus ? ANVIL : 0;
    for (uint32_t i = rng.Below(3); i > 0; --i)
        bot.Completed.push_back({HUB_QUEST + i, 9000 + i, false, RandomPlace(rng)});

    if (rng.Chance(90))
    {
        figures.Upkeep = Sellers(rng);
        auto visit = std::make_shared<UpkeepNeeds::VisitNeeds>();
        visit->index = figures.Upkeep;
        visit->snapshot.level = bot.Level;
        visit->snapshot.cls = CLASS;
        visit->snapshot.race = RACE_HUMAN;
        visit->needs = Needs(rng);
        figures.Needs = visit->needs;
        figures.Visit = visit;
        UpkeepNeeds::Need const* const learn = PicksOf(figures.Needs, figures.BuysAtVendors).Profession;
        if (learn)
            bot.Profession = {learn->item, UpkeepNeeds::ProfessionErrandDue(*learn)};
    }
    if (rng.Chance(30))
    {
        CraftLine& line = bot.Craft.Line;
        line.Recipe = CRAFT_SPELL;
        line.Known = rng.Chance(80);
        line.TaughtBy = TRADE_SPELL;
        line.Focus = rng.Chance(70) ? ANVIL : 0;
        line.Carried = rng.Chance(20);
        line.LagPoints = rng.Below(60);
        line.PointsPerCast = 1.0f;
        line.PointMinutes = 1.0f;
        line.Cap = 300;
        line.SpendCopper = 100000;
        CraftReagent reagent;
        reagent.Item = 2835;
        reagent.PerCast = 1;
        reagent.Bank = rng.Below(3);
        reagent.HouseUnits = rng.Below(20);
        reagent.HouseCopper = 10;
        reagent.VendorCopper = rng.Chance(50) ? 12 : 0;
        reagent.Bags = rng.Below(20);
        line.Reagents.push_back(reagent);
        for (uint32_t i = rng.Below(3); i > 0; --i)
        {
            uint32_t entry = 0;
            ErrandPlace const at = SpawnPlace(rng, index, 1000, MOUNT_SELLERS - 1, entry);
            if (entry)
                figures.CraftSupply.push_back({entry, at, SERVICE_VENDOR | SERVICE_SUPPLY_VENDOR});
        }
    }
    if (rng.Chance(80))
        figures.PvpSellers = {PVP_SELLERS, PVP_SELLERS + 1};
    if (rng.Chance(50))
        figures.Work = RandomPlace(rng);
    figures.RuneDue = rng.Chance(40);
    figures.NoProfession = rng.Chance(10);
    figures.NoAuction = rng.Chance(10);

    TripOrder& order = world.Order;
    switch (rng.Below(9))
    {
        case 0:
            for (uint32_t i = 1 + rng.Below(3); i > 0; --i)
                SpawnPlace(rng, index, 1000, 1000 + VENDORS, order.Vendors.emplace_back());
            break;
        case 3:
            order.VendorNeed = ErrandKind::Sell;
            break;
        case 4:
            order.VendorNeed = ErrandKind::Repair;
            break;
        case 1:
            order.TrainerPlace = SpawnPlace(rng, index, 2000, 2002, order.Trainer);
            break;
        case 2:
            order.ForgePlace = SpawnPlace(rng, index, FORGE_OBJECT, FORGE_OBJECT, order.Forge);
            break;
        default:
            break;
    }

    // Places the record refuses, and roads that end or run long
    if (!index.services.empty())
    {
        auto const any = [&]
        { return PlaceOf(index.services[rng.Below(static_cast<uint32_t>(index.services.size()))]); };
        if (rng.Chance(40))
            for (uint32_t i = 1 + rng.Below(4); i > 0; --i)
            {
                ErrandPlace const at = rng.Chance(20) && order.Trainer ? order.TrainerPlace : any();
                FailedAttempts::Entry& entry = figures.Failures.entries[figures.Failures.count++];
                entry.key.from = {at.MapId, at.X, at.Y, at.Z};
                entry.cause = "no_route";
                entry.lastMs = figures.NowMs - 1000;
                entry.liveMs = rng.Chance(80) ? 600000 : 1;
            }
        for (uint32_t i = rng.Below(8); i > 0; --i)
            (rng.Chance(50) ? world.Unroaded : world.LongRoad).push_back(any());
        figures.Sick = rng.Chance(15);
        if (figures.Sick)
            for (ErrandPlace const& place : PlacesToJudge(figures))
                if (rng.Chance(60))
                    figures.SafePlaces.push_back(place);
    }
    return world;
}

inline float RoadSeconds(World const& world, ErrandPlace const& to)
{
    auto const holds = [&to](std::vector<ErrandPlace> const& places)
    {
        return std::any_of(places.begin(), places.end(),
                           [&to](ErrandPlace const& place) { return Yards(place, to) <= 30.0f; });
    };
    if (holds(world.Unroaded))
        return -1.0f;
    if (holds(world.LongRoad))
        return ERRAND_MAX_WALK_MINUTES * 60.0f + 1.0f;
    return Yards(world.Figures.Places.Here, to) / RUN_YARDS_PER_SECOND;
}

// ---- The trip as the errand start assembled it ----

struct OldTrip
{
    std::string Skip;  // the row's word; empty: a trip
    std::string Rows;  // the upkeep skips, in their order
    std::vector<PlannedStop> Stops;
    std::vector<DroppedVendor> Dropped;
    std::vector<Refusal> PlaceRefused;
    TripPlan Plan;
    bool AnyVendor = false;
    bool AnyTrainer = false;
    bool Ordered = false;
};

struct OldStart
{
    World const& Of;
    TripFigures const& F = Of.Figures;
    Planner::PlannerIndexes const& Indexes = *F.Places.Index;
    ErrandPlace Here = F.Places.Here;
    float Reach = ERRAND_MAX_WALK_MINUTES * 60.0f * F.Places.RunSpeed;

    bool Home(Planner::Service const& spot) const
    {
        return Planner::FarTaste::HomeService(spot.zoneId, F.Places.Race, F.Places.Level);
    }
    bool Usable(Planner::Service const& spot) const
    {
        return Home(spot) && std::count(F.Places.Trades.begin(), F.Places.Trades.end(), spot.factionTemplate);
    }
    bool Refused(ErrandPlace const& place) const
    {
        return !FailedAttempts::PickRefusedBy(F.Failures, SightPoint{place.MapId, place.X, place.Y, place.Z}, F.NowMs)
                    .empty();
    }

    template <typename Serves>
    void Spawns(Planner::ServiceKind kind, uint32_t service, Serves const& serves, std::vector<ServiceStop>& stops,
                std::size_t most = 3) const
    {
        std::size_t taken = 0;
        for (Planner::Nearby const& found : Indexes.NearestAll(kind, Here.MapId, Here.X, Here.Y, Here.Z, Reach))
        {
            Planner::Service const& spawn = Indexes.services[found.index];
            if (!serves(spawn))
                continue;
            stops.push_back({spawn.IsObject() && kind != Planner::ServiceKind::Station ? 0 : spawn.entry,
                             {spawn.mapId, spawn.x, spawn.y, spawn.z},
                             service});
            if (++taken == most)
                break;
        }
    }

    void TrainerStops(uint32_t key, uint32_t service, std::vector<ServiceStop>& stops) const
    {
        std::vector<Planner::UpkeepTrainer> const& trainers = F.Upkeep->trainers;
        auto const trainer = std::find_if(trainers.begin(), trainers.end(),
                                          [key](Planner::UpkeepTrainer const& known) { return known.key == key; });
        if (!key || trainer == trainers.end())
            return;
        Spawns(
            Planner::ServiceKind::Trainer, service,
            [&](Planner::Service const& spawn)
            {
                return std::binary_search(trainer->entries.begin(), trainer->entries.end(), spawn.entry) &&
                       Usable(spawn);
            },
            stops);
    }

    void Stations(uint32_t focus, std::vector<ServiceStop>& stops) const
    {
        std::vector<ServiceStop> stations;
        Spawns(
            Planner::ServiceKind::Station, SERVICE_STATION,
            [&](Planner::Service const& spot) { return spot.focus == focus && Home(spot); }, stations);
        MergeServiceStops(stops, stations);
    }

    void BankMail(ErrandSnapshot& snapshot) const
    {
        if (!snapshot.Governed)
            return;
        bool const mail =
            snapshot.MailWaiting || snapshot.MailSeenCopper || snapshot.MailExpectedCopper || snapshot.OrderMail;
        bool const bank = snapshot.BankDueCount || snapshot.BankDepositSlots || snapshot.BankStockWorth;
        bool const auction = snapshot.AuctionStockWorth || snapshot.AuctionWantedWorth || snapshot.AuctionGearWorth ||
                             snapshot.BankStockWorth;
        CraftLine const& line = snapshot.Craft.Line;
        bool const run = line.LagPoints && line.Recipe && KnownOnTrip(snapshot);
        bool const town = run && !F.NoAuction;
        bool const townBank = run && std::any_of(line.Reagents.begin(), line.Reagents.end(),
                                                 [](CraftReagent const& unit) { return unit.Bank > 0; });
        if (!mail && !bank && !auction && !town && !townBank && !snapshot.GuildBankOpen)
            return;
        std::vector<ServiceStop> extras;
        auto const home = [&](Planner::Service const& spot) { return Home(spot); };
        auto const usable = [&](Planner::Service const& spot) { return Usable(spot); };
        if (mail)
            Spawns(Planner::ServiceKind::Mailbox, SERVICE_MAILBOX, home, extras, 4);
        if (snapshot.GuildBankOpen)
            Spawns(Planner::ServiceKind::GuildBank, SERVICE_GUILD_BANK, home, extras, 4);
        if (bank || townBank)
            Spawns(Planner::ServiceKind::Banker, SERVICE_BANKER, usable, extras, 4);
        if (auction || town)
        {
            std::vector<ServiceStop> auctioneers;
            Spawns(Planner::ServiceKind::Auctioneer, SERVICE_AUCTIONEER, usable, auctioneers, 4);
            std::vector<ServiceStop> joined;
            if (town)
                for (ServiceStop const& at : auctioneers)
                    for (Planner::Nearby const& found :
                         Indexes.NearestAll(Planner::ServiceKind::Mailbox, at.Place.MapId, at.Place.X, at.Place.Y,
                                            at.Place.Z, STOP_JOIN_YARDS))
                    {
                        Planner::Service const& box = Indexes.services[found.index];
                        if (!Home(box))
                            continue;
                        extras.push_back({0, {box.mapId, box.x, box.y, box.z}, SERVICE_MAILBOX});
                        joined.push_back(at);
                        break;
                    }
            std::vector<ServiceStop> const& taken = joined.empty() ? auctioneers : joined;
            extras.insert(extras.end(), taken.begin(), taken.end());
        }
        MergeServiceStops(snapshot.Stops, extras);
    }

    OldTrip Run() const
    {
        using Planner::StockMask;
        OldTrip trip;
        TripOrder const& order = Of.Order;
        Planner::UpkeepIndex const* const index = F.Upkeep.get();
        UpkeepNeeds::NeedList const& needs = F.Needs;
        std::unordered_map<uint32_t, StockMask> cover;
        StockMask dueKinds = 0;
        StockMask unmetKinds = 0;
        if (F.Visit)
        {
            dueKinds = UpkeepNeeds::PayableKinds(needs, true);
            unmetKinds = UpkeepNeeds::PayableKinds(needs, false);
            if (dueKinds | unmetKinds)
                cover = UpkeepNeeds::VendorCover(*index, F.Visit->snapshot, needs,
                                                 static_cast<StockMask>(dueKinds | unmetKinds));
        }
        std::vector<UpkeepNeeds::VendorCandidate> candidates;
        Planner::Service const* nearest = nullptr;
        std::vector<std::pair<float, Planner::Service const*>> inReach;
        for (Planner::Nearby const& found :
             Indexes.NearestAll(Planner::ServiceKind::Vendor, Here.MapId, Here.X, Here.Y, Here.Z))
        {
            Planner::Service const& vendor = Indexes.services[found.index];
            if (!Usable(vendor))
                continue;
            auto const covered = cover.find(vendor.entry);
            candidates.push_back({vendor.entry, WalkMinutes(found.distance, F.Places.RunSpeed),
                                  (vendor.npcFlags & Planner::NpcFlag::REPAIR) != 0,
                                  covered != cover.end() ? covered->second : StockMask(0)});
            if (!nearest)
                nearest = &vendor;
            if (found.distance <= Reach)
                inReach.emplace_back(found.distance, &vendor);
        }

        NeedLevel repair = F.Repair;
        if (repair != NeedLevel::None)
        {
            bool const pressing = repair >= NeedLevel::Pressing;
            std::size_t const at = UpkeepNeeds::PickVendor(candidates, true, 0, 0, std::numeric_limits<float>::max());
            if (at == UpkeepNeeds::NO_VENDOR)
            {
                if (pressing)
                    trip.Rows += "no_repairer;";
                repair = NeedLevel::None;
            }
            else if (candidates[at].walkMinutes > ERRAND_MAX_WALK_MINUTES)
            {
                if (pressing)
                    trip.Rows += "too_far;";
                repair = NeedLevel::None;
            }
        }
        bool const repairing = repair >= NeedLevel::Pressing;
        StockMask dueInReach = 0;
        for (UpkeepNeeds::VendorCandidate const& candidate : candidates)
            if (candidate.walkMinutes <= ERRAND_MAX_WALK_MINUTES)
                dueInReach |= static_cast<StockMask>(candidate.covers & dueKinds);

        UpkeepNeeds::Need const* training = nullptr;
        UpkeepNeeds::Need const* riding = nullptr;
        UpkeepNeeds::Need const* weapon = nullptr;
        UpkeepNeeds::Need const* pet = nullptr;
        UpkeepNeeds::Need const* pvp = nullptr;
        UpkeepNeeds::Need const* learnable = nullptr;
        for (UpkeepNeeds::Need const& need : needs.needs)
            if (F.BuysAtVendors && need.kind == UpkeepKind::Profession &&
                need.step != UpkeepNeeds::ProfessionStep::Tool && need.due && need.trainer && need.copper > 0 &&
                (!learnable ||
                 (!UpkeepNeeds::ProfessionErrandDue(*learnable) && UpkeepNeeds::ProfessionErrandDue(need))))
                learnable = &need;
        UpkeepNeeds::Need const* const profession =
            learnable && UpkeepNeeds::StopBuys(*learnable) ? learnable : nullptr;
        bool const professionDue = profession && UpkeepNeeds::ProfessionErrandDue(*profession);
        for (UpkeepNeeds::Need const& need : needs.needs)
        {
            if (need.kind == UpkeepKind::TrainerSpell)
                training = UpkeepNeeds::StopBuys(need) ? &need : nullptr;
            else if (!riding && F.BuysAtVendors && UpkeepNeeds::RidingErrandDue(need))
                riding = &need;
            else if (!weapon && F.BuysAtVendors && UpkeepNeeds::WeaponErrandDue(need))
                weapon = &need;
            else if (!pet && F.BuysAtVendors && UpkeepNeeds::PetErrandDue(need) && UpkeepNeeds::StopBuys(need))
                pet = &need;
            else if (!pvp && F.BuysAtVendors && UpkeepNeeds::PvpErrandDue(need))
                pvp = &need;
            StockMask const bit = Planner::StockBit(need.stock);
            if (!need.due || !UpkeepNeeds::StockPayable(need) || (dueInReach & bit))
                continue;
            bool const onMap = std::any_of(candidates.begin(), candidates.end(),
                                           [bit](UpkeepNeeds::VendorCandidate const& c) { return c.covers & bit; });
            trip.Rows += std::to_string(&need - needs.needs.data()) + (onMap ? "too_far;" : "no_vendor;");
        }
        bool const trainingDue = training && UpkeepNeeds::TrainingLevel(*training) >= NeedLevel::Pressing;
        bool const trainerWanted = (index && ((trainingDue && training->trainer) || (riding && riding->trainer) ||
                                              (weapon && weapon->trainer) || (professionDue && profession->trainer))) ||
                                   order.Forge;
        if (!ErrandCheckPlans(nearest != nullptr, trainerWanted || F.BankMailWaits || pet || F.Bot.MasterTask))
        {
            trip.Skip = "no_vendor";
            return trip;
        }

        ErrandSnapshot snapshot = F.Bot;
        snapshot.Profession = {};
        snapshot.Repair = repair;
        snapshot.DueStock = dueKinds;
        snapshot.OtherStock = unmetKinds;
        if (training)
            snapshot.Training = {training->units, training->levelsBehind, trainingDue, training->item};
        if (riding)
        {
            uint32_t mountVendor = riding->vendor;
            UpkeepNeeds::RankValue const* const rank = UpkeepNeeds::BoughtRank(needs, riding->item);
            float mountYards = std::numeric_limits<float>::max();
            if (index && rank && riding->vendor)
                for (auto const& [yards, vendor] : inReach)
                    if (yards < mountYards &&
                        UpkeepNeeds::MountSoldBy(*index, F.Places.Race, F.Class, *rank, vendor->entry))
                    {
                        mountYards = yards;
                        mountVendor = vendor->entry;
                    }
            snapshot.Riding = {riding->item, mountVendor, riding->trainer != 0};
        }
        if (pvp)
        {
            uint32_t pvpVendor = pvp->vendor;
            for (auto const& [yards, vendor] : inReach)
                if (std::find(F.PvpSellers.begin(), F.PvpSellers.end(), vendor->entry) != F.PvpSellers.end())
                {
                    pvpVendor = vendor->entry;
                    break;
                }
            snapshot.Pvp = {pvp->item, pvpVendor};
        }
        if (weapon)
            snapshot.Weapon = {weapon->item};
        if (profession)
            snapshot.Profession = {profession->item, professionDue};
        if (pet && pet->swap)
            snapshot.Stable = {pet->beast, {pet->beastAt.map, pet->beastAt.x, pet->beastAt.y, pet->beastAt.z}};
        else if (pet)
            snapshot.Pet = {pet->beast, {pet->beastAt.map, pet->beastAt.x, pet->beastAt.y, pet->beastAt.z}};
        std::size_t plainStops = 0;
        std::size_t needStops = 0;
        StockMask dueTaken = 0;
        bool repairTaken = false;
        bool mountTaken = false;
        bool pvpTaken = false;
        for (auto const& [yards, vendor] : inReach)
        {
            uint32_t const entry = vendor->entry;
            auto const covered = cover.find(entry);
            StockMask const covers = covered != cover.end() ? covered->second : StockMask(0);
            bool const repairs = (vendor->npcFlags & Planner::NpcFlag::REPAIR) != 0;
            bool const repairStop = repairing && repairs;
            bool const mountStop = snapshot.Riding.MountVendor && entry == snapshot.Riding.MountVendor;
            bool const pvpStop = snapshot.Pvp.Vendor && entry == snapshot.Pvp.Vendor;
            bool const answers = (covers & dueKinds) || repairStop || mountStop || pvpStop;
            bool const answersNew = (covers & dueKinds & ~dueTaken) || (repairStop && !repairTaken) ||
                                    (mountStop && !mountTaken) || (pvpStop && !pvpTaken);
            std::size_t& count = answers ? needStops : plainStops;
            if (count >= 8 && !answersNew)
                continue;
            dueTaken |= static_cast<StockMask>(covers & dueKinds);
            repairTaken = repairTaken || repairStop;
            mountTaken = mountTaken || mountStop;
            pvpTaken = pvpTaken || pvpStop;
            ++count;
            snapshot.Stops.push_back({entry,
                                      {vendor->mapId, vendor->x, vendor->y, vendor->z},
                                      VendorServices(snapshot, entry, repairs, covers)});
        }
        if (index && training)
        {
            std::vector<ServiceStop> stops;
            for (Planner::UpkeepTrainer const& trainer : index->trainers)
                if (UpkeepNeeds::Serves(*index, trainer, F.Class, {training->trainer, training->lastSpell}))
                    TrainerStops(trainer.key, SERVICE_TRAINER, stops);
            JoinTrainers(snapshot.Stops, stops, SERVICE_TRAINER);
            snapshot.Stops.insert(snapshot.Stops.end(), stops.begin(), stops.end());
        }
        if (index && riding && riding->trainer)
            for (Planner::UpkeepTrainer const& trainer : index->trainers)
                if (trainer.kind == Planner::TrainerKind::Mount && UpkeepNeeds::Teaches(*index, trainer, riding->item))
                    TrainerStops(trainer.key, SERVICE_RIDING_TRAINER, snapshot.Stops);
        if (index && weapon)
        {
            std::vector<ServiceStop> stops;
            for (Planner::WeaponSkill const& skill : index->weaponSkills)
                if (skill.spellId == weapon->item)
                    for (uint32_t const key : skill.trainers)
                        TrainerStops(key, SERVICE_WEAPON_MASTER, stops);
            JoinTrainers(snapshot.Stops, stops, SERVICE_WEAPON_MASTER);
            snapshot.Stops.insert(snapshot.Stops.end(), stops.begin(), stops.end());
        }
        if (index && profession)
        {
            std::vector<ServiceStop> stops;
            for (Planner::UpkeepTrainer const& trainer : index->trainers)
                if (trainer.kind == Planner::TrainerKind::Tradeskill &&
                    UpkeepNeeds::Teaches(*index, trainer, profession->item))
                    TrainerStops(trainer.key, SERVICE_PROFESSION_TRAINER, stops);
            JoinTrainers(snapshot.Stops, stops, SERVICE_PROFESSION_TRAINER);
            snapshot.Stops.insert(snapshot.Stops.end(), stops.begin(), stops.end());
        }
        auto const usable = [&](Planner::Service const& spot) { return Usable(spot); };
        if (pet && pet->swap)
            Spawns(Planner::ServiceKind::StableMaster, SERVICE_STABLE_MASTER, usable, snapshot.Stops);
        if (snapshot.MasterTask)
            Spawns(Planner::ServiceKind::GuildMaster, SERVICE_GUILD_MASTER, usable, snapshot.Stops);
        if (snapshot.Craft.Line.Focus && !snapshot.Craft.Line.Carried)
            Stations(snapshot.Craft.Line.Focus, snapshot.Stops);
        for (ServiceStop const& vendor : F.CraftSupply)
        {
            auto const same =
                std::find_if(snapshot.Stops.begin(), snapshot.Stops.end(), [&vendor](ServiceStop const& stop)
                             { return stop.Id == vendor.Id && Yards(stop.Place, vendor.Place) <= STOP_JOIN_YARDS; });
            if (same != snapshot.Stops.end())
                same->Services |= vendor.Services;
            else
                snapshot.Stops.push_back(vendor);
        }
        BankMail(snapshot);
        if (snapshot.Craft.Focus)
            Stations(snapshot.Craft.Focus, snapshot.Stops);

        TripRequest request;
        request.Start = Here;
        request.YardsPerSecond = F.Places.RunSpeed;
        request.Rates = snapshot.Rates;
        if (F.Work)
        {
            request.HasWork = true;
            request.Work = *F.Work;
        }
        std::vector<ErrandOffer> offers = CollectOffers(snapshot, TripProviders());
        if (F.NoProfession)
            std::erase_if(offers,
                          [](ErrandOffer const& offer)
                          {
                              return offer.Kind == ErrandKind::Profession ||
                                     (offer.Kind == ErrandKind::Shop &&
                                      offer.Id == Planner::StockBit(Planner::UpkeepStock::Tool));
                          });
        if (F.NoAuction)
            DropAuctionOffers(offers);
        if (F.Sick)
            KeepSickErrands(snapshot.Stops, offers,
                            [&](ErrandPlace const& place)
                            {
                                return std::any_of(F.SafePlaces.begin(), F.SafePlaces.end(),
                                                   [&](ErrandPlace const& safe) { return SamePlace(safe, place); });
                            });
        if (F.Failures.count)
            trip.PlaceRefused =
                KeepUnrefusedErrands(snapshot.Stops, offers, [&](ErrandPlace const& place) { return Refused(place); });

        std::optional<PlannedStop> spot;
        if (order.Trainer)
        {
            if (!Refused(order.TrainerPlace))
                spot = PlannedStop{order.TrainerPlace,
                                   {{.Step = ErrandStep::Trainer, .Kind = ErrandKind::Train, .Entry = order.Trainer}}};
        }
        else if (order.Forge)
        {
            if (!Refused(order.ForgePlace))
                spot = PlannedStop{order.ForgePlace, {{.Step = ErrandStep::Rune, .Kind = ErrandKind::Craft}}};
        }
        VendorsByRoad roads([&](ErrandPlace const& to) { return RoadSeconds(Of, to); }, snapshot.Stops, offers);
        bool const vendorOrder = order.VendorNeed || !order.Vendors.empty();
        if (vendorOrder)
            for (Planner::Nearby const& found :
                 Indexes.NearestAll(Planner::ServiceKind::Vendor, Here.MapId, Here.X, Here.Y, Here.Z))
            {
                Planner::Service const& vendor = Indexes.services[found.index];
                ErrandPlace const at{vendor.mapId, vendor.x, vendor.y, vendor.z};
                bool const serves =
                    order.VendorNeed == ErrandKind::Sell ||
                    (order.VendorNeed == ErrandKind::Repair && (vendor.npcFlags & Planner::NpcFlag::REPAIR)) ||
                    std::count(order.Vendors.begin(), order.Vendors.end(), vendor.entry);
                bool const safe =
                    !F.Sick || std::any_of(F.SafePlaces.begin(), F.SafePlaces.end(),
                                           [&](ErrandPlace const& place) { return SamePlace(place, at); });
                if (!serves || Refused(at) || !Usable(vendor) || !safe || found.distance > F.Places.ReachYards() ||
                    !roads.Fits(vendor.entry, at))
                    continue;
                spot = PlannedStop{at,
                                   {{.Step = ErrandStep::Vendor,
                                     .Kind = order.VendorNeed.value_or(ErrandKind::Sell),
                                     .Entry = vendor.entry}}};
                break;
            }
        if (spot)
        {
            request.OrderedEntry = order.Trainer ? order.Trainer : order.Forge ? order.Forge : spot->tasks[0].Entry;
            request.OrderedPlace = spot->Place;
            if (order.VendorNeed)
                roads.Bind(*order.VendorNeed, spot->tasks[0].Entry);
        }
        trip.Plan = roads.Plan(request);
        if (order.VendorNeed && spot)
        {
            // A vendor the trip goes to for another reason takes the need of one it goes to for nothing else
            TripStop const* own = nullptr;
            bool nearest = false;
            uint32_t const service = *order.VendorNeed == ErrandKind::Repair ? SERVICE_REPAIR : SERVICE_VENDOR;
            for (TripStop const& stop : trip.Plan.Stops)
            {
                std::size_t others = stop.OnRoute;
                for (ErrandOffer const& errand : stop.Errands)
                    others += errand.Kind != *order.VendorNeed;
                if (!others)
                    continue;
                nearest = nearest || Yards(stop.Place, spot->Place) <= STOP_JOIN_YARDS;
                if (!own && stop.Id && (stop.Services & SERVICE_VENDOR) && (stop.Services & service))
                    own = &stop;
            }
            if (own && !nearest && roads.Fits(own->Id, own->Place))
            {
                spot = PlannedStop{own->Place,
                                   {{.Step = ErrandStep::Vendor, .Kind = *order.VendorNeed, .Entry = own->Id}}};
                request.OrderedEntry = own->Id;
                request.OrderedPlace = own->Place;
                roads.Bind(*order.VendorNeed, own->Id);
                trip.Plan = roads.Plan(request);
            }
        }
        trip.Dropped = roads.Dropped();
        std::vector<PlannedStop>& stops = trip.Stops;
        for (TripStop const& tripStop : trip.Plan.Stops)
        {
            PlannedStop stop{tripStop.Place, TasksOf(tripStop, snapshot.Stable.Place)};
            trip.AnyVendor = trip.AnyVendor || FindTask(stop.tasks, ErrandStep::Vendor);
            trip.AnyTrainer = trip.AnyTrainer || FindTask(stop.tasks, ErrandStep::Trainer);
            stops.push_back(std::move(stop));
        }
        std::size_t const lead = trip.Plan.BeforeOrdered;
        trip.Ordered = Ordered(spot, lead, stops);
        if (!order.Forge || spot)
            trip.Ordered =
                (Forge(training, order.Forge ? spot : std::nullopt, lead, stops) && order.Forge) || trip.Ordered;
        trip.AnyVendor = (trip.Ordered && !order.Trainer && !order.Forge) || trip.AnyVendor;
        trip.AnyTrainer = (trip.Ordered && order.Trainer) || trip.AnyTrainer;
        if ((order.Trainer || order.Forge) && !trip.Ordered)
            trip.Skip = "no_stop";
        else if (stops.empty())
            trip.Skip = !nearest                                                  ? "no_vendor"
                        : !trip.PlaceRefused.empty() && trip.Plan.Refused.empty() ? PLACE_REFUSED
                                                                                  : "not_worth";
        return trip;
    }

    bool Ordered(std::optional<PlannedStop> const& spot, std::size_t lead, std::vector<PlannedStop>& stops) const
    {
        TripOrder const& order = Of.Order;
        if (order.Trainer)
            return PutOrderedTrainerFirst(stops, order.Trainer, spot ? &*spot : nullptr, lead);
        if (order.Forge || !spot)
            return false;
        auto const first = stops.begin() + static_cast<std::ptrdiff_t>(std::min(lead, stops.size()));
        auto const named = std::find_if(stops.begin(), stops.end(),
                                        [&spot](PlannedStop const& stop)
                                        {
                                            ErrandTask const* const vendor = FindTask(stop.tasks, ErrandStep::Vendor);
                                            return vendor && vendor->Entry == spot->tasks[0].Entry;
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

    bool Forge(UpkeepNeeds::Need const* training, std::optional<PlannedStop> const& ordered, std::size_t lead,
               std::vector<PlannedStop>& stops) const
    {
        if (!ordered && !F.RuneDue)
            return false;
        PlannedStop forge;
        if (ordered)
        {
            forge = *ordered;
            if (F.Upkeep && training)
                for (Planner::Nearby const& found :
                     Indexes.NearestAll(Planner::ServiceKind::Trainer, forge.Place.MapId, forge.Place.X, forge.Place.Y,
                                        forge.Place.Z, RuneRules::JOIN_YARDS))
                {
                    Planner::Service const& spawn = Indexes.services[found.index];
                    ErrandPlace const at{spawn.mapId, spawn.x, spawn.y, spawn.z};
                    if (!Usable(spawn) || Refused(at) ||
                        !UpkeepNeeds::EntryServes(*F.Upkeep, spawn.entry, F.Class,
                                                  {training->trainer, training->lastSpell}))
                        continue;
                    PlannedStop const trainer{
                        at, {{.Step = ErrandStep::Trainer, .Kind = ErrandKind::Train, .Entry = spawn.entry}}};
                    PutOrderedTrainerFirst(stops, spawn.entry, &trainer, lead);
                    break;
                }
        }
        else
        {
            for (auto stop = stops.rbegin(); stop != stops.rend() && forge.tasks.empty(); ++stop)
                for (Planner::Nearby const& found :
                     Indexes.StationNearest(CraftRules::Focus::RUNEFORGE, stop->Place.MapId, stop->Place.X,
                                            stop->Place.Y, stop->Place.Z, 1, RuneRules::JOIN_YARDS))
                {
                    Planner::Service const& spawn = Indexes.services[found.index];
                    ErrandPlace const at{spawn.mapId, spawn.x, spawn.y, spawn.z};
                    if (!Refused(at))
                        forge = {at, {{.Step = ErrandStep::Rune, .Kind = ErrandKind::Craft}}};
                }
            if (forge.tasks.empty())
                return false;
        }
        return RuneRules::PlaceForge(stops, forge, ordered.has_value(), lead, [&forge](PlannedStop const& stop)
                                     { return Yards(stop.Place, forge.Place) <= RuneRules::JOIN_YARDS; });
    }
};

// ---- The two compared ----

inline std::string Shape(std::vector<PlannedStop> const& stops)
{
    std::string text;
    for (PlannedStop const& stop : stops)
    {
        text += " @" + std::to_string(stop.Place.MapId) + "/" + std::to_string(stop.Place.X) + "/" +
                std::to_string(stop.Place.Y);
        for (ErrandTask const& task : stop.tasks)
            text += " " + std::to_string(static_cast<int>(task.Step)) + ":" +
                    std::to_string(static_cast<int>(task.Kind)) + ":" + std::to_string(task.Entry) + ":" +
                    std::to_string(task.Id) + ":" + std::to_string(task.WorthCopper) + (task.Posts ? "p" : "") +
                    (task.Greens ? "g" : "");
    }
    return text;
}

inline std::string Shape(std::vector<Refusal> const& refusals)
{
    std::string text;
    for (Refusal const& refusal : refusals)
        text += std::string(" ") + ErrandKindName(refusal.Offer.Kind) + "/" + std::to_string(refusal.Offer.Id) + "/" +
                refusal.Reason + "/" + std::to_string(refusal.CostCopper);
    return text;
}

inline std::string Shape(std::vector<DroppedVendor> const& dropped)
{
    std::string text;
    for (DroppedVendor const& vendor : dropped)
        text += " " + std::to_string(vendor.Entry) + "/" + vendor.Reason;
    return text;
}

struct StartCounts
{
    uint32_t Started = 0;
    uint32_t Shorter = 0;  // started without a task
    uint32_t Changed = 0;
    uint32_t PurposeGone = 0;
};

struct TripCounts
{
    uint32_t Trips = 0;
    uint32_t Stops = 0;
    uint32_t Dropped = 0;
    uint32_t Refused = 0;
    uint32_t Ordered = 0;
    uint32_t Sick = 0;
    uint32_t Runes = 0;
    uint32_t PastCap = 0;  // a need's vendor joined past the cap
    std::array<uint32_t, ERRAND_KIND_COUNT> Kinds{};
    StartCounts Starts;
    uint32_t NoVendor = 0;
    uint32_t NoStop = 0;
    uint32_t NotWorth = 0;
    uint32_t AtRefused = 0;
    uint32_t Outside = 0;  // a member's stops outside its town
    uint32_t Waited = 0;
    uint32_t Offered = 0;  // a goal's purpose the trip serves
    uint32_t NotOffered = 0;
};

inline std::string Differs(OldTrip const& old, PlannedErrands const& trip)
{
    std::string rows = trip.RepairSkip ? std::string(trip.RepairSkip) + ";" : "";
    for (NeedSkip const& skip : trip.Skips)
        rows += std::to_string(skip.Need) + skip.Reason + ";";
    auto const unlike = [](char const* what, std::string const& was, std::string const& is)
    { return was == is ? std::string() : std::string(what) + " was [" + was + "] is [" + is + "]"; };
    for (std::string const& found :
         {unlike("skip", old.Skip, trip.NoTrip ? trip.NoTrip : ""), unlike("rows", old.Rows, rows),
          unlike("stops", Shape(old.Stops), Shape(trip.Stops)),
          unlike("refused", Shape(old.Plan.Refused), Shape(trip.Plan.Refused)),
          unlike("place refused", Shape(old.PlaceRefused), Shape(trip.PlaceRefused)),
          unlike("dropped", Shape(old.Dropped), Shape(trip.Dropped)),
          unlike("flags", std::to_string(old.AnyVendor) + std::to_string(old.AnyTrainer) + std::to_string(old.Ordered),
                 std::to_string(trip.Sells) + std::to_string(trip.Learns) + std::to_string(trip.Ordered))})
        if (!found.empty())
            return found;
    return {};
}

// A goal's trip against the start's from the same bot: the submit's figures lack the road and the strength trip's
// claim, the start's own reading has both. The road is asked only where a figure's view of the bot is there
// (PlanErrandTrip)
inline std::string GoalTripDiffers(World const& world, Rng& rng)
{
    auto const plan = [&world](TripFigures const& figures)
    {
        RouteSeconds const road = [&world](ErrandPlace const& to) { return RoadSeconds(world, to); };
        return PlanErrands(figures, world.Order, figures.Route ? road : RouteSeconds{});
    };
    uint32_t const gearCopper = rng.Chance(30) ? 1 + rng.Below(500000) : 0;
    TripFigures start = world.Figures;
    start.Route.emplace();
    start.Bot.AuctionGearWorth = start.Bot.Governed && !start.NoAuction ? gearCopper : 0;
    TripFigures submit = world.Figures;
    submit.WorkOfPlan = rng.Chance(50);
    if (submit.WorkOfPlan)  // the submit saw the plan before, or none
        submit.Work = rng.Chance(50) ? std::optional(RandomPlace(rng)) : std::nullopt;
    submit.Route.reset();
    submit.Bot.AuctionGearWorth = 0;
    TravelRoute::Snapshot const view;
    PlannedErrands const started = plan(start);
    TripFigures const goal = GoalTripFigures(submit, {view, start.Work, gearCopper});
    PlannedErrands const planned = plan(goal);
    std::string const was = Shape(started.Stops) + (started.NoTrip ? started.NoTrip : "");
    std::string const is = Shape(planned.Stops) + (planned.NoTrip ? planned.NoTrip : "");
    if (was != is)
        return "goal trip: start [" + was + "] plan [" + is + "]";
    return {};
}

// CN.88: a vendor the trip visits stands within the limit by road, or within a stop's join distance of one that does
inline std::string BeyondRoad(World const& world, PlannedErrands const& trip)
{
    for (PlannedStop const& stop : trip.Stops)
    {
        ErrandTask const* const vendor = FindTask(stop.tasks, ErrandStep::Vendor);
        if (!vendor)
            continue;
        bool reached = false;
        for (Planner::Service const& service : world.Figures.Places.Index->services)
        {
            float const seconds = RoadSeconds(world, PlaceOf(service));
            reached = reached || (Yards(PlaceOf(service), stop.Place) <= STOP_JOIN_YARDS && seconds >= 0.0f &&
                                  seconds <= ERRAND_MAX_WALK_MINUTES * 60.0f);
        }
        if (!reached)
            return "vendor " + std::to_string(vendor->Entry) + " is beyond the limit by road";
    }
    return {};
}

// A need has one vendor: the trip meets it at the stop the offer names, not at another beside it
inline std::string MetElsewhere(World const& world, PlannedErrands const& trip)
{
    if (!world.Order.VendorNeed || !trip.Request.OrderedEntry)
        return {};
    for (TripStop const& stop : trip.Plan.Stops)
        for (ErrandOffer const& errand : stop.Errands)
            if (errand.Kind == *world.Order.VendorNeed && stop.Id != trip.Request.OrderedEntry)
                return "vendor " + std::to_string(stop.Id) + " meets the need of " +
                       std::to_string(trip.Request.OrderedEntry);
    return {};
}

// CN.90, CN.97: the tour's price against its legs summed here, a journey for those of the ordered trainer or forge
inline std::string Mispriced(World const& world, PlannedErrands const& trip)
{
    constexpr float JOURNEY = 25.0f;
    TripOrder const& order = world.Order;
    double minutes = 0.0;
    ErrandPlace const* from = &world.Figures.Places.Here;
    for (PlannedStop const& stop : trip.Stops)
    {
        bool journey = false;
        for (ErrandPlace const* end : {from, &stop.Place})
            journey = journey || (order.Trainer && SamePlace(*end, order.TrainerPlace)) ||
                      (order.Forge && SamePlace(*end, order.ForgePlace));
        double walk = Yards(*from, stop.Place) / world.Figures.Places.RunSpeed / 60.0;
        if (journey && (!std::isfinite(walk) || walk < JOURNEY))
            walk = JOURNEY;
        minutes += walk + 1.0;
        from = &stop.Place;
    }
    float const priced = TripMinutes(trip, world.Figures.Places.RunSpeed, order, JOURNEY);
    if (trip.NoTrip || std::abs(priced - minutes) <= 0.001 * (1.0 + minutes) ||
        (!std::isfinite(minutes) && !std::isfinite(priced)))
        return {};
    return "the tour takes " + std::to_string(minutes) + " min and is priced " + std::to_string(priced);
}

// CN.87: an offered trip met by a later bot, who moved or not and whose needs went at random. A trip that starts is the
// planned one less the tasks whose need is gone, in its order, and still has its purpose
inline std::string Misstarted(Planner::Goals::Goal goal, Planner::Goals::TripOffer const& offer,
                              TripFigures const& figures, Rng& rng, StartCounts& counts)
{
    goal.trip = offer.trip;
    PlannedErrands const& planned = *goal.trip;
    std::array<bool, ERRAND_KIND_COUNT> gone{};
    if (rng.Chance(70))
        for (bool& each : gone)
            each = rng.Chance(30);
    Planner::Goals::BotAtStart bot;
    bot.Here = figures.Places.Here;
    bot.Sick = rng.Chance(10);
    float const moved = rng.Chance(30) ? rng.Range(0.0f, 220.0f) : 0.0f;
    bot.Here.X += moved;
    if (rng.Chance(3))
        ++bot.Here.MapId;
    // Of a stop's tasks of one kind some may stay, as a quest of several
    bot.Gone = [&gone](ErrandTask const& task)
    { return gone[static_cast<std::size_t>(task.Kind)] && !(task.Kind == ErrandKind::TurnIn && task.Id % 2); };
    Planner::Goals::TripAtStart const start = Planner::Goals::StartOf(goal, bot);

    bool const elsewhere = bot.Here.MapId != figures.Places.Here.MapId || Yards(bot.Here, figures.Places.Here) > 100.0f;
    bool const newlySick = bot.Sick && !figures.Sick;
    uint32_t const vendor = planned.Request.OrderedEntry;
    auto const serves = [&](ErrandTask const& task) { return Planner::Goals::ServesPurpose(task, goal, vendor); };
    std::vector<std::pair<std::size_t, ErrandTask>> wanted;  // the stop and the task
    bool needed = false;                                     // a task of the purpose whose need stands
    for (std::size_t i = 0; i < planned.Stops.size(); ++i)
        for (ErrandTask const& task : planned.Stops[i].tasks)
        {
            wanted.emplace_back(i, task);
            needed = needed || (serves(task) && !bot.Gone(task));
        }
    using Planner::Goals::ErrandPurpose;
    std::optional<ErrandKind> const kind = goal.errand == ErrandPurpose::BagsFull ? std::optional(ErrandKind::Sell)
                                           : goal.errand == ErrandPurpose::Repair ? std::optional(ErrandKind::Repair)
                                           : goal.errand == ErrandPurpose::Bag    ? std::optional(ErrandKind::BuyBag)
                                                                                  : std::nullopt;
    bool const purposeGone = kind ? gone[static_cast<std::size_t>(*kind)] : !needed;
    if ((start.Changed != nullptr) != (elsewhere || newlySick || purposeGone))
        return std::string("a start that says ") + (start.Changed ? start.Changed : "go") +
               (elsewhere ? " elsewhere" : "") + (newlySick ? " sick" : "") + (purposeGone ? " without a purpose" : "");
    if (start.Changed)
    {
        ++counts.Changed;
        counts.PurposeGone += !elsewhere && !newlySick;
        return {};
    }
    ++counts.Started;
    counts.Shorter += !start.Dropped.empty();
    std::size_t next = 0;
    std::size_t tasks = 0;
    bool served = false;
    for (PlannedStop const& stop : start.Trip.Stops)
    {
        if (stop.tasks.empty())
            return "a stop without a task";
        for (ErrandTask const& task : stop.tasks)
        {
            auto const same = [&](std::pair<std::size_t, ErrandTask> const& each)
            {
                return SamePlace(planned.Stops[each.first].Place, stop.Place) && each.second.Step == task.Step &&
                       each.second.Kind == task.Kind && each.second.Entry == task.Entry && each.second.Id == task.Id;
            };
            while (next < wanted.size() && !same(wanted[next]))
                if (!bot.Gone(wanted[next++].second))
                    return "a start that drops a task still needed";
            if (next == wanted.size())
                return "a start that adds a task or changes their order";
            ++next;
            ++tasks;
            served = served || serves(task);
            if (bot.Gone(task) && (!kind || !serves(task) || needed))
                return "a start with a task whose need is gone";
        }
    }
    for (; next < wanted.size(); ++next)
        if (!bot.Gone(wanted[next].second))
            return "a start that drops a task still needed";
    if (!served)
        return "a start without its purpose";
    if (tasks + start.Dropped.size() != wanted.size())
        return "a dropped task that is not told";
    if (start.Trip.Plan.BeforeOrdered > start.Trip.Stops.size())
        return "more stops before the ordered one than stops";
    return {};
}

// CN.87, CN.88: what the planner's option takes from the trip. One that is offered serves its purpose at a stop the
// trip makes; a sale or repair without one had no vendor by road
inline std::string Misoffered(World const& world, PlannedErrands const& trip, uint32_t& offered, uint32_t& refused,
                              Rng& rng, StartCounts& starts)
{
    using Planner::Goals::ErrandPurpose;
    TripFigures const& figures = world.Figures;
    Planner::Goals::Goal goal;
    goal.kind = Planner::Goals::GoalKind::Errand;
    goal.minutes = 26.0f;
    if (world.Order.VendorNeed)
        goal.SetErrand(*world.Order.VendorNeed == ErrandKind::Sell ? ErrandPurpose::BagsFull : ErrandPurpose::Repair);
    else if (!world.Order.Vendors.empty())
    {
        goal.kind = Planner::Goals::GoalKind::BuyBag;
        goal.SetErrand(ErrandPurpose::Bag);
        goal.bagSellers = world.Order.Vendors;
    }
    else if (world.Order.Trainer || world.Order.Forge)
    {
        goal.SetErrand(world.Order.Trainer ? ErrandPurpose::Training : ErrandPurpose::Rune);
        goal.trainerEntry = world.Order.Trainer ? world.Order.Trainer : world.Order.Forge;
        ErrandPlace const& at = world.Order.Trainer ? world.Order.TrainerPlace : world.Order.ForgePlace;
        goal.place = {at.MapId, at.X, at.Y, at.Z};
    }
    else
        goal.SetErrand(ErrandPurpose::StrengthGear);
    Planner::Goals::TripOffer const offer = Planner::Goals::OfferOf(goal, trip, figures.Places.RunSpeed);
    if (!offer.refused)
    {
        ++offered;
        ErrandPlace const at{offer.place.map, offer.place.x, offer.place.y, offer.place.z};
        auto const stop = std::find_if(offer.trip->Stops.begin(), offer.trip->Stops.end(),
                                       [&at](PlannedStop const& made) { return SamePlace(made.Place, at); });
        if (stop == offer.trip->Stops.end() || offer.trip->Minutes != offer.minutes || offer.trip->NoTrip)
            return "an offer without its stop or its price";
        auto const has = [&](auto const& test) { return std::any_of(stop->tasks.begin(), stop->tasks.end(), test); };
        bool const serves =
            world.Order.Trainer ? has([&](ErrandTask const& task) { return task.Entry == world.Order.Trainer; })
            : world.Order.Forge ? has([](ErrandTask const& task) { return task.Step == ErrandStep::Rune; })
            : Planner::Goals::VendorErrand(goal.errand)
                ? has([&offer](ErrandTask const& task)
                      { return task.Step == ErrandStep::Vendor && task.Entry == offer.vendor; })
                : has([](ErrandTask const& task) { return task.Step == ErrandStep::Auction; });
        return serves ? Misstarted(goal, offer, figures, rng, starts) : "an offer whose stop does not serve it";
    }
    ++refused;
    if (offer.trip || !world.Order.VendorNeed || trip.Unplanned)
        return offer.trip ? "a refused offer with a trip" : "";
    // Refused: no vendor in reach serves, but beside one without a road, or past the searches
    std::vector<ErrandPlace> fits;
    std::vector<ErrandPlace> unfit;
    for (TripVendors::Vendor const& vendor : VendorsOf(figures, 0, 0).Known)
    {
        ErrandPlace const at = PlaceOf(*vendor.Spawn);
        if (!vendor.InReach || (*world.Order.VendorNeed == ErrandKind::Repair && !vendor.Repairs) ||
            PlaceRefused(figures, at) || (figures.Sick && !SickMayGo(figures, at)))
            continue;
        float const seconds = RoadSeconds(world, at);
        (seconds >= 0.0f && seconds <= ERRAND_MAX_WALK_MINUTES * 60.0f ? fits : unfit).push_back(at);
    }
    for (ErrandPlace const& at : fits)
        if (unfit.size() < VENDOR_ROUTE_SEARCHES &&
            std::none_of(unfit.begin(), unfit.end(),
                         [&at](ErrandPlace const& other) { return Yards(at, other) <= STOP_JOIN_YARDS; }))
            return std::string("a vendor in reach by road, and no offer: ") + offer.refused;
    return {};
}

// The first world where the two differ; empty: none
// CN.85, CN.98: a member's trip in a town: no stop outside it without a pressing errand
inline std::string LeftTown(World const& world, uint64_t draw, uint32_t& outside)
{
    Rng rng(draw);
    Planner::PlannerIndexes const& index = *world.Figures.Places.Index;
    if (index.services.empty())
        return {};
    auto const bit = [](ErrandKind kind) { return 1u << static_cast<uint32_t>(kind); };
    Planner::Service const& at = index.services[rng.Below(static_cast<uint32_t>(index.services.size()))];
    TripFigures figures = world.Figures;
    uint32_t const due = rng.Chance(50) ? bit(ErrandKind::Sell) | bit(ErrandKind::Repair) : bit(ErrandKind::Train);
    figures.Places.Town = TripTown{at.hub, PlaceOf(at), rng.Chance(70) ? due : 0u};
    PlannedErrands const trip =
        PlanErrands(figures, {}, [&world](ErrandPlace const& to) { return RoadSeconds(world, to); });
    uint32_t const pressing =
        figures.Places.Town->Pressing | bit(ErrandKind::Tame) | bit(ErrandKind::Stable) | bit(ErrandKind::Charter);
    for (TripStop const& stop : trip.Plan.Stops)
    {
        if (figures.Places.InTown(stop.Place))
            continue;
        ++outside;
        if (std::none_of(stop.Errands.begin(), stop.Errands.end(),
                         [&](ErrandOffer const& errand) { return (pressing & bit(errand.Kind)) != 0; }))
            return "a member leaves its town at stop " + std::to_string(stop.Id) + " for nothing pressing";
    }
    return {};
}

// CN.101: a need whose errand waits is off the trip, and nothing else changes
inline std::string KeptWaiting(World const& world, PlannedErrands const& trip, uint64_t draw, uint32_t& waited)
{
    Rng rng(draw);
    std::vector<ErrandTask> all;
    for (PlannedStop const& stop : trip.Stops)
        all.insert(all.end(), stop.tasks.begin(), stop.tasks.end());
    if (all.empty())
        return {};
    ErrandKind const kind = all[rng.Below(static_cast<uint32_t>(all.size()))].Kind;
    auto const waits = [kind](ErrandTask const& task) { return task.Kind == kind; };
    TripFigures figures = world.Figures;
    figures.Waiting = waits;
    PlannedErrands const planned =
        PlanErrands(figures, world.Order, [&world](ErrandPlace const& to) { return RoadSeconds(world, to); });
    std::vector<PlannedStop> left = trip.Stops;
    for (PlannedStop& stop : left)
        std::erase_if(stop.tasks, waits);
    std::erase_if(left, [](PlannedStop const& stop) { return stop.tasks.empty(); });
    ++waited;
    if (Shape(planned.Stops) != Shape(left) || planned.Waiting.empty())
        return "a need whose errand waits stays on the trip, or takes another with it";
    if (planned.Stops.empty() && !planned.NoTrip)
        return "a trip of waiting needs alone is one";
    return {};
}

// CN.85, CN.93: which town a place is in, what a member's trip there keeps and that the town's own stay past the caps
inline std::string TownRules()
{
    using namespace Planner;
    std::vector<SpawnRecord> spawns;
    auto const add = [&spawns](uint32_t entry, uint32_t flags, float x, float y)
    {
        SpawnRecord spawn;
        spawn.mapId = MAP;
        spawn.x = x;
        spawn.y = y;
        spawn.entry = entry;
        spawn.npcFlags = flags;
        spawn.factionTemplate = 1;
        spawns.push_back(spawn);
    };
    // A ring town of bankers, and inside its circle a street of vendors: a town of its own
    constexpr uint32_t RING = 48;
    for (uint32_t i = 0; i < RING; ++i)
    {
        float const turn = 6.2831853f * static_cast<float>(i) / RING;
        add(3200 + i, NpcFlag::BANKER, 600.0f * std::cos(turn), 600.0f * std::sin(turn));
    }
    for (uint32_t i = 0; i < 5; ++i)
        add(1000 + i, NpcFlag::VENDOR, 50.0f + 75.0f * static_cast<float>(i), 0.0f);
    // A stop in no town, and bankers near a bot far off
    add(1010, NpcFlag::VENDOR, 3000.0f, 0.0f);
    add(1011, NpcFlag::VENDOR, 3090.0f, 0.0f);
    add(1012, NpcFlag::VENDOR, 3150.0f, 0.0f);
    for (uint32_t i = 0; i < 4; ++i)
        add(3300 + i, NpcFlag::BANKER, -3000.0f, 20.0f * static_cast<float>(i));
    GatherInput input;
    input.spawns = std::move(spawns);
    TripPlaces places;
    places.Index = std::make_shared<PlannerIndexes const>(PlannerIndexes::Build(std::move(input)));
    uint32_t ring = NO_HUB;
    uint32_t street = NO_HUB;
    ErrandPlace first;
    ErrandPlace banker;
    for (Planner::Service const& service : places.Index->services)
        if (service.entry == 1000)
        {
            street = service.hub;
            first = PlaceOf(service);
        }
        else if (service.entry == 3200)
        {
            ring = service.hub;
            banker = PlaceOf(service);
        }
    if (ring == NO_HUB || street == NO_HUB || ring == street ||
        places.Index->HubAt(MAP, first.X, first.Y, 0.0f) != ring)
        return "town fixture: the two towns do not overlap";
    ErrandPlace const square{MAP, 0.0f, -300.0f, 0.0f};  // no service stands there
    places.Town = TripTown{street, first, 0};
    if (!places.InTown(first) || places.InTown(banker) || places.InTown(square))
        return "a service of a town is not in its own town only";
    places.Town = TripTown{ring, banker, 0};
    if (places.InTown(first) || !places.InTown(banker) || !places.InTown(square))
        return "a place that is no service of a town is not in the town round it";
    places.Town = TripTown{NO_HUB, {MAP, 3000.0f, 0.0f, 0.0f}, 0};
    if (!places.InTown({MAP, 3090.0f, 0.0f, 0.0f}) || places.InTown({MAP, 3150.0f, 0.0f, 0.0f}))
        return "a stop in no town does not hold what is within 100 yd";

    places.Here = {MAP, -3000.0f, 0.0f, 0.0f};
    places.RunSpeed = 7.0f;
    places.Town = TripTown{ring, banker, 0};
    std::vector<Planner::Service const*> const near =
        places.Near(ServiceKind::Banker, 4, [](Planner::Service const&) { return true; });
    if (std::none_of(near.begin(), near.end(),
                     [&places](Planner::Service const* spot) { return places.InTown(PlaceOf(*spot)); }))
        return "the town's bankers fall out behind nearer ones";

    constexpr uint32_t SELLS = 1;
    constexpr uint32_t REPAIRS = 2;
    constexpr uint32_t STOCKS = 4;
    auto const bit = [](ErrandKind kind) { return 1u << static_cast<uint32_t>(kind); };
    TripTown const town{street, first, bit(ErrandKind::Sell) | bit(ErrandKind::Repair)};
    places.Town = town;
    std::vector<ServiceStop> stops = {{1, first, SELLS},
                                      {2, banker, SELLS},
                                      {3, {MAP, 900.0f, 0.0f, 0.0f}, REPAIRS},
                                      {4, {MAP, 950.0f, 0.0f, 0.0f}, STOCKS}};
    auto const offer = [](ErrandKind kind, uint32_t service)
    {
        ErrandOffer made;
        made.Kind = kind;
        made.Service = service;
        return made;
    };
    std::vector<ErrandOffer> offers = {offer(ErrandKind::Sell, SELLS), offer(ErrandKind::Repair, REPAIRS),
                                       offer(ErrandKind::Shop, STOCKS), offer(ErrandKind::TurnIn, 0),
                                       offer(ErrandKind::TurnIn, 0)};
    offers[3].Placed = true;
    offers[3].Place = banker;
    offers[4].Placed = true;
    offers[4].Place = first;
    KeepTownErrands(
        stops, offers, [&places](ErrandPlace const& place) { return places.InTown(place); },
        [&town](ErrandKind kind) { return PressingOnTrip(town, kind); });
    if (stops.size() != 2 || stops[0].Id != 1 || stops[1].Id != 3)
        return "outside the town stays other than the pressing need no town place serves";
    if (offers.size() != 4 || offers.back().Place.X != first.X)
        return "a hand-in outside the town stays on a member's trip";
    return {};
}

inline std::string TripSearch(uint64_t seed, uint32_t worlds, TripCounts* counts)
{
    std::string const town = TownRules();
    if (!town.empty())
        return town;
    for (uint32_t i = 0; i < worlds; ++i)
    {
        Rng rng(seed ^ (0x7A1Dull + i) * 0x9E3779B97F4A7C15ull);
        World const world = RandomWorld(rng);
        OldTrip const old = OldStart{world}.Run();
        PlannedErrands trip =
            PlanErrands(world.Figures, world.Order, [&world](ErrandPlace const& to) { return RoadSeconds(world, to); });
        std::string const wrong = Differs(old, trip);
        std::string goal = wrong.empty() ? GoalTripDiffers(world, rng) : std::string();
        if (goal.empty())
            goal = BeyondRoad(world, trip);
        if (goal.empty())
            goal = Mispriced(world, trip);
        if (goal.empty())
            goal = MetElsewhere(world, trip);
        uint32_t outside = 0;
        if (goal.empty())
            goal = LeftTown(world, seed + i, outside);
        uint32_t waited = 0;
        if (goal.empty())
            goal = KeptWaiting(world, trip, seed + i, waited);
        trip.Read = std::make_shared<TripFigures const>(world.Figures);
        uint32_t offered = 0;
        uint32_t refused = 0;
        StartCounts starts;
        if (goal.empty())
            goal = Misoffered(world, trip, offered, refused, rng, starts);
        if (!wrong.empty() || !goal.empty())
            return "seed " + std::to_string(seed) + " world " + std::to_string(i) + ": " +
                   (wrong + goal).substr(0, 600);
        if (!counts)
            continue;
        counts->Outside += outside;
        counts->Waited += waited;
        counts->Offered += offered;
        counts->NotOffered += refused;
        counts->Starts.Started += starts.Started;
        counts->Starts.Shorter += starts.Shorter;
        counts->Starts.Changed += starts.Changed;
        counts->Starts.PurposeGone += starts.PurposeGone;
        std::string const skip = old.Skip;
        counts->NoVendor += skip == "no_vendor";
        counts->NoStop += skip == "no_stop";
        counts->NotWorth += skip == "not_worth";
        counts->AtRefused += skip == PLACE_REFUSED;
        counts->Dropped += !old.Dropped.empty();
        counts->Refused += !old.PlaceRefused.empty();
        if (!skip.empty())
            continue;
        ++counts->Trips;
        counts->Stops += static_cast<uint32_t>(old.Stops.size());
        counts->Ordered += old.Ordered;
        counts->Sick += world.Figures.Sick;
        uint32_t vendors = 0;
        for (ServiceStop const& stop : trip.Bot.Stops)
            vendors += stop.Id >= 1000 && stop.Id < 1000 + VENDORS;
        counts->PastCap += vendors > 16;
        for (TripStop const& stop : old.Plan.Stops)
            for (ErrandOffer const& errand : stop.Errands)
                ++counts->Kinds[static_cast<std::size_t>(errand.Kind)];
        for (PlannedStop const& stop : old.Stops)
            counts->Runes += FindTask(stop.tasks, ErrandStep::Rune) != nullptr;
    }
    return {};
}
}  // namespace TripWorld

constexpr char const* TRIP_MUTANTS[] = {
    "a need's vendor past the cap is left out",
    "a vendor without a road is kept",
    "the ordered stop is not first",
    "a stop at a refused place is kept",
    "a sick bot's stop outside its safe area",
    "no runeforge beside a stop",
    "a goal's trip without the bot's road",
    "a goal's strength trip without its claim",
    "a goal's trip priced to the work before its plan",
    "a tour priced to its first stop",
    "a need left where the plan puts it",
    "a town's service judged by the circle round it",
    "a stop in no town that holds nothing",
    "a wanted need that takes a member out of town",
    "a hand-in outside the member's town",
    "a town's own stops lost behind nearer ones",
    "a need whose errand waits stays on the trip",
};
static_assert(std::size(TRIP_MUTANTS) + 1 == static_cast<std::size_t>(TripMutant::Count), "a name for each wrong rule");

constexpr char const* START_MUTANTS[] = {
    "a start that adds a task",
    "a start without its purpose",
    "a start with a task nobody needs",
    "a start far from where the trip was planned",
};
static_assert(std::size(START_MUTANTS) + 1 == static_cast<std::size_t>(Planner::Goals::StartMutant::Count),
              "a name for each wrong rule");

inline std::vector<Check> TripChecks(uint64_t seed)
{
    constexpr uint32_t WORLDS = 6000;
    std::vector<Check> checks;
    TripWorld::TripCounts seen;
    std::string const wrong = TripWorld::TripSearch(seed, WORLDS, &seen);
    Add(checks, "trip: the plan from figures is the trip the start assembled", wrong.empty(),
        std::to_string(WORLDS) + " worlds, " + std::to_string(seen.Trips) + " trips, " + std::to_string(seen.Stops) +
            " stops; " + wrong);
    std::string kinds;
    for (std::size_t kind = 0; kind < ERRAND_KIND_COUNT; ++kind)
        kinds +=
            std::string(" ") + ErrandKindName(static_cast<ErrandKind>(kind)) + " " + std::to_string(seen.Kinds[kind]);
    using enum ErrandKind;
    bool every = true;
    for (ErrandKind const kind :
         {Sell, Repair, Shop, Train, Ride, Weapon, Profession, Stable, Tame, Mail, Auction, BankWithdraw, TurnIn})
        every = every && seen.Kinds[static_cast<std::size_t>(kind)];
    Add(checks, "trip: the worlds held every way a trip ends",
        every && seen.Dropped && seen.Refused && seen.Ordered && seen.Sick && seen.Runes && seen.NoVendor &&
            seen.NoStop && seen.NotWorth && seen.AtRefused && seen.Offered && seen.NotOffered && seen.Outside &&
            seen.Waited && seen.Starts.Started && seen.Starts.Shorter && seen.Starts.Changed && seen.Starts.PurposeGone,
        "dropped " + std::to_string(seen.Dropped) + ", refused places " + std::to_string(seen.Refused) + ", ordered " +
            std::to_string(seen.Ordered) + ", sick " + std::to_string(seen.Sick) + ", runes " +
            std::to_string(seen.Runes) + ", past the cap " + std::to_string(seen.PastCap) + ", no_vendor " +
            std::to_string(seen.NoVendor) + ", no_stop " + std::to_string(seen.NoStop) + ", not_worth " +
            std::to_string(seen.NotWorth) + ", place_refused " + std::to_string(seen.AtRefused) + ", offered " +
            std::to_string(seen.Offered) + ", not offered " + std::to_string(seen.NotOffered) + ", out of town " +
            std::to_string(seen.Outside) + ", with a waiting need " + std::to_string(seen.Waited) + ", started " +
            std::to_string(seen.Starts.Started) + ", with a task dropped " + std::to_string(seen.Starts.Shorter) +
            ", changed " + std::to_string(seen.Starts.Changed) + ", by their purpose " +
            std::to_string(seen.Starts.PurposeGone) + ";" + kinds);
#ifdef ERRAND_TASK_MUTANTS
    for (std::size_t m = 0; m < std::size(TRIP_MUTANTS); ++m)
    {
        tripMutant = static_cast<TripMutant>(m + 1);
        std::string const found = TripWorld::TripSearch(seed, WORLDS, nullptr);
        Add(checks, std::string("trip: refused: ") + TRIP_MUTANTS[m], !found.empty(), found.substr(0, 160));
    }
    tripMutant = TripMutant::None;
    for (std::size_t m = 0; m < std::size(START_MUTANTS); ++m)
    {
        Planner::Goals::startMutant = static_cast<Planner::Goals::StartMutant>(m + 1);
        std::string const found = TripWorld::TripSearch(seed, WORLDS, nullptr);
        Add(checks, std::string("trip: refused: ") + START_MUTANTS[m], !found.empty(), found.substr(0, 160));
    }
    Planner::Goals::startMutant = Planner::Goals::StartMutant::None;
#endif
    return checks;
}
}  // namespace ErrandHarness
}  // namespace WorldTravel

#endif
