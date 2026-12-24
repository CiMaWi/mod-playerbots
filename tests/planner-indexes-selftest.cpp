/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the planner indexes and the crowding book (travel plan WT12b): zones, services and their nearest
// lookups against a brute-force scan, hubs, determinism, publication under threads, the memory estimate; the who
// snapshot (WS11b): its zone listing, the guid find, a guid listed once, a held snapshot unchanged by a later publish.
// Build (Git Bash, module root): clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/World/Rpg
// tests/planner-indexes-selftest.cpp

#include <atomic>
#include <cstdio>
#include <limits>
#include <random>
#include <string>
#include <thread>

#include "PlannerIndexes.h"

using namespace Planner;

namespace
{
constexpr std::uint32_t MAP_A = 0;
constexpr std::uint32_t MAP_B = 1;
constexpr std::uint32_t MAP_EMPTY = 530;
constexpr std::uint32_t ZONE_TOWN = 12;
constexpr std::uint32_t ZONE_FIELDS = 40;
constexpr std::uint32_t AREA_TOWN = 87;
constexpr std::uint32_t AREA_HAMLET = 108;
constexpr std::uint32_t AREA_LONE = 109;
constexpr std::uint32_t FACTION_FRIEND = 12;
constexpr std::uint32_t FACTION_HOSTILE = 85;
constexpr std::uint8_t BAG_SLOTS = 10;
constexpr int QUERIES = 500;
constexpr int PUBLISHES = 2000;
constexpr int READERS = 4;
constexpr float NEAR_YARDS = 600.0f;

int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::printf("FAIL: %s\n", what.c_str());
    }
}

SpawnRecord Spawn(std::uint32_t map, float x, float y, std::uint32_t entry, std::uint32_t flags, std::uint32_t zone,
                  std::uint32_t area, std::uint32_t faction = FACTION_FRIEND, std::uint8_t bag = 0,
                  bool mailbox = false)
{
    return {map, x, y, 10.0f, entry, flags, faction, zone, area, bag, mailbox, 0.0f};
}

// Map A: a town (vendor, repairer, innkeeper, flight master, mailbox, a bag vendor, a hostile vendor, a stable master,
// quest givers), a hamlet of quest givers 1500 yd away, a hostile stable master 3000 yd and a lone vendor 4000 yd away.
// Map B: a second town
GatherInput Synthetic()
{
    GatherInput in;
    std::uint32_t entry = 100;
    auto add = [&in, &entry](std::uint32_t map, float x, float y, std::uint32_t flags, std::uint32_t zone,
                             std::uint32_t area, std::uint32_t faction = FACTION_FRIEND, std::uint8_t bag = 0,
                             bool mailbox = false)
    { in.spawns.push_back(Spawn(map, x, y, ++entry, flags, zone, area, faction, bag, mailbox)); };
    add(MAP_A, 100.0f, 100.0f, NpcFlag::VENDOR | NpcFlag::REPAIR, ZONE_TOWN, AREA_TOWN);
    add(MAP_A, 120.0f, 90.0f, NpcFlag::INNKEEPER | NpcFlag::VENDOR, ZONE_TOWN, AREA_TOWN);
    add(MAP_A, 150.0f, 130.0f, NpcFlag::FLIGHTMASTER, ZONE_TOWN, AREA_TOWN);
    add(MAP_A, 110.0f, 140.0f, 0, ZONE_TOWN, AREA_TOWN, FACTION_FRIEND, 0, true);
    add(MAP_A, 90.0f, 160.0f, NpcFlag::VENDOR, ZONE_TOWN, AREA_TOWN, FACTION_FRIEND, BAG_SLOTS);
    add(MAP_A, 170.0f, 80.0f, NpcFlag::VENDOR, ZONE_TOWN, AREA_TOWN, FACTION_HOSTILE);
    add(MAP_A, 130.0f, 110.0f, NpcFlag::TRAINER | NpcFlag::TRAINER_CLASS, ZONE_TOWN, AREA_TOWN);
    add(MAP_A, 135.0f, 115.0f, NpcFlag::BANKER, ZONE_TOWN, AREA_TOWN);
    add(MAP_A, 140.0f, 120.0f, NpcFlag::AUCTIONEER, ZONE_TOWN, AREA_TOWN);
    add(MAP_A, 95.0f, 120.0f, NpcFlag::STABLEMASTER, ZONE_TOWN, AREA_TOWN);
    add(MAP_A, 3000.0f, 100.0f, NpcFlag::STABLEMASTER, ZONE_FIELDS, AREA_LONE, FACTION_HOSTILE);
    add(MAP_A, 105.0f, 125.0f, NpcFlag::GUILDMASTER, ZONE_TOWN, AREA_TOWN);
    for (int i = 0; i < 8; ++i)
        add(MAP_A, 60.0f + 15.0f * static_cast<float>(i), 60.0f + 10.0f * static_cast<float>(i), NpcFlag::QUESTGIVER,
            ZONE_TOWN, AREA_TOWN);
    for (int i = 0; i < 6; ++i)
        add(MAP_A, 1600.0f + 20.0f * static_cast<float>(i), 100.0f, NpcFlag::QUESTGIVER, ZONE_FIELDS, AREA_HAMLET);
    add(MAP_A, 4100.0f, 100.0f, NpcFlag::VENDOR, ZONE_FIELDS, AREA_LONE);
    for (int i = 0; i < 12; ++i)
        add(MAP_B, -2000.0f + 12.0f * static_cast<float>(i), 500.0f + 9.0f * static_cast<float>(i % 4),
            i % 3 ? NpcFlag::QUESTGIVER : NpcFlag::VENDOR | NpcFlag::REPAIR, ZONE_FIELDS + 1, AREA_LONE + 1);
    in.zones.push_back({ZONE_TOWN, 1, 10, ZoneSide::Alliance, MAP_A});
    in.zones.push_back({ZONE_FIELDS, 10, 20, ZoneSide::Contested, MAP_A});
    in.zones.push_back({ZONE_FIELDS + 1, 0, 0, ZoneSide::Horde, MAP_B});
    in.unresolved = 3;
    return in;
}

