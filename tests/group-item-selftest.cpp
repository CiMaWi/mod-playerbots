/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Item use plan WI21a: group items (WI.19). The six drums are read from the committed dump of the item use index
// (tests/fixtures/item-use-dump.txt) and built through EntryOf; a seeded search over parties of 1 to 5 and raids of
// 10 (levels 60 to 80, members inside and beyond the radius, dead ones, group auras, danger, thrift and daring)
// hunts counterexamples to the invariants, each counter must stay 0:
//   (a) never a drum (a group item worth only its group, GroupOnly) when no member besides the user gains; a party
//       Protect or Heal item (the five TBC resistance pendants, CP6) then answers exactly as its user's own rule;
//   (b) never one when every member in its reach is covered;
//   (c) never two group objects of one kind within reach of each other (the object rule);
//   (d) monotonic: more danger never turns a spend into a keep, more members never lower the worth, a thriftier
//       bot never spends where a less thrifty one keeps; one more uncovered member in reach is one more member;
//   (e) the same input gives the same verdict;
//   (f) a member of level 80 is never counted for Drums of War, Battle or Restoration;
//   (g) a free ready item of the same need still wins.
// Reading pinned for "never one while a member is already under it": the core skips a covered member and applies
// the aura to the others (ExcludeTargetAuraSpell, the aura's own stacking), so a covered member does not block the
// use, it only does not count; the use is refused when nobody besides the user gains, and spent only when the gain
// summed over those who gain is worth the item. The search counts the offers made while a member was covered.
// The member counts are checked against an independent count written here from the core's rules (keyed by the
// drum's spell, not by the entry's fields). Choices for sample parties are always printed.
// Run: group-item-selftest <module root> [seed]

#include <array>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <optional>
#include <random>
#include <span>
#include <sstream>
#include <string>
#include <vector>

#include "ItemBuffRules.h"
#include "ItemOfferRules.h"
#include "ItemUsableRules.h"
#include "ItemUseFacts.h"

using namespace ItemUse;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::cout << "FAIL: " << what << "\n";
    }
}

constexpr std::uint32_t WAR = 35475;
constexpr std::uint32_t BATTLE = 35476;
constexpr std::uint32_t SPEED = 35477;
constexpr std::uint32_t RESTORATION = 35478;
constexpr std::uint32_t KINGS = 69378;
constexpr std::uint32_t WILD = 69381;

struct Drum
{
    std::uint32_t entry;
    std::uint32_t spell;
    Kind kind;
};

constexpr std::array<Drum, 6> DRUMS = {{{29528, WAR, Kind::Boost},
                                        {29529, BATTLE, Kind::Boost},
                                        {29530, SPEED, Kind::Move},
                                        {29531, RESTORATION, Kind::Heal},
                                        {49633, KINGS, Kind::LongBuff},
                                        {49634, WILD, Kind::LongBuff}}};

// CP6: the TBC resistance pendants (consumed, Protect, the party): a bot alone uses one by its own rule
constexpr std::array<Drum, 5> PENDANTS = {{{24092, 30997, Kind::Protect},
                                           {24093, 30994, Kind::Protect},
                                           {24095, 30999, Kind::Protect},
                                           {24097, 31000, Kind::Protect},
                                           {24098, 31002, Kind::Protect}}};

struct Item
{
    UsableEntry entry;
    std::uint32_t spell{0};  // 0: not a drum
    std::string name;
};

std::vector<DumpRow> dump;
std::array<Item, 6> drums;
std::array<Item, 5> pendants;

bool IsDrum(std::uint32_t spell)
{
    for (Drum const& drum : DRUMS)
        if (drum.spell == spell)
            return true;
    return false;
}

