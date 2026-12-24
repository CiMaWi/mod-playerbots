// Standalone check of the forced open-world fights' game-free parts (PvP test bench VT13, VT14): the counter table with
// several threads (src/Bot/Debug/PvpTestFightTable.h) and the place rules (PvpTestFightRules.h). Run from the
// repository root.
#include <cmath>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "PvpTestFightRules.h"
#include "PvpTestFightTable.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool condition, std::string const& name)
{
    if (condition)
    {
        ++passed;
        return;
    }

    ++failed;
    std::cout << "FAIL: " << name << "\n";
}

bool Near(float value, float expected) { return std::fabs(value - expected) < 0.01f; }

constexpr std::uint64_t Guid(std::size_t fight, std::size_t member) { return 1 + fight * 1024 + member; }

// Twenty fights of three a side; the guids of one member number share a bucket, so every chain is long
void TableUnderThreads()
{
    constexpr std::size_t FIGHTS = 20;
    constexpr std::size_t PER_SIDE = 3;
    constexpr std::size_t THREADS = 4;
    constexpr std::uint32_t ROUNDS = 2000;
    auto const table = std::make_unique<PvpTestFightTable>();
    std::vector<std::size_t> fights;
    for (std::size_t fight = 0; fight < FIGHTS; ++fight)
    {
        std::vector<std::uint64_t> members;
        for (std::size_t member = 0; member < PER_SIDE * 2; ++member)
            members.push_back(Guid(fight, member));

        fights.push_back(table->Begin(members, PER_SIDE));
    }

    // Every thread hits in every fight, as a bot's pet on another map thread may, and also across fights
    std::vector<std::thread> threads;
    for (std::size_t thread = 0; thread < THREADS; ++thread)
    {
        threads.emplace_back(
            [&table]
            {
                for (std::uint32_t round = 0; round < ROUNDS; ++round)
                {
                    for (std::size_t fight = 0; fight < FIGHTS; ++fight)
                    {
                        std::uint32_t const amount = static_cast<std::uint32_t>(fight) + 1;
                        table->AddDamage(Guid(fight, 0), Guid(fight, 3), amount);
                        table->AddDamage(Guid(fight, 4), Guid(fight, 1), 2 * amount);
                        table->AddHealing(Guid(fight, 1), Guid(fight, 2), 3 * amount);
                        table->AddDamage(Guid(fight, 0), Guid(fight, 1), 1000);
                        table->AddDamage(Guid(fight, 0), Guid((fight + 1) % FIGHTS, 3), 1000);
                        table->AddHealing(Guid(fight, 1), Guid(fight, 3), 1000);
                        table->AddDamage(999999, Guid(fight, 3), 1000);
                    }
                }
            });
    }

    for (std::thread& thread : threads)
        thread.join();

    bool own = true;
    for (std::size_t fight = 0; fight < FIGHTS; ++fight)
    {
        std::uint32_t const unit = static_cast<std::uint32_t>((fight + 1) * THREADS * ROUNDS);
        own = own && table->Get(fights[fight], 0).Damage == unit && table->Get(fights[fight], 4).Damage == 2 * unit &&
              table->Get(fights[fight], 1).Healing == 3 * unit && !table->Get(fights[fight], 1).Damage &&
              !table->Get(fights[fight], 3).Damage;
    }

    Check(table->FirstHit(fights[0]) == 0 || table->FirstHit(fights[0]) == 1, "one side hit first");
    Check(own, "20 fights, 4 threads: each fight holds exactly its own damage and healing");
}

