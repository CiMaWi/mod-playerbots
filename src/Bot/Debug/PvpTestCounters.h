/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PVPTESTCOUNTERS_H
#define _PLAYERBOT_PVPTESTCOUNTERS_H

#include <array>
#include <vector>

#include "Common.h"
#include "Occasion.h"
#include "PvpTestRecordRules.h"

// Counters of a bot while a harness match runs (PlayerbotAI::SetPvpTestCounting). The bot fills them, the record
// writer (PvpTestRecord) reads them; both include this header.

// Crowd control by diminishing-returns group: the indices are the core's DiminishingGroup values
constexpr uint32 PVPTEST_DR_GROUP_COUNT = 21;

constexpr std::array<char const*, PVPTEST_DR_GROUP_COUNT> PVPTEST_DR_GROUP_NAMES = {
    "none",   "banish",      "charge",     "openingStun", "controlledStun", "controlledRoot", "cyclone",
    "disarm", "disorient",   "entrapment", "fear",        "horror",         "mindControl",    "root",
    "stun",   "scatterShot", "silence",    "sleep",       "taunt",          "limitOnly",      "dragonsBreath"};

// The groups that count as crowd control: all but none, charge, taunt and the limit-only group
constexpr bool IsPvpTestCcGroup(uint32 group)
{
    return group > 0 && group < PVPTEST_DR_GROUP_COUNT && group != 2 && group != 18 && group != 19;
}

struct PvpTestCcCounters
{
    // CC casts that succeeded and CC auras of an enemy that landed on the bot, by DR group
    std::array<uint32, PVPTEST_DR_GROUP_COUNT> Cast{};
    std::array<uint32, PVPTEST_DR_GROUP_COUNT> Received{};
    // CC casts on a player target the core's DR state already held at immunity
    uint32 AtImmune = 0;
    // Damage of the bot or its pet on an enemy in a breakable CC of its team, one per CC aura (G4b)
    uint32 OwnBreaks = 0;
    // G5a: the bot's PvP trinket uses and racial breaks (every man for himself, will of the forsaken, escape artist),
    // and its dispels that freed a party member of a loss of control or a root (CF.340: any dispel)
    uint32 Trinket = 0;
    uint32 RacialBreak = 0;
    uint32 PartnerDispel = 0;
};