float Dist(float ax, float ay, float az, float bx, float by, float bz)
{
    float const dx = ax - bx;
    float const dy = ay - by;
    float const dz = az - bz;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// ---- The independent count, from the core's rules ----
std::uint8_t OwnBit(std::uint32_t spell)
{
    switch (spell)
    {
        case WAR:
            return GroupAuraBit(GroupAura::War);
        case BATTLE:
            return GroupAuraBit(GroupAura::Battle);
        case SPEED:
            return GroupAuraBit(GroupAura::Speed);
        case RESTORATION:
            return GroupAuraBit(GroupAura::Restoration);
        case KINGS:
            return GroupAuraBit(GroupAura::Kings);
        case WILD:
            return GroupAuraBit(GroupAura::Wild);
        default:
            return 0;
    }
}

bool TbcDrum(std::uint32_t spell) { return spell == WAR || spell == BATTLE || spell == SPEED || spell == RESTORATION; }

// spell_gen_filter_party_level_80 is on War, Battle and Restoration only
bool LevelFiltered(std::uint32_t spell) { return spell == WAR || spell == BATTLE || spell == RESTORATION; }

bool Gains(std::uint32_t spell, std::uint8_t level, std::uint8_t covered, float healthPct)
{
    if (LevelFiltered(spell) && level >= 80)
        return false;
    if (covered & OwnBit(spell))
        return false;
    if (TbcDrum(spell) && (covered & GroupAuraBit(GroupAura::DrumsSpent)))
        return false;
    return spell != RESTORATION || healthPct < HEAL_HEALTH_PCT;
}

bool Reached(Situation const& s, NearUnit const& u, std::uint32_t spell, float radius)
{
    bool const raid = spell == KINGS || spell == WILD;
    return u.friendly && u.healthPct > 0.0f && (raid || u.party) && Dist(s.x, s.y, s.z, u.x, u.y, u.z) <= radius;
}

int CountGain(Situation const& s, Item const& item)
{
    int n = 0;
    for (std::size_t i = 0; i < s.unitCount; ++i)
    {
        NearUnit const& u = s.units[i];
        if (Reached(s, u, item.spell, item.entry.radiusYards) && Gains(item.spell, u.level, u.coveredAuras, u.healthPct))
            ++n;
    }
    return n;
}

// Every member the item reaches is covered (and at least one is reached)
bool AllCovered(Situation const& s, Item const& item)
{
    int reached = 0;
    for (std::size_t i = 0; i < s.unitCount; ++i)
    {
        NearUnit const& u = s.units[i];
        if (!Reached(s, u, item.spell, item.entry.radiusYards))
            continue;
        ++reached;
        bool const covered =
            (u.coveredAuras & OwnBit(item.spell)) ||
            (TbcDrum(item.spell) && (u.coveredAuras & GroupAuraBit(GroupAura::DrumsSpent)));
        if (!covered)
            return false;
    }
    return reached > 0;
}

bool AnyCovered(Situation const& s, Item const& item)
{
    for (std::size_t i = 0; i < s.unitCount; ++i)
    {
        NearUnit const& u = s.units[i];
        if (Reached(s, u, item.spell, item.entry.radiusYards) && (u.coveredAuras & item.entry.coverAuras))
            return true;
    }
    return false;
}

bool AnyTop(Situation const& s, Item const& item)
{
    for (std::size_t i = 0; i < s.unitCount; ++i)
    {
        NearUnit const& u = s.units[i];
        if (Reached(s, u, item.spell, item.entry.radiusYards) && u.level >= 80)
            return true;
    }
    return false;
}

// ---- The draws ----
float Uniform(std::mt19937_64& rng, float lo, float hi)
{
    return std::uniform_real_distribution<float>(lo, hi)(rng);
}

std::uint8_t RandomCover(std::mt19937_64& rng)
{
    std::uint8_t bits = 0;
    for (std::size_t b = 0; b < static_cast<std::size_t>(GroupAura::Count); ++b)
        if (rng() % 5 == 0)
            bits |= GroupAuraBit(static_cast<GroupAura>(b));
    return bits;
}

std::uint8_t RandomLevel(std::mt19937_64& rng) { return rng() % 4 == 0 ? 80 : static_cast<std::uint8_t>(60 + rng() % 20); }

NearUnit Enemy(Situation const& s, Rank rank, float healthPct, bool onBot)
{
    NearUnit u;
    u.guid = 1000 + s.unitCount;
    u.x = s.x + 6.0f;
    u.y = s.y + 2.0f * static_cast<float>(s.unitCount);
    u.z = s.z;
    u.level = s.level;
    u.rank = rank;
    u.healthPct = healthPct;
    u.inFight = true;
    u.onBot = onBot;
    u.onGroup = true;
    return u;
}

NearUnit Mate(Situation const& s, float distance, float angle, std::uint8_t level, std::uint8_t covered,
              float healthPct, bool party)
{
    NearUnit u;
    u.guid = 2000 + s.unitCount;
    u.x = s.x + distance * std::cos(angle);
    u.y = s.y + distance * std::sin(angle);
    u.z = s.z;
    u.level = level;
    u.healthPct = healthPct;
    u.inFight = true;
    u.friendly = true;
    u.party = party;
    u.coveredAuras = covered;
    return u;
}

void Push(Situation& s, NearUnit const& u)
{
    if (s.unitCount < MAX_NEAR)
        s.units[s.unitCount++] = u;
}

constexpr std::array<std::uint8_t, 6> SIZES = {1, 2, 3, 4, 5, 10};

Situation GenSituation(std::mt19937_64& rng)
{
    Situation s;
    s.level = RandomLevel(rng);
    s.healthPct = Uniform(rng, 10.0f, 100.0f);
    s.maxHealth = 20000;
    s.healthLossPerSecond = rng() % 3 == 0 ? Uniform(rng, 0.0f, 1500.0f) : 0.0f;
    s.x = 100.0f;
    s.y = 200.0f;
    s.z = 10.0f;
    s.inFight = rng() % 10 != 0;
    s.bursts = rng() % 10 < 7;
    s.holdsBurst = rng() % 10 == 0;
    s.flees = rng() % 6 == 0;
    s.chases = rng() % 10 == 0;
    s.stake = rng() % 10 == 0 ? Stake::Player : Stake::Ordinary;
    s.thrift = Uniform(rng, -1.0f, 1.0f);
    s.daring = Uniform(rng, -1.0f, 1.0f);
    s.earnCopperPerMinute = 50 + static_cast<std::uint32_t>(rng() % 5000);
    s.repairCopper = static_cast<std::uint32_t>(rng() % 20000);
    s.selfCovered = RandomCover(rng);
    if (s.inFight)
    {
        std::size_t const enemies = 1 + rng() % 4;
        for (std::size_t i = 0; i < enemies; ++i)
        {
            std::uint64_t const r = rng() % 10;
            Rank const rank = r == 0 ? Rank::Boss : (r < 4 ? Rank::Elite : Rank::Normal);
            Push(s, Enemy(s, rank, Uniform(rng, 5.0f, 100.0f), rng() % 2 == 0));
        }
    }
    std::uint8_t const size = SIZES[rng() % SIZES.size()];
    s.groupSize = size;
    for (std::uint8_t m = 1; m < size; ++m)
    {
        float const health = rng() % 10 == 0 ? 0.0f : Uniform(rng, 10.0f, 100.0f);
        Push(s, Mate(s, Uniform(rng, 0.0f, 60.0f), Uniform(rng, 0.0f, 6.28f), RandomLevel(rng), RandomCover(rng), health,
                     m < 5));
    }
    return s;
}

Item FreeOf(Item const& drum)
{
    Item free;
    free.entry.kind = drum.entry.kind;
    free.entry.sub = drum.entry.sub;
    free.entry.rank = 10;
    free.entry.count = 1;
    free.entry.ready = true;
    free.entry.shape = Shape::Self;
    free.name = "free " + std::string(KindWord(drum.entry.kind));
    return free;
}

Item PotionItem()
{
    Item potion;
    potion.entry.kind = Kind::Heal;
    potion.entry.rank = 2000;
    potion.entry.count = 3;
    potion.entry.consumed = true;
    potion.entry.potion = true;
    potion.entry.replaceCopper = 4000;
    potion.entry.ready = true;
    potion.entry.shape = Shape::Self;
    potion.name = "healing potion";
    return potion;
}

std::vector<Item> GenList(std::mt19937_64& rng)
{
    std::vector<Item> items;
    std::size_t const count = 1 + rng() % 2;
    for (std::size_t i = 0; i < count; ++i)
    {
        Item drum = drums[rng() % 4];  // the fight drums
        drum.entry.count = 1 + static_cast<std::uint32_t>(rng() % 5);
        items.push_back(drum);
    }
    if (rng() % 10 < 3)
        items.push_back(FreeOf(items.front()));
    if (rng() % 10 < 3)
        items.push_back(PotionItem());
    if (rng() % 10 < 3)
    {
        Item pendant = pendants[rng() % pendants.size()];
        pendant.entry.count = 1 + static_cast<std::uint32_t>(rng() % 3);
        items.push_back(pendant);
    }
    return items;
}

std::vector<UsableEntry> EntriesOf(std::vector<Item> const& items)
{
    std::vector<UsableEntry> list;
    for (Item const& item : items)
        list.push_back(item.entry);
    return list;
}

bool SameOffer(Offer const& a, Offer const& b)
{
    return a.any == b.any && a.need == b.need && a.usable == b.usable && a.consumed == b.consumed &&
           a.verdict.spend == b.verdict.spend && a.verdict.reason == b.verdict.reason &&
           a.verdict.savesCopper == b.verdict.savesCopper && a.verdict.costCopper == b.verdict.costCopper &&
           a.target.kind == b.target.kind;
}

struct Counters
{
    std::size_t rounds{0};
    std::size_t partyOffers{0};
    std::array<std::size_t, 4> perDrum{};
    std::size_t keeps{0};
    std::size_t refusedNoGain{0};
    std::size_t coveredSkipped{0};
    std::size_t topSkipped{0};
    std::size_t raidRounds{0};
    std::size_t freeWins{0};
    int a{0};
    int b{0};
    int dDanger{0};
    int dMembers{0};
    int dThrift{0};
    int dReach{0};
    int e{0};
    int f{0};
    int g{0};
    int countWrong{0};
    std::size_t barredSkipped{0};  // WI21b: group rounds where the user carries the drums' exclusion
    int h{0};                      // WI21b: a TBC drum offered to a user under the exclusion
    int verdictWrong{0};           // WI21b: the verdict disagrees with the offer's target or the reach
    std::size_t pendantAlone{0};   // CP6: pendant offers with no member besides the user gaining
    int ownWrong{0};               // CP6: a pendant not used for its group answers unlike its user's own rule
};

std::size_t DrumIndex(std::uint32_t spell)
{
    for (std::size_t i = 0; i < 4; ++i)
        if (DRUMS[i].spell == spell)
            return i;
    return 4;
}

void CheckMonotone(Situation const& s, Item const& item, std::mt19937_64& rng, Counters& c)
{
    GroupReach const reach = GroupGain(s, item.entry);
    if (reach.members == 0)
        return;
    std::uint8_t const hits = static_cast<std::uint8_t>(reach.members + (reach.user ? 1 : 0));
    float const d = Uniform(rng, 0.0f, 1.0f);
    SpendCase const base = SpendCaseFor(s, item.entry, d, hits, false);
    SpendVerdict const v = Spend(base);

    SpendCase more = base;
    more.danger = d + Uniform(rng, 0.0f, 1.0f) * (1.0f - d);
    if (v.spend && !Spend(more).spend)
        ++c.dDanger;

    SpendCase wider = base;
    wider.members = static_cast<std::uint8_t>(base.members + 1);
    SpendVerdict const w = Spend(wider);
    if (w.savesCopper < v.savesCopper || (v.spend && !w.spend))
        ++c.dMembers;

    SpendCase thrifty = base;
    thrifty.thrift = base.thrift + Uniform(rng, 0.0f, 1.0f) * (1.0f - base.thrift);
    if (Spend(thrifty).spend && !v.spend)
        ++c.dThrift;

    if (s.unitCount < MAX_NEAR)
    {
        Situation plus = s;
        Push(plus, Mate(plus, 5.0f, 1.0f, 70, 0, 40.0f, true));
        if (GroupGain(plus, item.entry).members != reach.members + 1)
            ++c.dReach;
    }
}

void CheckRound(Situation const& s, std::vector<Item> const& items, std::mt19937_64& rng, Counters& c)
{
    std::vector<UsableEntry> const list = EntriesOf(items);
    Offer const offer = MakeOffer(s, list);
    std::vector<UsableEntry> const copy = list;
    if (!SameOffer(offer, MakeOffer(Situation(s), copy)))
        ++c.e;

    for (Item const& item : items)
    {
        if (item.spell && GroupGain(s, item.entry).members != CountGain(s, item))
            ++c.countWrong;
        if (!item.spell)
            continue;
        // WI21b: the verdict: alone iff nobody else is reached, use iff the offer would aim the item for its group
        GroupReach const reach = GroupGain(s, item.entry);
        GroupVerdict const verdict = GroupVerdictOf(reach);
        int reached = 0;
        for (std::size_t i = 0; i < s.unitCount; ++i)
            if (Reached(s, s.units[i], item.spell, item.entry.radiusYards))
                ++reached;
        bool const barred = TbcDrum(item.spell) && (s.selfCovered & GroupAuraBit(GroupAura::DrumsSpent));
        if (barred)
            ++c.barredSkipped;
        if ((verdict == GroupVerdict::Alone) != (reached == 0) || reach.barred != barred ||
            (verdict == GroupVerdict::Use) != (reached > 0 && !barred && CountGain(s, item) > 0))
            ++c.verdictWrong;
        bool const drum = IsDrum(item.spell);
        if (GroupOnly(item.entry) != drum)
            ++c.ownWrong;
        for (std::size_t n = 0; n < NEED_COUNT; ++n)
        {
            Need const need = static_cast<Need>(n);
            if (!OfferDetail::SelfNeed(need) || !EntryAnswers(item.entry, need))
                continue;
            Target target;
            std::uint8_t hits = 1;
            bool const answers = AnswerTarget(s, item.entry, need, target, hits);
            if (drum || verdict == GroupVerdict::Use)
            {
                if (answers != (verdict == GroupVerdict::Use))
                    ++c.verdictWrong;
                continue;
            }
            // CP6: a pendant no other member gains answers as the same item without its party reach
            UsableEntry own = item.entry;
            own.partyArea = false;
            Target ownTarget;
            std::uint8_t ownHits = 1;
            bool const ownAnswers = AnswerTarget(s, own, need, ownTarget, ownHits);
            if (answers != ownAnswers || hits != ownHits || (answers && target.kind != ownTarget.kind))
                ++c.ownWrong;
        }
    }
    // the raid drums through the same count (the fight offer does not list them: a long buff)
    for (std::size_t k = 4; k < 6; ++k)
        if (GroupGain(s, drums[k].entry).members != CountGain(s, drums[k]))
            ++c.countWrong;

    if (offer.any && offer.usable < items.size())
    {
        Item const& chosen = items[offer.usable];
        if (chosen.entry.partyArea)
        {
            ++c.partyOffers;
            std::size_t const index = DrumIndex(chosen.spell);
            if (index < 4)
                ++c.perDrum[index];
            if (CountGain(s, chosen) == 0 && IsDrum(chosen.spell))
                ++c.a;
            else if (CountGain(s, chosen) == 0)
                ++c.pendantAlone;
            if (TbcDrum(chosen.spell) && (s.selfCovered & GroupAuraBit(GroupAura::DrumsSpent)))
                ++c.h;
            if (AllCovered(s, chosen))
                ++c.b;
            if (AnyCovered(s, chosen))
                ++c.coveredSkipped;
            if (LevelFiltered(chosen.spell) && AnyTop(s, chosen))
                ++c.topSkipped;
            // (f): the same party with every member at level 80 never takes a level-filtered drum
            if (LevelFiltered(chosen.spell))
            {
                Situation top = s;
                for (std::size_t i = 0; i < top.unitCount; ++i)
                    if (top.units[i].friendly)
                        top.units[i].level = 80;
                Offer const again = MakeOffer(top, list);
                if (again.any && again.usable < items.size() && items[again.usable].entry.partyArea &&
                    LevelFiltered(items[again.usable].spell))
                    ++c.f;
            }
        }
        // (g): a consumed offer while a free ready item answers the same need
        if (offer.consumed)
            for (std::size_t i = 0; i < list.size(); ++i)
            {
                UsableEntry const& entry = list[i];
                Target target;
                std::uint8_t hits = 1;
                if (!entry.consumed && EntryUsable(s, entry) && EntryAnswers(entry, offer.need) &&
                    AnswerTarget(s, entry, offer.need, target, hits))
                    ++c.g;
            }
        else if (!chosen.spell)
            ++c.freeWins;
    }
    else if (!offer.any && offer.consumed && offer.usable < items.size() && items[offer.usable].entry.partyArea)
        ++c.keeps;

    // a group item that answers a wanted need and is refused because nobody else gains
    NeedMask const wanted = WantedNeeds(s);
    for (Item const& item : items)
    {
        if (!item.spell)
            continue;
        for (std::size_t n = 0; n < NEED_COUNT; ++n)
        {
            Need const need = static_cast<Need>(n);
            Target target;
            std::uint8_t hits = 1;
            if (IsDrum(item.spell) && (wanted & NeedBit(need)) && EntryAnswers(item.entry, need) &&
                !AnswerTarget(s, item.entry, need, target, hits) && CountGain(s, item) == 0)
                ++c.refusedNoGain;
        }
        CheckMonotone(s, item, rng, c);
    }
}

// (c): members place objects of three kinds at random spots, each asking the rule first
void CheckObjects(std::mt19937_64& rng, int& violations, std::size_t& placed, std::size_t& refused,
                  std::size_t& mixedNear)
{
    std::vector<GroupObject> world;
    for (int attempt = 0; attempt < 30; ++attempt)
    {
        GroupObject object;
        object.kind = static_cast<GroupObjectKind>(rng() % static_cast<std::size_t>(GroupObjectKind::Count));
        object.x = Uniform(rng, 0.0f, 150.0f);
        object.y = Uniform(rng, 0.0f, 150.0f);
        object.z = Uniform(rng, 0.0f, 5.0f);
        if (ObjectInRange(object.kind, world, object.x, object.y, object.z))
        {
            ++refused;
            continue;
        }
        for (GroupObject const& other : world)
            if (other.kind != object.kind &&
                Dist(other.x, other.y, other.z, object.x, object.y, object.z) <= GROUP_OBJECT_YARDS)
                ++mixedNear;
        world.push_back(object);
        ++placed;
    }
    for (std::size_t i = 0; i < world.size(); ++i)
        for (std::size_t j = i + 1; j < world.size(); ++j)
            if (world[i].kind == world[j].kind &&
                Dist(world[i].x, world[i].y, world[i].z, world[j].x, world[j].y, world[j].z) <= GROUP_OBJECT_YARDS)
                ++violations;
    if (!AtMostOne(world))
        ++violations;
}

// ---- Samples ----
struct SampleMate
{
    float distance;
    std::uint8_t level;
    std::uint8_t covered;
    float healthPct;
    bool party;
};

Situation SampleParty(std::uint8_t level, float healthPct, std::vector<SampleMate> const& mates, Rank enemy, bool bursts)
{
    Situation s;
    s.level = level;
    s.healthPct = healthPct;
    s.maxHealth = 20000;
    s.x = 100.0f;
    s.y = 200.0f;
    s.z = 10.0f;
    s.inFight = true;
    s.bursts = bursts;
    s.earnCopperPerMinute = 1500;
    s.repairCopper = 5000;
    s.groupSize = static_cast<std::uint8_t>(mates.size() + 1);
    Push(s, Enemy(s, enemy, 90.0f, true));
    float angle = 0.3f;
    for (SampleMate const& m : mates)
    {
        Push(s, Mate(s, m.distance, angle, m.level, m.covered, m.healthPct, m.party));
        angle += 1.1f;
    }
    return s;
}

std::string CoverWords(std::uint8_t bits)
{
    constexpr std::array<char const*, 7> WORDS = {"spent", "war", "battle", "speed", "restoration", "kings", "wild"};
    std::string words;
    for (std::size_t b = 0; b < WORDS.size(); ++b)
        if (bits & (1u << b))
            words += (words.empty() ? "" : "+") + std::string(WORDS[b]);
    return words.empty() ? "-" : words;
}

std::string PartyWords(Situation const& s)
{
    std::ostringstream out;
    out << "user L" << int(s.level) << " " << int(s.healthPct) << "% " << CoverWords(s.selfCovered) << "; mates";
    int mates = 0;
    for (std::size_t i = 0; i < s.unitCount; ++i)
    {
        NearUnit const& u = s.units[i];
        if (!u.friendly)
            continue;
        ++mates;
        out << " [L" << int(u.level) << " " << int(Dist(s.x, s.y, s.z, u.x, u.y, u.z)) << "yd " << int(u.healthPct)
            << "% " << CoverWords(u.coveredAuras) << (u.party ? "" : " other-subgroup") << "]";
    }
    if (mates == 0)
        out << " none";
    return out.str();
}

void Sample(std::string const& label, Situation const& s, std::vector<Item> const& items)
{
    std::vector<UsableEntry> const list = EntriesOf(items);
    Offer const offer = MakeOffer(s, list);
    std::ostringstream out;
    out << "SAMPLE " << label << ": " << PartyWords(s) << "\n  ";
    for (Item const& item : items)
        if (item.entry.partyArea)
        {
            GroupReach const reach = GroupGain(s, item.entry);
            out << item.name << " reaches " << int(reach.members) << (reach.user ? " + user" : "") << "; ";
        }
    if (offer.any)
        out << "-> " << NeedWord(offer.need) << " by " << items[offer.usable].name
            << (offer.consumed ? " (spend " + std::string(SpendReasonWord(offer.verdict.reason)) + ", saves " +
                                     std::to_string(int(offer.verdict.savesCopper)) + " > cost " +
                                     std::to_string(int(offer.verdict.costCopper)) + ")"
                               : " (free)");
    else if (offer.consumed)
        out << "-> keep " << items[offer.usable].name << " (" << SpendReasonWord(offer.verdict.reason) << ", saves "
            << int(offer.verdict.savesCopper) << " <= cost " << int(offer.verdict.costCopper) << ")";
    else
        out << "-> no group item (nobody else gains, or no need)";
    std::cout << out.str() << "\n";
}

void Samples()
{
    Item const& war = drums[0];
    Item const& speed = drums[2];
    Item const& resto = drums[3];
    std::uint8_t const spent = GroupAuraBit(GroupAura::DrumsSpent);
    std::uint8_t const warAura = GroupAuraBit(GroupAura::War);
    std::vector<SampleMate> const five = {
        {8.0f, 72, 0, 90.0f, true}, {12.0f, 74, 0, 90.0f, true}, {6.0f, 70, 0, 90.0f, true}, {20.0f, 75, 0, 90.0f, true}};
    std::vector<SampleMate> const fiveTop = {
        {8.0f, 80, 0, 90.0f, true}, {12.0f, 80, 0, 90.0f, true}, {6.0f, 80, 0, 90.0f, true}, {20.0f, 80, 0, 90.0f, true}};

    Sample("1 solo, boss, burst", SampleParty(72, 80.0f, {}, Rank::Boss, true), {war});
    Sample("2 party of 5 at 70-75, boss, burst", SampleParty(72, 80.0f, five, Rank::Boss, true), {war});
    Sample("3 party of 5 at 80, boss, burst", SampleParty(80, 80.0f, fiveTop, Rank::Boss, true), {war});
    Situation flee = SampleParty(80, 40.0f, fiveTop, Rank::Elite, false);
    flee.flees = true;
    Sample("4 party of 5 at 80, fleeing an elite", flee, {speed});
    Sample("5 party of 5, every mate spent",
           SampleParty(72, 80.0f,
                       {{8.0f, 72, spent, 90.0f, true},
                        {12.0f, 74, spent, 90.0f, true},
                        {6.0f, 70, spent, 90.0f, true},
                        {20.0f, 75, spent, 90.0f, true}},
                       Rank::Boss, true),
           {war});
    Sample("6 party of 5, two mates under it (pinned reading)",
           SampleParty(72, 80.0f,
                       {{8.0f, 72, warAura, 90.0f, true},
                        {12.0f, 74, spent, 90.0f, true},
                        {6.0f, 70, 0, 90.0f, true},
                        {20.0f, 75, 0, 90.0f, true}},
                       Rank::Boss, true),
           {war});
    Sample("7 party of 5, mates beyond 40 yd",
           SampleParty(72, 80.0f,
                       {{45.0f, 72, 0, 90.0f, true},
                        {50.0f, 74, 0, 90.0f, true},
                        {55.0f, 70, 0, 90.0f, true},
                        {58.0f, 75, 0, 90.0f, true}},
                       Rank::Boss, true),
           {war});
    std::vector<SampleMate> raid = {{8.0f, 72, spent, 90.0f, true},  {9.0f, 72, spent, 90.0f, true},
                                    {10.0f, 72, spent, 90.0f, true}, {11.0f, 72, spent, 90.0f, true},
                                    {8.0f, 72, 0, 90.0f, false},     {9.0f, 72, 0, 90.0f, false},
                                    {10.0f, 72, 0, 90.0f, false},    {11.0f, 72, 0, 90.0f, false},
                                    {12.0f, 72, 0, 90.0f, false}};
    Sample("8 raid of 10, own subgroup spent", SampleParty(72, 80.0f, raid, Rank::Boss, true), {war, drums[4]});
    Sample("9 restoration, only the user hurt", SampleParty(72, 40.0f, five, Rank::Elite, false), {resto});
    std::vector<SampleMate> hurt = five;
    hurt[0].healthPct = 30.0f;
    hurt[2].healthPct = 50.0f;
    Sample("10 restoration, two mates hurt", SampleParty(72, 40.0f, hurt, Rank::Elite, false), {resto});
    Sample("11 free boost trinket ready beside the drum", SampleParty(72, 80.0f, five, Rank::Boss, true),
           {war, FreeOf(war)});
    Situation easy = SampleParty(72, 100.0f, five, Rank::Normal, true);
    easy.units[0].healthPct = 20.0f;
    easy.units[0].onBot = false;
    easy.thrift = 1.0f;
    easy.daring = -1.0f;
    Sample("12 a weak normal enemy, thrifty bot", easy, {war});
    Sample("13 no burst", SampleParty(72, 80.0f, five, Rank::Boss, false), {war});
}

std::optional<Item> DrumOf(Drum const& drum)
{
    for (std::size_t i = 0; i < dump.size(); ++i)
    {
        Record const& r = dump[i].record;
        if (r.itemEntry != drum.entry || r.spellId != drum.spell)
            continue;
        Item item;
        ItemRef ref;
        ref.entry = r.itemEntry;
        item.entry = EntryOf(r, Classify(r), static_cast<std::uint32_t>(i), ref, 5, false);
        item.entry.ready = true;
        item.spell = drum.spell;
        item.name = dump[i].name;
        return item;
    }
    return std::nullopt;
}
// WI21b: the buff picker's group arm on the raid drums: alone, covered, used for the group, never before anything is
// ahead; one hand case each, the reach given as the caller's GroupGain gives it
void GroupBuffCases()
{
    for (std::size_t k = 4; k < 6; ++k)
    {
        Item const& drum = drums[k];
        Record const& record = dump[drum.entry.record].record;
        std::vector<UsableEntry> const list = {drum.entry};
        std::vector<Record> const records = {record};
        Check(GroupBuff(drum.entry, record), "the raid drum is a group buff " + drum.name);
        Check(BuffMinutes(record) == GROUP_BLESSING_MINUTES, "the raid drum lasts the blessing's minutes " + drum.name);
        struct Case
        {
            char const* what;
            Ahead ahead;
            BuffReach reach;
            bool use;
            BuffReason reason;
        };
        std::array<Case, 4> const cases = {{
            {"nothing ahead", Ahead::None, {3, 3, 4}, false, BuffReason::NothingAhead},
            {"alone", Ahead::Dungeon, {0, 0, 1}, false, BuffReason::Alone},
            {"covered", Ahead::Dungeon, {2, 0, 0}, false, BuffReason::Covered},
            {"for the group", Ahead::Dungeon, {4, 3, 4}, true, BuffReason::AheadDungeon},
        }};
        for (Case const& c : cases)
        {
            BuffBot bot;
            bot.level = 80;
            bot.ahead = c.ahead;
            bot.earnCopperPerMinute = 2000;
            bot.deathCopper = DeathCopper(bot.earnCopperPerMinute, 0);
            std::array<BuffReach, 1> const reach = {c.reach};
            bot.reach = reach;
            std::vector<BuffPick> const picks = PickBuffs(bot, list, records);
            bool const one = picks.size() == 1 && picks[0].group;
            std::cout << "BUFF group " << drum.name << " " << c.what << ": "
                      << (one ? BuffChoice(picks[0]) + " " + std::string(BuffReasonWord(picks[0].reason)) : "no pick")
                      << "\n";
            Check(one && picks[0].use == c.use && picks[0].reason == c.reason,
                  std::string("group buff ") + c.what + " " + drum.name);
        }
    }
}
}  // namespace