void TableLifecycle()
{
    auto const table = std::make_unique<PvpTestFightTable>();
    Check(!table->Running(), "an empty table counts nothing");
    std::vector<std::size_t> fights;
    for (std::size_t fight = 0; fight < PvpTestFightTable::MaxFights; ++fight)
        fights.push_back(table->Begin({Guid(fight, 0), Guid(fight, 1)}, 1));

    Check(fights.back() != PvpTestFightTable::NoFight, "the last of MaxFights fits");
    Check(table->Begin({7, 8}, 1) == PvpTestFightTable::NoFight, "one more fight is refused");

    // Out of the middle of a chain, its end and its head
    for (std::size_t const fight : {std::size_t(5), std::size_t(0), PvpTestFightTable::MaxFights - 1})
        table->End(fights[fight]);

    Check(!table->Has(Guid(5, 0)) && !table->Has(Guid(0, 1)) && !table->Has(Guid(39, 0)), "ended members are gone");
    bool rest = true;
    for (std::size_t fight = 1; fight < PvpTestFightTable::MaxFights - 1; ++fight)
        rest = rest && (fight == 5 || (table->Has(Guid(fight, 0)) && table->Has(Guid(fight, 1))));

    Check(rest, "the other fights keep their members");
    table->AddDamage(Guid(6, 0), Guid(6, 1), 50);
    Check(table->Begin({Guid(6, 0), 8}, 1) == PvpTestFightTable::NoFight, "a bot is in one fight only");
    Check(table->FirstHit(fights[6]) == 0 && table->FirstHit(fights[7]) == -1, "the first hit is the fight's own");
    table->AddDamage(Guid(6, 1), Guid(6, 0), 50);
    Check(table->FirstHit(fights[6]) == 0, "a later hit back changes nothing");
    std::size_t const again = table->Begin({Guid(5, 0), Guid(5, 1)}, 1);
    Check(again != PvpTestFightTable::NoFight && !table->Get(again, 0).Damage, "a freed fight starts from zero");
    table->AddKill(Guid(5, 0), Guid(5, 1));
    table->AddKill(Guid(5, 1), Guid(6, 0));
    Check(table->Get(again, 0).KillingBlows == 1 && table->Get(again, 1).Deaths == 1 &&
              !table->Get(again, 1).KillingBlows && !table->Get(fights[6], 0).Deaths,
          "a kill counts inside its fight only");

    table->SetDuelEnd(Guid(5, 1), Guid(6, 0), 1);
    Check(!table->GetDuelEnd(again).Seen, "a duel end needs both of one fight");
    table->SetDuelEnd(Guid(5, 1), Guid(5, 0), 2);
    PvpTestFightTable::DuelEnd const end = table->GetDuelEnd(again);
    Check(end.Seen && end.Winner == 1 && end.Loser == 0 && end.Type == 2 && !table->GetDuelEnd(fights[6]).Seen,
          "a duel ends in its own fight");

    for (std::size_t fight = 0; fight < PvpTestFightTable::MaxFights; ++fight)
        table->End(fight);

    table->End(PvpTestFightTable::NoFight);
    Check(!table->Running() && !table->Has(Guid(6, 0)), "all ended: one load and out");
    Check(table->Begin({}, 0) == PvpTestFightTable::NoFight &&
              table->Begin(std::vector<std::uint64_t>(PvpTestFightTable::MaxMembers + 1, 1), 1) ==
                  PvpTestFightTable::NoFight,
          "no members and too many members are refused");
}

