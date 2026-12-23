/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ITEMOFFERRULES_H
#define _PLAYERBOT_ITEMOFFERRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string_view>

#include "ItemSituation.h"
#include "ItemSpendRules.h"
#include "ItemUseKinds.h"
#include "ItemUseTypes.h"

// Item use plan WI14, PLAN 3.5 and 3.7, INTERFACE 1.11: the offer and the aim. Pure and std only, any thread, no
// allocation, no clock and no global state: the same situation and list give the same offer.
//
// The offer. WantedNeeds says which needs the situation has (thresholds below). The needs are tried in their enum
// order (NeedAt: Control just before Boost while the enemy it holds runs, WI18b); for each, the entries that answer it
// (EntryAnswers: the need's kind and sub, a fitting shape, never the PvP trinket, which stays its tactic's) and are
// usable (ready, uses left) and whose target can be built (AnswerTarget). A free entry (not consumed) wins at once over
// any consumed one (free before consumed). Among one class the stronger: higher rank, then the lower price, then the
// lower list index. Consumed entries are weighed by the spend rule (Spend) in that order; the first it spends answers
// the need, a weaker cheaper one only when the stronger is refused. The first need with an answer wins, except a
// potion: when the winning need's answer is a potion, every wanted need's spent potion is gathered and BestPotionNeed
// picks the need where it saves most (one potion per fight). A heal goes to the bot while it is below the heal bar,
// else (WI15b) to the most hurt friendly unit below it within the item's friend reach, by an item of the friend or
// any-unit shape. Nothing answers: any == false; when a consumed candidate was weighed, need, usable, consumed and
// verdict hold the first wanted need's strongest weighed candidate and its keep verdict (the item_spend row's
// keep:<kind>, SpendDecision), else consumed == false.
//
// WI16 (PLAN 3.8, the chain): among the consumed answers of one need a non-potion is weighed before a potion (a
// healthstone or a rune before the fight's one potion), each class strongest first. Two rules of usable (EntryUsable):
// in an arena a consumed heal is the PvP tactics' (DefensiveTacticStrategy's potion gate holds the healthstone and the
// healing potion), never the offer's; a channelled use (a bandage) only while no enemy hits the bot and it stands, and
// a channelled heal not while the engine's Recently Bandaged is on the bot.
//
// WI18 (PLAN 3.9, the gadgets): control is also wanted against one enemy of the fight that flees (a chase) or casts
// (StopTarget), and that enemy is the one it holds; a casting target takes only an item that stops a cast
// (UsableEntry::stopsCast: a stun, a silence; a net's root does not), and a control item on an enemy that flees saves
// RUNNER_MINUTES of the spend rule. A ground decoy goes to the nearest enemy's place within its range, else the
// bot's own (DecoyTarget). Helper and decoy are wanted when overwhelmed, resurrection after the fight, repair out of
// it with broken gear and no vendor near; chases stays unset by the sampler (a fleeing enemy is NearUnit::flees).
//
// ready (UsableEntry) is CheapCheck's target-independent part, folded by the caller when the situation is sampled:
// cooldown, charges, potion, busy, dead, no control, the in-fight need, arena, form, place, level and class. The
// target-dependent part (shape against the target's kind, range, too close) is what Offer::target satisfies by
// construction; an area spot's sight is the sampler's (Situation::aimSight, WI17), a unit's the caller's (Check). A
// drunk potion and an empty stack are refused here as well.
//
// The aim (3.7). Candidates: the AIM_ENEMIES fight enemies nearest the bot (alive, in the fight, not friendly, not
// controlled; ties by index), the point between each two of them and their centre; an item on units (enemy shape)
// only the enemies; an item centred on the bot only the bot's place. Each spot covers the fight enemies (not
// controlled, all of them, not only the nearest) within the radius (3D, the edge inside). Forbidden: a unit inside
// the radius that is not friendly and not in the fight (nothing new is pulled), a controlled fight enemy inside, or
// for a bot-centred item health below RECOIL_HEALTH_PCT. A friendly unit inside is not forbidden (it is not pulled;
// PLAN 3.7 forbids units not in the fight, read as non-friendly ones). AimPick: the most covers among the spots that
// are allowed, in range and in sight; ties the lower index; none when none covers an enemy. The offer wants at least
// AREA_MIN_HITS, or one enemy of AREA_ELITE_MIN_RANK or higher (an elite, a rare, a boss; not a player) alone
// (AreaWorth, WI17). How many enemies make it worth it is the spend rule's answer (hits). A spot's sight (WI17):
// bit k of Situation::aimSight; the sampler asks the engine in the pick's order (NextSightCheck) until the best spot
// it sees is known, so the pick over those bits is the pick over every spot's sight.
//
// Tuning values [E], one declaration each (CS.16), no conf option; the thresholds mirror the config defaults
// (Playerbots.MediumHealth 65, MediumMana 40) without reading them.
namespace ItemUse
{
constexpr float HEAL_HEALTH_PCT = 65.0f;           // below it the bot wants a heal (MediumHealth)
constexpr float MANA_PCT = 40.0f;                  // below it a mana user wants mana (MediumMana)
constexpr std::uint8_t PROTECT_ATTACKERS = 2;      // this many on the bot want a protection at any health
constexpr std::uint8_t CONTROL_ATTACKERS = 2;      // this many on the bot want one controlled
constexpr std::uint8_t OVERWHELMED_ATTACKERS = 2;  // with OVERWHELMED_DANGER: a helper or a decoy
constexpr float OVERWHELMED_DANGER = 0.5f;         // the fight lasts as long as the bot lives
constexpr std::uint8_t AREA_MIN_HITS = 2;          // below it the need is damage to one
constexpr Rank AREA_ELITE_MIN_RANK = Rank::Elite;  // WI17: one enemy of this rank or higher is worth an area item
constexpr std::size_t AIM_ENEMIES = 6;             // nearest enemies that make candidates: 6 + 15 pairs + 1 centre
constexpr float RECOIL_HEALTH_PCT = 40.0f;         // a bot-centred item's recoil needs this much health
constexpr float MELEE_YARDS = 5.0f;                // the reach of a unit item whose range is 0

// Words: heal mana protect dispel speed boost damage_one damage_area control helper decoy resurrect repair
enum class Need : std::uint8_t
{
    Heal,
    Mana,
    Protect,
    Dispel,
    Speed,
    Boost,
    DamageOne,
    DamageArea,
    Control,
    Helper,
    Decoy,
    Resurrect,
    Repair,
    Count
};

constexpr std::size_t NEED_COUNT = static_cast<std::size_t>(Need::Count);
constexpr std::array<std::string_view, NEED_COUNT> NEED_WORDS = {
    "heal",        "mana",    "protect", "dispel", "speed",     "boost", "damage_one",
    "damage_area", "control", "helper",  "decoy",  "resurrect", "repair"};
static_assert(static_cast<std::size_t>(Need::Repair) + 1 == NEED_COUNT, "a word per need");

constexpr std::string_view NeedWord(Need need)
{
    std::size_t const index = static_cast<std::size_t>(need);
    return index < NEED_COUNT ? NEED_WORDS[index] : std::string_view("heal");
}

using NeedMask = std::uint16_t;
static_assert(NEED_COUNT <= 16, "a bit per need");

constexpr NeedMask NeedBit(Need need) { return static_cast<NeedMask>(1u << static_cast<unsigned>(need)); }

// The kind whose entries answer a need (lane 1's demand reads it, INTERFACE 2.3)
constexpr Kind NeedKind(Need need)
{
    switch (need)
    {
        case Need::Heal:
            return Kind::Heal;
        case Need::Mana:
            return Kind::Mana;
        case Need::Protect:
            return Kind::Protect;
        case Need::Dispel:
            return Kind::Dispel;
        case Need::Speed:
            return Kind::Move;
        case Need::Boost:
            return Kind::Boost;
        case Need::DamageOne:
            return Kind::DamageOne;
        case Need::DamageArea:
            return Kind::DamageArea;
        case Need::Control:
            return Kind::Control;
        case Need::Helper:
        case Need::Decoy:
        case Need::Repair:
            return Kind::Summon;
        case Need::Resurrect:
            return Kind::Resurrect;
        default:
            return Kind::Unclassified;
    }
}

struct Offer
{
    bool any{false};
    Need need{Need::Heal};
    std::uint8_t usable{0};  // index into the list
    Target target;
    bool consumed{false};
    SpendVerdict
        verdict;  // a consumed candidate was weighed: the spend that allowed the offer, or with any==false the keep
};

struct AimSpot
{
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
    std::uint8_t covers{0};
    bool forbidden{false};
    bool inRange{false};
    bool inSight{true};    // the harness (or the caller's sight check) sets it
    std::int8_t unit{-1};  // WI14 append: the unit the spot is on, -1: a point between, the centre or the bot
};

constexpr std::size_t MAX_SPOTS = 24;
static_assert(AIM_ENEMIES + AIM_ENEMIES * (AIM_ENEMIES - 1) / 2 + 1 <= MAX_SPOTS, "the candidates fit");

struct AimSpots
{
    std::array<AimSpot, MAX_SPOTS> spots{};
    std::uint8_t count{0};
};

// What the aim needs of an item
struct AimItem
{
    float radius{0.0f};
    float range{0.0f};
    float minRange{0.0f};
    bool selfCentred{false};  // the area is around the bot
    bool onUnits{false};      // the area is around an enemy it targets
};

namespace OfferDetail
{
inline float Distance(float ax, float ay, float az, float bx, float by, float bz)
{
    float const dx = ax - bx;
    float const dy = ay - by;
    float const dz = az - bz;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

inline std::size_t UnitCount(Situation const& situation)
{
    return std::min<std::size_t>(situation.unitCount, MAX_NEAR);
}

inline bool Alive(NearUnit const& unit) { return unit.healthPct > 0.0f; }

inline bool FightEnemy(NearUnit const& unit) { return !unit.friendly && unit.inFight && Alive(unit); }

inline bool Hittable(NearUnit const& unit) { return FightEnemy(unit) && !unit.controlled && !unit.recalled; }

inline bool Fighting(Situation const& situation) { return situation.inFight && !situation.fightEnded; }

// WI17: an enemy worth an area item alone (rank AREA_ELITE_MIN_RANK or higher, not a player)
inline bool StrongEnemy(NearUnit const& unit) { return unit.rank >= AREA_ELITE_MIN_RANK && unit.rank != Rank::Player; }

inline float BotDistance(Situation const& situation, NearUnit const& unit)
{
    return Distance(situation.x, situation.y, situation.z, unit.x, unit.y, unit.z);
}

inline float UnitReach(float range) { return range > 0.0f ? range : MELEE_YARDS; }

inline bool InRange(float distance, float minRange, float range) { return distance >= minRange && distance <= range; }

inline std::uint8_t Attackers(Situation const& situation)
{
    std::uint8_t count = 0;
    for (std::size_t i = 0; i < UnitCount(situation); ++i)
        if (Hittable(situation.units[i]) && situation.units[i].onBot)
            ++count;
    return count;
}

// WI16: a held foe within melee reach still threatens a channel: a root does not stop its blows, and the hold
// breaking ends the channel at once
inline bool HeldInReach(Situation const& situation)
{
    for (std::size_t i = 0; i < UnitCount(situation); ++i)
    {
        NearUnit const& unit = situation.units[i];
        if (FightEnemy(unit) && unit.controlled && BotDistance(situation, unit) <= MELEE_YARDS)
            return true;
    }
    return false;
}

inline std::uint8_t Hittables(Situation const& situation)
{
    std::uint8_t count = 0;
    for (std::size_t i = 0; i < UnitCount(situation); ++i)
        if (Hittable(situation.units[i]))
            ++count;
    return count;
}

inline bool Won(Situation const& situation)
{
    if (situation.fightEnded)
        return true;
    for (std::size_t i = 0; i < UnitCount(situation); ++i)
        if (FightEnemy(situation.units[i]))
            return false;
    return true;
}

inline bool ValidTarget(Situation const& situation)
{
    return situation.target >= 0 && static_cast<std::size_t>(situation.target) < UnitCount(situation);
}

// The enemy a damage item hits: the bot's target, else the nearest one on the bot; -1: none
inline std::int8_t DamageTarget(Situation const& situation)
{
    if (ValidTarget(situation) && Hittable(situation.units[static_cast<std::size_t>(situation.target)]))
        return situation.target;
    std::int8_t best = -1;
    float bestDistance = 0.0f;
    for (std::size_t i = 0; i < UnitCount(situation); ++i)
    {
        NearUnit const& unit = situation.units[i];
        if (!Hittable(unit) || !unit.onBot)
            continue;
        float const distance = BotDistance(situation, unit);
        if (best < 0 || distance < bestDistance)
        {
            best = static_cast<std::int8_t>(i);
            bestDistance = distance;
        }
    }
    return best;
}

// WI18: the enemy of the fight a control item stops: the nearest that flees (a chase) or casts; -1: none
inline std::int8_t StopTarget(Situation const& situation)
{
    std::int8_t best = -1;
    float bestDistance = 0.0f;
    for (std::size_t i = 0; i < UnitCount(situation); ++i)
    {
        NearUnit const& unit = situation.units[i];
        if (!Hittable(unit) || !(unit.flees || unit.casts))
            continue;
        float const distance = BotDistance(situation, unit);
        if (best < 0 || distance < bestDistance)
        {
            best = static_cast<std::int8_t>(i);
            bestDistance = distance;
        }
    }
    return best;
}

// The enemy a control item holds: the one StopTarget names, else the nearest one on the bot that is not its
// target, else its target; -1: none
inline std::int8_t ControlTarget(Situation const& situation)
{
    std::int8_t const stop = StopTarget(situation);
    if (stop >= 0)
        return stop;
    std::int8_t best = -1;
    float bestDistance = 0.0f;
    for (std::size_t i = 0; i < UnitCount(situation); ++i)
    {
        NearUnit const& unit = situation.units[i];
        if (!Hittable(unit) || !unit.onBot || static_cast<std::int8_t>(i) == situation.target)
            continue;
        float const distance = BotDistance(situation, unit);
        if (best < 0 || distance < bestDistance)
        {
            best = static_cast<std::int8_t>(i);
            bestDistance = distance;
        }
    }
    if (best < 0 && ValidTarget(situation) && Hittable(situation.units[static_cast<std::size_t>(situation.target)]))
        best = situation.target;
    return best;
}

// The nearest dead friendly unit within reach whose resurrection is not pending already (WI.20); -1: none
inline std::int8_t DeadFriend(Situation const& situation, float minRange, float reach)
{
    std::int8_t best = -1;
    float bestDistance = 0.0f;
    for (std::size_t i = 0; i < UnitCount(situation); ++i)
    {
        NearUnit const& unit = situation.units[i];
        if (!unit.friendly || Alive(unit) || unit.rezPending)
            continue;
        float const distance = BotDistance(situation, unit);
        if (InRange(distance, minRange, reach) && (best < 0 || distance < bestDistance))
        {
            best = static_cast<std::int8_t>(i);
            bestDistance = distance;
        }
    }
    return best;
}

// The most hurt living friendly unit below the heal bar within reach (ties: the lower index); -1: none
inline std::int8_t HurtFriend(Situation const& situation, float minRange, float reach)
{
    std::int8_t best = -1;
    for (std::size_t i = 0; i < UnitCount(situation); ++i)
    {
        NearUnit const& unit = situation.units[i];
        if (!unit.friendly || !Alive(unit) || unit.healthPct >= HEAL_HEALTH_PCT)
            continue;
        if (!InRange(BotDistance(situation, unit), minRange, reach))
            continue;
        if (best < 0 || unit.healthPct < situation.units[static_cast<std::size_t>(best)].healthPct)
            best = static_cast<std::int8_t>(i);
    }
    return best;
}

inline bool SelfNeed(Need need)
{
    return need != Need::DamageOne && need != Need::DamageArea && need != Need::Control && need != Need::Resurrect;
}

inline bool StrongerThan(UsableEntry const& a, std::size_t ia, UsableEntry const& b, std::size_t ib)
{
    if (a.rank != b.rank)
        return a.rank > b.rank;
    if (a.replaceCopper != b.replaceCopper)
        return a.replaceCopper < b.replaceCopper;
    return ia < ib;
}

// The order consumed answers of one need are weighed in (WI16, the chain): a non-potion first, then the stronger
inline bool ConsumedBefore(UsableEntry const& a, std::size_t ia, UsableEntry const& b, std::size_t ib)
{
    if (a.potion != b.potion)
        return !a.potion;
    return StrongerThan(a, ia, b, ib);
}

inline Target SelfTarget(Situation const& situation, Shape shape)
{
    Target target;
    if (shape == Shape::None)
        return target;
    if (shape == Shape::Ground)
    {
        target.kind = TargetKind::Spot;
        target.x = situation.x;
        target.y = situation.y;
        target.z = situation.z;
        return target;
    }
    target.kind = TargetKind::Self;
    return target;
}

inline Target UnitTarget(NearUnit const& unit)
{
    Target target;
    target.kind = TargetKind::Unit;
    target.guid = unit.guid;
    target.dead = !Alive(unit);
    return target;
}

inline Target SpotTarget(float x, float y, float z)
{
    Target target;
    target.kind = TargetKind::Spot;
    target.x = x;
    target.y = y;
    target.z = z;
    return target;
}

// WI18: a ground decoy's spot, beside the enemies: the nearest fight enemy's place within the item's range, else the
// bot's own spot when the range allows it; false: neither
inline bool DecoyTarget(Situation const& situation, UsableEntry const& entry, Target& target)
{
    std::int8_t best = -1;
    float bestDistance = 0.0f;
    for (std::size_t i = 0; i < UnitCount(situation); ++i)
    {
        NearUnit const& unit = situation.units[i];
        if (!FightEnemy(unit) || unit.recalled)
            continue;
        float const distance = BotDistance(situation, unit);
        if (InRange(distance, entry.minRangeYards, entry.rangeYards) && (best < 0 || distance < bestDistance))
        {
            best = static_cast<std::int8_t>(i);
            bestDistance = distance;
        }
    }
    if (best >= 0)
    {
        NearUnit const& unit = situation.units[static_cast<std::size_t>(best)];
        target = SpotTarget(unit.x, unit.y, unit.z);
        return true;
    }
    if (!InRange(0.0f, entry.minRangeYards, entry.rangeYards))
        return false;
    target = SelfTarget(situation, Shape::Ground);
    return true;
}
}  // namespace OfferDetail

// WI21a (WI.19): whom a group item reaches and who gains. The core's own skips decide: a unit outside the party (a
// party target in a raid reaches the user's subgroup only), beyond the radius, at the entry's top level or above, or
// covered (GroupAura) is not reached; a covered member does not block the use, it only does not count. A heal gains
// only the hurt. The sample lists MAX_NEAR units, so a big raid is clipped
struct GroupReach
{
    std::uint8_t inReach{0};  // WI21b: the others it reaches, gaining or not
    std::uint8_t members{0};  // the others who gain
    bool user{false};         // the user gains too
    bool barred{false};       // WI21b: the user carries the drums' exclusion, so the core refuses its cast (111)
};

inline bool GroupGains(UsableEntry const& entry, std::uint8_t level, std::uint8_t covered, float healthPct)
{
    if (entry.topLevel > 0 && level >= entry.topLevel)
        return false;
    if ((covered & entry.coverAuras) != 0)
        return false;
    return entry.kind != Kind::Heal || healthPct < HEAL_HEALTH_PCT;
}

inline GroupReach GroupGain(Situation const& situation, UsableEntry const& entry)
{
    using namespace OfferDetail;
    GroupReach reach;
    reach.user = GroupGains(entry, situation.level, situation.selfCovered, situation.healthPct);
    reach.barred = (situation.selfCovered & entry.coverAuras & GroupAuraBit(GroupAura::DrumsSpent)) != 0;
    for (std::size_t i = 0; i < UnitCount(situation); ++i)
    {
        NearUnit const& unit = situation.units[i];
        if (!unit.friendly || !Alive(unit) || (!entry.raidArea && !unit.party))
            continue;
        if (entry.radiusYards > 0.0f && BotDistance(situation, unit) > entry.radiusYards)
            continue;
        if (reach.inReach < 255)
            ++reach.inReach;
        if (GroupGains(entry, unit.level, unit.coveredAuras, unit.healthPct) && reach.members < 255)
            ++reach.members;
    }
    return reach;
}

// WI21b: the group verdict, the item_group row's word (world-log.md): use (another gains, the user may cast it),
// alone (no other member in its reach), covered (the user carries the drums' exclusion, or no member in reach gains:
// covered, of the top level, or whole for a heal). Words: use alone covered
enum class GroupVerdict : std::uint8_t
{
    Use,
    Alone,
    Covered,
    Count
};

constexpr std::array<std::string_view, static_cast<std::size_t>(GroupVerdict::Count)> GROUP_VERDICT_WORDS = {
    "use", "alone", "covered"};

constexpr std::string_view GroupVerdictWord(GroupVerdict verdict)
{
    std::size_t const index = static_cast<std::size_t>(verdict);
    return index < GROUP_VERDICT_WORDS.size() ? GROUP_VERDICT_WORDS[index] : std::string_view("covered");
}

constexpr GroupVerdict GroupVerdictOf(GroupReach const& reach)
{
    if (reach.inReach == 0)
        return GroupVerdict::Alone;
    if (reach.barred || reach.members == 0)
        return GroupVerdict::Covered;
    return GroupVerdict::Use;
}

// CP6: a group item worth only its group is never used without a member who gains: the drums (the drums' exclusion
// marks every TBC drum, Restoration's heal too) and the Boost, Move and LongBuff kinds. A party Protect or Heal item
// (the TBC resistance pendants) answers the user's own need as well: then it takes the user's own rule
inline bool GroupOnly(UsableEntry const& entry)
{
    if (!entry.partyArea)
        return false;
    if ((entry.coverAuras & GroupAuraBit(GroupAura::DrumsSpent)) != 0)
        return true;
    return entry.kind != Kind::Protect && entry.kind != Kind::Heal;
}

// The item is used for its group: a party item with a member who gains, the user not barred (the offer's group danger
// and member count apply)
inline bool GroupUse(Situation const& situation, UsableEntry const& entry)
{
    return entry.partyArea && GroupVerdictOf(GroupGain(situation, entry)) == GroupVerdict::Use;
}

// WI21a, the object rule (WI21c and WI21d read it): at most one group object of a kind (a feast, a soulwell, a
// refreshment table) within GROUP_OBJECT_YARDS of another; the caller lists the objects near, the rule scans nothing
constexpr float GROUP_OBJECT_YARDS = 40.0f;  // the sample's friend reach: a member near the one there walks to it

enum class GroupObjectKind : std::uint8_t
{
    Feast,
    Soulwell,
    Table,
    Ritual,  // WI21c: a summoning ritual (a refreshment portal, a soul portal): its owner channels, others click
    Count
};

struct GroupObject
{
    GroupObjectKind kind{GroupObjectKind::Feast};
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
};

// One of the kind already stands within reach of the spot: none is placed there
inline bool ObjectInRange(GroupObjectKind kind, std::span<GroupObject const> objects, float x, float y, float z,
                          float reach = GROUP_OBJECT_YARDS)
{
    for (GroupObject const& object : objects)
        if (object.kind == kind && OfferDetail::Distance(object.x, object.y, object.z, x, y, z) <= reach)
            return true;
    return false;
}

// The rule's invariant over a world: no two objects of one kind within reach of each other
inline bool AtMostOne(std::span<GroupObject const> objects, float reach = GROUP_OBJECT_YARDS)
{
    for (std::size_t i = 0; i < objects.size(); ++i)
        if (ObjectInRange(objects[i].kind, objects.subspan(i + 1), objects[i].x, objects[i].y, objects[i].z, reach))
            return false;
    return true;
}

// WI21c, WI.19: an object another member placed is clicked by each member who gains, as an object use (no item, no
// offer). The kinds by the objects' entries (gameobject_template: type 22 spellcasters with the party-only flag, type
// 18 summoning rituals); WI21d's placing reads the same gain test
constexpr std::array<std::uint32_t, 5> FEAST_OBJECTS = {192625, 192675, 193055, 193056, 195303};
constexpr std::array<std::uint32_t, 6> SOULWELL_OBJECTS = {181621, 183510, 183511, 193169, 193170, 193171};
constexpr std::array<std::uint32_t, 2> TABLE_OBJECTS = {186812, 193061};
constexpr std::array<std::uint32_t, 4> RITUAL_OBJECTS = {186811, 193062, 181622, 193168};
// The soulwell's stone spells (core go_soulwell: the owner's talent picks one); a member holding what any of them
// creates holds a stone
constexpr std::array<std::uint32_t, 6> SOULWELL_STONE_SPELLS = {34130, 34149, 34150, 58890, 58896, 58898};
// A member walks to an object this near (out of it the object is another place's)
constexpr float GROUP_OBJECT_WALK_YARDS = 20.0f;

// WI21f (WI.20): the cables' user walks to a body this near, out of a fight only, and gives the walk this long
constexpr float CABLES_WALK_YARDS = 40.0f;
constexpr std::uint32_t CABLES_WALK_MS = 20000;
// The first rank of each class resurrection the healer rule reads (priest Resurrection, paladin Redemption, shaman
// Ancestral Spirit; spell_ranks, 7 ranks each). A druid's Rebirth is a fight's (reagent, cooldown): not counted
constexpr std::array<std::uint32_t, 3> CLASS_REZ_SPELLS = {2006, 7328, 2008};

// The cables' answer to the group's bodies within CABLES_WALK_YARDS: Use one; Healer: a ready class resurrection
// goes first; Pending: every body has a resurrection offered; None: no body (no row)
enum class RezChoice : std::uint8_t
{
    Use,
    Healer,
    Pending,
    None,
    Count
};

constexpr std::array<std::string_view, static_cast<std::size_t>(RezChoice::Count)> REZ_CHOICE_WORDS = {
    "rez", "skip:healer", "skip:pending", "skip:none"};

constexpr std::string_view RezChoiceWord(RezChoice choice)
{
    std::size_t const index = static_cast<std::size_t>(choice);
    return index < REZ_CHOICE_WORDS.size() ? REZ_CHOICE_WORDS[index] : std::string_view("skip:none");
}

// The walk's step: Use in reach, Walk to the body, Stop (in a fight, beyond the walk's yards, or its time is up)
enum class CablesStep : std::uint8_t
{
    Use,
    Walk,
    Stop
};

inline CablesStep CablesStepOf(float yards, float useReach, bool inFight, std::uint32_t walkedMs)
{
    if (inFight || yards > CABLES_WALK_YARDS)
        return CablesStep::Stop;
    if (yards <= useReach)
        return CablesStep::Use;
    return walkedMs >= CABLES_WALK_MS ? CablesStep::Stop : CablesStep::Walk;
}

// The cables' choice (WI.20) over the friendly bodies within CABLES_WALK_YARDS; bodies: how many lie there
inline RezChoice RezChoiceOf(Situation const& situation, float minRange, std::uint8_t& bodies)
{
    using namespace OfferDetail;
    bodies = 0;
    bool open = false;
    for (std::size_t i = 0; i < UnitCount(situation); ++i)
    {
        NearUnit const& unit = situation.units[i];
        if (!unit.friendly || Alive(unit) || !InRange(BotDistance(situation, unit), minRange, CABLES_WALK_YARDS))
            continue;
        ++bodies;
        open = open || !unit.rezPending;
    }
    if (!bodies || Fighting(situation))
        return RezChoice::None;
    if (situation.healerRezReady)
        return RezChoice::Healer;
    return open ? RezChoice::Use : RezChoice::Pending;
}

// WI21f2: a warlock hands its healthstone to a member without one (the mage hand-out's path, NQ28). The game lets
// the bags hold one stone of this limit category, any rank, so the warlock holds one and a holder takes none
constexpr std::uint32_t HEALTHSTONE_LIMIT_CATEGORY = 3;

struct StoneMember
{
    float yards{0.0f};
    bool alive{false};
    bool moving{false};
    bool bot{false};    // a real player asks or trades
    bool holds{false};  // a stone of the limit category in its bags
    bool takes{false};  // its level uses the warlock's stone and its bags have room
    bool healer{false};
};

// Whom the warlock hands its stone next: a member alive, standing and within range that holds none and takes it, a
// healer first, else the first in the group's order; members.size() when nobody. Outside a fight only (the caller)
inline std::size_t NextStone(std::span<StoneMember const> members, float range)
{
    std::size_t next = members.size();
    for (std::size_t at = 0; at < members.size(); ++at)
    {
        StoneMember const& member = members[at];
        if (!member.bot || !member.alive || member.moving || member.yards > range || member.holds || !member.takes)
            continue;
        if (next == members.size() || (member.healer && !members[next].healer))
            next = at;
    }
    return next;
}

// CP6: the soul shards a warlock keeps from its group's healthstones: one for its own next soulstone, one for its
// pet's resummon (a Voidwalker, Succubus, Felhunter or Felguard takes one, the Imp none). It hands its stone out only
// while it holds more (StoneSpare), so the stone it makes after each hand-out leaves the reserve
constexpr std::uint32_t ShardReserve(bool soulstone, bool shardPet)
{
    return (soulstone ? 1u : 0u) + (shardPet ? 1u : 0u);
}

constexpr bool StoneSpare(std::uint32_t shards, std::uint32_t reserve) { return shards > reserve; }

// GroupObjectKind::Count: not a group object
constexpr GroupObjectKind GroupObjectKindOf(std::uint32_t entry)
{
    auto const in = [entry](auto const& list)
    {
        for (std::uint32_t const e : list)
            if (e == entry)
                return true;
        return false;
    };
    if (in(FEAST_OBJECTS))
        return GroupObjectKind::Feast;
    if (in(SOULWELL_OBJECTS))
        return GroupObjectKind::Soulwell;
    if (in(TABLE_OBJECTS))
        return GroupObjectKind::Table;
    if (in(RITUAL_OBJECTS))
        return GroupObjectKind::Ritual;
    return GroupObjectKind::Count;
}

constexpr std::array<std::string_view, static_cast<std::size_t>(GroupObjectKind::Count)> GROUP_OBJECT_WORDS = {
    "feast", "soulwell", "table", "ritual"};

constexpr std::string_view GroupObjectWord(GroupObjectKind kind)
{
    std::size_t const index = static_cast<std::size_t>(kind);
    return index < GROUP_OBJECT_WORDS.size() ? GROUP_OBJECT_WORDS[index] : std::string_view("none");
}

// What a member does at a group object. Click: it gains; Fed, Holds, Full, Owner: it does not gain (a row, once per
// object); Fight, Busy, Done: not now or not any more (no row: the fight ends, the cast ends, the object was clicked)
enum class ObjectChoice : std::uint8_t
{
    Click,
    Fight,
    Busy,
    Done,
    Fed,
    Holds,
    Full,
    Owner,
    Count
};

constexpr std::array<std::string_view, static_cast<std::size_t>(ObjectChoice::Count)> OBJECT_CHOICE_WORDS = {
    "click", "skip:fight", "skip:busy", "skip:done", "skip:fed", "skip:holds", "skip:full", "skip:owner"};

constexpr std::string_view ObjectChoiceWord(ObjectChoice choice)
{
    std::size_t const index = static_cast<std::size_t>(choice);
    return index < OBJECT_CHOICE_WORDS.size() ? OBJECT_CHOICE_WORDS[index] : std::string_view("skip:none");
}

// The rows a choice writes: the member's own no-gain reasons
constexpr bool ObjectChoiceNoted(ObjectChoice choice) { return choice >= ObjectChoice::Fed; }

struct ObjectFacts
{
    GroupObjectKind kind{GroupObjectKind::Count};
    bool inFight{false};
    bool busy{false};         // casting or channelling
    bool clicked{false};      // this member clicked the object before (one click per object and member)
    bool grouped{true};       // the object takes this member's click: no owner, the owner, or the owner's party/raid
    bool fed{false};          // under a well-fed buff (the feast's gain)
    bool holdsStone{false};   // a soulwell's stone in the bags
    bool provisioned{false};  // food and water held at the grouped amount's half (upkeep's Provisions::Provisioned)
    bool owner{false};        // the ritual's summoner (it channels; the core takes no click of its own)
    bool ownerChannels{false};
    std::uint32_t users{0};   // the ritual's participants so far, the owner too
    std::uint32_t needed{0};  // the ritual's participants needed (Data0)
};

// The gain test (pure; the action asks it at most once a second per member near an object)
constexpr ObjectChoice ObjectChoiceOf(ObjectFacts const& f)
{
    if (f.kind == GroupObjectKind::Count || f.inFight)
        return ObjectChoice::Fight;
    if (f.kind == GroupObjectKind::Ritual && f.owner)
        return ObjectChoice::Owner;
    if (f.clicked || !f.grouped)
        return ObjectChoice::Done;
    switch (f.kind)
    {
        case GroupObjectKind::Feast:
            if (f.fed)
                return ObjectChoice::Fed;
            break;
        case GroupObjectKind::Soulwell:
            if (f.holdsStone)
                return ObjectChoice::Holds;
            break;
        case GroupObjectKind::Table:
            if (f.provisioned)
                return ObjectChoice::Full;
            break;
        case GroupObjectKind::Ritual:
            if (!f.ownerChannels || f.users >= f.needed)
                return ObjectChoice::Done;
            break;
        default:
            break;
    }
    return f.busy ? ObjectChoice::Busy : ObjectChoice::Click;
}

// WI21d, WI.19: placing a group object at the group's rest hold or set-out wait (a feast from the bags, a mage's
// Ritual of Refreshment, a warlock's Ritual of Souls): when GROUP_PLACE_GAINERS or more members near gain (the click's
// gain test: not well fed, not provisioned, no stone), the group has that many, and none of the kind stands in range;
// one place per kind and hold. The caller lists the objects near (PlacedKindOf) and counts the gainers
constexpr std::uint8_t GROUP_PLACE_GAINERS = 3;

// The rituals a member places: the kind its completion gives, the spells highest rank first, the reagent
struct PlaceRitual
{
    GroupObjectKind kind{GroupObjectKind::Count};
    std::array<std::uint32_t, 2> spells{};
    std::uint32_t reagent{0};
};
constexpr std::array<PlaceRitual, 2> PLACE_RITUALS = {
    {{GroupObjectKind::Table, {58659, 43987}, 17020}, {GroupObjectKind::Soulwell, {58887, 29893}, 6265}}};

// The kind an object near stands for: a ritual portal for what its completion gives (the table, the soulwell), so a
// started ritual counts as the object it becomes
constexpr GroupObjectKind PlacedKindOf(std::uint32_t entry)
{
    if (entry == RITUAL_OBJECTS[0] || entry == RITUAL_OBJECTS[1])
        return GroupObjectKind::Table;
    if (entry == RITUAL_OBJECTS[2] || entry == RITUAL_OBJECTS[3])
        return GroupObjectKind::Soulwell;
    return GroupObjectKindOf(entry);
}

// Place: the member places one; Placed: it placed one this hold (no row); Present, Few: a row, once a hold
enum class PlaceChoice : std::uint8_t
{
    Place,
    Placed,
    Present,
    Few,
    Count
};

constexpr std::array<std::string_view, static_cast<std::size_t>(PlaceChoice::Count)> PLACE_CHOICE_WORDS = {
    "place", "skip:placed", "skip:present", "skip:few"};

constexpr std::string_view PlaceChoiceWord(PlaceChoice choice)
{
    std::size_t const index = static_cast<std::size_t>(choice);
    return index < PLACE_CHOICE_WORDS.size() ? PLACE_CHOICE_WORDS[index] : std::string_view("skip:none");
}

struct PlaceFacts
{
    GroupObjectKind kind{GroupObjectKind::Count};
    std::uint8_t groupSize{0};  // the group's members
    std::uint8_t gainers{0};    // the members within GROUP_OBJECT_YARDS who gain, the placer too
    bool placed{false};         // the member placed one of the kind this hold
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
};

// The place rule (pure; asked at a hold, at most once per trigger check)
inline PlaceChoice PlaceFor(PlaceFacts const& f, std::span<GroupObject const> objects)
{
    if (f.placed)
        return PlaceChoice::Placed;
    if (ObjectInRange(f.kind, objects, f.x, f.y, f.z))
        return PlaceChoice::Present;
    if (f.groupSize < GROUP_PLACE_GAINERS || f.gainers < GROUP_PLACE_GAINERS)
        return PlaceChoice::Few;
    return PlaceChoice::Place;
}

// WI21e: the members a repair bot placed now would serve: the bot (broken, or worn below upkeep's wanted level) and
// its worn mates near (the sampler's, out of a fight with a ready repair gadget)
constexpr std::uint8_t RepairMembers(Situation const& situation)
{
    std::uint32_t const self = situation.gearBroken || situation.selfWorn ? 1 : 0;
    return static_cast<std::uint8_t>(std::min<std::uint32_t>(self + situation.matesWorn, 255));
}

// The needs the situation has, as bits (NeedBit); danger is Danger(situation)
inline NeedMask WantedNeeds(Situation const& situation, float danger)
{
    using namespace OfferDetail;
    NeedMask mask = 0;
    bool const fighting = Fighting(situation);
    bool const fightOrAfter = situation.inFight || situation.fightEnded;
    std::uint8_t const attackers = Attackers(situation);
    bool const hurt = situation.healthPct < HEAL_HEALTH_PCT;
    // WI15b: a hurt friend in the situation (a group member near) wants a heal too; reach is the item's (AnswerTarget)
    bool const friendHurt = HurtFriend(situation, 0.0f, std::numeric_limits<float>::max()) >= 0;

    if (fightOrAfter && (hurt || friendHurt))
        mask |= NeedBit(Need::Heal);
    if (fightOrAfter && situation.usesMana && situation.manaPct < MANA_PCT)
        mask |= NeedBit(Need::Mana);
    // plan 3.8: a flight asks for protection as well as speed, whoever has the bot as victim at that moment
    if (fighting &&
        ((hurt && situation.healthLossPerSecond > 0.0f) || attackers >= PROTECT_ATTACKERS || situation.flees))
        mask |= NeedBit(Need::Protect);
    if (situation.dispelMask != 0)
        mask |= NeedBit(Need::Dispel);
    if (situation.flees || situation.chases || ((situation.rooted || situation.snared) && attackers > 0))
        mask |= NeedBit(Need::Speed);
    if (fighting && situation.bursts && !situation.holdsBurst)
        mask |= NeedBit(Need::Boost);
    if (fighting && DamageTarget(situation) >= 0)
        mask |= NeedBit(Need::DamageOne);
    bool strongHittable = false;
    for (std::size_t i = 0; i < UnitCount(situation) && !strongHittable; ++i)
        strongHittable = Hittable(situation.units[i]) && StrongEnemy(situation.units[i]);
    if (fighting && (Hittables(situation) >= AREA_MIN_HITS || strongHittable))
        mask |= NeedBit(Need::DamageArea);
    if (fighting && (attackers >= CONTROL_ATTACKERS || situation.cornered || StopTarget(situation) >= 0) &&
        ControlTarget(situation) >= 0)
        mask |= NeedBit(Need::Control);
    bool const overwhelmed = fighting && danger >= OVERWHELMED_DANGER && attackers >= OVERWHELMED_ATTACKERS;
    if (overwhelmed)
        mask |= NeedBit(Need::Helper);
    if (overwhelmed || (fighting && (situation.flees || situation.cornered)))
        mask |= NeedBit(Need::Decoy);
    // WI21f (WI.20): the cables are the fallback: a healer of the group with a ready resurrection goes first
    if (!fighting && situation.groupDead > 0 && !situation.healerRezReady)
        mask |= NeedBit(Need::Resurrect);
    // WI21e: broken gear of its own, or a worn mate near (a whole member places one for its mates, WI.19)
    if ((situation.gearBroken || situation.matesWorn > 0) && !situation.inFight && !situation.vendorNear)
        mask |= NeedBit(Need::Repair);
    return mask;
}

inline NeedMask WantedNeeds(Situation const& situation) { return WantedNeeds(situation, Danger(situation)); }

// The entry can answer the need: its kind and sub, a shape that fits; never the PvP trinket. Not its readiness.
inline bool EntryAnswers(UsableEntry const& entry, Need need)
{
    if (entry.pvpTrinket || entry.kind != NeedKind(need))
        return false;

    std::uint8_t const sub = entry.sub;
    switch (need)
    {
        case Need::Mana:
            if (sub != static_cast<std::uint8_t>(Sub::Mana))
                return false;
            break;
        case Need::Speed:
            if (sub != static_cast<std::uint8_t>(Sub::Speed))
                return false;
            break;
        case Need::Helper:
            if (sub != static_cast<std::uint8_t>(Sub::Helper))
                return false;
            break;
        case Need::Decoy:
            if (sub != static_cast<std::uint8_t>(Sub::Decoy))
                return false;
            break;
        case Need::Repair:
            if (sub != static_cast<std::uint8_t>(Sub::Repair))
                return false;
            break;
        default:
            break;
    }

    Shape const shape = entry.shape;
    switch (need)
    {
        case Need::DamageOne:
        case Need::Control:
            return shape == Shape::Enemy || shape == Shape::AnyUnit || shape == Shape::Ground;
        case Need::DamageArea:
            return entry.radiusYards > 0.0f && (shape == Shape::Self || shape == Shape::None || shape == Shape::Enemy ||
                                                shape == Shape::AnyUnit || shape == Shape::Ground);
        case Need::Resurrect:
            return shape == Shape::Friend || shape == Shape::AnyUnit;
        default:
            return shape == Shape::Self || shape == Shape::Friend || shape == Shape::AnyUnit || shape == Shape::None ||
                   shape == Shape::Ground;
    }
}

// WI16: a potion or a bandage in an arena is the PvP tactics' (the potion gate), never the offer's. A healthstone is
// the offer's (VR4), but not while a heal lands before the bot would die
inline bool ArenaHeld(Situation const& situation, UsableEntry const& entry)
{
    if (!situation.inArena || !entry.consumed || entry.kind != Kind::Heal)
        return false;
    if (entry.potion || entry.channeled)
        return true;
    if (!situation.heals.count)
        return false;
    FightDanger const danger = FightDangerOf(situation);
    return danger.liveS > danger.burstS;
}

// WI16: a channel (a bandage) breaks on a hit or a step: none while an enemy hits the bot, a held one stands within
// its melee reach or the bot moves, and a channelled heal not while Recently Bandaged is on the bot
inline bool ChannelHeld(Situation const& situation, UsableEntry const& entry)
{
    if (!entry.channeled)
        return false;
    return situation.moving || OfferDetail::Attackers(situation) > 0 || OfferDetail::HeldInReach(situation) ||
           (entry.kind == Kind::Heal && situation.recentlyBandaged);
}

// Usable now: ready, uses left, not the PvP trinket, not a potion after this fight's potion, not held (WI16)
inline bool EntryUsable(Situation const& situation, UsableEntry const& entry)
{
    return entry.ready && entry.count > 0 && !entry.pvpTrinket && !(entry.potion && situation.potionDrunk) &&
           !ArenaHeld(situation, entry) && !ChannelHeld(situation, entry);
}

inline AimItem AimItemOf(Shape shape, float radius, float range, float minRange)
{
    AimItem item;
    item.radius = radius;
    item.range = range;
    item.minRange = minRange;
    item.selfCentred =
        radius > 0.0f && (shape == Shape::Self || shape == Shape::None || (shape == Shape::Ground && range <= 0.0f));
    item.onUnits = !item.selfCentred && (shape == Shape::Enemy || shape == Shape::AnyUnit);
    return item;
}

inline AimItem AimItemOf(UsableEntry const& entry)
{
    return AimItemOf(entry.shape, entry.radiusYards, entry.rangeYards, entry.minRangeYards);
}

inline AimItem AimItemOf(Record const& record)
{
    return AimItemOf(record.shape, record.radiusYards, record.rangeYards, record.minRangeYards);
}

// The candidate spots with their covers, forbidden and range facts, pure
inline AimSpots AimCandidates(Situation const& situation, AimItem const& item)
{
    using namespace OfferDetail;
    AimSpots out;
    if (!(item.radius > 0.0f))
        return out;

    auto const add = [&out](float x, float y, float z, std::int8_t unit)
    {
        AimSpot& spot = out.spots[out.count++];
        spot.x = x;
        spot.y = y;
        spot.z = z;
        spot.unit = unit;
    };

    if (item.selfCentred)
        add(situation.x, situation.y, situation.z, -1);
    else
    {
        // the nearest hittable enemies, sorted by distance, ties by index
        std::array<std::uint8_t, AIM_ENEMIES> chosen{};
        std::array<float, AIM_ENEMIES> distances{};
        std::size_t count = 0;
        for (std::size_t i = 0; i < UnitCount(situation); ++i)
        {
            if (!Hittable(situation.units[i]))
                continue;
            float const distance = BotDistance(situation, situation.units[i]);
            std::size_t at = count;
            while (at > 0 && distances[at - 1] > distance)
                --at;
            if (at >= AIM_ENEMIES)
                continue;
            std::size_t const last = std::min(count, AIM_ENEMIES - 1);
            for (std::size_t k = last; k > at; --k)
            {
                chosen[k] = chosen[k - 1];
                distances[k] = distances[k - 1];
            }
            chosen[at] = static_cast<std::uint8_t>(i);
            distances[at] = distance;
            count = std::min(count + 1, AIM_ENEMIES);
        }
        for (std::size_t k = 0; k < count; ++k)
        {
            NearUnit const& unit = situation.units[chosen[k]];
            add(unit.x, unit.y, unit.z, static_cast<std::int8_t>(chosen[k]));
        }
        if (!item.onUnits)
        {
            for (std::size_t a = 0; a < count; ++a)
                for (std::size_t b = a + 1; b < count; ++b)
                {
                    NearUnit const& ua = situation.units[chosen[a]];
                    NearUnit const& ub = situation.units[chosen[b]];
                    add((ua.x + ub.x) * 0.5f, (ua.y + ub.y) * 0.5f, (ua.z + ub.z) * 0.5f, -1);
                }
            if (count >= 3)
            {
                float x = 0.0f;
                float y = 0.0f;
                float z = 0.0f;
                for (std::size_t k = 0; k < count; ++k)
                {
                    x += situation.units[chosen[k]].x;
                    y += situation.units[chosen[k]].y;
                    z += situation.units[chosen[k]].z;
                }
                float const n = static_cast<float>(count);
                add(x / n, y / n, z / n, -1);
            }
        }
    }

    bool const recoilBorne = situation.healthPct >= RECOIL_HEALTH_PCT;
    float const reach = item.onUnits ? UnitReach(item.range) : item.range;
    for (std::size_t s = 0; s < out.count; ++s)
    {
        AimSpot& spot = out.spots[s];
        std::uint8_t covers = 0;
        bool forbidden = item.selfCentred && !recoilBorne;
        for (std::size_t i = 0; i < UnitCount(situation); ++i)
        {
            NearUnit const& unit = situation.units[i];
            if (unit.friendly || unit.recalled || !Alive(unit) ||
                Distance(spot.x, spot.y, spot.z, unit.x, unit.y, unit.z) > item.radius)
                continue;
            if (!unit.inFight || unit.controlled)
                forbidden = true;
            else
                ++covers;
        }
        spot.covers = covers;
        spot.forbidden = forbidden;
        spot.inRange = item.selfCentred
                           ? item.minRange <= 0.0f
                           : InRange(Distance(situation.x, situation.y, situation.z, spot.x, spot.y, spot.z),
                                     item.minRange, reach);
        spot.inSight = item.selfCentred || s >= 32 || ((situation.aimSight >> s) & 1u) != 0;
    }
    return out;
}

inline AimSpots AimCandidates(Situation const& situation, Record const& record)
{
    return AimCandidates(situation, AimItemOf(record));
}

inline AimSpots AimCandidates(Situation const& situation, UsableEntry const& entry)
{
    return AimCandidates(situation, AimItemOf(entry));
}

// The best spot allowed, in range and in sight: the most covers, ties the lower index; -1: none covers an enemy
inline std::int8_t AimPick(AimSpots const& spots)
{
    std::int8_t best = -1;
    std::uint8_t bestCovers = 0;
    std::size_t const count = std::min<std::size_t>(spots.count, MAX_SPOTS);
    for (std::size_t i = 0; i < count; ++i)
    {
        AimSpot const& spot = spots.spots[i];
        if (spot.forbidden || !spot.inRange || !spot.inSight)
            continue;
        if (spot.covers > bestCovers)
        {
            best = static_cast<std::int8_t>(i);
            bestCovers = spot.covers;
        }
    }
    return best;
}

// WI17: the sampler's next sight question for an area item: the spot whose sight the engine must answer so that
// AimPick over the bits answered (known; sight: the answers, other bits 0) equals AimPick over every spot's sight.
// The order is the pick's: allowed, in range and covering an enemy, the most covers first, ties the lower index; the
// first known to be in sight settles it. -1: settled (none left, or a bot-centred item, which needs no sight)
inline std::int8_t NextSightCheck(AimSpots const& spots, bool selfCentred, std::uint32_t known, std::uint32_t sight)
{
    if (selfCentred)
        return -1;
    std::size_t const count = std::min<std::size_t>(spots.count, std::min<std::size_t>(MAX_SPOTS, 32));
    std::uint32_t passed = 0;
    while (true)
    {
        std::int8_t best = -1;
        for (std::size_t i = 0; i < count; ++i)
        {
            AimSpot const& spot = spots.spots[i];
            if (spot.forbidden || !spot.inRange || spot.covers == 0 || ((passed >> i) & 1u) != 0)
                continue;
            if (best < 0 || spot.covers > spots.spots[static_cast<std::size_t>(best)].covers)
                best = static_cast<std::int8_t>(i);
        }
        if (best < 0)
            return -1;
        std::uint32_t const bit = std::uint32_t(1) << best;
        if ((known & bit) == 0)
            return best;
        if ((sight & bit) != 0)
            return -1;
        passed |= bit;
    }
}

// WI17: the spot is worth the area item: AREA_MIN_HITS enemies covered, or one StrongEnemy among those covered
inline bool AreaWorth(Situation const& situation, AimItem const& item, AimSpot const& spot)
{
    using namespace OfferDetail;
    if (spot.covers >= AREA_MIN_HITS)
        return true;
    if (spot.covers == 0)
        return false;
    for (std::size_t i = 0; i < UnitCount(situation); ++i)
    {
        NearUnit const& unit = situation.units[i];
        if (Hittable(unit) && StrongEnemy(unit) &&
            Distance(spot.x, spot.y, spot.z, unit.x, unit.y, unit.z) <= item.radius)
            return true;
    }
    return false;
}

// The target the entry would be used on for the need, and how many enemies it hits; false: none fits
inline bool AnswerTarget(Situation const& situation, UsableEntry const& entry, Need need, Target& target,
                         std::uint8_t& hits)
{
    using namespace OfferDetail;
    target = Target{};
    hits = 1;
    Shape const shape = entry.shape;

    // WI21a (WI.19): a group item is used for the others it reaches (hits: those who gain), never by a user the core
    // refuses (WI21b). One worth only its group is never used for the user alone; a party Protect or Heal item then
    // takes the user's own rule below (CP6, GroupOnly)
    if (entry.partyArea && SelfNeed(need))
    {
        GroupReach const reach = GroupGain(situation, entry);
        if (GroupVerdictOf(reach) == GroupVerdict::Use)
        {
            target = SelfTarget(situation, shape);
            hits = static_cast<std::uint8_t>(std::min(reach.members + (reach.user ? 1 : 0), 255));
            return true;
        }
        if (GroupOnly(entry))
            return false;
    }

    // a heal while the bot is whole goes to the most hurt friend in reach, by an item that can be aimed at one
    if (need == Need::Heal && situation.healthPct >= HEAL_HEALTH_PCT)
    {
        if (shape != Shape::Friend && shape != Shape::AnyUnit)
            return false;
        std::int8_t const index = HurtFriend(situation, entry.minRangeYards, UnitReach(entry.rangeFriendYards));
        if (index < 0)
            return false;
        target = UnitTarget(situation.units[static_cast<std::size_t>(index)]);
        return true;
    }

    if (SelfNeed(need))
    {
        if (need == Need::Decoy && shape == Shape::Ground)
            return DecoyTarget(situation, entry, target);
        if (shape == Shape::Ground && !InRange(0.0f, entry.minRangeYards, entry.rangeYards))
            return false;
        target = SelfTarget(situation, shape);
        return true;
    }

    if (need == Need::DamageOne || need == Need::Control)
    {
        std::int8_t const index = need == Need::DamageOne ? DamageTarget(situation) : ControlTarget(situation);
        if (index < 0)
            return false;
        NearUnit const& unit = situation.units[static_cast<std::size_t>(index)];
        if (need == Need::Control && unit.casts && !entry.stopsCast)
            return false;  // WI18: a root holds a runner, never a caster
        float const distance = BotDistance(situation, unit);
        if (shape == Shape::Ground)
        {
            if (!InRange(distance, entry.minRangeYards, entry.rangeYards))
                return false;
            target = SpotTarget(unit.x, unit.y, unit.z);
            return true;
        }
        if (!InRange(distance, entry.minRangeYards, UnitReach(entry.rangeYards)))
            return false;
        target = UnitTarget(unit);
        return true;
    }

    if (need == Need::DamageArea)
    {
        AimItem const item = AimItemOf(entry);
        AimSpots const spots = AimCandidates(situation, item);
        std::int8_t const pick = AimPick(spots);
        if (pick < 0)
            return false;
        AimSpot const& spot = spots.spots[static_cast<std::size_t>(pick)];
        if (!AreaWorth(situation, item, spot))
            return false;
        hits = spot.covers;
        if (item.selfCentred)
            target = SelfTarget(situation, shape);
        else if (item.onUnits)
            target = UnitTarget(situation.units[static_cast<std::size_t>(spot.unit)]);
        else
            target = SpotTarget(spot.x, spot.y, spot.z);
        return true;
    }

    // Resurrect: the nearest dead group member in the walk's reach (WI21f: UseCablesAction walks up to it)
    std::int8_t const index =
        DeadFriend(situation, entry.minRangeYards, std::max(UnitReach(entry.rangeFriendYards), CABLES_WALK_YARDS));
    if (index < 0)
        return false;
    target = UnitTarget(situation.units[static_cast<std::size_t>(index)]);
    return true;
}

// The spend rule's case for a consumed entry in this situation
inline SpendCase SpendCaseFor(Situation const& situation, UsableEntry const& entry, float danger, std::uint8_t hits,
                              bool freeReadySameNeed)
{
    SpendCase spendCase;
    spendCase.kind = entry.kind;
    spendCase.rank = entry.rank;
    spendCase.replaceCopper = entry.replaceCopper;
    spendCase.potion = entry.potion;
    spendCase.potionDrunk = situation.potionDrunk;
    spendCase.freeReadySameNeed = freeReadySameNeed;
    spendCase.danger = danger;
    spendCase.minutesSaved = 0.0f;  // the verdict is death and stake, but for a chase spared (WI18)
    if (entry.kind == Kind::Control)
    {
        std::int8_t const index = OfferDetail::ControlTarget(situation);
        if (index >= 0 && situation.units[static_cast<std::size_t>(index)].flees)
            spendCase.minutesSaved = RUNNER_MINUTES;
    }
    // WI21e: a repair bot spares each member who repairs at it the errand's trip, out of a fight (no death to weigh)
    if (entry.kind == Kind::Summon && entry.sub == static_cast<std::uint8_t>(Sub::Repair))
    {
        spendCase.trip = true;
        spendCase.minutesSaved = situation.tripMinutes * static_cast<float>(RepairMembers(situation));
    }
    spendCase.hits = entry.partyArea ? 1 : hits;  // WI21a: a group item's hits are its members
    spendCase.members = entry.partyArea ? hits : 1;
    spendCase.stake = situation.stake;
    spendCase.won = OfferDetail::Won(situation);
    spendCase.deathCopper = DeathCopper(situation.earnCopperPerMinute, situation.repairCopper);
    spendCase.earnCopperPerMinute = situation.earnCopperPerMinute;
    spendCase.thrift = situation.thrift;
    spendCase.daring = situation.daring;
    spendCase.control = situation.control;
    return spendCase;
}

// The need the offer tries at turn n (0 .. NEED_COUNT - 1; WI18b): the enum order, except that Control comes just
// before Boost while the enemy a control item holds runs. A boost is not wanted while a runner can still be stopped:
// its use would take the turn the runner needs to get away (lab12: a warrior's boost came first and the runner
// escaped). A caster keeps the enum order.
constexpr Need NeedAt(std::size_t n, bool controlFirst)
{
    std::size_t const boost = static_cast<std::size_t>(Need::Boost);
    std::size_t const control = static_cast<std::size_t>(Need::Control);
    if (!controlFirst || n < boost || n > control)
        return static_cast<Need>(n);
    return n == boost ? Need::Control : static_cast<Need>(n - 1);
}
static_assert(NeedAt(static_cast<std::size_t>(Need::Boost), true) == Need::Control &&
                  NeedAt(static_cast<std::size_t>(Need::Control), true) == Need::DamageArea &&
                  NeedAt(static_cast<std::size_t>(Need::Boost), false) == Need::Boost,
              "Control moves just before Boost, the needs between move one on");

// Which kind is wanted now and which item answers it best; see the header comment. Entries past index 255 are not
// read (usable is one byte).
inline Offer MakeOffer(Situation const& situation, std::span<UsableEntry const> list)
{
    using namespace OfferDetail;
    Offer offer;
    FightDanger const fight = FightDangerOf(situation);
    float const danger = fight.danger;
    float const groupDanger = std::max(danger, fight.groupDanger);  // WI21a: a group item weighs the group's
    NeedMask const wanted = WantedNeeds(situation, danger);
    if (wanted == 0)
        return offer;

    std::size_t const size = std::min<std::size_t>(list.size(), 256);
    bool keepSet = false;
    std::array<SpendCase, NEED_COUNT> potionCases{};
    std::array<Offer, NEED_COUNT> potionOffers{};
    std::size_t potions = 0;
    std::int8_t const held = (wanted & NeedBit(Need::Control)) ? ControlTarget(situation) : -1;
    bool const runnerFirst = held >= 0 && situation.units[static_cast<std::size_t>(held)].flees;

    for (std::size_t n = 0; n < NEED_COUNT; ++n)
    {
        Need const need = NeedAt(n, runnerFirst);
        if (!(wanted & NeedBit(need)))
            continue;

        // free first: the strongest free ready answer
        std::size_t freeBest = size;
        Target freeTarget;
        for (std::size_t i = 0; i < size; ++i)
        {
            UsableEntry const& entry = list[i];
            if (entry.consumed || !EntryUsable(situation, entry) || !EntryAnswers(entry, need))
                continue;
            if (freeBest < size && !StrongerThan(entry, i, list[freeBest], freeBest))
                continue;
            Target target;
            std::uint8_t hits = 1;
            if (!AnswerTarget(situation, entry, need, target, hits))
                continue;
            freeBest = i;
            freeTarget = target;
        }
        if (freeBest < size)
        {
            if (potions > 0)
                continue;  // an earlier need's potion takes the turn
            offer.any = true;
            offer.need = need;
            offer.usable = static_cast<std::uint8_t>(freeBest);
            offer.target = freeTarget;
            offer.consumed = false;
            offer.verdict = SpendVerdict{};
            return offer;
        }

        // consumed, a non-potion first, each strongest first: the first the spend rule spends
        std::size_t previous = size;
        while (true)
        {
            std::size_t next = size;
            for (std::size_t i = 0; i < size; ++i)
            {
                UsableEntry const& entry = list[i];
                if (!entry.consumed || !EntryUsable(situation, entry) || !EntryAnswers(entry, need))
                    continue;
                if (previous < size && !ConsumedBefore(list[previous], previous, entry, i))
                    continue;  // already weighed, or before the one weighed last
                if (next < size && !ConsumedBefore(entry, i, list[next], next))
                    continue;
                next = i;
            }
            if (next >= size)
                break;
            previous = next;

            UsableEntry const& entry = list[next];
            Target target;
            std::uint8_t hits = 1;
            if (!AnswerTarget(situation, entry, need, target, hits))
                continue;
            SpendCase const spendCase =
                SpendCaseFor(situation, entry, GroupUse(situation, entry) ? groupDanger : danger, hits, false);
            SpendVerdict const verdict = Spend(spendCase);
            if (!verdict.spend)
            {
                if (!keepSet)
                {
                    keepSet = true;
                    offer.need = need;
                    offer.usable = static_cast<std::uint8_t>(next);
                    offer.consumed = true;
                    offer.verdict = verdict;
                }
                continue;
            }

            Offer found;
            found.any = true;
            found.need = need;
            found.usable = static_cast<std::uint8_t>(next);
            found.target = target;
            found.consumed = true;
            found.verdict = verdict;
            if (entry.potion)
            {
                potionCases[potions] = spendCase;
                potionOffers[potions] = found;
                ++potions;
            }
            else if (potions == 0)
                return found;
            break;
        }
    }

    if (potions > 0)
    {
        std::size_t const best = BestPotionNeed(std::span<SpendCase const>(potionCases.data(), potions));
        return potionOffers[best < potions ? best : 0];
    }
    offer.any = false;
    offer.target = Target{};
    if (!keepSet)
    {
        offer.need = Need::Heal;
        offer.usable = 0;
        offer.consumed = false;
        offer.verdict = SpendVerdict{};
    }
    return offer;
}
}  // namespace ItemUse

#endif