// Named counters each tactic adds through PlayerbotAI::CountTactic, one list for the enum and the record's names:
// X(enumerator, record name). Adding a counter: one entry at the end of the list.
// clang-format off
#define PVPTEST_TACTIC_COUNTERS(X) \
    /* G1b: per plan-interval sample, the bot's target is the skull (or, without marks, a partner's) */ \
    X(FocusSame, "focusSame") \
    /* G1b: the same sample, another target */ \
    X(FocusDiff, "focusDiff") \
    /* G1b: a new skull after the match's first marks */ \
    X(PlanSwitch, "planSwitch") \
    /* G1b: ms from the skull seen immune to the new skull (summed) */ \
    X(ImmuneSwapMs, "immuneSwapMs") \
    /* G1b: switches the hold allowed (any verdict, G1b-c) and the bot took */ \
    X(HoldSwitch, "holdSwitch") \
    /* G4b: CC casts (a CC DR group) that went on the planned CC target (arena: moon; else the kept one) */ \
    X(CcOnTarget, "ccOnTarget") \
    /* G4c: |landing - end of the team's previous loss-of-control CC| of a CC the bot picked as a chain */ \
    X(ChainGapMs, "chainGapMs") \
    /* G4c: those landings (the mean gap is chainGapMs / chains; G4c-d: picked chains only) */ \
    X(Chains, "chains") \
    /* G4c: ms the bot's loss-of-control CC stayed on enemy players (the CC uptime) */ \
    X(CcHeldMs, "ccHeldMs") \
    /* G4c-b: own breaks by an area, cone or chain spell */ \
    X(OwnBreakAoe, "ownBreakAoe") \
    /* G4c-b: own breaks by a periodic damage tick */ \
    X(OwnBreakDot, "ownBreakDot") \
    /* G4c-b: own breaks by the bot's pet */ \
    X(OwnBreakPet, "ownBreakPet") \
    /* G4c-b: enemy trinkets (early CC ends) the bot's opponent memory learned */ \
    X(OppTrinkets, "oppTrinkets") \
    /* G4c-b: enemy dispels of the team's CC the bot's opponent memory learned */ \
    X(OppDispels, "oppDispels") \
    /* G4c-d: the overlap of those chains (landing before the end), summed: the signed gap sum is chainGapMs - 2 * \
       chainEarlyMs */ \
    X(ChainEarlyMs, "chainEarlyMs") \
    /* G4c-d: chains whose bot was still casting at the chain's moment */ \
    X(ChainBusy, "chainBusy") \
    /* G4c-d: the bot's other loss-of-control landings that follow the team's CC (a re-CC of a freed target, a \
       rotation, racial or pet stun) */ \
    X(ReCcs, "reCcs") \
    /* G4c-d: their |gap|, summed */ \
    X(ReCcGapMs, "reCcGapMs") \
    /* G5a: the bot's breaks of a CC on it (pvp trinket, racials) that did not matter (CcMatters false: the \
       wasted-break roll of a low skill) */ \
    X(BreakWasted, "breakWasted") \
    /* G5a: the CC's age (ms since it landed) at every break (CF.340: whoever decided it), summed (the mean is \
       breakMs / (cc.trinket + cc.racialBreak)) */ \
    X(BreakMs, "breakMs") \
    /* G5a: the CC's age at the bot's dispels that freed a party member (cc.partnerDispel), summed */ \
    X(PartnerDispelMs, "partnerDispelMs") \
    /* G5b: the bot's interrupts (a kick, a silence, a stun on a cast bar) of a heal */ \
    X(IntHeal, "intHeal") \
    /* G5b: of a crowd control cast */ \
    X(IntCc, "intCc") \
    /* G5b: of a damage cast */ \
    X(IntDamage, "intDamage") \
    /* G5b: heal interrupts at or after ArenaInterrupt::LATE_SHARE_PCT of the bar */ \
    X(IntLate, "intLate") \
    /* G5b: kicks at an enemy with no cast bar left (a fake or a finished cast), and damage interrupts while \
       another enemy in spell range and sight cast a heal */ \
    X(IntWasted, "intWasted") \
    /* G5b: enemy heals the bot saw finish (the opponent memory's casts seen to their end), counted once per heal \
       by the lowest-guid bot of the group alive in the map */ \
    X(IntHealDone, "intHealDone") \
    /* G1b-d: ms the bot's target was the skull and out of its reach (melee range for a melee bot, spell range \
       else) or out of sight, while Hold is active */ \
    X(SkullOutOfReachMs, "skullOutOfReachMs") \
    /* G5c-c: damage casts the bot let go for an expected cast heal (HoldPolicy 1) */ \
    X(IntHold, "intHold") \
    /* G5c-c: hold episodes (from the first held cast to its reset, a heal kick or the match end) */ \
    X(IntHoldEpisodes, "intHoldEpisodes") \
    /* G5c-c: episodes that ended with a heal kicked */ \
    X(IntHoldPaid, "intHoldPaid") \
    /* G5c-c: episodes that ended with no heal bar of the healer seen (instants only or none) */ \
    X(IntHoldVain, "intHoldVain") \
    /* G5c-c: episodes that ran past the bot's longest hold (its damage casts kicked again) */ \
    X(IntHoldExpired, "intHoldExpired") \
    /* G4e: interrupts on the bot's focus target (not its target) */ \
    X(FocusKick, "focusKick") \
    /* G4e: crowd control on the bot's focus target (not its target) */ \
    X(FocusCc, "focusCc") \
    /* G4e: interrupts on an enemy that was neither the bot's target nor its focus */ \
    X(SwitchKick, "switchKick") \
    /* G5d: self-defensive cooldowns pressed by the Defensive tactic */ \
    X(DefSelf, "defSelf") \
    /* G5d: defensives pressed on a partner (blessing of protection, pain suppression, ...) */ \
    X(DefPartner, "defPartner") \
    /* G5d: bursts the sampler detected */ \
    X(DefBurst, "defBurst") \
    /* G5d: the bot died with a self-defensive ready (known, not on cooldown) */ \
    X(DeathsDefReady, "deathsDefReady") \
    /* G5e: casts the bot cancelled on purpose as a bait */ \
    X(Fakes, "fakes") \
    /* G5e: an enemy kick within the baited window after a fake cancel */ \
    X(KicksBaited, "kicksBaited") \
    /* G5e: enemy kicks seen used (the kick memory) */ \
    X(KickSeen, "kickSeen") \
    /* G2a: natural turn flicks started */ \
    X(TurnFlicks, "turnFlicks") \
    /* G2a: ms a cast or swing waited for the bot's facing arc to hold */ \
    X(TurnWaitMs, "turnWaitMs") \
    /* G2a: casts that failed for the facing arc */ \
    X(FaceFails, "faceFails") \
    /* G2b: chase destinations set from the lagged, predicted point */ \
    X(TrackChases, "trackChases") \
    /* G2b: the lag applied, summed over the chases (mean = trackLagMs / trackChases) */ \
    X(TrackLagMs, "trackLagMs") \
    /* G2c: paths whose interior waypoints were offset sideways */ \
    X(PathOffsets, "pathOffsets") \
    /* G2c: strafe legs started */ \
    X(PathStrafes, "pathStrafes") \
    /* G2c: cosmetic hops made */ \
    X(PathHops, "pathHops") \
    /* G2c: hops refused by the guards (edge, void, arc ray, landing) */ \
    X(PathHopsRefused, "pathHopsRefused") \
    /* G2e: regains of LOS started */ \
    X(LosRegains, "losRegains") \
    /* G2e: regains not finished within TimeoutMs */ \
    X(LosTimeouts, "losTimeouts") \
    /* G2e: ms a healer could not see an alive partner (both sides count it) */ \
    X(PartnerLosLostMs, "partnerLosLostMs") \
    /* G2f: LOS breaks from an enemy cast started */ \
    X(LosBreaks, "losBreaks") \
    /* G2f: enemy casts that failed for the lost LOS */ \
    X(CastsLosBroken, "castsLosBroken") \
    /* G2f: pillar hops made */ \
    X(PillarSteps, "pillarSteps") \
    /* G2e/G2f: relocations the guards refused (hold time, relocations per window) */ \
    X(RelocGuards, "relocGuards") \
    /* G3a: kite steps issued */ \
    X(KiteSteps, "kiteSteps") \
    /* G3a: sum of the distance x10 from a healer/caster to the nearest melee on it (1 sample/s) */ \
    X(MeleeDistX10, "meleeDistX10") \
    /* G3a: those samples */ \
    X(MeleeDistN, "meleeDistN") \
    /* G3a: ms a melee was within the melee distance */ \
    X(MeleeNearMs, "meleeNearMs") \
    /* G3a: kite steps that were a snare */ \
    X(KiteSnares, "kiteSnares") \
    /* G3a: kite steps that were a pillar step */ \
    X(KitePillars, "kitePillars") \
    /* G3a: kite steps towards the partner */ \
    X(KitePartner, "kitePartner") \
    /* G3a: kite steps that were a jump */ \
    X(KiteJumps, "kiteJumps") \
    /* G3a: FleeAction executions of a bot in a counted match */ \
    X(FleeRuns, "fleeRuns") \
    /* G3b: drinks started */ \
    X(Drinks, "drinks") \
    /* G3b: of them in preparation */ \
    X(PrepDrinks, "prepDrinks") \
    /* G3b: drinks broken (enemy, combat, partner low) */ \
    X(DrinkBroken, "drinkBroken") \
    /* G3b: a drink wanted, none to use */ \
    X(DrinkNoItem, "drinkNoItem") \
    /* G2g: tactical jumps made */ \
    X(Jumps, "jumps") \
    /* G2g: of them to escape */ \
    X(JumpsEscape, "jumpsEscape") \
    /* G2g: of them to chase */ \
    X(JumpsChase, "jumpsChase") \
    /* G2g: jumps refused by the guards */ \
    X(JumpsRefused, "jumpsRefused") \
    /* G2g: landings below the spot's floor - 2 yd */ \
    X(JumpFalls, "jumpFalls") \
    /* CF.340: the Interrupt tactic's decisions (BotTactics::DecideInterrupt, one per enemy cast) */ \
    X(IntDecided, "intDecided") \
    /* CF.340: casts of the Dispel tactic's dispel cc on party */ \
    X(DispelCcCasts, "dispelCcCasts") \
    /* VG4: ms on a target the bot cannot act on (out of sight or, held in place, out of reach; not hurt below) */ \
    X(TargetIdleMs, "targetIdleMs") \
    /* VG4: ms on a target that lets half of the bot's damage or less through */ \
    X(TargetGuardedMs, "targetGuardedMs") \
    /* VG4: ms on a target under healing */ \
    X(TargetHealedMs, "targetHealedMs") \
    /* VG4: targets taken again within 5 s of leaving them */ \
    X(TargetReturns, "targetReturns") \
    /* VR8: deaths of the bot */ \
    X(SvDeaths, "svDeaths") \
    /* VR8: of them with an own answer ready and usable for 0.5 s or more while it lived under 4 s */ \
    X(SvDeathsReady, "svDeathsReady") \
    /* VR8: how long that answer had been due at those deaths, summed */ \
    X(SvReadyMs, "svReadyMs") \
    /* VR8: deaths in a loss of control over 2 s with a breaker ready */ \
    X(SvDeathsHeld, "svDeathsHeld") \
    /* VR8: the seconds to live read 3 s before a death x10, 30 s at most, summed */ \
    X(SvLive3, "svLive3") \
    /* VR8: those readings */ \
    X(SvLive3N, "svLive3N") \
    /* VR8: the same 6 s before a death */ \
    X(SvLive6, "svLive6") \
    /* VR8: those readings */ \
    X(SvLive6N, "svLive6N") \
    /* VR8: big answers pressed */ \
    X(SvBig, "svBig") \
    /* VR8: of them with no enemy player at the bot and no hit in the 3 s after */ \
    X(SvBigIdle, "svBigIdle") \
    /* VR8: the health percent at those presses, summed */ \
    X(SvBigHealth, "svBigHealth") \
    /* VR8: other own answers pressed (no heal of a healer) */ \
    X(SvSmall, "svSmall") \
    /* VR8: losses of control over 3 s suffered */ \
    X(SvHeld, "svHeld") \
    /* VR8: of the breaks (trinket, racials) those of a hold the watch saw */ \
    X(SvBreaks, "svBreaks") \
    /* VR8: of them with nobody of the group under 6 s to live and no death of the target within the control */ \
    X(SvBreaksIdle, "svBreaksIdle") \
    /* VR8: deaths of a mate in reach */ \
    X(SvMateDeaths, "svMateDeaths") \
    /* VR8: of them with a protection of the bot ready while the mate lived under 4 s */ \
    X(SvMateReady, "svMateReady") \
    /* VR8: ms in combat beyond 35 yd or out of sight of the own healer */ \
    X(SvFarMs, "svFarMs") \
    /* VR8: the seconds to live at the big presses x10, 30 s at most, summed */ \
    X(SvBigLive, "svBigLive") \
    /* VR8: ms seated with a drink */ \
    X(SvSeatedMs, "svSeatedMs") \
    /* VR8: drinks that gave 2 % of the mana or more */ \
    X(SvDrinkPaid, "svDrinkPaid") \
    /* VR8: mana gained while seated, in tenths of a percent, summed */ \
    X(SvDrinkMana, "svDrinkMana") \
    /* VA3: ms of the bot's life in each phase of its team's fight (TeamRead.h) */ \
    X(TrOpeningMs, "trOpeningMs") \
    X(TrEvenMs, "trEvenMs") \
    X(TrPushMs, "trPushMs") \
    X(TrHoldMs, "trHoldMs") \
    /* VA3: pushes begun; with an enemy's death (not the one that ends the match); ended without; own deaths \
       within 10 s of those */ \
    X(TrPushes, "trPushes") \
    X(TrPushKills, "trPushKills") \
    X(TrPushFails, "trPushFails") \
    X(TrPushPrice, "trPushPrice") \
    /* VA3: readings compared with a mate's while both were free, and those that agreed */ \
    X(TrPairs, "trPairs") \
    X(TrSame, "trSame") \
    /* VA16: ms with a window open (WindowRules.h); windows begun; with the victim's death (not the one that ends the \
       match); ms with the healer to shut out held, and with the bot on the victim */ \
    X(TrWindowMs, "trWindowMs") \
    X(TrWindows, "trWindows") \
    X(TrWindowKills, "trWindowKills") \
    X(TrWindowHeldMs, "trWindowHeldMs") \
    X(TrWindowOnMs, "trWindowOnMs") \
    /* VA16: readings compared with a mate's while one of the two had a window open, and those on the same victim */ \
    X(TrWindowPairs, "trWindowPairs") \
    X(TrWindowSame, "trWindowSame")