// WI21c: the gain test at a group object, over every combination of its facts
void ObjectCases()
{
    Check(GroupObjectKindOf(192625) == GroupObjectKind::Feast &&
              GroupObjectKindOf(181621) == GroupObjectKind::Soulwell &&
              GroupObjectKindOf(186812) == GroupObjectKind::Table &&
              GroupObjectKindOf(186811) == GroupObjectKind::Ritual && GroupObjectKindOf(1) == GroupObjectKind::Count,
          "the group objects by entry");
    int wrong = 0;
    std::size_t clicks = 0;
    std::size_t combos = 0;
    for (std::size_t k = 0; k < static_cast<std::size_t>(GroupObjectKind::Count); ++k)
        for (std::uint32_t bits = 0; bits < (1u << 9); ++bits)
            for (std::uint32_t users = 0; users <= 3; ++users)
            {
                ObjectFacts f;
                f.kind = static_cast<GroupObjectKind>(k);
                f.inFight = bits & 1;
                f.busy = bits & 2;
                f.clicked = bits & 4;
                f.grouped = bits & 8;
                f.fed = bits & 16;
                f.holdsStone = bits & 32;
                f.provisioned = bits & 64;
                f.owner = bits & 128;
                f.ownerChannels = bits & 256;
                f.users = users;
                f.needed = 3;
                bool const ritual = f.kind == GroupObjectKind::Ritual;
                bool gains = !f.inFight && !f.busy && !f.clicked && f.grouped;
                if (f.kind == GroupObjectKind::Feast)
                    gains = gains && !f.fed;
                if (f.kind == GroupObjectKind::Soulwell)
                    gains = gains && !f.holdsStone;
                if (f.kind == GroupObjectKind::Table)
                    gains = gains && !f.provisioned;
                if (ritual)
                    gains = gains && !f.owner && f.ownerChannels && f.users < f.needed;
                ObjectChoice const choice = ObjectChoiceOf(f);
                ++combos;
                if ((choice == ObjectChoice::Click) != gains)
                    ++wrong;
                // the owner never clicks its ritual and says so; a fight writes no row
                if (ritual && f.owner && !f.inFight && choice != ObjectChoice::Owner)
                    ++wrong;
                if (f.inFight && ObjectChoiceNoted(choice))
                    ++wrong;
                // a reason row only for what the member itself lacks no gain from, never once it clicked
                if (f.clicked && !(ritual && f.owner) && ObjectChoiceNoted(choice))
                    ++wrong;
                clicks += choice == ObjectChoice::Click;
            }
    std::cout << "objects: " << combos << " fact sets, " << clicks << " clicks, " << wrong << " wrong\n";
    Check(wrong == 0 && clicks > 0, "the gain test at a group object clicks exactly when the member gains");
    Check(ObjectChoiceWord(ObjectChoice::Fed) == "skip:fed" && ObjectChoiceWord(ObjectChoice::Owner) == "skip:owner" &&
              GroupObjectWord(GroupObjectKind::Ritual) == "ritual",
          "the object words");
}

