/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ITEMSITUATION_H
#define _PLAYERBOT_ITEMSITUATION_H

#include <array>
#include <cstddef>
#include <cstdint>

#include "ItemUseKinds.h"
#include "ItemUseTypes.h"
#include "LiveRules.h"

// Item use plan, INTERFACE 1.9: what the bot carries that it could use, and the situation it is in. Pure and std
// only, any thread. Written by WI13 (the spend rule's Danger reads the Situation); WI14's ItemOfferRules.h includes
// it. Fields may be appended at the end of a struct, never reordered.
namespace ItemUse
{
// WI21a: a group aura a unit may already carry, one bit each (NearUnit::coveredAuras, Situation::selfCovered,
// UsableEntry::coverAuras); the spells behind each bit are ItemUsableRules.h's GROUP_AURA_SPELLS
enum class GroupAura : std::uint8_t
{
    DrumsSpent,  // the drums' exclusion: the core skips a unit that carries it
    War,
    Battle,
    Speed,
    Restoration,
    Kings,
    Wild,
    Count
};
static_assert(static_cast<std::size_t>(GroupAura::Count) <= 8, "a bit per group aura");

constexpr std::uint8_t GroupAuraBit(GroupAura aura)
{
    return static_cast<std::uint8_t>(1u << static_cast<unsigned>(aura));
}

struct UsableEntry  // one use effect of something the bot carries or wears
{
    std::uint32_t record{0};  // the index's id (2.1)
    ItemRef item;
    Kind kind{Kind::Unclassified};
    std::uint8_t sub{0};
    std::int32_t rank{0};
    std::uint32_t count{0};  // uses left: the stacks' total, or the charges
    bool consumed{false};
    bool potion{false};
    std::uint32_t replaceCopper{0};
    bool ready{false};  // CheapCheck's ready part, refreshed when the situation is sampled
    // WI14: the Record's target facts the offer reads (filled from the Record when the list is built)
    Shape shape{Shape::None};
    float radiusYards{0.0f};  // 0: no area
    float rangeYards{0.0f};   // against an enemy or a spot
    float minRangeYards{0.0f};
    float rangeFriendYards{0.0f};
    bool pvpTrinket{false};  // spell 42292 or 65547: the PvP trinket, its tactic's (TrinketStrategy), never offered
    bool channeled{false};   // WI16: the use is a channel (a bandage): started only while nothing hits the bot
    bool stopsCast{false};   // WI18: a control item whose effect stops a cast (a stun, a silence; not a root)
    // WI21a: a group item (PartyArea, RaidArea of the Record; GROUP_ITEM_AURAS for the rest)
    bool partyArea{false};       // it reaches the party around the user
    bool raidArea{false};        // the raid, not only the user's party
    std::uint8_t coverAuras{0};  // GroupAura bits: a unit carrying one gains nothing
    std::uint8_t topLevel{0};    // a unit of this level or higher is skipped by the core; 0: none
};

enum class Rank : std::uint8_t
{
    Normal,
    Elite,
    Rare,
    RareElite,
    Boss,
    Player
};

enum class Role : std::uint8_t
{
    Tank,
    Healer,
    Melee,
    Ranged,
    Caster
};

enum class Stake : std::uint8_t
{
    Ordinary,
    Player,
    Objective
};  // what is lost with the fight

struct NearUnit
{
    std::uint64_t guid{0};
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
    std::uint8_t level{1};
    Rank rank{Rank::Normal};
    float healthPct{100.0f};
    std::uint32_t health{0};
    bool inFight{false};
    bool onBot{false};
    bool controlled{false};  // the core's breakable test: damage frees it (item offers read this)
    bool held{false};        // CF.148: the hold's test: a stun, fear, confusion, charm or banish; the danger reads this
    bool flees{false};
    bool casts{false};
    bool friendly{false};
    bool onGroup{false};  // CF.124: its victim is the bot or a living member of its group near it (FightDangerOf)
    // WI21a: a member's group facts (SampleGroup); the auras only while the fight list holds a group item
    std::uint8_t coveredAuras{0};  // GroupAura bits it carries
    bool party{false};             // in the bot's party (its subgroup in a raid)
    // WI21f (WI.20): a member's body with a resurrection offered and not yet taken (isResurrectRequested), or
    // a person's that had its one raise of this death (GroupPurposeMgr::HadItsRaise)
    bool rezPending{false};
    // A hidden enemy as the bot remembers it: the last look's health, a guessed place, a guid that no unit has. It
    // counts for the danger; no item aims at it
    bool recalled{false};
};

constexpr std::size_t MAX_NEAR = 16;

struct Situation
{
    std::uint8_t level{1};
    Role role{Role::Melee};
    float healthPct{100.0f};
    float manaPct{100.0f};
    bool usesMana{false};
    std::uint32_t maxHealth{0};
    float healthLossPerSecond{0.0f};  // over the last seconds of the fight
    std::array<NearUnit, MAX_NEAR> units{};
    std::uint8_t unitCount{0};
    std::int8_t target{-1};  // index into units, -1: none
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
    bool inFight{false};
    bool fightEnded{false};
    bool bursts{false};
    bool holdsBurst{false};
    bool flees{false};
    bool cornered{false};
    bool chases{false};
    bool inArena{false};
    Stake stake{Stake::Ordinary};
    std::uint8_t groupSize{1};
    std::uint8_t groupHurt{0};
    std::uint8_t groupDead{0};
    // WI21f (WI.20): read only with a body in the group: a priest, paladin or shaman of the group (the bot too) within
    // the listing's yards, out of a fight, whose class resurrection is known and paid for (CLASS_REZ_SPELLS)
    bool healerRezReady{false};
    std::uint32_t dispelMask{0};
    bool rooted{false};
    bool snared{false};
    bool gearBroken{false};
    bool vendorNear{false};
    // WI21e: read only out of a fight with a ready repair gadget: the bot's most worn piece is below upkeep's
    // REPAIR_WANTED_PERCENT, and the group members within GROUP_OBJECT_WALK_YARDS whose most worn piece is
    bool selfWorn{false};
    std::uint8_t matesWorn{0};
    float tripMinutes{0.0f};  // WI21e: the errand trip's minutes (CurrentRates), what a repair bot spares a member
    bool potionDrunk{false};
    float thrift{0.0f};  // -1..1 (family rule 9)
    float daring{0.0f};  // -1..1: minus the Caution trait's unit (Q3, settled by WI13; ItemSpendRules.h)
    std::uint32_t earnCopperPerMinute{0};
    std::uint32_t repairCopper{0};
    bool control{false};           // the test's nospend: nothing consumed is spent
    bool moving{false};            // WI16: the bot moves (a channel would break)
    bool recentlyBandaged{false};  // WI16: the engine's Recently Bandaged (11196) is on the bot: no bandage
    // WI17: bit k set: the bot sees candidate spot k of an aimed area item (AimCandidates' order); the sampler asks the
    // engine only for the spots the pick needs (NextSightCheck), every other bit stays 0; all set: no sight known
    std::uint32_t aimSight{~std::uint32_t(0)};
    std::uint8_t selfCovered{0};  // WI21a: the GroupAura bits the bot carries (read as NearUnit::coveredAuras)
    // PvP survival (VR1, VR2): read only in a fight with a player in it; elsewhere the figures above decide alone
    bool playerFight{false};
    LiveRules::Loss playerLoss;       // the damage taken, absorbs included
    LiveRules::Landings heals;        // the direct heals under way at the bot
    std::uint32_t fightAgeMs{0};
    bool hitInFight{false};
    float newcomerStrength{0.0f};     // of the enemies on the bot who joined late
    bool enemyHealerSeen{false};      // an enemy of the fight was seen healing
};
}  // namespace ItemUse

#endif