bool SameIndexes(PlannerIndexes const& a, PlannerIndexes const& b)
{
    if (a.services.size() != b.services.size() || a.hubs.size() != b.hubs.size() || a.zones.size() != b.zones.size())
        return false;
    for (std::size_t i = 0; i < a.services.size(); ++i)
        if (a.services[i].entry != b.services[i].entry || a.services[i].hub != b.services[i].hub)
            return false;
    for (std::size_t i = 0; i < a.hubs.size(); ++i)
        if (a.hubs[i].x != b.hubs[i].x || a.hubs[i].y != b.hubs[i].y || a.hubs[i].members != b.hubs[i].members ||
            a.hubs[i].counts != b.hubs[i].counts)
            return false;
    return true;
}

void Zones(PlannerIndexes const& idx)
{
    ZoneRecord const* town = idx.FindZone(ZONE_TOWN);
    Check(town && town->low == 1 && town->high == 10 && town->side == ZoneSide::Alliance && town->mapId == MAP_A,
          "zone bracket, side and continent copied");
    ZoneRecord const* other = idx.FindZone(ZONE_FIELDS + 1);
    Check(other && other->side == ZoneSide::Horde && other->mapId == MAP_B, "second map's zone");
    Check(!idx.FindZone(9999), "an unknown zone is absent");
}