// WI21d: the place rule. Every fact set: a place exactly when nothing was placed this hold, none of the kind stands in
// range and 3+ of 3+ members gain. Seeded holds: members place in turn, each placed object joins the world; never a
// second of a kind in range (AtMostOne), and a placed kind never places again, also when the member forgot it placed
void PlaceCases()
{
    Check(PlacedKindOf(186811) == GroupObjectKind::Table && PlacedKindOf(181622) == GroupObjectKind::Soulwell &&
              PlacedKindOf(193168) == GroupObjectKind::Soulwell && PlacedKindOf(192625) == GroupObjectKind::Feast &&
              PlacedKindOf(1) == GroupObjectKind::Count,
          "a ritual portal counts as the object it completes");
    int wrong = 0;
    std::size_t places = 0;
    for (std::uint8_t size = 0; size <= 6; ++size)
        for (std::uint8_t gainers = 0; gainers <= size; ++gainers)
            for (int bits = 0; bits < 4; ++bits)
            {
                PlaceFacts f;
                f.kind = GroupObjectKind::Feast;
                f.groupSize = size;
                f.gainers = gainers;
                f.placed = bits & 1;
                std::vector<GroupObject> objects;
                if (bits & 2)
                    objects.push_back({GroupObjectKind::Feast, 10.0f, 0.0f, 0.0f});
                objects.push_back({GroupObjectKind::Soulwell, 1.0f, 1.0f, 0.0f});  // another kind never blocks
                PlaceChoice const choice = PlaceFor(f, objects);
                bool const place = !f.placed && !(bits & 2) && size >= 3 && gainers >= 3;
                wrong += (choice == PlaceChoice::Place) != place;
                wrong += size < 3 && choice == PlaceChoice::Place;
                wrong += f.placed && choice != PlaceChoice::Placed;
                places += choice == PlaceChoice::Place;
            }
    Check(wrong == 0 && places > 0, "the place rule places exactly when 3+ of 3+ gain and none of the kind is near");
    std::mt19937_64 rng(2112);
    int violations = 0;
    std::size_t placed = 0;
    std::size_t holds = 0;
    for (int seed = 0; seed < 1000; ++seed)
    {
        std::vector<GroupObject> world;
        // a few objects standing before the hold, kept by the rule's own invariant
        for (int k = 0; k < 3; ++k)
        {
            GroupObject o{static_cast<GroupObjectKind>(rng() % 3), Uniform(rng, 0.0f, 80.0f), Uniform(rng, 0.0f, 80.0f),
                          0.0f};
            if (!ObjectInRange(o.kind, world, o.x, o.y, o.z))
                world.push_back(o);
        }
        std::uint8_t const size = static_cast<std::uint8_t>(1 + rng() % 5);
        float const hx = Uniform(rng, 0.0f, 80.0f);
        float const hy = Uniform(rng, 0.0f, 80.0f);
        std::array<bool, 3> placedKind{};
        // members at the hold in turn, each with a feast and both rituals, asked again at every trigger check
        for (int turn = 0; turn < 4 * size; ++turn)
        {
            std::size_t const k = rng() % 3;
            PlaceFacts f;
            f.kind = static_cast<GroupObjectKind>(k);
            f.groupSize = size;
            f.gainers = static_cast<std::uint8_t>(rng() % (size + 1));
            f.placed = (rng() % 2) && placedKind[k];  // a member that placed it may or may not be the one asked
            f.x = hx + Uniform(rng, -5.0f, 5.0f);
            f.y = hy + Uniform(rng, -5.0f, 5.0f);
            if (PlaceFor(f, world) != PlaceChoice::Place)
                continue;
            if (placedKind[k] || size < 3)
                ++violations;
            placedKind[k] = true;
            world.push_back({f.kind, f.x, f.y, f.z});
            ++placed;
        }
        if (!AtMostOne(world))
            ++violations;
        ++holds;
    }
    std::cout << "place: " << holds << " holds, " << placed << " placed, " << violations << " violations\n";
    Check(violations == 0 && placed > 0, "a hold places at most one object of a kind, never a second in range");
    Check(PlaceChoiceWord(PlaceChoice::Few) == "skip:few" && PlaceChoiceWord(PlaceChoice::Present) == "skip:present" &&
              PlaceChoiceWord(PlaceChoice::Place) == "place",
          "the place words");
}