enum class TacticCounter : uint8
{
#define PVPTEST_TACTIC_ENUM(name, key) name,
    PVPTEST_TACTIC_COUNTERS(PVPTEST_TACTIC_ENUM)
#undef PVPTEST_TACTIC_ENUM
    Count
};

constexpr uint32 PVPTEST_TACTIC_COUNT = static_cast<uint32>(TacticCounter::Count);

constexpr std::array<char const*, PVPTEST_TACTIC_COUNT> PVPTEST_TACTIC_NAMES = {
#define PVPTEST_TACTIC_NAME(name, key) key,
    PVPTEST_TACTIC_COUNTERS(PVPTEST_TACTIC_NAME)
#undef PVPTEST_TACTIC_NAME
};
// clang-format on

// The executed actions of the notice categories, in the order of PlayerbotAI.h's SkillNoticeCounters
constexpr uint32 PVPTEST_NOTICE_CATEGORY_COUNT = 6;

// PvP survival VR8: what SurvivalWatch remembers of the last seconds of a bot in a counted match
struct PvpTestSurvivalState
{
    static constexpr uint32 SAMPLE_MS = 250;
    static constexpr uint32 SAMPLES = 28;  // 7 s
    static constexpr uint32 MATES = 4;

    struct Mate
    {
        uint64 guid = 0;
        uint32 readyMs = 0;  // since when a protection was ready for it in danger; 0: not
        bool alive = false;
    };