void Services(PlannerIndexes const& idx)
{
    IndexStats const& s = idx.stats;
    auto count = [&s](ServiceKind kind) { return s.perKind[static_cast<std::size_t>(kind)]; };
    Check(count(ServiceKind::Vendor) == 9, "vendors: 9 (town 5, lone 1, map B 4)");
    Check(count(ServiceKind::BagVendor) == 1, "one bag vendor");
    Check(count(ServiceKind::Repairer) == 5, "repairers: town 1, map B 4");
    Check(count(ServiceKind::Innkeeper) == 1 && count(ServiceKind::FlightMaster) == 1 &&
              count(ServiceKind::Mailbox) == 1 && count(ServiceKind::Trainer) == 1 && count(ServiceKind::Banker) == 1 &&
              count(ServiceKind::Auctioneer) == 1,
          "innkeeper, flight master, mailbox, trainer, banker, auctioneer: one each");
    Check(count(ServiceKind::QuestGiver) == 22, "quest givers: 8 + 6 + 8");
    Check(count(ServiceKind::StableMaster) == 2, "stable masters: town 1, far 1 (WU29)");
    Check(ParseServiceKind("stablemaster") == ServiceKind::StableMaster, "the kind parses by name");
    Check(count(ServiceKind::GuildMaster) == 1 && ParseServiceKind("guildmaster") == ServiceKind::GuildMaster,
          "the town's guild master");
    std::vector<ServiceKind> const vault = Detail::KindsOf(0, 0, false, 0, true);
    Check(vault.size() == 1 && vault[0] == ServiceKind::GuildBank && ParseServiceKind("guildbank") == vault[0],
          "a guild vault is one service, and parses by name");
    Check(NpcFlag::IsService(NpcFlag::GUILDMASTER) && !NpcFlag::IsService(NpcFlag::PETITIONER) &&
              !NpcFlag::IsService(NpcFlag::TABARDDESIGNER) && NpcFlag::IsService(NpcFlag::BANKER) &&
              Detail::KindsOf(NpcFlag::PETITIONER | NpcFlag::VENDOR, 0, false).size() == 1,
          "a petitioner that is no tabard designer sells no guild charter");
    Check(s.unresolved == 3 && s.spawns == 39, "spawn and unresolved counts carried");

    std::vector<Nearby> const bag = idx.Nearest(ServiceKind::BagVendor, MAP_A, 0.0f, 0.0f, 10.0f, 3);
    Check(bag.size() == 1 && idx.services[bag[0].index].bagSlots == BAG_SLOTS, "a bag vendor reports its slots");
    std::vector<Nearby> const hostile = idx.Nearest(ServiceKind::Vendor, MAP_A, 170.0f, 80.0f, 10.0f, 1);
    Check(hostile.size() == 1 && idx.services[hostile[0].index].factionTemplate == FACTION_HOSTILE,
          "the hostile vendor is kept with its faction");
    // The errands' stable search: the town's one first, the far hostile one second with its faction, none within a
    // short reach of the far one, none as a vendor, none on another map
    std::vector<Nearby> const stable = idx.Nearest(ServiceKind::StableMaster, MAP_A, 100.0f, 100.0f, 10.0f, 8);
    Check(stable.size() == 2 && (idx.services[stable[0].index].npcFlags & NpcFlag::STABLEMASTER) &&
              idx.services[stable[0].index].x == 95.0f && idx.services[stable[1].index].x == 3000.0f &&
              idx.services[stable[1].index].factionTemplate == FACTION_HOSTILE && stable[0].distance < 30.0f,
          "stable masters found nearest first with their faction");
    Check(idx.Nearest(ServiceKind::StableMaster, MAP_A, 100.0f, 100.0f, 10.0f, 8, 500.0f).size() == 1,
          "stable masters within reach");
    Check(idx.Nearest(ServiceKind::StableMaster, MAP_B, 0.0f, 0.0f, 10.0f, 8).empty(), "no stable master on map B");
    bool stableAsVendor = false;
    for (Nearby const& found : idx.Nearest(ServiceKind::Vendor, MAP_A, 95.0f, 120.0f, 10.0f, 50))
        stableAsVendor = stableAsVendor || (idx.services[found.index].npcFlags & NpcFlag::STABLEMASTER);
    Check(!stableAsVendor, "a stable master is no vendor");
    Check(idx.Nearest(ServiceKind::Vendor, MAP_EMPTY, 0.0f, 0.0f, 0.0f, 3).empty(), "a map without any: empty");
    Check(idx.Nearest(ServiceKind::Innkeeper, MAP_A, 0.0f, 0.0f, 0.0f, 50).size() == 1, "k above the count is safe");
    Check(idx.Nearest(ServiceKind::Vendor, MAP_A, 4100.0f, 900.0f, 10.0f, 5, 500.0f).empty(),
          "maxYards excludes far vendors");

    // Nearest against a brute-force scan
    std::mt19937 rng(12345);
    std::uniform_real_distribution<float> coord(-3000.0f, 5000.0f);
    std::uniform_int_distribution<int> pick(0, static_cast<int>(SERVICE_KINDS) - 1);
    int mismatches = 0;
    for (int q = 0; q < QUERIES; ++q)
    {
        std::uint32_t const map = q % 2 ? MAP_B : MAP_A;
        ServiceKind const kind = static_cast<ServiceKind>(pick(rng));
        float const x = coord(rng);
        float const y = coord(rng);
        std::size_t const k = 1 + static_cast<std::size_t>(q % 4);
        std::vector<float> brute;
        for (Service const& svc : idx.services)
        {
            if (svc.mapId != map)
                continue;
            std::vector<ServiceKind> const kinds = Detail::KindsOf(svc.npcFlags, svc.bagSlots, svc.mailbox);
            if (std::find(kinds.begin(), kinds.end(), kind) != kinds.end())
                brute.push_back(Detail::Distance(x, y, 10.0f, svc.x, svc.y, svc.z));
        }
        std::sort(brute.begin(), brute.end());
        std::vector<Nearby> const got = idx.Nearest(kind, map, x, y, 10.0f, k);
        bool ok = got.size() == std::min(k, brute.size());
        for (std::size_t i = 0; ok && i < got.size(); ++i)
            ok = std::fabs(got[i].distance - brute[i]) < 0.01f;
        if (!ok)
            ++mismatches;
    }
    Check(mismatches == 0,
          "Nearest equals a brute-force scan on 500 queries (" + std::to_string(mismatches) + " mismatches)");
}