// WI21f (WI.20): cables after a class resurrection and the walk to the body
NearUnit Body(float yards, bool pending)
{
    NearUnit u;
    u.friendly = true;
    u.healthPct = 0.0f;
    u.x = yards;
    u.rezPending = pending;
    return u;
}

void CablesCases(std::mt19937_64& rng)
{
    std::uint8_t bodies = 0;
    Situation s;
    s.groupDead = 1;
    Push(s, Body(4.0f, true));
    Check(RezChoiceOf(s, 0.0f, bodies) == RezChoice::Pending && bodies == 1 &&
              OfferDetail::DeadFriend(s, 0.0f, CABLES_WALK_YARDS) < 0,
          "a body with a resurrection pending: no cables");
    s.healerRezReady = true;
    Check(RezChoiceOf(s, 0.0f, bodies) == RezChoice::Healer && !(WantedNeeds(s) & NeedBit(Need::Resurrect)),
          "a healer with a ready resurrection goes first: no resurrection need");
    Check((SampledKinds(s) & KindBit(Kind::Resurrect)) != 0,
          "a healer goes first: the cables' readiness is read all the same, for the row");
    s.inFight = true;
    Check(!(SampledKinds(s) & KindBit(Kind::Resurrect)), "a healer beside a body in a fight: no readiness read");
    s = Situation{};
    s.groupDead = 2;
    Push(s, Body(45.0f, false));
    Check(RezChoiceOf(s, 0.0f, bodies) == RezChoice::None && OfferDetail::DeadFriend(s, 0.0f, CABLES_WALK_YARDS) < 0,
          "a body beyond the walk's yards: none");
    Push(s, Body(35.0f, false));
    Check(RezChoiceOf(s, 0.0f, bodies) == RezChoice::Use && bodies == 1 &&
              OfferDetail::DeadFriend(s, 0.0f, CABLES_WALK_YARDS) == 1 && (WantedNeeds(s) & NeedBit(Need::Resurrect)),
          "a body at 35 yd: the cables, after a walk");
    Check(CablesStepOf(20.0f, 4.0f, false, 0) == CablesStep::Walk &&
              CablesStepOf(3.0f, 4.0f, false, CABLES_WALK_MS) == CablesStep::Use &&
              CablesStepOf(20.0f, 4.0f, true, 0) == CablesStep::Stop &&
              CablesStepOf(41.0f, 4.0f, false, 0) == CablesStep::Stop &&
              CablesStepOf(20.0f, 4.0f, false, CABLES_WALK_MS) == CablesStep::Stop,
          "the walk: out of a fight, within 40 yd, until its time is up");
    Check(RezChoiceWord(RezChoice::Healer) == "skip:healer" && RezChoiceWord(RezChoice::Pending) == "skip:pending" &&
              RezChoiceWord(RezChoice::Use) == "rez",
          "the cables' words");

    // seeded search: never cables on a pending body, a ready healer first, the walk bounded
    int wrong = 0;
    std::size_t used = 0;
    for (int round = 0; round < 20000; ++round)
    {
        Situation r;
        r.inFight = rng() % 5 == 0;
        r.healerRezReady = rng() % 3 == 0;
        int const count = static_cast<int>(rng() % 5);
        bool open = false;
        for (int i = 0; i < count; ++i)
        {
            float const yards = Uniform(rng, 0.0f, 60.0f);
            bool const pending = rng() % 2 == 0;
            Push(r, Body(yards, pending));
            open = open || (!pending && yards <= CABLES_WALK_YARDS);
        }
        r.groupDead = static_cast<std::uint8_t>(count);
        RezChoice const choice = RezChoiceOf(r, 0.0f, bodies);
        bool const use = open && !r.inFight && !r.healerRezReady;
        wrong += (choice == RezChoice::Use) != use;
        std::int8_t const index = OfferDetail::DeadFriend(r, 0.0f, CABLES_WALK_YARDS);
        if (index >= 0)
        {
            NearUnit const& body = r.units[static_cast<std::size_t>(index)];
            wrong += body.rezPending || body.x > CABLES_WALK_YARDS;
        }
        wrong += (index >= 0) != open;
        bool const wanted = (WantedNeeds(r) & NeedBit(Need::Resurrect)) != 0;
        wrong += choice != RezChoice::None && !(SampledKinds(r) & KindBit(Kind::Resurrect));
        wrong += wanted && (r.healerRezReady || r.inFight || !count);
        used += use;
        float const yards = Uniform(rng, 0.0f, 60.0f);
        std::uint32_t const walked = static_cast<std::uint32_t>(rng() % (2 * CABLES_WALK_MS));
        CablesStep const step = CablesStepOf(yards, 4.0f, r.inFight, walked);
        wrong += step != CablesStep::Stop && (r.inFight || yards > CABLES_WALK_YARDS);
        wrong += step == CablesStep::Walk && walked >= CABLES_WALK_MS;
        wrong += (step == CablesStep::Use) != (!r.inFight && yards <= 4.0f);
    }
    std::cout << "cables: 20000 rounds, " << used << " uses, " << wrong << " violations\n";
    Check(wrong == 0 && used > 0, "cables: never on a pending body, a ready healer first, the walk bounded");
}

