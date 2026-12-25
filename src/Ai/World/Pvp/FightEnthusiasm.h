/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_FIGHTENTHUSIASM_H
#define _PLAYERBOT_FIGHTENTHUSIASM_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

#include "Enthusiasm.h"
#include "NoWayRules.h"
#include "OpenedOnRules.h"
#include "PvpKeepRules.h"

// A bot's enthusiasm as its AI holds it (WP23, PlayerbotAI::enthusiasm) and the steps the glue (FightEnthusiasm.cpp)
// takes on it: who starts by the rules, the reach test, the seed, the engaged edges, the cached traits, local balance
// and group hold, the value a start counts with (WP59), the one-off edits, the pick, the entering check and the leaving
// (WP24). Player-free, so tests/fight-enthusiasm-selftest.cpp checks the same code the server runs
namespace WorldPvp
{
// The traits, the real master (RealMasterOf) and the prohibited zone are read again after this long
constexpr uint32_t ENTHUSIASM_CONTEXT_MS = 5 * 1000;
// The local balance and the graveyard's distance are read again after this long: the scan's cadence
// (EnemyPlayerValue, 1 s)
constexpr uint32_t BALANCE_REFRESH_MS = 1000;

// Where a bot is, for the choice between the rules and today's attack on sight. No master term: a bot with a real
// master is in the rules too, which ban it every target outside its master's fight (MastersFight)
struct BotPlace
{
    // IsPersistentBot(), read at each call
    bool persistent = false;
    // An open-world map (not instanceable)
    bool openWorld = false;
    bool battleground = false;
    // A PvpTest fighter (WP.6): the constraint row onsight
    bool forced = false;
};

// A persistent bot on an open-world map outside battlegrounds and arenas, unless PvpTest forces it, starts fights by
// the rules; every other bot keeps today's attack on sight
constexpr bool StartsByRules(BotPlace const& place)
{
    return place.persistent && place.openWorld && !place.battleground && !place.forced;
}

// What is known when a bot is about to take a player, or a player's pet or charm, as its target (AW44, AW.28)
struct TakeFacts
{
    // sWorld->IsPvPRealm()
    bool pvpRealm = false;
    // An open-world map (not instanceable)
    bool openWorld = false;
    bool battleground = false;
    // A duel of the bot with that player
    bool duel = false;
    // The player or the unit is in combat with the bot or its pet
    bool fightsBot = false;
    // The player or the unit is in combat with a member of the bot's group, its master included
    bool fightsGroup = false;
    // The bot's own choice allows this player (Chosen)
    bool chosen = false;
};

// On a normal realm a bot begins no fight with a player, but by its own choice (WP59): in the open world, outside a
// duel, it takes a player only who fights it or its group, or whom it has chosen. Every other case is allowed, so on a
// PvP realm nothing changes
constexpr bool MayTakePlayer(TakeFacts const& facts)
{
    return facts.pvpRealm || !facts.openWorld || facts.battleground || facts.duel || facts.fightsBot ||
           facts.fightsGroup || facts.chosen;
}

// What the bot's choice says of a player (WP59)
struct ChoiceFacts
{
    // Playerbots.WorldPvp.Enable, and the bot starts by the rules (StartsByRules)
    bool on = false;
    // The bot's flag is up by its own choice (ChoseToFight)
    bool willing = false;
    // The bot entered on this player (its pick): the start's cost may take the choice back before the first hit
    bool entered = false;
    // The player or the unit attacks a player of the bot's faction
    bool attacksFaction = false;
    // The unit is the player's pet or charm, not the player
    bool pet = false;
};

// A player the bot may choose still has to pass the entering check (MayEnter); its pet has no such check, so it is
// chosen only with its player: once the bot entered on that player
constexpr bool Chosen(ChoiceFacts const& facts)
{
    return facts.on && (facts.entered || (!facts.pet && (facts.willing || facts.attacksFaction)));
}

// Whose engaged edges are tracked (and written as PvpEnthusiasm engaged rows): the bots that start by the rules and
// PvpTest's forced fighters (onsight) in the same places, whose rows carry the pvptest tag
constexpr bool TracksEngaged(BotPlace const& place)
{
    return place.persistent && place.openWorld && !place.battleground;
}

// The target fights the bot's real master (BanFacts::mastersFight): the player its victim belongs to is that master.
// Raw guids, 0 for none (a lone bot under the realmaster constraint has a real master but no master to join)
constexpr bool MastersFight(bool realMaster, uint64_t victimSide, uint64_t master)
{
    return realMaster && victimSide != 0 && victimSide == master;
}

// The most height between a bot and an enemy player it attacks (EnemyPlayerValue; a cannon has no limit)
constexpr float REACH_HEIGHT_YARDS = 30.0f;

// Whether a bot can attack an enemy player `heightYards` above or below it, given its line of sight to it (`inSight`
// asks for it only when the height passes): the attack's own test, applied before entering, so an enemy out of reach
// is not picked (a priest picked an enemy it never attacked, WP6 stalemate-b35)
template <typename Sight>
inline bool InReach(float heightYards, Sight const& inSight)
{
    return std::fabs(heightYards) < REACH_HEIGHT_YARDS && inSight();
}

struct Point
{
    float x = 0.0f;
    float y = 0.0f;
};

// The yards to the nearest of `points` (FAR_YARDS for none)
inline float NearestYards(std::vector<Point> const& points, float x, float y)
{
    float nearest = FAR_YARDS;
    for (Point const& point : points)
        nearest = std::min(nearest, std::hypot(point.x - x, point.y - y));
    return nearest;
}

// The terms of a join threshold, as the entering row's bit mask (alt.terms, world-log.md)
enum JoinTerm : uint32_t
{
    TERM_GREEN = 1,
    TERM_FACTION = 2,
    TERM_GROUP = 4,
    TERM_GRAVEYARD = 8,
    TERM_HELPFULNESS = 16,
    TERM_BALANCE = 32,
    TERM_WEAK_AGGRESSION = 64,
    TERM_OBJECTIVE = 128,
    TERM_GRUDGE = 256,
};

// No saved pet react state (the ReactStates values are 0 to 2)
constexpr uint8_t NO_PET_REACT = 0xFF;

struct BotEnthusiasm
{
    Enthusiasm state;
    bool seeded = false;
    double seed = 0.0;
    bool seedShown = false;
    // The value came from the saved table, not from the random seed (WP60)
    bool restored = false;
    // The players who killed the bot lately (WP60)
    PvpKeep::Killers killers{};
    // The traits (-1..+1) and what follows from them alone, read at ENTHUSIASM_CONTEXT_MS
    bool contextKnown = false;
    uint32_t contextMs = 0;
    float aggression = 0.0f;
    float caution = 0.0f;
    float helpfulness = 0.0f;
    float confidence = 0.0f;
    float lowestJoin = 0.0f;  // LowestJoinThreshold
    float line = 0.0f;        // FightLine
    float flee = 0.0f;        // FleeThreshold, no group member engaged
    float fleeLowest = 0.0f;  // FleeThreshold with the group hold on: the lowest the traits allow
    float fleeNow = 0.0f;     // FleeThreshold as it holds now (groupEngaged)
    bool realMaster = false;
    bool prohibitedZone = false;
    // The bot works at an outdoor PvP objective it chose, is on its way to one or carries for it (WP66). Outdoor PvP
    // objectives set it (WOP27); no other part does
    bool atObjective = false;
    // The local balance (LocalBalance) with its factor and shift, and the graveyard row, read at BALANCE_REFRESH_MS
    bool balanceKnown = false;
    uint32_t balanceMs = 0;
    float balance = EVEN_BALANCE;
    uint32_t balanceOwn = 0;  // the players of each side it counted, for the entering row
    uint32_t balanceFoes = 0;
    float factor = 1.0f;
    float joinShift = 0.0f;
    bool nearGraveyard = false;
    // Its allies near (StandsWith), counted with the balance
    uint32_t allies = 0;
    // A living member of the bot's group within groupHoldYards is engaged (GroupMemberHolds), read at
    // BALANCE_REFRESH_MS also while the scan is skipped (a member's fight lowers the threshold the skip uses)
    bool groupKnown = false;
    uint32_t groupMs = 0;
    bool groupEngaged = false;
    // That member, or another one, is a person: the bot does not leave the person's fight (open-world fights VW8)
    bool personEngaged = false;
    // A person of the group is on the bot's map, and one of them shows its PvP flag (WP59); read with the hold
    bool personHere = false;
    bool personFlagged = false;
    // The group is a person's company, wherever that person is; read with the context
    bool personsGroup = false;
    // No start by the clock (WP59, PLAN 3.9): the lowest value since the last picture without an enemy player, that
    // picture's included. Unknown until the first such picture: a bot that logs in beside an enemy starts nothing
    bool startKnown = false;
    double startValue = 0.0;
    // The picture read last for it (Picture::builtMs)
    bool viewKnown = false;
    uint32_t viewMs = 0;
    // The enemy the bot entered on (raw guid, 0 for none) and when
    uint64_t pickGuid = 0;
    uint32_t pickMs = 0;
    // In PvP combat with an enemy player (either side's combat reference) or holding one as its victim (EngagedBy),
    // since engagedMs
    bool engaged = false;
    uint32_t engagedMs = 0;
    // The bot left the fight it is engaged in (LeavesNow), at leftMs; it clears only on the disengaged edge
    bool left = false;
    uint32_t leftMs = 0;
    // It wants to leave (Leaves) and has no chance to yet (HasChance), since wantsLeaveMs (LeavesNow)
    bool wantsLeave = false;
    uint32_t wantsLeaveMs = 0;
    // An enemy player in PvP combat with the bot has it or its pet as its victim or selected target; read with the
    // balance while engaged and at the leave edge
    bool attacked = false;
    // The pet's react state before the leave edge set it passive (SavePetReact), NO_PET_REACT for none; restored on
    // the disengaged edge (RestoredPetReact)
    uint8_t petReact = NO_PET_REACT;
    // The moment the bot is opened on (open-world fights VW12)
    OpenedOnRules::State opened;
    // The enemy players the bot has no way to (NoWayRules.h)
    NoWay::State noWay;
};

// Whether a player in PvP combat with the bot is one it fights: an enemy, or anybody where all fight all. Not its
// opponent in a duel, nor one of its own side with whom it is still in combat right after one
constexpr bool IsFoe(bool otherTeam, bool freeForAll, bool duels) { return !duels && (otherTeam || freeForAll); }

// Engaged (PLAN 3.2): on an open-world map, in PvP combat with one it fights (IsFoe) or holding an enemy player (or
// its pet) as its victim; a chase of a runner out of reach has no combat references, yet it drains the value
inline bool EngagedBy(bool openWorld, bool pvpCombat, bool holdsEnemyPlayer)
{
    return openWorld && (pvpCombat || holdsEnemyPlayer);
}

// What the group row reads of one member other than the bot (engine state only, never its AI): alive, its distance
// and whether it is engaged (PvP combat on an open-world map). A member that fled still counts until its PvP combat
// lapses or it is farther than groupHoldYards: the hold fades as members flee or die
struct GroupMember
{
    bool alive = false;
    float yards = 0.0f;
    bool engaged = false;
    bool person = false;   // IsPersonPlayer, no bot
    bool flagged = false;  // a person's visible flag (IsPvP)
    bool raid = false;     // the group is a battleground's or a battlefield's raid: nobody's company
};

inline bool GroupMemberHolds(GroupMember const& member, EnthusiasmValues const& values)
{
    return member.alive && member.engaged && member.yards <= values.groupHoldYards;
}

// The group row over all members near, and the persons on the bot's map
struct GroupHold
{
    bool engaged = false;
    bool person = false;
    bool personHere = false;
    bool personFlagged = false;