void Hubs(PlannerIndexes const& idx, GatherInput const& input)
{
    Check(idx.hubs.size() == 3,
          "three hubs: the town, the hamlet, map B's town (" + std::to_string(idx.hubs.size()) + ")");
    std::optional<Nearby> const town = idx.NearestHub(MAP_A, 120.0f, 110.0f, 10.0f);
    Check(town.has_value(), "a hub near the town");
    if (town)
    {
        Hub const& hub = idx.hubs[town->index];
        Check(hub.x > 60.0f && hub.x < 175.0f && hub.y > 60.0f && hub.y < 165.0f, "the town's centroid is inside it");
        Check(hub.zoneId == ZONE_TOWN && hub.areaId == AREA_TOWN, "the town's zone and area");
        Check(hub.Count(ServiceKind::Vendor) == 4 && hub.Count(ServiceKind::BagVendor) == 1 &&
                  hub.Count(ServiceKind::Repairer) == 1 && hub.Count(ServiceKind::Innkeeper) == 1 &&
                  hub.Count(ServiceKind::FlightMaster) == 1 && hub.Count(ServiceKind::Mailbox) == 1 &&
                  hub.Count(ServiceKind::QuestGiver) == 8,
              "the town's counts per kind");
        Check(idx.ServicesInHub(town->index).size() == 17 && hub.Count(ServiceKind::StableMaster) == 0 &&
                  hub.Count(ServiceKind::GuildMaster) == 0,
              "the town has 17 services: its stable master and guild master are no hub input (WU29)");
    }
    std::optional<Nearby> const hamlet = idx.NearestHub(MAP_A, 1650.0f, 100.0f, 10.0f, 200.0f);
    Check(hamlet && idx.hubs[hamlet->index].Count(ServiceKind::QuestGiver) == 6 &&
              !idx.hubs[hamlet->index].Has(ServiceKind::Vendor),
          "the hamlet is a hub of quest givers only");
    Check(!idx.NearestHub(MAP_A, 4100.0f, 100.0f, 10.0f, 500.0f), "the lone vendor is no hub (maxYards honoured)");
    std::vector<Nearby> const lone = idx.Nearest(ServiceKind::Vendor, MAP_A, 4100.0f, 100.0f, 10.0f, 1);
    Check(lone.size() == 1 && idx.services[lone[0].index].hub == NO_HUB, "the lone vendor belongs to no hub");
    Check(idx.HubsInZone(ZONE_TOWN).size() == 1 && idx.HubsInZone(ZONE_FIELDS).size() == 1 &&
              idx.HubsInZone(9999).empty(),
          "hubs by zone");
    Check(idx.NearestHubs(MAP_A, 0.0f, 0.0f, 0.0f, 10).size() == 2, "all hubs of a map, k above the count");

    // WU29: without its stable masters and guild master the input builds the same hubs (count, centroid, radius, counts
    // per kind)
    GatherInput noStables = input;
    noStables.spawns.erase(
        std::remove_if(noStables.spawns.begin(), noStables.spawns.end(), [](SpawnRecord const& s)
                       { return s.npcFlags == NpcFlag::STABLEMASTER || s.npcFlags == NpcFlag::GUILDMASTER; }),
        noStables.spawns.end());
    PlannerIndexes const bare = PlannerIndexes::Build(noStables);
    bool sameHubs = bare.hubs.size() == idx.hubs.size() && bare.services.size() + 3 == idx.services.size();
    for (std::size_t i = 0; sameHubs && i < bare.hubs.size(); ++i)
        sameHubs = bare.hubs[i].x == idx.hubs[i].x && bare.hubs[i].y == idx.hubs[i].y &&
                   bare.hubs[i].radius == idx.hubs[i].radius && bare.hubs[i].counts == idx.hubs[i].counts &&
                   bare.hubs[i].members.size() == idx.hubs[i].members.size();
    Check(sameHubs, "adding the stable masters moves no hub (" + std::to_string(bare.hubs.size()) + " hubs before, " +
                        std::to_string(idx.hubs.size()) + " after)");

    PlannerIndexes const again = PlannerIndexes::Build(input);
    Check(SameIndexes(idx, again), "two builds are equal");
    GatherInput shuffled = input;
    std::mt19937 rng(777);
    std::shuffle(shuffled.spawns.begin(), shuffled.spawns.end(), rng);
    std::reverse(shuffled.zones.begin(), shuffled.zones.end());
    Check(SameIndexes(idx, PlannerIndexes::Build(shuffled)), "the build does not depend on the input order");
}

void Crowding()
{
    CrowdingBook book;
    Check(!book.Current(), "an empty book reads null");
    auto first = std::make_shared<CrowdingSnapshot>();
    first->Add(MAP_A, ZONE_TOWN, AREA_TOWN, true);
    first->Add(MAP_A, ZONE_TOWN, AREA_TOWN, false);
    first->sequence = 1;
    book.Publish(first);
    std::shared_ptr<CrowdingSnapshot const> held = book.Current();
    auto second = std::make_shared<CrowdingSnapshot>();
    second->sequence = 2;
    book.Publish(second);
    Check(held && held->sequence == 1 && held->total.bots == 1 && held->total.players == 1 &&
              held->byArea.at(AreaKey(MAP_A, AREA_TOWN)).bots == 1,
          "a reader's old snapshot is unaffected by a later publish");
    Check(book.Current()->sequence == 2, "the new snapshot is current");

    // One publisher, four readers: every read is whole (the total equals the sum of its areas), never null
    CrowdingBook shared;
    shared.Publish(std::make_shared<CrowdingSnapshot>());
    std::atomic<bool> done{false};
    std::atomic<int> torn{0};
    std::atomic<long> reads{0};
    std::vector<std::thread> readers;
    for (int r = 0; r < READERS; ++r)
        readers.emplace_back(
            [&]
            {
                std::uint64_t last = 0;
                while (!done.load())
                {
                    std::shared_ptr<CrowdingSnapshot const> snap = shared.Current();
                    if (!snap)
                    {
                        ++torn;
                        continue;
                    }
                    std::uint32_t bots = 0;
                    std::uint32_t players = 0;
                    for (auto const& [key, counts] : snap->byArea)
                    {
                        bots += counts.bots;
                        players += counts.players;
                    }
                    if (bots != snap->total.bots || players != snap->total.players || snap->sequence < last)
                        ++torn;
                    last = snap->sequence;
                    ++reads;
                }
            });
    for (int i = 1; i <= PUBLISHES; ++i)
    {
        auto snap = std::make_shared<CrowdingSnapshot>();
        for (int b = 0; b < i % 50; ++b)
            snap->Add(b % 3, ZONE_TOWN + static_cast<std::uint32_t>(b % 5),
                      AREA_TOWN + static_cast<std::uint32_t>(b % 7), b % 4 != 0);
        snap->sequence = static_cast<std::uint64_t>(i);
        shared.Publish(std::move(snap));
    }
    done = true;
    for (std::thread& t : readers)
        t.join();
    Check(torn == 0 && reads > 0,
          "4 readers x 2000 publishes: no torn or null read (" + std::to_string(reads.load()) + " reads)");
}