// WI21f2: a warlock's healthstone to its group (NextStone): never to a member that holds one, never beyond the range,
// never to a dead, moving or real player's member; a healer first; nobody when nobody qualifies
// CP6: a bot alone in a fight that asks for protection uses its resistance pendant by its own rule; the drums are
// still never used alone; with a member in reach the pendant goes to the group (both gain)
void PendantCases()
{
    Situation solo;
    solo.level = 70;
    solo.healthPct = 25.0f;
    solo.maxHealth = 12000;
    solo.healthLossPerSecond = 1500.0f;
    solo.x = 100.0f;
    solo.y = 200.0f;
    solo.z = 10.0f;
    solo.inFight = true;
    solo.bursts = true;
    solo.earnCopperPerMinute = 2000;
    solo.repairCopper = 20000;
    solo.groupSize = 1;
    Push(solo, Enemy(solo, Rank::Boss, 95.0f, true));
    Push(solo, Enemy(solo, Rank::Elite, 95.0f, true));

    for (Item const& pendant : pendants)
    {
        Offer const offer = MakeOffer(solo, EntriesOf({pendant}));
        std::cout << "PENDANT alone " << pendant.name << ": any " << offer.any << " need " << NeedWord(offer.need)
                  << " spend " << offer.verdict.spend << " saves " << offer.verdict.savesCopper << " cost "
                  << offer.verdict.costCopper << "\n";
        Check(offer.any && offer.usable == 0 && offer.need == Need::Protect && offer.target.kind == TargetKind::Self,
              "a pendant alone in a fight that asks for protection: offered by its own rule " + pendant.name);
    }
    for (std::size_t k = 0; k < 4; ++k)
    {
        Offer const offer = MakeOffer(solo, EntriesOf({drums[k]}));
        Check(!offer.any, "a drum alone: never " + drums[k].name);
    }

    Situation party = solo;
    party.groupSize = 2;
    Push(party, Mate(party, 5.0f, 1.0f, 70, 0, 80.0f, true));
    Target target;
    std::uint8_t hits = 1;
    Check(AnswerTarget(party, pendants[0].entry, Need::Protect, target, hits) && hits == 2,
          "a pendant with a member in reach: for the group, both gain");
}

