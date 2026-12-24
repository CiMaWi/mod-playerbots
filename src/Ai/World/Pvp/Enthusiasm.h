/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ENTHUSIASM_H
#define _PLAYERBOT_ENTHUSIASM_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>

#include "WorldPvpConfig.h"

// The enthusiasm of world PvP (WP22): one value per bot on a scale of 0..max that recovers while the bot is not
// engaged and drains while it is, a few one-off edits, the join and flee thresholds it is compared with, the local
// balance and the bans. Pure functions of what the caller passes (traits as -1..+1, colours, flags, times in ms);
// no Player, no globals, no allocation, O(1) except LocalBalance (O(n) over the caller's list). The modifier table
// lists every number by row. Header-only so tests/enthusiasm-selftest.cpp checks the same code the server runs.
namespace WorldPvp
{
// --- Colours ---

enum class Colour : uint8_t
{
    Grey,
    Green,
    Yellow,
    Orange,
    Red
};

constexpr std::array<char const*, 5> COLOUR_WORDS = {"grey", "green", "yellow", "orange", "red"};

constexpr char const* Word(Colour value) { return COLOUR_WORDS[static_cast<size_t>(value)]; }

// The core's grey level (Acore::XP::GetGrayLevel, Formulas.h)
constexpr int GreyLevel(int level)
{
    if (level <= 5)
        return 0;
    if (level <= 39)
        return level - 5 - level / 10;
    if (level <= 59)
        return level - 1 - level / 5;
    return level - 9;
}

// The colour of a target of `targetLevel` to a player of `level`, as the core's Acore::XP::GetColorCode gives it
constexpr Colour ColourOf(uint32_t level, uint32_t targetLevel)
{
    int const own = static_cast<int>(level);
    int const other = static_cast<int>(targetLevel);
    if (other >= own + 5)
        return Colour::Red;
    if (other >= own + 3)
        return Colour::Orange;
    if (other >= own - 2)
        return Colour::Yellow;
    if (other > GreyLevel(own))
        return Colour::Green;
    return Colour::Grey;
}

// --- Values ---

constexpr double RATE_MINUTE_MS = 60.0 * 1000.0;
constexpr double RATE_HOUR_MS = 60.0 * RATE_MINUTE_MS;
constexpr float EVEN_BALANCE = 0.5f;

// Enthusiasm's numbers (WorldPvpEnthusiasmConfig, made by FromConfig; the config's initialisers are the defaults).
// Edits and threshold terms are sizes in points; the functions give them their signs
struct EnthusiasmValues
{
    float max = 0.0f;
    float recoveryPerHour = 0.0f;
    float depletionPerMinute = 0.0f;
    float deathEdit = 0.0f;
    float deathEditConfident = 0.0f;
    float deathEditUnconfident = 0.0f;
    float startCost = 0.0f;
    float groupDeathShare = 0.0f;
    float groupDeathYards = 0.0f;
    float joinBase = 0.0f;
    float joinAggression = 0.0f;
    float joinAggressionFactor = 1.0f;
    float joinGreen = 0.0f;
    float joinFactionAttacked = 0.0f;
    float joinFactionHelpfulness = 0.0f;
    float joinGroupAttacked = 0.0f;
    float joinGraveyard = 0.0f;
    float joinGrudge = 0.0f;
    float joinObjective = 0.0f;
    float graveyardYards = 0.0f;
    float joinBalanceMax = 0.0f;
    float fleeBase = 0.0f;
    float fleeCaution = 0.0f;
    float fleeGroupHold = 0.0f;
    float groupHoldYards = 0.0f;
    float fleeLosing = 0.0f;
    float losingFrom = 0.0f;
    float losingFull = 1.0f;
    float losingPerFoe = 0.0f;
    float losingLeastHealth = 0.0f;
    float balanceYards = 0.0f;
    // A player's weight in the local balance by its level colour to the bot (index: Colour)
    std::array<float, 5> weights = {};
    float depletionFactorLead = 1.0f;
    float depletionFactorBehind = 1.0f;
    float balanceLead = 1.0f;
    float balanceBehind = 0.0f;
    // How far above its fight line a bot's value must be before it raises its PvP flag (WP59)
    float flagMargin = 0.0f;
};

inline EnthusiasmValues FromConfig(WorldPvpConfig const& config)
{
    WorldPvpEnthusiasmConfig const& zeal = config.Enthusiasm;
    EnthusiasmValues values;
    values.max = std::max(zeal.Max, 1.0f);
    values.recoveryPerHour = std::max(zeal.RecoveryPerHour, 0.0f);
    values.depletionPerMinute = std::max(zeal.DepletionPerMinute, 0.0f);
    values.deathEdit = zeal.DeathEdit;
    values.deathEditConfident = zeal.DeathEditConfident;
    values.deathEditUnconfident = zeal.DeathEditUnconfident;
    values.startCost = std::max(zeal.StartCost, 0.0f);
    values.groupDeathShare = std::clamp(zeal.GroupDeathShare, 0.0f, 1.0f);
    values.groupDeathYards = static_cast<float>(zeal.GroupDeathYards);
    values.joinBase = zeal.JoinBase;
    values.joinAggression = zeal.JoinAggression;
    values.joinAggressionFactor = std::clamp(zeal.AggressionJoinFactor, 0.0f, 1.0f);
    values.joinGreen = zeal.JoinGreen;
    values.joinFactionAttacked = zeal.JoinFactionAttacked;
    values.joinFactionHelpfulness = zeal.JoinFactionHelpfulness;
    values.joinGroupAttacked = zeal.JoinGroupAttacked;
    values.joinGraveyard = zeal.JoinGraveyard;
    values.joinGrudge = zeal.JoinGrudge;
    values.joinObjective = zeal.JoinObjective;
    values.graveyardYards = static_cast<float>(config.GraveyardYards);
    values.joinBalanceMax = zeal.JoinBalanceMax;
    values.fleeBase = zeal.FleeBase;
    values.fleeCaution = zeal.FleeCaution;
    values.fleeGroupHold = zeal.FleeGroupHold;
    values.groupHoldYards = static_cast<float>(zeal.GroupHoldYards);
    values.fleeLosing = std::max(zeal.FleeLosing, 0.0f);
    values.losingFrom = zeal.LosingFrom;
    values.losingFull = std::max(zeal.LosingFull, zeal.LosingFrom + 0.01f);
    values.losingPerFoe = zeal.LosingPerFoe;
    values.losingLeastHealth = zeal.LosingLeastHealth;
    values.balanceYards = static_cast<float>(zeal.BalanceYards);
    values.weights = {zeal.WeightGrey, zeal.WeightGreen, zeal.WeightYellow, zeal.WeightOrange, zeal.WeightRed};
    values.depletionFactorLead = std::clamp(zeal.DepletionFactorLead, 0.01f, 1.0f);
    values.depletionFactorBehind = std::max(zeal.DepletionFactorBehind, 1.0f);
    // The ends lie on either side of even, so the lean between them is defined
    values.balanceLead = std::clamp(zeal.BalanceLead, 0.51f, 1.0f);
    values.balanceBehind = std::clamp(zeal.BalanceBehind, 0.0f, 0.49f);
    values.flagMargin = std::max(config.FlagMargin, 0.0f);
    return values;
}

// --- The value ---

// A bot's enthusiasm: the value at its last change and that change's time. A read applies recovery or depletion for
// the time since; entering or leaving the engaged state and every edit settle it first. A login starts it with
// the saved value (PvpKeep.h), or with StartValue when none is saved
struct Enthusiasm
{
    double value = 0.0;
    uint32_t atMs = 0;
};

// A uniform random draw (0..UINT32_MAX, the caller's) as a value across the scale, so bots are not in step
inline double StartValue(uint32_t random, EnthusiasmValues const& values)
{
    return static_cast<double>(random) / static_cast<double>(std::numeric_limits<uint32_t>::max()) * values.max;
}

inline double RecoveryPerMs(EnthusiasmValues const& values) { return values.recoveryPerHour / RATE_HOUR_MS; }

// The depletion while engaged, times the local balance's factor (BalanceDepletionFactor)
inline double DepletionPerMs(float balanceFactor, EnthusiasmValues const& values)
{
    return values.depletionPerMinute * std::max(balanceFactor, 0.0f) / RATE_MINUTE_MS;
}

// The value at `nowMs`: one straight segment from the last change, up while not engaged, down while engaged, held
// within the scale. The segment is monotone, so reading once equals settling at every step on the way. It has one
// rate: the caller settles before `engaged` or `balanceFactor` changes (the scan's new balance included), or the new
// rate would count for the whole time since the last change. Unsigned subtraction counts across the wrap of the ms
// clock
inline double Read(Enthusiasm const& state, uint32_t nowMs, bool engaged, float balanceFactor,
                   EnthusiasmValues const& values)
{
    double const elapsed = static_cast<double>(nowMs - state.atMs);
    double const value = engaged ? state.value - DepletionPerMs(balanceFactor, values) * elapsed
                                 : state.value + RecoveryPerMs(values) * elapsed;
    return std::clamp(value, 0.0, static_cast<double>(values.max));
}

inline Enthusiasm Settle(Enthusiasm const& state, uint32_t nowMs, bool engaged, float balanceFactor,
                         EnthusiasmValues const& values)
{
    return {Read(state, nowMs, engaged, balanceFactor, values), nowMs};
}

// The longest an engaged bot takes from the scale's top to 0: at the slowest depletion, its side
// clearly leading
inline uint32_t EngagedBoundMs(EnthusiasmValues const& values)
{
    double const slowest =
        DepletionPerMs(std::min({values.depletionFactorLead, 1.0f, values.depletionFactorBehind}), values);
    if (slowest <= 0.0)
        return std::numeric_limits<uint32_t>::max();
    return static_cast<uint32_t>(std::min(std::ceil(values.max / slowest), 4.0e9));
}

// --- One-off edits ---

enum class EditCause : uint8_t
{
    None,
    Death,       // the bot's own PvP death
    GroupDeath,  // a group member's PvP death within groupDeathYards (the caller measures)
    Start,       // the bot began a fight (PaysStart)
};

constexpr std::array<char const*, 4> EDIT_CAUSE_WORDS = {"none", "death", "group_death", "start"};

constexpr char const* Word(EditCause value) { return EDIT_CAUSE_WORDS[static_cast<size_t>(value)]; }

// The death edit's size: deathEdit at confidence 0, linear to deathEditConfident at +1 and deathEditUnconfident at -1
inline float DeathEditSize(float confidence, EnthusiasmValues const& values)
{
    float const c = std::clamp(confidence, -1.0f, 1.0f);
    float const end = c >= 0.0f ? values.deathEditConfident : values.deathEditUnconfident;
    return values.deathEdit + (end - values.deathEdit) * std::fabs(c);
}

// The signed change an edit makes (before the scale's limits)
inline float Edit(EditCause cause, float confidence, EnthusiasmValues const& values)
{
    switch (cause)
    {
        case EditCause::Death:
            return -DeathEditSize(confidence, values);
        case EditCause::GroupDeath:
            return -values.groupDeathShare * DeathEditSize(confidence, values);
        case EditCause::Start:
            return -values.startCost;
        default:
            return 0.0f;
    }
}

// Settles the value at `nowMs`, then applies the edit within the scale
inline Enthusiasm Apply(Enthusiasm const& state, uint32_t nowMs, bool engaged, float balanceFactor, EditCause cause,
                        float confidence, EnthusiasmValues const& values)
{
    Enthusiasm settled = Settle(state, nowMs, engaged, balanceFactor, values);
    settled.value = std::clamp(settled.value + Edit(cause, confidence, values), 0.0, static_cast<double>(values.max));
    return settled;
}

// --- The local balance ---

// One living player within balanceYards of the bot (the bot included): its side, its level colour to the bot
// (ColourOf) and its health share 0..1
struct BalanceEntry
{
    bool ownSide = false;
    Colour colour = Colour::Yellow;
    float healthShare = 1.0f;
};

// Numbers count for more than their sum (WP69): a side of n equals is as strong as n^HEADS_EXPONENT of them. The lower
// end of what fights measured (1.6 to 1.9)
constexpr double HEADS_EXPONENT = 1.6;

// Weight.Red fits a bot of RED_LOW_LEVEL, where five levels are worth most: from there the weight goes in a line to
// RED_WEIGHT_HIGH at RED_HIGH_LEVEL and stays there
constexpr uint32_t RED_LOW_LEVEL = 19;
constexpr uint32_t RED_HIGH_LEVEL = 29;
constexpr float RED_WEIGHT_HIGH = 2.25f;

// What a player of this level colour counts for a bot of `level`
inline float WeightOf(Colour colour, uint32_t level, EnthusiasmValues const& values)
{
    float const weight = values.weights[static_cast<size_t>(colour)];
    if (colour != Colour::Red || weight <= RED_WEIGHT_HIGH)
        return weight;
    float const share = (static_cast<float>(std::clamp(level, RED_LOW_LEVEL, RED_HIGH_LEVEL)) - RED_LOW_LEVEL) /
                        (RED_HIGH_LEVEL - RED_LOW_LEVEL);
    return weight + (RED_WEIGHT_HIGH - weight) * share;
}

// The bot's side's share of both sides' strength, 0.5 when even or when nobody counts. A side's strength is
// (sum of q^(1/HEADS_EXPONENT))^HEADS_EXPONENT, q a player's weight times its health share: so one who is grey or
// nearly dead does not count as a head. `level`: the bot's
inline float LocalBalance(std::span<BalanceEntry const> entries, uint32_t level, EnthusiasmValues const& values)
{
    double own = 0.0;
    double other = 0.0;
    for (BalanceEntry const& entry : entries)
    {
        double const worth =
            static_cast<double>(WeightOf(entry.colour, level, values)) * std::clamp(entry.healthShare, 0.0f, 1.0f);
        (entry.ownSide ? own : other) += std::pow(worth, 1.0 / HEADS_EXPONENT);
    }
    own = std::pow(own, HEADS_EXPONENT);
    other = std::pow(other, HEADS_EXPONENT);
    double const total = own + other;
    return total > 0.0 ? static_cast<float>(own / total) : EVEN_BALANCE;
}

// The balance as a lean: -1 when the bot's side clearly leads (balance >= balanceLead), 0 when even, +1 when it is
// clearly behind (balance <= balanceBehind), linear between even and each end
inline float BalanceLean(float balance, EnthusiasmValues const& values)
{
    if (balance >= EVEN_BALANCE)
        return -std::min(1.0f, (balance - EVEN_BALANCE) / (values.balanceLead - EVEN_BALANCE));
    return std::min(1.0f, (EVEN_BALANCE - balance) / (EVEN_BALANCE - values.balanceBehind));
}

// The depletion's factor: 1 when even, depletionFactorLead when clearly leading, depletionFactorBehind when clearly
// behind, linear in the lean
inline float BalanceDepletionFactor(float balance, EnthusiasmValues const& values)
{
    float const lean = BalanceLean(balance, values);
    float const end = lean >= 0.0f ? values.depletionFactorBehind : values.depletionFactorLead;
    return 1.0f + (end - 1.0f) * std::fabs(lean);
}

// The join threshold's shift: -joinBalanceMax when clearly leading, 0 when even, +joinBalanceMax when clearly behind
inline float BalanceJoinShift(float balance, EnthusiasmValues const& values)
{
    return values.joinBalanceMax * BalanceLean(balance, values);
}

// --- Entering a fight ---

// What the bot sees of a target it could attack
struct JoinFacts
{
    float aggression = 0.0f;
    float helpfulness = 0.0f;
    Colour colour = Colour::Yellow;     // the target's level colour to the bot (ColourOf)
    bool targetAttacksFaction = false;  // attacks a player of the bot's faction, its group's members included
    bool targetAttacksGroup = false;    // attacks a member of the bot's group
    bool nearGraveyard = false;         // the bot is within graveyardYards of a graveyard or spirit healer
    bool defendsTown = false;           // the target attacks a town of the bot's side, the bot in it (WP.36)
    float balance = EVEN_BALANCE;       // LocalBalance, cached at the scan's cadence
    bool atObjective = false;           // at an outdoor PvP objective the bot wants to hold (WP66)
    bool killedBot = false;             // the target killed the bot lately, itself or its pet (WP62)
};

// Whether the target already fights the bot's side: it attacks a player of the bot's faction or a group member
inline bool FightOngoing(JoinFacts const& facts) { return facts.targetAttacksFaction || facts.targetAttacksGroup; }

// Whether the graveyard row applies: it keeps bots from camping a graveyard, not from defending a town beside one
inline bool GraveyardCounts(JoinFacts const& facts) { return facts.nearGraveyard && !facts.defendsTown; }

// Whether a creature defends the places of the bot's side against the enemy's: by the masks of its faction template,
// not by the bot's reputation, for a side's defenders are neutral to many of its players (an orc in Tarren Mill). A
// neutral town's guards have no side in their masks
constexpr bool DefendsSide(uint32_t friendlyMask, uint32_t hostileMask, uint32_t ownMask, uint32_t enemyMask)
{
    return (friendlyMask & ownMask) && !(hostileMask & ownMask) && (hostileMask & enemyMask);
}

// The threshold before the other rows: joinBase - joinAggression x aggression. When the fight is already ongoing the
// Aggression term counts at joinAggressionFactor of its size
inline float JoinBaseThreshold(float aggression, bool ongoing, EnthusiasmValues const& values)
{
    float const term = values.joinAggression * (ongoing ? values.joinAggressionFactor : 1.0f);
    return values.joinBase - term * std::clamp(aggression, -1.0f, 1.0f);
}

// The sum of the join rows, not held to the scale (above max: the bot never joins). Starting a fight: Aggression
// alone putting the threshold at the scale's top makes the most peaceable bot one that never starts, and no other row
// lowers it then. Joining one (FightOngoing): the weakened Aggression term lets that bot join, above all its group
inline float JoinThreshold(JoinFacts const& facts, EnthusiasmValues const& values)
{
    bool const ongoing = FightOngoing(facts);
    float const base = JoinBaseThreshold(facts.aggression, ongoing, values);
    if (!ongoing && base >= values.max)
        return base;
    float threshold = base;
    if (facts.colour == Colour::Green)
        threshold += values.joinGreen;
    if (facts.targetAttacksFaction)
    {
        // Up to joinFactionHelpfulness more, from none for the least helpful bot to all of it for the most helpful
        float const helpful = (std::clamp(facts.helpfulness, -1.0f, 1.0f) + 1.0f) * 0.5f;
        threshold -= values.joinFactionAttacked + values.joinFactionHelpfulness * helpful;
    }
    if (facts.targetAttacksGroup)
        threshold -= values.joinGroupAttacked;
    if (GraveyardCounts(facts))
        threshold += values.joinGraveyard;
    if (facts.killedBot)
        threshold -= values.joinGrudge;
    if (facts.atObjective)
        threshold -= values.joinObjective;
    return threshold + BalanceJoinShift(facts.balance, values);
}

// The lowest join threshold a bot of these traits could have, joining or starting: below it the bot skips the
// enemy-player scan
inline float LowestJoinThreshold(float aggression, float helpfulness, EnthusiasmValues const& values,
                                 bool atObjective = false, bool knowsKiller = false)
{
    JoinFacts facts;
    facts.atObjective = atObjective;
    facts.killedBot = knowsKiller;
    facts.aggression = aggression;
    facts.helpfulness = helpfulness;
    facts.balance = 1.0f;
    float const starting = JoinThreshold(facts, values);
    facts.targetAttacksFaction = true;
    facts.targetAttacksGroup = true;
    return std::min(starting, JoinThreshold(facts, values));
}

inline bool MayJoin(double value, float joinThreshold) { return value > joinThreshold; }

// --- Leaving a fight ---

struct FleeFacts
{
    float caution = 0.0f;
    bool groupMemberEngaged = false;  // a living member of the bot's group within groupHoldYards is engaged
    float losing = 0.0f;              // LosingShare
};

// How a fight goes, as the bot sees it
struct FightCourse
{
    float ownHealth = 1.0f;  // shares 0..1
    float foeHealth = 1.0f;  // the nearest attacker's
    uint32_t attackers = 0;  // the enemy players attacking the bot
    uint32_t allies = 0;     // the players near that stand with it (StandsWith)
    bool wayOut = false;     // it has a spell ready that would carry it away (FlightToolRules.h)
    bool getsAway = false;   // from everybody who attacks it, as they stand now (FleeRules::GetsAway)
};

// More attack the bot than stand on its side
inline bool Outnumbered(FightCourse const& course) { return course.attackers > 1 + course.allies; }

// Whether a bot that leaves now has a real chance to live. Without one it fights on: of the bots that run from one who
// is as fast and free to follow fewer live than of those that go on (open-world fights VW.28)
inline bool HasChance(FightCourse const& course)
{
    return course.attackers < 1 || course.getsAway || course.wayOut || Outnumbered(course);
}

// Whether a living player of the bot's side makes up for an attacker: one of its group, or any with its PvP flag up,
// within groupHoldYards and no grey one. Whoever stands there counts, not only who struck a blow: at a skirmish's first
// hit nobody has
inline bool StandsWith(Colour colour, float yards, bool flagged, bool grouped, EnthusiasmValues const& values)
{
    return (flagged || grouped) && colour != Colour::Grey && yards <= values.groupHoldYards;
}

// How surely the bot is losing a fight that it had better leave: 0 while it goes on, 1 when it is as good as lost. From
// staged fights (PLAN 3.5): behind by losingFull one on one a bot wins one of six. Running then saves two of three that
// would have died when it has a chance to get away, and no more than it costs in wins when it has none. Alone against
// two nobody wins, so anybody runs. Beside an ally that matches the attackers it fights on: running cost as many kills
// as it saved deaths, and left a living ally alone
inline float LosingShare(FightCourse const& course, EnthusiasmValues const& values)
{
    if (course.attackers < 1 || course.ownHealth < values.losingLeastHealth ||
        (!Outnumbered(course) && (course.allies != 0 || !HasChance(course))))
        return 0.0f;
    float const more = Outnumbered(course) ? static_cast<float>(course.attackers - 1 - course.allies) : 0.0f;
    float const behind = course.foeHealth - course.ownHealth + values.losingPerFoe * more;
    return std::clamp((behind - values.losingFrom) / (values.losingFull - values.losingFrom), 0.0f, 1.0f);
}

// The losing term at a share of 1: whole for a bot of middling Caution or more, none for the most daring
inline float LosingShift(float caution, EnthusiasmValues const& values)
{
    return values.fleeLosing * std::clamp(1.0f + caution, 0.0f, 1.0f);
}

// fleeBase + fleeCaution x caution, fleeGroupHold lower while a group member is engaged, up to LosingShift higher while
// the bot is losing; below 0 the bot never flees
inline float FleeThreshold(FleeFacts const& facts, EnthusiasmValues const& values)
{
    float const hold = facts.groupMemberEngaged ? values.fleeGroupHold : 0.0f;
    return values.fleeBase + values.fleeCaution * std::clamp(facts.caution, -1.0f, 1.0f) - hold +
           LosingShift(facts.caution, values) * std::clamp(facts.losing, 0.0f, 1.0f);
}

inline bool MustLeave(double value, float fleeThreshold) { return value < fleeThreshold; }

// --- The entering check ---

// The target a bot entered on stays its scan's target this long (it closes in and attacks within it)
constexpr uint32_t PICK_MS = 20 * 1000;

// What an even fight drains while one pick lasts (6.67 points at the defaults): the margin entering keeps above the
// flee threshold
inline double EnterMargin(EnthusiasmValues const& values)
{
    return DepletionPerMs(BalanceDepletionFactor(EVEN_BALANCE, values), values) * PICK_MS;
}

// The lowest value that enters beside a flee threshold: the threshold plus EnterMargin, so a bot enters no fight it
// would leave before its pick ends. A bot that left a hair below its threshold recovers past it within seconds, and
// where its join threshold lies lower (its side leads) it would enter, drain for a second and leave again (wp-leave
// run 3: four times in 13 s); now it needs the margin's recovery first (27 min at the defaults). Under a threshold
// of 0 or below there is no floor: that bot never leaves (the value stops at 0, MustLeave is strict)
inline double EnterFloor(float fleeThreshold, EnthusiasmValues const& values)
{
    return fleeThreshold > 0.0f ? fleeThreshold + EnterMargin(values) : 0.0;
}

// The bot's fight line (WP59, PLAN 3.9): the value above which it would fight at all, from its traits alone. The higher
// of the base threshold of a start and the entering floor of its plain flee threshold (no group member engaged). At
// the scale's top or above no value passes it, so that bot never raises its flag
inline float FightLine(float aggression, float fleeThreshold, EnthusiasmValues const& values)
{
    return std::max(JoinBaseThreshold(aggression, false, values),
                    static_cast<float>(EnterFloor(fleeThreshold, values)));
}

// Starting costs enthusiasm (WP34): a pick that begins a fight (not a join) while the bot is not engaged costs
// startCost at once (EditCause::Start). Joining, being attacked and a new pick while engaged cost nothing
constexpr bool PaysStart(bool starting, bool engaged) { return starting && !engaged; }

// A bot enters a fight only above its join threshold and at or above its flee threshold's floor (EnterFloor). A start
// it pays for needs the floor after the cost, so it does not start and leave at once; the join threshold is compared
// with the value before the cost. The plan says "above the entering floor": read as the floor's own test (at or
// above), one rule for starts and joins
inline bool Enters(double value, float joinThreshold, float fleeThreshold, EnthusiasmValues const& values,
                   bool paysStart = false)
{
    double const cost = paysStart ? static_cast<double>(values.startCost) : 0.0;
    return MayJoin(value, joinThreshold) && value - cost >= EnterFloor(fleeThreshold, values);
}

// --- Bans ---

enum class BanReason : uint8_t
{
    None,
    Red,             // the target is red to the bot
    Grey,            // grey, and it attacks no player of the bot's faction
    ProhibitedZone,  // PvpProhibitedZoneIds
    Transport,       // the bot is on a transport
    Instance,        // a dungeon, battleground or arena
    RealMaster,      // the bot has a real master and the target is not in its master's fight
    Company,         // a start by a bot in a person's group (WP59)
    Unwilling,       // a start by a bot whose flag is not up by its own choice (WP59)
};

constexpr std::array<char const*, 9> BAN_WORDS = {"none",     "red",         "grey",    "prohibited_zone", "transport",
                                                  "instance", "real_master", "company", "unwilling"};

constexpr char const* Word(BanReason value) { return BAN_WORDS[static_cast<size_t>(value)]; }

struct BanFacts
{
    Colour colour = Colour::Yellow;  // the target's level colour to the bot
    bool targetAttacksFaction = false;
    bool prohibitedZone = false;
    bool onTransport = false;
    bool inInstance = false;
    bool realMaster = false;
    bool mastersFight = false;  // the target fights the bot's real master
    // The bot's choice (WP59); company and unwilling stay false while the switch is off
    bool starts = false;     // no join (FightOngoing): attacking the target begins a fight
    bool company = false;    // a person is in the bot's group
    bool unwilling = false;  // the bot's own flag is not up by its choice
};

// The first ban on choosing this target, or None
inline BanReason Banned(BanFacts const& facts)
{
    if (facts.colour == Colour::Red)
        return BanReason::Red;
    if (facts.colour == Colour::Grey && !facts.targetAttacksFaction)
        return BanReason::Grey;
    if (facts.prohibitedZone)
        return BanReason::ProhibitedZone;
    if (facts.onTransport)
        return BanReason::Transport;
    if (facts.inInstance)
        return BanReason::Instance;
    if (facts.realMaster && !facts.mastersFight)
        return BanReason::RealMaster;
    if (facts.starts && facts.company)
        return BanReason::Company;
    if (facts.starts && facts.unwilling)
        return BanReason::Unwilling;
    return BanReason::None;
}

// --- The modifier table ---

enum class ModifierCategory : uint8_t
{
    Recovery,
    Depletion,
    JoinThreshold,
    FleeThreshold,
    OneOffEdit,
    Never,
    Start
};

constexpr std::array<char const*, 7> MODIFIER_CATEGORY_WORDS = {
    "recovery", "depletion", "join_threshold", "flee_threshold", "edit", "never", "start"};

constexpr char const* Word(ModifierCategory value) { return MODIFIER_CATEGORY_WORDS[static_cast<size_t>(value)]; }

// Rate: points per hour (recovery) or per minute (depletion); Shift: points added to a threshold; Factor: multiplies
// the depletion; Edit: points added to the value once; Ban: the target is never chosen; Need: a start without it is
// refused
enum class ModifierForm : uint8_t
{
    Rate,
    Shift,
    Factor,
    Edit,
    Ban,
    Need
};

constexpr std::array<char const*, 6> MODIFIER_FORM_WORDS = {"rate", "shift", "factor", "edit", "ban", "need"};

constexpr char const* Word(ModifierForm value) { return MODIFIER_FORM_WORDS[static_cast<size_t>(value)]; }

// The rows, in table order
enum class Modifier : uint8_t
{
    RecoveryRate,
    DepletionRate,
    DepletionBehind,
    DepletionLead,
    JoinBase,
    JoinAggression,
    JoinAggressionOngoing,
    JoinGreen,
    JoinFaction,
    JoinHelpfulness,
    JoinGroup,
    JoinGraveyard,
    JoinGrudge,
    JoinObjective,
    JoinBehind,
    JoinLead,
    FleeBase,
    FleeCaution,
    FleeGroupEngaged,
    FleeLosing,
    Death,
    DeathConfident,
    DeathUnconfident,
    GroupDeath,
    Start,
    BanRed,
    BanGrey,
    BanZone,
    BanTransport,
    BanInstance,
    BanRealMaster,
    BanCompany,
    StartWilling,
    Count
};

constexpr size_t MODIFIER_COUNT = static_cast<size_t>(Modifier::Count);

// A row's value is signed as it applies when the row is on: a trait row at the trait's +1, a balance row at its end
struct ModifierRow
{
    char const* name;
    ModifierCategory category;
    ModifierForm form;
    float value;
};

// Every row with its number, made from the values the functions above read (one source: the config), so the table
// stays true for a tuned server; tests/enthusiasm-selftest.cpp proves each row against the functions
inline std::array<ModifierRow, MODIFIER_COUNT> ModifierTable(EnthusiasmValues const& v)
{
    using C = ModifierCategory;
    using F = ModifierForm;
    return {{
        {"base rate, points per hour", C::Recovery, F::Rate, v.recoveryPerHour},
        {"base rate while engaged, points per minute", C::Depletion, F::Rate, v.depletionPerMinute},
        {"local balance, clearly behind", C::Depletion, F::Factor, v.depletionFactorBehind},
        {"local balance, clearly leading", C::Depletion, F::Factor, v.depletionFactorLead},
        {"base", C::JoinThreshold, F::Shift, v.joinBase},
        {"Aggression, per +1", C::JoinThreshold, F::Shift, -v.joinAggression},
        {"Aggression, per +1, target already attacks the bot's faction or group", C::JoinThreshold, F::Shift,
         -v.joinAggression * v.joinAggressionFactor},
        {"green target", C::JoinThreshold, F::Shift, v.joinGreen},
        {"target attacks a player of the bot's faction", C::JoinThreshold, F::Shift, -v.joinFactionAttacked},
        {"the same, most helpful bot (Helpfulness)", C::JoinThreshold, F::Shift, -v.joinFactionHelpfulness},
        {"target attacks a group member", C::JoinThreshold, F::Shift, -v.joinGroupAttacked},
        {"near a graveyard or spirit healer, unless it defends a town of its side", C::JoinThreshold, F::Shift,
         v.joinGraveyard},
        {"a remembered killer", C::JoinThreshold, F::Shift, -v.joinGrudge},
        {"at an objective it wants to hold", C::JoinThreshold, F::Shift, -v.joinObjective},
        {"local balance, clearly behind", C::JoinThreshold, F::Shift, v.joinBalanceMax},
        {"local balance, clearly leading", C::JoinThreshold, F::Shift, -v.joinBalanceMax},
        {"base", C::FleeThreshold, F::Shift, v.fleeBase},
        {"Caution, per +1", C::FleeThreshold, F::Shift, v.fleeCaution},
        {"a group member still engaged", C::FleeThreshold, F::Shift, -v.fleeGroupHold},
        {"the fight as good as lost", C::FleeThreshold, F::Shift, v.fleeLosing},
        {"PvP death", C::OneOffEdit, F::Edit, -v.deathEdit},
        {"PvP death, most confident bot", C::OneOffEdit, F::Edit, -v.deathEditConfident},
        {"PvP death, least confident bot", C::OneOffEdit, F::Edit, -v.deathEditUnconfident},
        {"group member's PvP death", C::OneOffEdit, F::Edit, -v.groupDeathShare * v.deathEdit},
        {"starting a fight while not engaged", C::OneOffEdit, F::Edit, -v.startCost},
        {"red as chosen target", C::Never, F::Ban, 0.0f},
        {"grey unless it attacks a player of the bot's faction", C::Never, F::Ban, 0.0f},
        {"prohibited zone", C::Never, F::Ban, 0.0f},
        {"on a transport", C::Never, F::Ban, 0.0f},
        {"in a dungeon, battleground or arena", C::Never, F::Ban, 0.0f},
        {"with a real master, outside its fight", C::Never, F::Ban, 0.0f},
        {"a start in a person's group", C::Never, F::Ban, 0.0f},
        {"the own flag raised by choice", C::Start, F::Need, 0.0f},
    }};
}
}  // namespace WorldPvp

#endif