WhoEntry Bot(std::uint32_t guid, std::uint32_t zoneId, std::uint8_t level)
{
    WhoEntry entry;
    entry.guid = guid;
    entry.zoneId = zoneId;
    entry.mapId = MAP_A;
    entry.level = level;
    entry.classId = 1;
    return entry;
}

// Every guid listed in a zone resolves to an entry of that zone, and every entry is listed once
bool WhoWhole(WhoSnapshot const& who)
{
    std::size_t listed = 0;
    for (auto const& [zoneId, indexes] : who.byZone)
        for (std::uint32_t const index : indexes)
        {
            WhoEntry const* found = index < who.entries.size() ? who.Find(who.entries[index].guid) : nullptr;
            if (!found || found != &who.entries[index] || found->zoneId != zoneId)
                return false;
            ++listed;
        }
    return listed == who.entries.size() && who.byGuid.size() == who.entries.size();
}

void Who()
{
    WhoBook book;
    Check(!book.Current(), "who: an empty book reads null");
    auto first = std::make_shared<WhoSnapshot>();
    first->Add(Bot(7, ZONE_TOWN, 20));
    first->Add(Bot(3, ZONE_TOWN, 21));
    first->Add(Bot(9, ZONE_FIELDS, 30));
    WhoEntry again = Bot(7, ZONE_FIELDS, 60);
    first->Add(again);
    first->sequence = 1;
    Check(first->entries.size() == 3 && first->InZone(ZONE_TOWN).size() == 2 && first->InZone(ZONE_FIELDS).size() == 1,
          "who: the zone listing; a guid already listed is not added again");
    Check(first->Find(7) && first->Find(7)->level == 20 && first->Find(7)->zoneId == ZONE_TOWN && first->Find(9) &&
              first->Find(9)->level == 30 && !first->Find(4),
          "who: the guid find");
    Check(first->InZone(AREA_LONE).empty(), "who: a zone without bots lists none");
    Check(WhoWhole(*first), "who: every listed guid resolves in the guid lookup");
    book.Publish(first);
    std::shared_ptr<WhoSnapshot const> held = book.Current();
    auto second = std::make_shared<WhoSnapshot>();
    second->Add(Bot(5, ZONE_FIELDS, 40));
    second->sequence = 2;
    book.Publish(second);
    Check(held->sequence == 1 && held->entries.size() == 3 && held->Find(7) && !held->Find(5),
          "who: a reader's old snapshot is unaffected by a later publish");
    Check(book.Current()->sequence == 2 && book.Current()->Find(5) && !book.Current()->Find(7),
          "who: the new snapshot is current");

    // A large pass: the invariant over 3000 bots in 40 zones
    auto large = std::make_shared<WhoSnapshot>();
    for (std::uint32_t guid = 1; guid <= 3000; ++guid)
        large->Add(Bot(guid * 7 % 3001, 1 + guid % 40, static_cast<std::uint8_t>(1 + guid % 80)));
    std::size_t perZone = 0;
    for (std::uint32_t zoneId = 1; zoneId <= 40; ++zoneId)
        perZone += large->InZone(zoneId).size();
    Check(WhoWhole(*large) && perZone == 3000, "who: 3000 bots, every one in its zone once and found by guid");
}

void Publication(GatherInput const& input)
{
    IndexBook book;
    book.Publish(std::make_shared<PlannerIndexes const>(PlannerIndexes::Build(input)));
    std::shared_ptr<PlannerIndexes const> held = book.Current();
    std::size_t const services = held->services.size();
    book.Publish(std::make_shared<PlannerIndexes const>(PlannerIndexes::Build(GatherInput{})));
    Check(held->services.size() == services && !held->Nearest(ServiceKind::Vendor, MAP_A, 0, 0, 0, 1).empty(),
          "a reader keeps the old indexes alive after a new publish");
    Check(book.Current()->services.empty(), "the new (empty) indexes are current");
}

void Memory(PlannerIndexes const& idx)
{
    Check(idx.stats.estimatedBytes > 0, "the memory estimate is not zero");
    std::uint64_t previous = 0;
    bool monotone = true;
    for (int n = 1; n <= 4; ++n)
    {
        GatherInput in;
        for (int i = 0; i < n * 200; ++i)
            in.spawns.push_back(Spawn(MAP_A, static_cast<float>(i % 40) * 30.0f, static_cast<float>(i / 40) * 30.0f,
                                      static_cast<std::uint32_t>(i), NpcFlag::VENDOR, ZONE_TOWN, AREA_TOWN));
        std::uint64_t const bytes = PlannerIndexes::Build(in).stats.estimatedBytes;
        monotone = monotone && bytes > previous;
        previous = bytes;
    }
    Check(monotone, "the memory estimate grows with the spawns");
}

