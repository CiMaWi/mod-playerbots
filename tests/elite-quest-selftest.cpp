/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the party's fight strength against an elite quest's target (groups-guilds WS3a,
// EliteQuestRules.h). The invariants, on planted cases and random parties (the seed is printed; argv[1] replays it):
//  - a lone bot's strength is awareness's own take: its worth at its health less the reserve;
//  - the reserve is kept once: the party's strength is the least of the members' views, each with that member kept
//    and the others whole;
//  - strength sums are monotonic: a member more or a member's health more never lowers it;
//  - a lone bot above the target holds, one below it lacks slots; missing slots are > 0 exactly when the party does
//    not hold and newcomers within the cap make it hold;
//  - no party holds without members, and a target beyond a full party gets no slots;
//  - WS16c (WS.43), one party one number: awareness's picture of the party (the lowest member as the bot, the others
//    its group members, all on one target) gives as the least of its members' `target` views FightStrength's own;
//    a weak member counts less than the prior, a strong one more.
//  - WS17e (WS.50), the party stop: a quest a pair may list (Allows) that each member alone may not; the level at which
//    fresh bots (the login prior) are such a pair against an elite of level 11 (the live case's target), and the
//    strength of the members present, an away member counting nothing.
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/World/Rpg /I src/Ai/Awareness tests/elite-quest-selftest.cpp

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "EliteQuestRules.h"

using namespace Planner::EliteQuest;
using AwarenessRules::Rank;

namespace
{
constexpr std::uint32_t DEFAULT_SEED = 20261213;
constexpr int RANDOM_PARTIES = 2000;
constexpr std::uint8_t GAP = 4;       // Playerbots.QuestGroup.LevelGap's default (WS20b)
constexpr std::uint8_t MAX_GAP = 10;  // its largest
constexpr std::size_t CAP = 4;        // WS.3
constexpr std::uint8_t LEVEL = 20;
constexpr std::uint32_t START = 200;  // the login prior in hundredths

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

std::uint8_t RankOf(Rank rank) { return static_cast<std::uint8_t>(rank); }

Party Of(std::vector<Fighter> const& members) { return FightStrength(members); }

// The least view straight from the definition: each member at its health less the reserve, the others whole
std::uint32_t LeastView(std::vector<Fighter> const& members)
{
    std::uint8_t level = members.front().level;
    for (Fighter const& member : members)
        level = std::min(level, member.level);
    std::uint32_t least = UINT32_MAX;
    for (std::size_t i = 0; i < members.size(); ++i)
    {
        std::uint32_t view = 0;
        for (std::size_t j = 0; j < members.size(); ++j)
        {
            Fighter const& m = members[j];
            double const share = static_cast<double>(m.healthPct) / 100.0 - (i == j ? AwarenessRules::RESERVE : 0.0);
            view +=
                AwarenessRules::StrengthByShare(AwarenessRules::MemberWorth(m.worthHundredths), m.level - level, share);
        }
        least = std::min(least, view);
    }
    return least;
}

void Planted()
{
    // A lone bot at the login prior and full health: 2.0 kept to two thirds of its health
    Party const lone = Of({{START, 100, LEVEL}});
    Check(lone.size == 1 && lone.Ours() == AwarenessRules::StrengthKept(2.0, 0, 100.0f, AwarenessRules::RESERVE),
          "planted: a lone bot's strength is awareness's take, its reserve kept");
    Check(Of({{0, 100, LEVEL}}).Ours() == lone.Ours(), "planted: an unknown worth reads the login prior");

    Foe const normal{LEVEL, RankOf(Rank::Normal)};
    Foe const elite{static_cast<std::uint8_t>(LEVEL + 2), RankOf(Rank::Elite)};
    Check(Holds(lone, normal) && MissingSlots(lone, normal, CAP, 0) == 0,
          "planted: a lone bot above its target holds, no slots");
    std::uint32_t const loneSlots = MissingSlots(lone, elite, CAP, 0);
    Check(!Holds(lone, elite) && loneSlots == 1,
          "planted: a lone bot below an elite two levels up lacks 1 slot, got " + std::to_string(loneSlots));
    Check(Holds(WithNewcomers(lone, loneSlots, 0), elite), "planted: with its newcomer it holds");

    Party const pair = Of({{START, 100, LEVEL}, {START, 100, LEVEL}});
    Check(Holds(pair, elite) && MissingSlots(pair, elite, CAP, 0) == 0, "planted: a pair holds against that elite");
    Foe const higher{static_cast<std::uint8_t>(LEVEL + 6), RankOf(Rank::Elite)};
    Check(!Holds(pair, higher) && MissingSlots(pair, higher, CAP, 0) == 1,
          "planted: a pair below an elite six levels up lacks 1 slot");

    Foe const boss{LEVEL, RankOf(Rank::Boss)};
    Party const full = Of({{START, 100, LEVEL}, {START, 100, LEVEL}, {START, 100, LEVEL}, {START, 100, LEVEL}});
    Check(!Holds(full, boss) && MissingSlots(pair, boss, CAP, 0) == 0 && MissingSlots(full, boss, CAP, 0) == 0,
          "planted: a boss beyond a full party gets no slots");

    Check(!Holds(Party{}, normal) && MissingSlots(Party{}, normal, CAP, 0) == 0,
          "planted: no party, nothing holds and no slots");

    // WS20b (WS.80) invariant 3: the band is the level gap below and above the party's level, within 1 and the top
    // level; the missing members are counted at its floor, so a party filled at the floor holds and one fewer does not
    Check(BandFloor(LEVEL, GAP) == LEVEL - GAP && BandFloor(3, GAP) == 1 && BandFloor(LEVEL, 0) == LEVEL &&
              BandTop(LEVEL, GAP, 80) == LEVEL + GAP && BandTop(78, GAP, 80) == 80 && BandTop(LEVEL, 0, 80) == LEVEL,
          "planted (WS20b): the band is the gap below and above the party's level, within 1 and the top level");
    std::uint32_t const floorSlots = MissingSlots(lone, elite, CAP, GAP);
    Check(floorSlots >= loneSlots && floorSlots > 0 && Holds(WithNewcomers(lone, floorSlots, GAP), elite) &&
              (floorSlots == 1 || !Holds(WithNewcomers(lone, floorSlots - 1, GAP), elite)),
          "planted (WS20b): a lone bot below an elite two levels up lacks " + std::to_string(floorSlots) +
              " newcomers at the band's floor (" + std::to_string(loneSlots) + " at its level), and with them holds");
    Check(!Holds(WithNewcomers(lone, loneSlots, GAP), elite) || floorSlots == loneSlots,
          "planted (WS20b): the slots counted at the party's level are too few once the newcomers stand at the floor");

    Check(Stronger(elite, normal) && Stronger(Foe{LEVEL, RankOf(Rank::Elite)}, Foe{LEVEL, RankOf(Rank::Normal)}) &&
              Stronger(Foe{static_cast<std::uint8_t>(LEVEL + 1), 0}, Foe{LEVEL, 0}) &&
              !Stronger(Foe{LEVEL, 0}, Foe{LEVEL, 0}),
          "planted: an elite above a normal of its level, a higher level above a lower");

    // A bot below the reserve's share of its health keeps nothing for a fight
    Party const hurt = Of({{START, 30, LEVEL}});
    Check(hurt.Ours() < lone.Ours() && !Holds(hurt, normal), "planted: a bot at 30 % health does not hold a normal");
}

// A quest's target and whether a party may list it: the gathered foe, else the quest's level and elite flag; no
// dungeon, raid, PvP or dungeon-ended quest whatever the strength
void Quests()
{
    using Planner::QuestFlag::DUNGEON;
    using Planner::QuestFlag::DUNGEON_ENDER;
    using Planner::QuestFlag::ELITE;
    Planner::QuestRecord quest;
    quest.level = LEVEL;
    quest.flags = ELITE;
    Foe const plain = FoeOf(quest);
    quest.level = -1;
    quest.minLevel = LEVEL + 2;
    Foe const scaling = FoeOf(quest);
    quest.foeLevel = LEVEL;
    quest.foeRank = RankOf(Rank::Normal);
    Foe const gathered = FoeOf(quest);
    Check(plain.level == LEVEL && plain.rank == RankOf(Rank::Elite) && scaling.level == LEVEL + 2 &&
              gathered.level == LEVEL && gathered.rank == RankOf(Rank::Normal),
          "quests: the gathered foe, else the quest's level (its minimum when it scales) at elite for an elite quest");
    Party const lone = Of({{START, 100, LEVEL}});
    Check(Allows(quest, lone) && !Allows(quest, Party{}), "quests: a lone bot may list an elite quest of a normal foe");
    quest.flags = ELITE | DUNGEON;
    bool const dungeon = Allows(quest, lone);
    quest.flags = ELITE | DUNGEON_ENDER;
    Check(!dungeon && !Allows(quest, lone), "quests: never a dungeon quest or one ended inside a dungeon");
}

void Random(std::uint32_t seed)
{
    std::mt19937 gen(seed);
    auto pick = [&gen](int low, int high) { return std::uniform_int_distribution<int>(low, high)(gen); };
    int monotonic = 0;
    int reserveOnce = 0;
    int slotsExact = 0;
    int floorSlots = 0;
    int oldShort = 0;
    std::string firstFail;
    for (int round = 0; round < RANDOM_PARTIES; ++round)
    {
        std::vector<Fighter> members;
        int const size = pick(1, static_cast<int>(CAP) - 1);
        std::uint8_t const base = static_cast<std::uint8_t>(pick(5, 75));
        for (int i = 0; i < size; ++i)
            members.push_back({static_cast<std::uint32_t>(pick(125, 400)), static_cast<std::uint8_t>(pick(1, 100)),
                               static_cast<std::uint8_t>(base + pick(0, 4))});
        Party const party = Of(members);
        bool ok = party.Ours() == LeastView(members);
        reserveOnce += ok ? 0 : 1;

        std::vector<Fighter> more = members;
        more.push_back({static_cast<std::uint32_t>(pick(125, 400)), static_cast<std::uint8_t>(pick(1, 100)),
                        static_cast<std::uint8_t>(base + pick(0, 4))});
        std::vector<Fighter> healthier = members;
        Fighter& one = healthier[static_cast<std::size_t>(pick(0, size - 1))];
        one.healthPct = static_cast<std::uint8_t>(std::min(100, one.healthPct + pick(1, 50)));
        // Compared at the same level: a member below the lowest moves the frame, so read both at the larger party's
        bool const sameFrame = Of(more).level == party.level;
        bool const grows = (!sameFrame || Of(more).Ours() >= party.Ours()) && Of(healthier).Ours() >= party.Ours();
        monotonic += grows ? 0 : 1;
        ok = ok && grows;

        Foe const foe{static_cast<std::uint8_t>(base + pick(-3, 8)),
                      static_cast<std::uint8_t>(pick(0, static_cast<int>(Rank::Count) - 1))};
        std::uint32_t const slots = MissingSlots(party, foe, CAP, 0);
        bool exact = false;
        if (slots)
            exact = !Holds(party, foe) && Holds(WithNewcomers(party, slots, 0), foe) &&
                    (slots == 1 || !Holds(WithNewcomers(party, slots - 1, 0), foe)) && party.size + slots <= CAP;
        else
            exact =
                Holds(party, foe) || !Holds(WithNewcomers(party, static_cast<std::uint32_t>(CAP - party.size), 0), foe);
        slotsExact += exact ? 0 : 1;
        ok = ok && exact;

        // WS20b invariant 3 (b) to (e): with newcomers at the band's floor, at a random gap: the slots are exact
        // there; none is beyond a full party; counted as "never enough" when 0 and the party lacks strength, the
        // slots never fall as the gap grows; the old count (gap 0) is short at the floor in some parties (old_short)
        std::uint8_t const gap = static_cast<std::uint8_t>(pick(0, MAX_GAP));
        std::uint32_t const atFloor = MissingSlots(party, foe, CAP, gap);
        bool floorExact = party.size + atFloor <= CAP;
        if (atFloor)
            floorExact = floorExact && !Holds(party, foe) && Holds(WithNewcomers(party, atFloor, gap), foe) &&
                         (atFloor == 1 || !Holds(WithNewcomers(party, atFloor - 1, gap), foe));
        else
            floorExact =
                floorExact && (Holds(party, foe) ||
                               !Holds(WithNewcomers(party, static_cast<std::uint32_t>(CAP - party.size), gap), foe));
        auto const needed = [&party, &foe](std::uint8_t g)
        {
            std::uint32_t const n = MissingSlots(party, foe, CAP, g);
            return n || Holds(party, foe) ? n : static_cast<std::uint32_t>(CAP + 1);
        };
        bool ordered = true;
        for (std::uint8_t g = 1; g <= MAX_GAP; ++g)
            ordered = ordered && needed(g) >= needed(static_cast<std::uint8_t>(g - 1));
        bool const sameAtZero = needed(0) == (slots || Holds(party, foe) ? slots : CAP + 1);
        floorSlots += floorExact && ordered && sameAtZero ? 0 : 1;
        ok = ok && floorExact && ordered && sameAtZero;
        if (slots && party.level > GAP && !Holds(WithNewcomers(party, slots, GAP), foe))
            ++oldShort;
        if (!ok && firstFail.empty())
            firstFail =
                "round " + std::to_string(round) + " size " + std::to_string(size) + " level " + std::to_string(base);
    }
    Check(reserveOnce == 0, "random: the reserve is kept once (the least view), " + std::to_string(reserveOnce) +
                                " parties off" + (firstFail.empty() ? "" : "; first: " + firstFail));
    Check(monotonic == 0,
          "random: a member or health more never lowers the strength, " + std::to_string(monotonic) + " parties off");
    Check(slotsExact == 0, "random: missing slots are > 0 exactly when newcomers make it hold, " +
                               std::to_string(slotsExact) + " parties off");
    Check(floorSlots == 0,
          "random (WS20b): at the band's floor the slots are exact, within a full party, never fewer "
          "as the gap grows and the old ones at gap 0, " +
              std::to_string(floorSlots) + " parties off");
    std::printf(
        "info: elite-quest (WS20b): the old count (at the party's level) is short at a floor %d levels down "
        "in %d of %d parties\n",
        GAP, oldShort, RANDOM_PARTIES);
    Check(oldShort > 0,
          "random (WS20b): the rule of before, counted at the party's level, leaves some filled parties "
          "short at the floor (the case WS.80 mends)");
    std::printf("elite-quest: seed %u, %d random parties\n", seed, RANDOM_PARTIES);
}

// WS16c (WS.43): one party, one number. The party as awareness pictures it: its lowest member as the bot (Self, its
// worth by MemberWorth), the others as group members of the picture at their worth (0: not known), all fighting one
// target; the least of every member's `target` view is FightStrength's Ours, exactly. A weak member counts less than
// the prior, a strong one more
void OneNumber(std::uint32_t seed)
{
    namespace AR = AwarenessRules;
    Party const weak = Of({{START, 100, LEVEL}, {125, 100, LEVEL}});
    Party const prior = Of({{START, 100, LEVEL}, {0, 100, LEVEL}});
    Party const strong = Of({{START, 100, LEVEL}, {400, 100, LEVEL}});
    Party const twoAtStart = Of({{START, 100, LEVEL}, {START, 100, LEVEL}});
    Check(weak.Ours() < prior.Ours() && prior.Ours() < strong.Ours() && prior.Ours() == twoAtStart.Ours(),
          "one number: a weak member counts less than one at the prior (unknown, 0), a strong one more");

    std::mt19937 gen(seed + 16);
    auto pick = [&gen](int low, int high) { return std::uniform_int_distribution<int>(low, high)(gen); };
    constexpr std::uint64_t TARGET = 99;
    int off = 0;
    std::string firstFail;
    for (int round = 0; round < RANDOM_PARTIES; ++round)
    {
        std::vector<Fighter> members;
        int const size = pick(1, static_cast<int>(CAP));
        std::uint8_t const base = static_cast<std::uint8_t>(pick(5, 75));
        for (int i = 0; i < size; ++i)
            members.push_back({static_cast<std::uint32_t>(pick(0, 3) ? pick(125, 400) : 0),
                               static_cast<std::uint8_t>(pick(1, 100)),
                               static_cast<std::uint8_t>(i == 0 ? base : base + pick(0, 4))});
        AR::Picture picture;
        picture.self.guid = 1;
        picture.self.level = base;
        picture.self.worth = AR::MemberWorth(members[0].worthHundredths);
        picture.self.healthPct = members[0].healthPct;
        picture.self.fightsGuid = TARGET;
        AR::Seen& target = picture.units[picture.count++];
        target.guid = TARGET;
        target.side = AR::Side::Enemy;
        target.rank = static_cast<Rank>(pick(0, static_cast<int>(Rank::Count) - 1));
        for (int i = 1; i < size; ++i)
        {
            AR::Seen& unit = picture.units[picture.count++];
            unit.guid = 100 + static_cast<std::uint64_t>(i);
            unit.type = AR::UnitType::Player;
            unit.side = AR::Side::Ally;
            unit.kind = AR::Kind::Group;
            unit.worthHundredths = members[i].worthHundredths;
            unit.healthPct = members[i].healthPct;
            unit.levelDiff = static_cast<std::int16_t>(members[i].level - base);
            unit.busy = AR::Busy::Fighting;
            unit.fightsGuid = TARGET;
        }
        AR::LinkUp(picture);
        std::uint32_t least = AR::JudgeTarget(picture, AR::THE_BOT, 0, AR::UnitList{}).ours;
        for (std::int16_t slot = 1; slot < static_cast<std::int16_t>(picture.count); ++slot)
            least = std::min(least, AR::JudgeTarget(picture, slot, 0, AR::UnitList{}).ours);
        std::uint32_t const ours = Of(members).Ours();
        if (least != ours)
        {
            ++off;
            if (firstFail.empty())
                firstFail = "round " + std::to_string(round) + " size " + std::to_string(size) + ": awareness " +
                            std::to_string(least) + ", FightStrength " + std::to_string(ours);
        }
    }
    Check(off == 0, "one number: awareness's least view is FightStrength's, " + std::to_string(off) + " parties off" +
                        (firstFail.empty() ? "" : "; first: " + firstFail));
}
}  // namespace

// WS17e: a party stop for an elite quest is one the pair holds and each alone does not. The live party-wait case's
// target is an elite of level 11 (ws-questgroup.json's note: at level 7 a lone bot lacks two, a pair one); the table
// lists, for fresh bots of levels 7 to 14, the members a party of them lacks, and names the lowest level at which a
// pair holds and one alone does not
void PartyStops()
{
    Foe const target{11, RankOf(Rank::Elite)};
    Planner::QuestRecord quest;
    quest.flags = Planner::QuestFlag::ELITE;
    quest.foeLevel = target.level;
    quest.foeRank = target.rank;
    Party const sevenAlone = Of({{START, 100, 7}});
    Check(MissingSlots(sevenAlone, target, CAP, 0) == 2 &&
              MissingSlots(Of({{START, 100, 7}, {START, 100, 7}}), target, CAP, 0) == 1,
          "party stops: at level 7 a lone bot lacks two against the level-11 elite, a pair one (the case's note)");
    std::uint8_t pairLevel = 0;
    std::string table;
    for (std::uint8_t level = 7; level <= 14; ++level)
    {
        Party const one = Of({{START, 100, level}});
        Party const two = Of({{START, 100, level}, {START, 100, level}});
        table += " " + std::to_string(level) + ":" + std::to_string(MissingSlots(one, target, CAP, 0)) + "/" +
                 std::to_string(MissingSlots(two, target, CAP, 0));
        if (!pairLevel && !Allows(quest, one) && Allows(quest, two))
            pairLevel = level;
    }
    std::printf("party stops: level-11 elite, members lacking alone/pair by level:%s; pair level %u\n", table.c_str(),
                static_cast<unsigned>(pairLevel));
    Check(pairLevel > 7,
          "party stops: a level at which a pair of fresh bots holds the level-11 elite and one does not");
    if (pairLevel)
    {
        Party const one = Of({{START, 100, pairLevel}});
        Party const two = Of({{START, 100, pairLevel}, {START, 100, pairLevel}});
        Check(!Allows(quest, one) && Allows(quest, two) && MissingSlots(one, target, CAP, 0) == 1,
              "party stops: at that level alone no, a pair yes, one member lacking");
        quest.flags = Planner::QuestFlag::ELITE | Planner::QuestFlag::DUNGEON;
        Check(!Allows(quest, two), "party stops: a dungeon quest is no party stop, whatever the strength");
    }
    // The strength of the members present: an away member adds nothing, so the pair present lacks what the three hold
    std::vector<Fighter> const present{{START, 100, LEVEL}, {START, 100, LEVEL}};
    std::vector<Fighter> all = present;
    all.push_back({START * 3, 100, LEVEL});
    Party const there = FightStrength(present);
    Foe strong{LEVEL, RankOf(Rank::Elite)};
    for (std::uint8_t up = 0; up < 12 && !(Holds(Of(all), strong) && !Holds(there, strong)); ++up)
        strong.level = static_cast<std::uint8_t>(LEVEL + up);
    Check(there.Ours() == LeastView(present) && there.Ours() < Of(all).Ours() && there.size == 2,
          "party stops: the present pair's strength is its own least view, below the three's");
    Check(
        Holds(Of(all), strong) && !Holds(there, strong),
        "party stops: a foe the three hold and the pair present does not (level " + std::to_string(strong.level) + ")");
}

// Groups-2 GR6 (WS.80, GR.15): the ask's place is judged at the band's floor, the weakest member the ask would call.
// The ground: a zone from the node (x = 0) to x = 35 that is deadly below level 18, at the asker's x = 200
void AskPlaces()
{
    constexpr float YELL = 300.0f;
    constexpr float STEP = 10.0f;
    AskPoint const node{0.0f, 0.0f, 5.0f};
    AskPoint const asker{200.0f, 0.0f, 5.0f};
    std::vector<int> seen;  // the levels every probe was asked at
    auto const zone = [&seen](float x, float, float, std::uint8_t level)
    {
        seen.push_back(level);
        return x < 35.0f && level < 18;
    };
    auto const flat = [](float, float, float) { return std::optional<float>(7.0f); };

    // A level 20 asker, gap 5: floor 15, the zone deadly there: the first quiet point along the line (x = 40), never
    // the node, which the asker's own level 20 would take (mutant: the ground judged at the asker's level)
    std::optional<AskPoint> const first = AskLine(node, asker, YELL, STEP, 20, 5, zone, flat);
    bool onlyFloor = !seen.empty();
    for (int const level : seen)
        onlyFloor = onlyFloor && level == 15;
    Check(
        first && first->x == 40.0f && first->z == 7.0f && onlyFloor && seen.size() == 5,
        "ask place: judged at the band's floor (15), the first quiet point is x 40, not the node; every probe's level "
        "is the floor (probes " +
            std::to_string(seen.size()) + ")");

    // Quiet at the floor: the node itself, one probe, its own height
    seen.clear();
    auto const mild = [&seen](float, float, float, std::uint8_t level)
    {
        seen.push_back(level);
        return level < 10;
    };
    std::optional<AskPoint> const here = AskLine(node, asker, YELL, STEP, 20, 5, mild, flat);
    Check(here && here->x == 0.0f && here->z == 5.0f && seen == std::vector<int>{15},
          "ask place: a node quiet at the floor is the place, probed once, its height as given");

    // Deadly all along: none within the line's reach; within a short yell range none, and it stops at that range
    seen.clear();
    auto const always = [&seen](float, float, float, std::uint8_t level)
    {
        seen.push_back(level);
        return true;
    };
    Check(!AskLine(node, asker, YELL, STEP, 20, 5, always, flat) && seen.size() == ASK_PLACE_STEPS + 1,
          "ask place: deadly all along the line: no ask, after ASK_PLACE_STEPS + 1 probes");
    seen.clear();
    Check(!AskLine(node, asker, 25.0f, STEP, 20, 5, always, flat) && seen.size() == 4,
          "ask place: deadly within the yell range (25 yd: points 0, 10, 20, 25): no ask");
    Check(!AskLine(node, asker, 30.0f, STEP, 20, 5, zone, flat),
          "ask place: the first quiet point lies beyond the yell range (30 yd): no ask");

    // A level at or below the gap judges at level 1; the asker at the node asks there
    Check(BandFloor(5, 5) == 1 && BandFloor(3, 5) == 1 && BandFloor(20, 5) == 15 && BandFloor(20, 0) == 20 &&
              BandFloor(1, 4) == 1,
          "ask place: the band's floor is level less gap, at least 1");
    seen.clear();
    AskLine(node, asker, YELL, STEP, 4, 5, mild, flat);
    bool const allOne = !seen.empty() && std::all_of(seen.begin(), seen.end(), [](int level) { return level == 1; });
    std::optional<AskPoint> const atNode = AskLine(node, node, YELL, STEP, 20, 5, mild, flat);
    Check(allOne && atNode && atNode->x == 0.0f,
          "ask place: a party level at or below the gap is judged at level 1; an asker at the node asks there");
    // No ground height (none on the map): the line's own z
    std::optional<AskPoint> const noHeight =
        AskLine(node, asker, YELL, STEP, 20, 5, zone, [](float, float, float) { return std::optional<float>(); });
    Check(noHeight && noHeight->x == 40.0f && noHeight->z == 5.0f,
          "ask place: with no height from the map the point keeps the line's z");
}

int main(int argc, char** argv)
{
    std::uint32_t seed = DEFAULT_SEED;
    if (argc > 1)
        seed = static_cast<std::uint32_t>(std::strtoul(argv[1], nullptr, 10));
    Planted();
    Quests();
    Random(seed);
    OneNumber(seed);
    PartyStops();
    AskPlaces();
    std::printf("elite-quest: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