    void Add(GroupMember const& member, EnthusiasmValues const& values)
    {
        bool const holds = GroupMemberHolds(member, values);
        engaged = engaged || holds;
        person = person || (holds && member.person);
        bool const company = member.person && !member.raid;
        personHere = personHere || company;
        personFlagged = personFlagged || (company && member.flagged);
    }

    // No further member changes it
    bool Full() const { return engaged && person && personHere && personFlagged; }
};

// The flee thresholds of the cached caution and group hold
inline void SetFlee(BotEnthusiasm& bot, EnthusiasmValues const& values)
{
    FleeFacts flee;
    flee.caution = bot.caution;
    bot.flee = FleeThreshold(flee, values);
    flee.groupMemberEngaged = true;
    bot.fleeLowest = FleeThreshold(flee, values);
    bot.fleeNow = bot.groupEngaged ? bot.fleeLowest : bot.flee;
}

inline void NewGroup(BotEnthusiasm& bot, GroupHold const& hold, uint32_t nowMs, EnthusiasmValues const& values)
{
    bot.groupEngaged = hold.engaged;
    bot.personEngaged = hold.person;
    bot.personHere = hold.personHere;
    bot.personFlagged = hold.personFlagged;
    bot.groupKnown = true;
    bot.groupMs = nowMs;
    SetFlee(bot, values);
}

inline bool GroupDue(BotEnthusiasm const& bot, uint32_t nowMs)
{
    return !bot.groupKnown || nowMs - bot.groupMs >= BALANCE_REFRESH_MS;
}

// Whether the bot holds a killer at all, for the scan's lowest threshold. ReadContext drops the ended ones
inline bool KnowsKiller(BotEnthusiasm const& bot)
{
    return std::any_of(bot.killers.begin(), bot.killers.end(),
                       [](PvpKeep::Killer const& killer) { return killer.guid != 0; });
}

// The first use starts the value at a random level (StartValue of `random`, a uniform draw); later calls do nothing
inline void Seed(BotEnthusiasm& bot, uint32_t random, uint32_t nowMs, EnthusiasmValues const& values)
{
    if (bot.seeded)
        return;
    bot.seed = StartValue(random, values);
    bot.state = {bot.seed, nowMs};
    bot.seeded = true;
}

// The first use of a bot with a saved state (WP60), before Seed, which then does nothing: the saved value from now on,
// and the killers still known. A saved state without a value leaves the value to Seed
inline void Restore(BotEnthusiasm& bot, PvpKeep::Kept const& kept, uint32_t nowMs, uint32_t nowSeconds,
                    EnthusiasmValues const& values)
{
    if (bot.seeded)
        return;
    bot.killers = PvpKeep::Live(kept.killers, nowSeconds);
    std::optional<double> const start = PvpKeep::StartOf(kept, values.max);
    if (!start)
        return;
    bot.seed = *start;
    bot.state = {bot.seed, nowMs};
    bot.seeded = true;
    bot.restored = true;
}

inline double ValueAt(BotEnthusiasm const& bot, uint32_t nowMs, EnthusiasmValues const& values)
{
    return Read(bot.state, nowMs, bot.engaged, bot.factor, values);
}

// The bot is in a person's group: a person is here, or the group is a person's who is elsewhere
inline bool InCompany(BotEnthusiasm const& bot) { return bot.personHere || bot.personsGroup; }

// A new picture. Without an enemy player in it a start counts with the value from now on; with one, what a start counts
// with only falls
inline void NewView(BotEnthusiasm& bot, bool enemyInView, uint32_t nowMs, EnthusiasmValues const& values)
{
    if (enemyInView)
        return;
    bot.startKnown = true;
    bot.startValue = ValueAt(bot, nowMs, values);
}

// After every settle and edit: the value is one straight segment between two of them, so its lowest point since the
// last view without an enemy is one of these or now
inline void KeepLowest(BotEnthusiasm& bot) { bot.startValue = std::min(bot.startValue, bot.state.value); }

// The value a start counts with: the lowest since no enemy player was in view, so recovery beside an enemy starts
// nothing (PLAN 3.9: "as it was then, or as it is now if that is lower"; a fight in between lowers it for good).
// Below every threshold while it is unknown
inline double StartValueAt(BotEnthusiasm const& bot, uint32_t nowMs, EnthusiasmValues const& values)
{
    return bot.startKnown ? std::min(bot.startValue, ValueAt(bot, nowMs, values))
                          : -std::numeric_limits<double>::infinity();
}

// An engaged edge: settles the value with the old state first, then flips it. The pick holds through the engaged
// edge (WP35: a bot engaged by its held target before any combat reference exists scanned that target again in the
// same update, a second entering row and a second start cost) and ends at the disengaged edge (an open pick would be
// attacked again without a new decision). True on an edge
inline bool Observe(BotEnthusiasm& bot, bool engaged, uint32_t nowMs, EnthusiasmValues const& values)
{
    if (engaged == bot.engaged)
        return false;
    bot.state = Settle(bot.state, nowMs, bot.engaged, bot.factor, values);
    KeepLowest(bot);
    bot.engaged = engaged;
    bot.engagedMs = nowMs;
    if (!engaged)
    {
        bot.pickGuid = 0;
        bot.left = false;
        bot.wantsLeave = false;
        bot.attacked = false;
    }
    return true;
}

// A new local balance: the value is settled with the old factor up to now, then the new factor and shift hold
inline void NewBalance(BotEnthusiasm& bot, float balance, bool nearGraveyard, uint32_t nowMs,
                       EnthusiasmValues const& values)
{
    bot.state = Settle(bot.state, nowMs, bot.engaged, bot.factor, values);
    KeepLowest(bot);
    bot.balance = balance;
    bot.factor = BalanceDepletionFactor(balance, values);
    bot.joinShift = BalanceJoinShift(balance, values);
    bot.nearGraveyard = nearGraveyard;
    bot.balanceKnown = true;
    bot.balanceMs = nowMs;
}

inline void NewTraits(BotEnthusiasm& bot, float aggression, float caution, float helpfulness, float confidence,
                      uint32_t nowMs, EnthusiasmValues const& values)
{
    bot.aggression = aggression;
    bot.caution = caution;
    bot.helpfulness = helpfulness;
    bot.confidence = confidence;
    bot.lowestJoin = LowestJoinThreshold(aggression, helpfulness, values, bot.atObjective, KnowsKiller(bot));
    SetFlee(bot, values);
    bot.line = FightLine(aggression, bot.flee, values);
    bot.contextKnown = true;
    bot.contextMs = nowMs;
}

// The bot came to, left or gave up an objective it wants to hold: its lowest threshold follows at once
inline void SetObjective(BotEnthusiasm& bot, bool atObjective, EnthusiasmValues const& values)
{
    if (bot.atObjective == atObjective)
        return;
    bot.atObjective = atObjective;
    if (bot.contextKnown)
        bot.lowestJoin = LowestJoinThreshold(bot.aggression, bot.helpfulness, values, atObjective, KnowsKiller(bot));
}

// A player killed the bot (WP60): it is remembered, and the lowest threshold follows at once
inline void NoteKiller(BotEnthusiasm& bot, uint32_t guid, uint32_t nowSeconds, EnthusiasmValues const& values)
{
    PvpKeep::Remember(bot.killers, guid, nowSeconds);
    if (bot.contextKnown)
        bot.lowestJoin =
            LowestJoinThreshold(bot.aggression, bot.helpfulness, values, bot.atObjective, KnowsKiller(bot));
}

// The points by which the grudge lowers a start on the player `guid` (a guid counter), 0 for one it does not remember
inline float GrudgePoints(BotEnthusiasm const& bot, uint32_t guid, uint32_t nowSeconds, EnthusiasmValues const& values)
{
    return PvpKeep::Knows(bot.killers, guid, nowSeconds) ? values.joinGrudge : 0.0f;
}

inline bool ContextDue(BotEnthusiasm const& bot, uint32_t nowMs)
{
    return !bot.contextKnown || nowMs - bot.contextMs >= ENTHUSIASM_CONTEXT_MS;
}

inline bool BalanceDue(BotEnthusiasm const& bot, uint32_t nowMs)
{
    return !bot.balanceKnown || nowMs - bot.balanceMs >= BALANCE_REFRESH_MS;
}

// A one-off edit (Apply with the bot's confidence); the value before it
inline double EditBy(BotEnthusiasm& bot, EditCause cause, uint32_t nowMs, EnthusiasmValues const& values)
{
    double const before = ValueAt(bot, nowMs, values);
    bot.state = Apply(bot.state, nowMs, bot.engaged, bot.factor, cause, bot.confidence, values);
    KeepLowest(bot);
    return before;
}

inline bool IsPick(BotEnthusiasm const& bot, uint64_t guid, uint32_t nowMs)
{
    return guid && bot.pickGuid == guid && nowMs - bot.pickMs < PICK_MS;
}

// The bot fights players and has not left that fight, or is on its way to the enemy it entered on: the fight's rules
// move it, and nobody beside its foe holds it off (WP67a: a caster has no victim, so the bot that joins against its
// companion would keep away from it)
inline bool InOwnFight(BotEnthusiasm const& bot, uint32_t nowMs)
{
    return !bot.left && (bot.engaged || IsPick(bot, bot.pickGuid, nowMs));
}

inline void SetPick(BotEnthusiasm& bot, uint64_t guid, uint32_t nowMs)
{
    bot.pickGuid = guid;
    bot.pickMs = nowMs;
}

// The enemy-player scan is skipped while the value can enter nothing (not even at the lowest join threshold the
// traits allow, below the floor of the flee threshold as it holds now: the group hold is read every second whatever
// the skip)
// and no pick is open; attackers still reach the bot by its combat references
inline bool SkipsScan(BotEnthusiasm const& bot, uint32_t nowMs, EnthusiasmValues const& values)
{
    return !IsPick(bot, bot.pickGuid, nowMs) &&
           !Enters(ValueAt(bot, nowMs, values), bot.lowestJoin, bot.fleeNow, values);
}

// The flee threshold as it holds now, with the losing term. `losing`: LosingShare of the fight. The term counts for the
// leave alone: no entering floor and no fight line reads it
inline float LeaveThreshold(BotEnthusiasm const& bot, float losing, EnthusiasmValues const& values)
{
    return bot.fleeNow + LosingShift(bot.caution, values) * losing;
}

// Whether the bot wants to leave (PLAN 3.5), once per engaged episode: an engaged bot that starts by the rules, alive,
// with no real master and no person of its group fighting near (VW.9: it may leave once the person is dead, away or
// done), whose value fell below its flee threshold as it holds now (LeaveThreshold). A threshold of 0 or below never
// fires (the value stops at 0 and MustLeave is strict)
inline bool Leaves(BotEnthusiasm const& bot, double value, bool alive, bool byRules, float leaveThreshold)
{
    return alive && byRules && bot.engaged && !bot.left && !bot.realMaster && !bot.personEngaged &&
           MustLeave(value, leaveThreshold);
}

inline bool Leaves(BotEnthusiasm const& bot, double value, bool alive, bool byRules)
{
    return Leaves(bot, value, alive, byRules, bot.fleeNow);
}

// A bot that left a fight it was losing has had enough of it: its value is no more than its plain flee threshold then,
// as after a leave by the drain, so it enters no fight again before it has recovered (EnterFloor)
inline void SettleLeave(BotEnthusiasm& bot, double value, uint32_t nowMs)
{
    bot.state = {std::min(value, std::max(0.0, static_cast<double>(bot.fleeNow))), nowMs};
}

// A bot that wants to leave fights on until it has a chance to (HasChance), at most this long: then it leaves whoever
// follows it, so that a fight in which nobody gets hurt ends too
constexpr uint32_t LEAVE_WAIT_MS = 30000;

// One leave check: `wants` is Leaves, `chance` HasChance. Whether it leaves now. While it waits nothing of the leave
// happens: it keeps its target, its pet and its choice to be flagged, and holds its group's thresholds as before
inline bool LeavesNow(BotEnthusiasm& bot, bool wants, bool chance, uint32_t nowMs)
{
    if (wants && !bot.wantsLeave)
        bot.wantsLeaveMs = nowMs;
    bot.wantsLeave = wants;
    return wants && (chance || nowMs - bot.wantsLeaveMs >= LEAVE_WAIT_MS);
}

// Leaving also ends the pick: a scan while engaged opens a new one, and a pick still open when the leave clears on
// the disengaged edge would be attacked again without a new decision
inline void MarkLeft(BotEnthusiasm& bot, bool attacked, uint32_t nowMs)
{
    bot.left = true;
    bot.leftMs = nowMs;
    bot.wantsLeave = false;
    bot.attacked = attacked;
    bot.pickGuid = 0;
}

// The leave edge sets the pet passive (WP38a): its react state before (a ReactStates value) is kept until the
// disengaged edge; a second save before the restore keeps the first (the pet is passive by then)
inline void SavePetReact(BotEnthusiasm& bot, uint8_t react)
{
    if (bot.petReact == NO_PET_REACT)
        bot.petReact = react;
}

// A stance about to be set on the bot's pet (`react`: a new pet's default) waits while the bot has left its fight: the
// pet stays passive and the stance is the one given back on the disengaged edge, unless the leave saved one. The leave
// itself sets the bot off to its everyday engine, whose new-pet trigger would undo the passive in the same tick
// (wp-leave stalemate-b70: the pet fought on and held both sides in PvP combat)
inline bool PetStaysBack(BotEnthusiasm& bot, uint8_t react)
{
    if (!bot.left)
        return false;
    SavePetReact(bot, react);
    return true;
}

// The units the leave dismisses (WP38a-5): the bot's guardians (unit-type mask) other than its pet, which goes passive
// instead, and its fire totem. The other totems and a companion stay. A guardian is not called off by the pet step and
// its script may fight on without a victim (a fire elemental's nova), and its hits keep its owner in PvP combat with
// the foe: wp-leave stalemate-b70, a shaman's elemental on a death knight until its two minutes ran out. So do the
// hits of a fire totem: wp-leave chase-b35, one left behind took its owner back into the fight twice
inline bool DismissedAtLeave(bool guardian, bool pet, bool fireTotem) { return (guardian && !pet) || fireTotem; }

// The pet's react state to restore, once, after the disengaged edge (not engaged, not left); NO_PET_REACT while the
// leave holds or when none was saved
inline uint8_t RestoredPetReact(BotEnthusiasm& bot)
{
    if (bot.engaged || bot.left)
        return NO_PET_REACT;
    uint8_t const react = bot.petReact;
    bot.petReact = NO_PET_REACT;
    return react;
}

// A bot that left leaves alone every enemy player (and its pets) that does not attack it; it answers whoever does
// (a cornered bot stands and fights). The caller checks that the bot starts by the rules
inline bool LeftAloneBy(BotEnthusiasm const& bot, bool attacksBot) { return bot.left && !attacksBot; }

// Whether the bot leaves the player `guid` alone for want of a way (NoWayRules.h). A bot with a real master takes the
// targets its master gives it, as it never leaves a fight by itself either
inline bool LeftForNoWay(BotEnthusiasm const& bot, uint64_t guid, uint32_t nowMs)
{
    return !bot.realMaster && NoWay::IsLeft(bot.noWay, guid, nowMs);
}

// The flight trigger's reason: the bot left and an enemy player attacks it (FleeAttackersAction::Due then runs the
// flight to its outcome and lets a bot that stood fight on in that PvP combat)
inline bool FleesNow(BotEnthusiasm const& bot) { return bot.left && bot.attacked; }

// The join facts of a target from the cached state and what the caller sees of the target. `targetGuid`: the target's
// guid counter at `nowSeconds`, for the grudge (WP62); 0 for no player in particular
inline JoinFacts FactsFor(BotEnthusiasm const& bot, Colour colour, bool targetAttacksFaction, bool targetAttacksGroup,
                          uint32_t targetGuid = 0, uint32_t nowSeconds = 0)
{
    JoinFacts facts;
    facts.aggression = bot.aggression;
    facts.helpfulness = bot.helpfulness;
    facts.colour = colour;
    facts.targetAttacksGroup = targetAttacksGroup;
    facts.targetAttacksFaction = targetAttacksFaction || targetAttacksGroup;
    facts.nearGraveyard = bot.nearGraveyard;
    facts.balance = bot.balance;
    facts.atObjective = bot.atObjective;
    facts.killedBot = PvpKeep::Knows(bot.killers, targetGuid, nowSeconds);
    return facts;
}

// Whether a pick on a target of these facts is a start the bot pays for (PaysStart): not a join, the bot not engaged
inline bool PaysStart(BotEnthusiasm const& bot, JoinFacts const& facts)
{
    return PaysStart(!FightOngoing(facts), bot.engaged);
}

// The entering check of one enemy (the glue's Evaluate): the bans, the join threshold and whether the bot enters
struct Entering
{
    bool enters = false;
    bool pays = false;  // a start the bot pays for (PaysStart)
    BanReason ban = BanReason::None;
    JoinFacts facts;
    float join = 0.0f;
    double value = 0.0;
};

// The entering check of an enemy no ban holds (PLAN 3.3), from entering.facts. `choice`: the switch is on, so a start
// counts with StartValueAt; a join always counts with the value now
inline void Judge(Entering& entering, BotEnthusiasm const& bot, uint32_t nowMs, bool choice,
                  EnthusiasmValues const& values)
{
    bool const starts = !FightOngoing(entering.facts);
    entering.join = JoinThreshold(entering.facts, values);
    entering.value = ValueAt(bot, nowMs, values);
    entering.pays = PaysStart(bot, entering.facts);
    entering.enters = Enters(choice && starts ? StartValueAt(bot, nowMs, values) : entering.value, entering.join,
                             bot.fleeNow, values, entering.pays);
}

// Reading the enemy-player target (MayEnter, WP39): an open pick on `guid`, else what the entering check `evaluate`
// says (run only then). The state is const: a read makes no pick, writes no row and charges nothing
template <typename Evaluate>
bool ReadsEnter(BotEnthusiasm const& bot, uint64_t guid, uint32_t nowMs, Evaluate&& evaluate)
{
    return IsPick(bot, guid, nowMs) || evaluate().enters;
}

// What the attack's note did (NotePick)
struct PickNote
{
    bool enters = false;   // the bot attacks
    bool opened = false;   // a new pick: its fight_start or fight_join row follows (of `entering`)
    bool charged = false;  // the start cost was paid; `before`: the value before it
    double before = 0.0;
    Entering entering;
};

// The attack's note (AttackEnemyPlayerAction, WP39): an open pick on `guid` holds (no row, no cost, no check); a new
// one the entering check `evaluate` allows opens for PICK_MS, and a start the bot pays for charges the start cost
template <typename Evaluate>
PickNote NotePick(BotEnthusiasm& bot, uint64_t guid, uint32_t nowMs, EnthusiasmValues const& values,
                  Evaluate&& evaluate)
{
    PickNote note;
    if (IsPick(bot, guid, nowMs))
    {
        note.enters = true;
        return note;
    }
    note.entering = evaluate();
    if (!note.entering.enters)
        return note;
    note.enters = true;
    note.opened = true;
    SetPick(bot, guid, nowMs);
    if (note.entering.pays)
    {
        note.charged = true;
        note.before = EditBy(bot, EditCause::Start, nowMs, values);
    }
    return note;
}

// The rows JoinThreshold applied to these facts (JoinTerm bits); none when Aggression alone puts a start at the top
inline uint32_t JoinTerms(JoinFacts const& facts, EnthusiasmValues const& values)
{
    bool const ongoing = FightOngoing(facts);
    if (!ongoing && JoinBaseThreshold(facts.aggression, false, values) >= values.max)
        return 0;
    uint32_t terms = 0;
    if (facts.colour == Colour::Green && values.joinGreen != 0.0f)
        terms |= TERM_GREEN;
    if (facts.targetAttacksFaction)
    {
        terms |= TERM_FACTION;
        if (facts.helpfulness > -1.0f && values.joinFactionHelpfulness != 0.0f)
            terms |= TERM_HELPFULNESS;
    }
    if (facts.targetAttacksGroup)
        terms |= TERM_GROUP;
    if (GraveyardCounts(facts) && values.joinGraveyard != 0.0f)
        terms |= TERM_GRAVEYARD;
    if (facts.atObjective && values.joinObjective != 0.0f)
        terms |= TERM_OBJECTIVE;
    if (facts.killedBot && values.joinGrudge != 0.0f)
        terms |= TERM_GRUDGE;
    if (BalanceJoinShift(facts.balance, values) != 0.0f)
        terms |= TERM_BALANCE;
    if (ongoing && facts.aggression != 0.0f && values.joinAggressionFactor != 1.0f)
        terms |= TERM_WEAK_AGGRESSION;
    return terms;
}

// The values built once per config load (WorldPvp.h PublishConfigValues) from one WorldPvpConfig, immutable after
struct ConfigValues
{
    EnthusiasmValues enthusiasm;

    explicit ConfigValues(WorldPvpConfig const& config) : enthusiasm(FromConfig(config)) {}
};
}  // namespace WorldPvp

#endif