// Review note WT12b a: NaN, inf and huge points return at once (empty or from the nearest edge cell) and a point
// outside the occupied cells still gets the exact nearest services
void Guards(PlannerIndexes const& idx)
{
    float const nan = std::numeric_limits<float>::quiet_NaN();
    float const inf = std::numeric_limits<float>::infinity();
    float const huge = 1e30f;
    Check(Detail::Cell(huge, SERVICE_CELL_YARDS) == CELL_OFFSET - 1 &&
              Detail::Cell(-huge, SERVICE_CELL_YARDS) == -CELL_OFFSET &&
              Detail::Cell(nan, SERVICE_CELL_YARDS) == -CELL_OFFSET && Detail::Cell(-1.0f, SERVICE_CELL_YARDS) == -1,
          "cells clamp into the key range");
    Check(idx.Nearest(ServiceKind::Vendor, MAP_A, nan, 0.0f, 0.0f, 3).empty() &&
              idx.Nearest(ServiceKind::Vendor, MAP_A, 0.0f, inf, 0.0f, 3).empty() &&
              idx.Nearest(ServiceKind::Vendor, MAP_A, 0.0f, 0.0f, -inf, 3).empty(),
          "Nearest: NaN and inf give none");
    Check(idx.NearestHubs(MAP_A, nan, 0.0f, 0.0f, 3).empty() && !idx.NearestHub(MAP_A, 0.0f, inf, 0.0f),
          "NearestHubs: NaN and inf give none");
    Check(idx.Nearest(ServiceKind::Vendor, MAP_A, huge, 0.0f, 0.0f, 3).size() == 3 &&
              idx.Nearest(ServiceKind::Vendor, MAP_A, -huge, -huge, 0.0f, 3).size() == 3 &&
              idx.Nearest(ServiceKind::Vendor, MAP_A, huge, 0.0f, 0.0f, 3, 500.0f).empty(),
          "Nearest: 1e30 answers from the edge, none within 500 yd");

    int mismatches = 0;
    for (float const x : {50000.0f, -50000.0f, 2000.0f})
        for (float const y : {50000.0f, -50000.0f, 300.0f})
        {
            std::vector<std::pair<float, std::uint32_t>> brute;
            for (std::uint32_t i = 0; i < idx.services.size(); ++i)
            {
                Service const& svc = idx.services[i];
                std::vector<ServiceKind> const kinds = Detail::KindsOf(svc.npcFlags, svc.bagSlots, svc.mailbox);
                if (svc.mapId == MAP_A && std::find(kinds.begin(), kinds.end(), ServiceKind::QuestGiver) != kinds.end())
                    brute.push_back({Detail::Distance(x, y, 10.0f, svc.x, svc.y, svc.z), i});
            }
            std::sort(brute.begin(), brute.end());
            std::vector<Nearby> const got = idx.Nearest(ServiceKind::QuestGiver, MAP_A, x, y, 10.0f, 3);
            bool ok = got.size() == 3;
            for (std::size_t i = 0; ok && i < got.size(); ++i)
                ok = got[i].index == brute[i].second;
            mismatches += ok ? 0 : 1;
        }
    Check(mismatches == 0,
          "points outside the occupied cells get the exact nearest (" + std::to_string(mismatches) + " mismatches)");
}

// Review note WT12b b: the spread of the hub radii
void Radii(PlannerIndexes const& idx)
{
    HubRadii const r = idx.RadiusStats();
    std::vector<float> radii;
    for (Hub const& hub : idx.hubs)
        radii.push_back(hub.radius);
    std::sort(radii.begin(), radii.end());
    Check(r.count == 3 && r.max == radii.back() && r.p50 == radii[1] && r.p95 == radii.back() && r.wide == 0,
          "radius percentiles of three hubs (nearest rank)");
    Check(r.widest.size() == 3 && idx.hubs[r.widest.front()].radius == radii.back() &&
              idx.hubs[r.widest.back()].radius == radii.front(),
          "the widest hubs, widest first");
    GatherInput wide;
    for (int i = 0; i < 12; ++i)
        wide.spawns.push_back(
            Spawn(MAP_A, 80.0f * static_cast<float>(i), 0.0f, static_cast<std::uint32_t>(i), NpcFlag::VENDOR, 1, 1));
    HubRadii const one = PlannerIndexes::Build(wide).RadiusStats();
    Check(one.count == 1 && one.wide == 1 && one.max > HUB_WIDE_YARDS && one.p50 == one.max,
          "a chain of services 80 yd apart is one wide hub");
    Check(PlannerIndexes().RadiusStats().count == 0, "no hubs: empty stats");
}

// GP8: a tier-1 set (Northrend closed, Hellfire closed on Outland's map) takes the services and zones there out of the
// gather and nothing else: the result equals the build without them, Eversong keeps all of its own. The empty set
// changes nothing
constexpr std::uint32_t OUTLAND = 530;
constexpr std::uint32_t NORTHREND = 571;
constexpr std::uint32_t HELLFIRE = 3483;
constexpr std::uint32_t EVERSONG = 3430;
constexpr std::uint32_t BOREAN = 3537;

void AddLockTestPlaces(GatherInput& in, bool closed)
{
    std::uint32_t entry = 9000;
    auto add = [&in, &entry](std::uint32_t map, float x, std::uint32_t flags, std::uint32_t zone)
    { in.spawns.push_back(Spawn(map, x, 300.0f, ++entry, flags, zone, zone)); };
    add(OUTLAND, -500.0f, NpcFlag::VENDOR | NpcFlag::REPAIR, EVERSONG);
    add(OUTLAND, -480.0f, NpcFlag::INNKEEPER, EVERSONG);
    add(OUTLAND, -460.0f, NpcFlag::FLIGHTMASTER, EVERSONG);
    add(OUTLAND, 0.0f, NpcFlag::VENDOR, 0);  // an unknown zone of an open map stays open
    in.zones.push_back({EVERSONG, 1, 10, ZoneSide::Horde, OUTLAND});
    if (!closed)
        return;
    add(OUTLAND, 500.0f, NpcFlag::VENDOR | NpcFlag::REPAIR, HELLFIRE);
    add(OUTLAND, 520.0f, NpcFlag::FLIGHTMASTER, HELLFIRE);
    add(NORTHREND, 100.0f, NpcFlag::INNKEEPER, BOREAN);
    add(NORTHREND, 120.0f, NpcFlag::QUESTGIVER, BOREAN);
    in.zones.push_back({HELLFIRE, 58, 63, ZoneSide::Contested, OUTLAND});
    in.zones.push_back({BOREAN, 68, 72, ZoneSide::Contested, NORTHREND});
}