    uint32 lastMs = 0;
    std::array<float, SAMPLES> liveS{};
    uint32 count = 0;       // samples since the bot last stood up
    uint32 readySince = 0;  // since when an own answer was due and ready; 0: not
    uint32 readySpell = 0;  // and the tool
    uint32 heldSpell = 0;   // the loss of control on the bot
    uint32 heldSince = 0;
    float heldLeftS = 0.0f;
    bool heldCounted = false;
    bool breakerReady = false;
    float leastS = 0.0f;  // the shortest life of the group at the last sample
    uint32 bigMs = 0;     // a big press whose next 3 s are watched
    uint32 bigSpell = 0;
    bool bigNeeded = false;
    uint64 breakTarget = 0;  // a break with nobody in danger: its target, until the control would have ended
    uint32 breakUntil = 0;
    bool seated = false;  // it drinks
    bool drinkPaid = false;
    uint32 mana = 0;      // at the last seated sample
    uint32 manaGain = 0;  // of this drink
    bool dead = false;
    std::array<Mate, MATES> mates{};
};

// One bot's counters while a harness match runs: made by PlayerbotAI::SetPvpTestCounting(true), zeroed at each start
// and kept until logout, so a bot that never counts carries only the pointer. Read through
// PlayerbotAI::GetPvpTestCounters.
struct PvpTestCounterBlock
{
    std::array<uint32, PVPTEST_NOTICE_CATEGORY_COUNT> Executed{};
    PvpTestCcCounters Cc;
    std::array<uint32, PVPTEST_TACTIC_COUNT> Tactics{};
    PvpTestSurvivalState Survival;
    // VT6: each death, and the health and mana the arena's end read before it refilled the living
    std::vector<PvpTestRecordRules::DeathStamp> Died;
    PvpTestRecordRules::EndState End;
    // A priest in Spirit of Redemption: the death is noted, the one at the form's end is not a second death
    bool SpiritForm = false;
    // VT7: the chances a tactic had, by kind (Occasion.h)
    Occasion::State Occasions;
};

#endif