void Places()
{
    using namespace PvpTestFightRules;
    Place place;
    Check(ParsePlace("-436.6,-581.2,53.5,1.25,0", place) && place.Map == 0 && Near(place.X, -436.6f) &&
              Near(place.Z, 53.5f) && Near(place.O, 1.25f),
          "at= reads x,y,z,o,map");
    Check(!ParsePlace("1,2,3,4", place) && !ParsePlace("1,2,3,4,x", place) && !ParsePlace("1,2,nan,4,0", place) &&
              !ParsePlace("1,2,3,4,1.5", place) && !ParsePlace("1,2,3,4,-1", place) && Near(place.X, -436.6f),
          "a bad at= is refused and changes nothing");

    float gap = DefaultGap;
    Check(ParseGap("30", gap) && Near(gap, 30.0f) && !ParseGap("3", gap) && !ParseGap("81", gap) &&
              !ParseGap("10y", gap) && Near(gap, 30.0f),
          "gap= from 4 to 80");

    Place const here{0, 100.0f, 100.0f, 0.0f, 0.0f};
    Check(PlacesTooClose(here, {0, 299.0f, 100.0f, 500.0f, 0.0f}),
          "199 yd on one map is too close, whatever the height");
    Check(!PlacesTooClose(here, {0, 300.0f, 100.0f, 0.0f, 0.0f}), "200 yd is far enough");
    Check(!PlacesTooClose(here, {1, 100.0f, 100.0f, 0.0f, 0.0f}), "another map never is too close");

    Place const a = MemberSpot(here, 30.0f, 0, 0, 1);
    Place const b = MemberSpot(here, 30.0f, 1, 0, 1);
    Check(Near(a.X, 115.0f) && Near(b.X, 85.0f) && Near(a.Y, 100.0f), "the sides stand gap apart");
    Check(Near(a.O, Pi) && Near(b.O, 0.0f), "the sides face each other");
    Check(Near(MemberSpot(here, 8.0f, 0, 0, 3).Y, 98.5f) && Near(MemberSpot(here, 8.0f, 0, 2, 3).Y, 101.5f),
          "the members of a side stand beside each other");

    // a thing 7 yd high under one of two sides 8 yd apart (Duskwood, 2026-12-23), then ground that is sound
    Check(SpotFault(true, std::nullopt, 48.0f) != nullptr, "a spot without a floor of the navmesh is refused");
    Check(SpotFault(true, 40.7f, 48.0f) != nullptr, "the top of a thing over the floor is refused");
    Check(SpotFault(false, std::nullopt, 40.7f) != nullptr, "a place without a navmesh is refused");
    Check(SpotFault(true, 40.3f, 40.7f) == nullptr, "ground beside the mesh's height is taken");

    FactionAsk ask;
    Check(ParseFactionAsk("Alliance:2", 5, ask) && ask.Alliance && ask.Count == 2, "alliance:2");
    Check(ParseFactionAsk("horde:5", 5, ask) && !ask.Alliance && ask.Count == 5, "horde:5");
    Check(!ParseFactionAsk("horde:6", 5, ask) && !ParseFactionAsk("horde:0", 5, ask) &&
              !ParseFactionAsk("horde", 5, ask) && !ParseFactionAsk("Bob,Eve", 5, ask),
          "names and bad counts are no faction ask");

    FightFacts facts;
    facts.Kind = "brawl";
    facts.At = here;
    facts.Swapped = true;
    std::string const head =
        "{\"kind\":\"brawl\",\"place\":{\"map\":0,\"x\":100.00,\"y\":100.00,\"z\":0.00,\"o\":0.000},\"gap\":8.0,"
        "\"swap\":true,";
    Check(FactsJson(facts) == head +
                                  "\"situation\":null,\"opens\":\"both\",\"end\":\"dead\",\"endedBy\":null,"
                                  "\"openedBy\":null,\"openedMs\":null,\"start\":[]}",
          "the record's fight object of a plain brawl that did not start");

    facts.Situation = "opened-on";
    facts.Opens = "A";
    facts.End = "dead+time:60";
    facts.EndedBy = "time";
    facts.OpenedBy = "A";
    facts.OpenedMs = 1250;
    facts.Start.push_back({12, 40.0f, 20.04f, 0, -1.0f, false, {1953, 42292}});
    facts.Start.push_back({13, 100.0f, -1.0f, 29562, 50.0f, true, {}});
    Check(FactsJson(facts) ==
              head +
                  "\"situation\":\"opened-on\",\"opens\":\"A\",\"end\":\"dead+time:60\",\"endedBy\":\"time\","
                  "\"openedBy\":\"A\",\"openedMs\":1250,\"start\":[{\"guid\":12,\"health\":40.0,\"mana\":20.0,"
                  "\"cooldowns\":[1953,42292],\"creature\":null},{\"guid\":13,\"health\":100.0,\"mana\":null,"
                  "\"cooldowns\":[],\"creature\":{\"entry\":29562,\"health\":50.0,\"onBot\":true}}]}",
          "the record's fight object of a situation");
}
}  // namespace

int main()
{
    TableUnderThreads();
    TableLifecycle();
    Places();
    std::cout << "pvp-fight: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