ContentLocks::LockSet TierOne()
{
    ContentLocks::LockSet locks;
    locks.tier = 1;
    locks.maps.insert(NORTHREND);
    locks.CloseZone(OUTLAND, HELLFIRE);
    locks.transports.insert(181688);
    locks.triggers.insert(4354);
    return locks;
}

void Locks(GatherInput const& input)
{
    GatherInput same = input;
    AddLockTestPlaces(same, true);
    GatherInput const before = same;
    GatherLeftOut const none = LeaveOutClosed(same, ContentLocks::LockSet{});
    Check(none.spawns == 0 && none.zones == 0 && same.spawns.size() == before.spawns.size() &&
              same.zones.size() == before.zones.size() &&
              SameIndexes(PlannerIndexes::Build(same), PlannerIndexes::Build(before)),
          "the empty lock set changes nothing");

    GatherInput world = input;
    AddLockTestPlaces(world, true);
    GatherInput open = input;
    AddLockTestPlaces(open, false);
    ContentLocks::LockSet const locks = TierOne();
    GatherLeftOut const left = LeaveOutClosed(world, locks);
    Check(left.spawns == 4 && left.zones == 2, "tier 1 takes 4 services and 2 zones out");
    PlannerIndexes const idx = PlannerIndexes::Build(world);
    bool allOpen = true;
    std::size_t eversong = 0;
    for (Service const& service : idx.services)
    {
        allOpen = allOpen && locks.Open(service.mapId, service.zoneId);
        eversong += service.mapId == OUTLAND && service.zoneId == EVERSONG ? 1 : 0;
    }
    Check(allOpen, "tier 1: no service in a closed place");
    Check(!idx.FindZone(HELLFIRE) && !idx.FindZone(BOREAN) && idx.FindZone(EVERSONG), "tier 1: no closed zone");
    Check(eversong == 3, "tier 1: Eversong keeps its services");
    PlannerIndexes const expected = PlannerIndexes::Build(open);
    Check(SameIndexes(idx, expected) && idx.zones.size() == expected.zones.size(),
          "tier 1: the rest equals the build without the closed places");
}

// GP41: tier 2's closed area, the land behind the Gate of Ahn'Qiraj (a box of Kalimdor in the open Silithus): the
// services in the box go, the zone and the services north of the gate and west of the box stay
constexpr std::uint32_t KALIMDOR = 1;
constexpr std::uint32_t SILITHUS = 1377;

void AddAreaTestPlaces(GatherInput& in, bool closed)
{
    std::uint32_t entry = 9100;
    auto add = [&in, &entry](float x, float y, std::uint32_t flags)
    { in.spawns.push_back(Spawn(KALIMDOR, x, y, ++entry, flags, SILITHUS, SILITHUS)); };
    add(-8000.0f, 1600.0f, NpcFlag::VENDOR | NpcFlag::REPAIR);  // north of the gate
    add(-8500.0f, 700.0f, NpcFlag::FLIGHTMASTER);               // west of the box
    in.zones.push_back({SILITHUS, 55, 60, ZoneSide::Contested, KALIMDOR});
    if (!closed)
        return;
    add(-8500.0f, 1525.0f, NpcFlag::VENDOR);
    add(-9500.0f, 2500.0f, NpcFlag::INNKEEPER);
}

// Questing-3 QT45b round 4: a new player's base standing and the sides a quest giver of a faction with reputation will
// not serve (QuestPlace::hostileTo), on rows as Faction.dbc holds them (Darnassus, Undercity, Timbermaw Hold, Kurenai)
void GiverSides()
{
    constexpr std::uint32_t HUMAN = 1u << 0;
    constexpr std::uint32_t ORC = 1u << 1;
    constexpr std::uint32_t WARRIOR = 1u << 0;
    constexpr std::uint32_t ROGUE = 1u << 3;
    constexpr std::uint32_t ALLIANCE_RACES = 1101;  // human, dwarf, night elf, gnome, draenei
    constexpr std::uint32_t HORDE_RACES = 690;      // orc, undead, tauren, troll, blood elf
    BaseReputation const darnassus{.raceMask = {ALLIANCE_RACES, HORDE_RACES, 0, 0}, .value = {3100, -42000, 0, 0}};
    Check(BaseStanding(darnassus, HUMAN, WARRIOR) == 3100 && BaseStanding(darnassus, ORC, WARRIOR) == -42000,
          "base standing: Darnassus' rows, 3100 for a human, -42000 for an orc");
    BaseReputation const byClass{
        .raceMask = {0, ALLIANCE_RACES, 0, 0}, .classMask = {ROGUE, 0, 0, 0}, .value = {-500, 2000, 0, 0}};
    Check(BaseStanding(byClass, HUMAN, ROGUE) == -500 && BaseStanding(byClass, HUMAN, WARRIOR) == 2000 &&
              BaseStanding(byClass, ORC, WARRIOR) == 0,
          "base standing: a row by class only first, else the race's row, else 0");
    Check(HostileSidesOf(BaseStanding(darnassus, HUMAN, WARRIOR), BaseStanding(darnassus, ORC, WARRIOR)) == 2,
          "giver sides: a Darnassus giver is hostile to the Horde only");
    Check(HostileSidesOf(-42000, 500) == 1, "giver sides: an Undercity giver is hostile to the Alliance only");
    Check(HostileSidesOf(-3500, -3500) == 0 && HostileSidesOf(-1200, -42000) == 0,
          "giver sides: a faction both sides start below neutral with (Timbermaw Hold, Kurenai) marks neither");
    Check(HostileSidesOf(0, 0) == 0 && HostileSidesOf(0, -42000) == 2,
          "giver sides: a neutral faction marks neither, a battleground's the side it starts hated by");
}

