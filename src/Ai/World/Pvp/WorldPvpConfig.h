/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_WORLDPVPCONFIG_H
#define _PLAYERBOT_WORLDPVPCONFIG_H

#include <cstdint>

// The numbers of world PvP for persistent bots in the open world (Playerbots.WorldPvp.*), read once at config load
// (PlayerbotAIConfig::WorldPvp); the initial values are the defaults, conf.dist documents them. Player-free (the
// selftests include it).

// Enthusiasm (WP22, read; Enthusiasm.h; WP23/WP24 decide by it): starting values the nights tune. Points are on the
// scale 0..Max; edits and threshold terms are sizes, Enthusiasm.h gives them their signs
struct WorldPvpEnthusiasmConfig
{
    float Max = 100.0f;
    // Points per hour of play while not engaged, per minute while engaged (times the local balance's factor)
    float RecoveryPerHour = 15.0f;
    float DepletionPerMinute = 20.0f;
    // A PvP death costs DeathEdit at confidence 0, DeathEditConfident at +1, DeathEditUnconfident at -1; a group
    // member's PvP death within GroupDeathYards costs GroupDeathShare of the bot's own death edit
    float DeathEdit = 50.0f;
    float DeathEditConfident = 25.0f;
    float DeathEditUnconfident = 75.0f;
    uint32_t GroupDeathYards = 60;
    float GroupDeathShare = 0.3f;
    // Starting costs enthusiasm (WP34): a pick that begins a fight (not a join) while the bot is not engaged costs
    // StartCost at once
    float StartCost = 5.0f;
    // Join threshold: JoinBase - JoinAggression x aggression; +JoinGreen for a green target; -JoinFactionAttacked and
    // up to -JoinFactionHelpfulness more by the bot's zeal for its faction (LC.47: the helpfulness trait is gone, the
    // option keeps its name) when the target attacks a player of the bot's faction;
    // -JoinGroupAttacked when it attacks a group member; +JoinGraveyard within GraveyardYards of a graveyard;
    // -JoinObjective at an outdoor PvP objective the bot wants to hold; -JoinGrudge for a target that killed the bot
    // in the last four hours;
    // -JoinBalanceMax..+JoinBalanceMax by the local balance. When the target already attacks a player of the bot's
    // faction or a group member, the Aggression term counts at AggressionJoinFactor of its size (0..1)
    float JoinBase = 60.0f;
    float JoinAggression = 40.0f;
    float AggressionJoinFactor = 0.25f;
    float JoinGreen = 20.0f;
    float JoinFactionAttacked = 30.0f;
    float JoinFactionHelpfulness = 15.0f;
    float JoinGroupAttacked = 50.0f;
    float JoinGraveyard = 40.0f;
    float JoinGrudge = 20.0f;
    float JoinObjective = 20.0f;
    float JoinBalanceMax = 30.0f;
    // Flee threshold: FleeBase + FleeCaution x caution, FleeGroupHold lower while a living group member within
    // GroupHoldYards is engaged
    float FleeBase = 15.0f;
    float FleeCaution = 20.0f;
    float FleeGroupHold = 15.0f;
    uint32_t GroupHoldYards = 40;
    // A fight that is being lost raises the flee threshold by up to FleeLosing (none of it for the most daring bot).
    // How far behind the bot is: the nearest attacker's health share less its own, plus LosingPerFoe for each attacker
    // beyond its side's number. The term sets in at LosingFrom and is whole at LosingFull. One on one it is for a bot
    // alone, with a spell ready that would carry it away; the others fight on, as does one below LosingLeastHealth of
    // its own health: running would help it no more
    float FleeLosing = 90.0f;
    float LosingFrom = 0.25f;
    float LosingFull = 0.35f;
    float LosingPerFoe = 0.5f;
    float LosingLeastHealth = 0.15f;
    // The local balance: living players within BalanceYards, weighted by level colour to the bot times health share;
    // the bot's side clearly leads at a share of BalanceLead or more and is clearly behind at BalanceBehind or less,
    // where the depletion factor reaches DepletionFactorLead and DepletionFactorBehind (1 when even)
    uint32_t BalanceYards = 40;
    float WeightGrey = 0.25f;
    float WeightGreen = 0.5f;
    float WeightYellow = 1.0f;
    float WeightOrange = 2.0f;
    float WeightRed = 4.0f;
    float DepletionFactorLead = 0.5f;
    float DepletionFactorBehind = 3.0f;
    float BalanceLead = 0.75f;
    float BalanceBehind = 0.25f;
};

struct WorldPvpConfig
{
    // Off: no reason raises a persistent bot's PvP flag, the realm type sets it as before (WP58, PvpFlag.h), and a
    // fight needs no choice of the bot (WP59)
    bool Enable = true;
    // A bot raises its flag when its enthusiasm is this many points above its fight line (FightLine, WP59): the one
    // dial of how many bots are flagged
    float FlagMargin = 0.0f;

    // An enemy player within ScanYards is one the bot may enter a fight on; within GraveyardYards of a graveyard the
    // join threshold's graveyard term applies
    uint32_t ScanYards = 40;
    uint32_t GraveyardYards = 80;

    // --- Enthusiasm (WP22, read; WP23/WP24 decide by it) ---
    WorldPvpEnthusiasmConfig Enthusiasm;
};

template <typename Struct>
struct ConfigFamily;

// The config table families (WorldPvpConfig.cpp): the top keys, then Enthusiasm.*
extern ConfigFamily<WorldPvpConfig> const WorldPvpFamily;
extern ConfigFamily<WorldPvpEnthusiasmConfig> const WorldPvpEnthusiasmFamily;

// The one instance (WorldPvpConfig.cpp), filled by the config walk. Only PlayerbotAIConfig's constructor calls this:
// readers use sPlayerbotAIConfig.WorldPvp.
WorldPvpConfig& WorldPvpConfigStorage();

namespace WorldPvp
{
// The yards of "nothing there" (no graveyard on a map)
constexpr float FAR_YARDS = 1.0e9f;
}  // namespace WorldPvp

#endif