void StoneCases(std::mt19937_64& rng)
{
    constexpr float RANGE = 30.0f;
    StoneMember open;
    open.yards = 10.0f;
    open.alive = open.bot = open.takes = true;
    StoneMember holder = open;
    holder.holds = true;
    holder.takes = false;
    StoneMember far = open;
    far.yards = 31.0f;
    StoneMember healer = open;
    healer.healer = true;
    std::vector<StoneMember> members = {holder, far};
    Check(NextStone(members, RANGE) == members.size(), "a holder and a member beyond range: nobody");
    members.push_back(open);
    members.push_back(healer);
    Check(NextStone(members, RANGE) == 3, "the healer first");
    members.pop_back();
    Check(NextStone(members, RANGE) == 2, "else the first that holds none");

    int wrong = 0;
    std::size_t given = 0;
    for (int round = 0; round < 20000; ++round)
    {
        std::vector<StoneMember> r(rng() % 40);
        for (StoneMember& m : r)
        {
            m.yards = Uniform(rng, 0.0f, 60.0f);
            m.alive = rng() % 6 != 0;
            m.moving = rng() % 5 == 0;
            m.bot = rng() % 8 != 0;
            m.holds = rng() % 2 == 0;
            m.takes = !m.holds && rng() % 6 != 0;
            m.healer = rng() % 4 == 0;
        }
        std::size_t const next = NextStone(r, RANGE);
        bool any = false;
        bool anyHealer = false;
        for (StoneMember const& m : r)
        {
            bool const ok = m.bot && m.alive && !m.moving && m.yards <= RANGE && !m.holds && m.takes;
            any = any || ok;
            anyHealer = anyHealer || (ok && m.healer);
        }
        if (next == r.size())
        {
            wrong += any;
            continue;
        }
        ++given;
        StoneMember const& m = r[next];
        wrong += m.holds || m.yards > RANGE || !m.alive || m.moving || !m.bot || !m.takes;
        wrong += anyHealer && !m.healer;
    }
    std::cout << "stones: 20000 rounds, " << given << " hand-outs, " << wrong << " violations\n";
    Check(wrong == 0 && given > 0, "stones: never to a holder or beyond range, a healer first");

    // CP6: the shard reserve, and the warlock's hand-out with the stone it makes after each (a shard each)
    Check(ShardReserve(false, false) == 0 && ShardReserve(true, false) == 1 && ShardReserve(false, true) == 1 &&
              ShardReserve(true, true) == 2,
          "the shard reserve: one for the own soulstone, one for a shard pet's resummon");
    Check(!StoneSpare(2, 2) && StoneSpare(3, 2) && !StoneSpare(0, 0) && StoneSpare(1, 0),
          "a stone is handed out only while the shards exceed the reserve");
    int reserveWrong = 0;
    std::size_t handed = 0;
    std::size_t held = 0;
    for (int round = 0; round < 5000; ++round)
    {
        std::uint32_t const reserve = ShardReserve(rng() % 2 == 0, rng() % 2 == 0);
        std::uint32_t const start = static_cast<std::uint32_t>(rng() % 12);
        std::vector<StoneMember> party(1 + rng() % 4, open);
        std::uint32_t shards = start;
        std::uint32_t given = 0;
        while (true)
        {
            std::size_t const next = NextStone(party, RANGE);
            if (next == party.size() || !StoneSpare(shards, reserve))
                break;
            party[next].holds = true;
            party[next].takes = false;
            ++given;
            --shards;  // the next stone made
        }
        std::uint32_t const want =
            std::min<std::uint32_t>(static_cast<std::uint32_t>(party.size()), start > reserve ? start - reserve : 0);
        reserveWrong += given != want || (start >= reserve && shards < reserve);
        handed += given;
        held += given < party.size() && start > 0;
    }
    std::cout << "shard reserve: 5000 warlocks, " << handed << " stones handed out, " << held
              << " held back for the reserve, " << reserveWrong << " violations\n";
    Check(reserveWrong == 0 && handed > 0 && held > 0,
          "the hand-out and the stones made after it leave the soulstone's and the pet's shards");
}