void AreaLocks(GatherInput const& input)
{
    ContentLocks::LockSet locks;
    locks.tier = 2;
    locks.areas.push_back({KALIMDOR, -9800.0f, -8130.0f, 1000.0f, 2600.0f});
    locks.spells = {28596, 29356};

    GatherInput same = input;
    AddAreaTestPlaces(same, true);
    GatherInput const before = same;
    GatherLeftOut const none = LeaveOutClosed(same, ContentLocks::LockSet{});
    Check(
        none.spawns == 0 && none.zones == 0 && SameIndexes(PlannerIndexes::Build(same), PlannerIndexes::Build(before)),
        "tier 2's places: the empty lock set changes nothing");

    GatherInput world = input;
    AddAreaTestPlaces(world, true);
    GatherInput open = input;
    AddAreaTestPlaces(open, false);
    GatherLeftOut const left = LeaveOutClosed(world, locks);
    Check(left.spawns == 2 && left.zones == 0, "tier 2 takes the 2 services behind the gate out and no zone");
    PlannerIndexes const idx = PlannerIndexes::Build(world);
    bool outside = true;
    for (Service const& service : idx.services)
        outside = outside && !locks.InClosedArea(service.mapId, service.x, service.y);
    Check(outside && idx.FindZone(SILITHUS), "tier 2: no service behind the gate; the zone stays");
    Check(SameIndexes(idx, PlannerIndexes::Build(open)), "tier 2: the rest equals the build without the land behind");
}
// Planner-5 PY19: a neutral service that wanders far is no errand stop
void FarWalkers()
{
    constexpr std::uint32_t TRADER = NpcFlag::VENDOR | NpcFlag::REPAIR;
    auto walker = [](std::uint32_t entry, std::uint32_t flags, bool hostileToAlliance, float far)
    {
        SpawnRecord spawn = Spawn(MAP_A, 100.0f, 100.0f, entry, flags, ZONE_TOWN, AREA_TOWN);
        spawn.answered = true;
        spawn.hostileToAlliance = hostileToAlliance;
        spawn.bagSlots = BAG_SLOTS;
        spawn.pathFarYards = far;
        return spawn;
    };
    GatherInput in;
    in.spawns = {walker(1, TRADER, false, 380.0f), walker(2, TRADER, false, 86.0f), walker(3, TRADER, true, 699.0f),
                 walker(4, TRADER | NpcFlag::QUESTGIVER, false, 380.0f)};
    std::size_t const count = LeaveOutFarWalkers(in);
    auto find = [&in](std::uint32_t entry) -> SpawnRecord const*
    {
        for (SpawnRecord const& spawn : in.spawns)
            if (spawn.entry == entry)
                return &spawn;
        return nullptr;
    };
    Check(count == 2, "far walkers: the log counts 2");
    Check(!find(1), "far walkers: neutral at 380 yd is out");
    Check(find(2) && find(2)->npcFlags == TRADER, "far walkers: neutral at 86 yd stays");
    Check(find(3) && find(3)->npcFlags == TRADER, "far walkers: one side's own at 699 yd stays");
    SpawnRecord const* const giver = find(4);
    Check(giver && giver->npcFlags == NpcFlag::QUESTGIVER && !giver->bagSlots,
          "far walkers: a neutral quest giver stays as quest giver only");
}
}  // namespace

int main()
{
    GatherInput const input = Synthetic();
    PlannerIndexes const idx = PlannerIndexes::Build(input);
    Zones(idx);
    Services(idx);
    Hubs(idx, input);
    Crowding();
    Who();
    Publication(input);
    Memory(idx);
    Guards(idx);
    Radii(idx);
    Locks(input);
    AreaLocks(input);
    GiverSides();
    FarWalkers();
    std::vector<Nearby> const near = idx.Nearest(ServiceKind::Vendor, MAP_A, 100.0f, 100.0f, 10.0f, 3, NEAR_YARDS);
    std::printf("PLANNER indexes selftest: %zu services, %zu hubs, about %llu bytes; nearest vendor %.1f yd\n",
                idx.services.size(), idx.hubs.size(), static_cast<unsigned long long>(idx.stats.estimatedBytes),
                near.empty() ? -1.0 : static_cast<double>(near[0].distance));
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