int main(int argc, char** argv)
{
    std::string const root = argc > 1 ? argv[1] : ".";
    std::uint64_t seed = 20261221;
    if (argc > 2)
        seed = std::stoull(argv[2]);

    std::ifstream in(root + "/tests/fixtures/item-use-dump.txt", std::ios::binary);
    Check(static_cast<bool>(in), "the dump opens");
    std::string line;
    std::getline(in, line);
    std::getline(in, line);
    while (std::getline(in, line))
        if (std::optional<DumpRow> row = ParseDumpLine(line))
            dump.push_back(*row);
    Check(dump.size() > 7000, "the dump loads");

    // The six drums through EntryOf
    bool allDrums = true;
    for (std::size_t k = 0; k < DRUMS.size(); ++k)
    {
        std::optional<Item> const item = DrumOf(DRUMS[k]);
        Check(item.has_value(), "drum in the dump: " + std::to_string(DRUMS[k].entry));
        if (!item)
        {
            allDrums = false;
            continue;
        }
        drums[k] = *item;
        UsableEntry const& e = item->entry;
        bool const raid = DRUMS[k].spell == KINGS || DRUMS[k].spell == WILD;
        std::uint8_t const covers =
            static_cast<std::uint8_t>(OwnBit(DRUMS[k].spell) | (raid ? 0 : GroupAuraBit(GroupAura::DrumsSpent)));
        std::cout << "GROUP drum " << DRUMS[k].entry << " " << item->name << ": " << KindWord(e.kind) << " sub "
                  << SubWord(e.sub) << " radius " << e.radiusYards << " partyArea " << e.partyArea << " raidArea "
                  << e.raidArea << " covers " << CoverWords(e.coverAuras) << " topLevel " << int(e.topLevel)
                  << " fightListed " << FightListed(e) << "\n";
        Check(e.kind == DRUMS[k].kind, "drum kind " + item->name);
        Check(e.partyArea && e.raidArea == raid && e.coverAuras == covers, "drum group facts " + item->name);
        Check(e.topLevel == (LevelFiltered(DRUMS[k].spell) ? 80 : 0), "drum top level " + item->name);
        Check(FightListed(e) == !raid, "drum in the fight list (the raid drums are long buffs) " + item->name);
        Check(e.radiusYards > 0.0f, "drum radius " + item->name);
        Check(GroupOnly(e), "a drum is never used alone (GroupOnly) " + item->name);
    }
    for (std::size_t k = 0; k < PENDANTS.size(); ++k)
    {
        std::optional<Item> const item = DrumOf(PENDANTS[k]);
        Check(item.has_value(), "pendant in the dump: " + std::to_string(PENDANTS[k].entry));
        if (!item)
        {
            allDrums = false;
            continue;
        }
        pendants[k] = *item;
        UsableEntry const& e = item->entry;
        std::cout << "GROUP pendant " << PENDANTS[k].entry << " " << item->name << ": " << KindWord(e.kind)
                  << " radius " << e.radiusYards << " partyArea " << e.partyArea << " consumed " << e.consumed
                  << " covers " << CoverWords(e.coverAuras) << " fightListed " << FightListed(e) << "\n";
        Check(e.kind == Kind::Protect && e.partyArea && e.consumed && FightListed(e) && !GroupOnly(e),
              "a pendant: a consumed party Protect item, its own rule alone " + item->name);
    }
    if (!allDrums)
    {
        std::cout << passed << " passed, " << failed << " failed\n";
        return 1;
    }

    // Every record of the dump that reaches the party, with its kind (the census's party area)
    int partyRecords = 0;
    for (DumpRow const& row : dump)
    {
        if (!PartyArea(row.record))
            continue;
        ++partyRecords;
        Classified const c = Classify(row.record);
        std::cout << "PARTY " << row.record.itemEntry << " spell " << row.record.spellId << " " << row.name << ": "
                  << KindWord(c.kind) << " raid " << RaidArea(row.record) << " consumed " << row.record.consumed
                  << "\n";
    }
    Check(partyRecords >= 6, "the dump holds the party records");

    Samples();
    ObjectCases();
    PlaceCases();
    PendantCases();

    std::cout << "search seed " << seed << "\n";
    std::mt19937_64 rng(seed);
    CablesCases(rng);
    StoneCases(rng);
    Counters c;
    constexpr std::size_t ROUNDS = 60000;
    for (std::size_t round = 0; round < ROUNDS; ++round)
    {
        Situation const s = GenSituation(rng);
        ++c.rounds;
        if (s.groupSize > 5)
            ++c.raidRounds;
        CheckRound(s, GenList(rng), rng, c);
    }
    int objectViolations = 0;
    std::size_t placed = 0;
    std::size_t refused = 0;
    std::size_t mixedNear = 0;
    for (int world = 0; world < 5000; ++world)
        CheckObjects(rng, objectViolations, placed, refused, mixedNear);

    std::cout << "search: " << c.rounds << " parties (" << c.raidRounds << " raids), " << c.partyOffers
              << " group offers (war " << c.perDrum[0] << ", battle " << c.perDrum[1] << ", speed " << c.perDrum[2]
              << ", restoration " << c.perDrum[3] << "), " << c.keeps << " group keeps, " << c.refusedNoGain
              << " refused (nobody else gains), " << c.coveredSkipped << " offers past a covered member, "
              << c.topSkipped << " past a level-80 member, " << c.freeWins << " free wins\n";
    std::cout << "objects: " << placed << " placed, " << refused << " refused, " << mixedNear
              << " near one of another kind\n";
    std::cout << "counterexamples: a=" << c.a << " b=" << c.b << " c=" << objectViolations << " d_danger=" << c.dDanger
              << " d_members=" << c.dMembers << " d_thrift=" << c.dThrift << " d_reach=" << c.dReach << " e=" << c.e
              << " f=" << c.f << " g=" << c.g << " count_wrong=" << c.countWrong << "\n";
    int const total = c.a + c.b + objectViolations + c.dDanger + c.dMembers + c.dThrift + c.dReach + c.e + c.f + c.g +
                      c.countWrong + c.h + c.verdictWrong + c.ownWrong;
    std::cout << "WI21b: " << c.barredSkipped << " drum rounds under the exclusion, h=" << c.h
              << " verdict_wrong=" << c.verdictWrong << "\n";
    std::cout << "CP6: " << c.pendantAlone << " pendant offers alone, own_wrong=" << c.ownWrong << "\n";
    std::cout << (total == 0 ? "no counterexample" : "COUNTEREXAMPLES FOUND") << "\n";

    Check(c.partyOffers > 0 && c.keeps > 0 && c.refusedNoGain > 0 && c.coveredSkipped > 0 && c.topSkipped > 0 &&
              c.freeWins > 0 && c.raidRounds > 0,
          "the search is not empty");
    for (std::size_t k = 0; k < 4; ++k)
        Check(c.perDrum[k] > 0, "the search offers drum " + std::to_string(DRUMS[k].entry));
    Check(placed > 0 && refused > 0 && mixedNear > 0, "the object search places, refuses and mixes kinds");
    Check(c.a == 0, "(a) no group item when nobody else gains");
    Check(c.b == 0, "(b) no group item when every member in reach is covered");
    Check(objectViolations == 0, "(c) never two objects of one kind in reach");
    Check(c.dDanger == 0, "(d) more danger never keeps");
    Check(c.dMembers == 0, "(d) more members never lower the worth");
    Check(c.dThrift == 0, "(d) a thriftier bot never spends more");
    Check(c.dReach == 0, "(d) one more uncovered member in reach is one more member");
    Check(c.e == 0, "(e) same input, same verdict");
    Check(c.f == 0, "(f) a level-80 member is never counted for War, Battle, Restoration");
    Check(c.g == 0, "(g) the free ready item of the same need wins");
    Check(c.countWrong == 0, "GroupGain equals the independent count");
    Check(c.barredSkipped > 0, "the search puts users under the drums' exclusion");
    Check(c.h == 0, "(h) no TBC drum for a user under the drums' exclusion (the core refuses its cast)");
    Check(c.verdictWrong == 0, "(i) the item_group verdict: alone, covered, use as the reach and the offer say");
    Check(c.pendantAlone > 0, "the search offers a pendant alone");
    Check(c.ownWrong == 0, "(a) a pendant no other member gains answers as its user's own rule; the drums only");

    GroupBuffCases();

    std::cout << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}
