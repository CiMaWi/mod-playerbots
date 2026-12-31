/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_CRAFTLINETYPES_H
#define _PLAYERBOT_CRAFTLINETYPES_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

// The types of a lagging line's town run that both its rules (ErrandRules.h) and the bot's memory (BankMailState.h)
// hold
namespace WorldTravel
{
// Economy EC15a (EC.12): a reagent of a lagging line's next craft and where a town run gets its units: the bags, the
// bank, the mail, the house within the buy line's ceiling, a supply vendor (Materials::Kind::Bought)
struct CraftReagent
{
    uint32_t Item = 0;
    uint32_t PerCast = 0;
    uint32_t Bags = 0;
    uint32_t Bank = 0;          // the run withdraws them before the craft
    uint32_t Mail = 0;          // waiting in the mail: taken before the craft
    uint32_t HouseUnits = 0;    // listed within the buy line's ceiling
    uint32_t HouseCopper = 0;   // a listed unit's price, at most that ceiling
    uint32_t VendorCopper = 0;  // a supply vendor's price a unit; 0 = no vendor sells it
    // Economy ED5d: the item is a herb the run mills for the reagent the craft takes: PerCast counts that pigment, all
    // other units are herbs. Takes 0 = the craft takes the item itself
    uint32_t Pigment = 0;
    uint32_t Takes = 0;   // herbs a milling cast uses
    double Yields = 0.0;  // pigments it is expected to give
};

// Economy ED5c: the units a town run needs of a reagent for its casts. The plan counts this number, the visit buys it
// and the claim keeps it from the sale
inline uint32_t RunUnits(uint32_t casts, uint32_t perCast)
{
    return static_cast<uint32_t>(std::min<uint64_t>(static_cast<uint64_t>(casts) * perCast, UINT32_MAX));
}

// Economy ED5d: a yield's sum may miss a whole number by a rounding error
constexpr double YIELD_SLACK = 1e-6;

// The milling casts that give the pigments of `casts` casts
inline uint32_t MillCasts(CraftReagent const& herb, uint32_t casts)
{
    double const mills = std::ceil(static_cast<double>(casts) * herb.PerCast / herb.Yields - YIELD_SLACK);
    return static_cast<uint32_t>(std::min(mills, static_cast<double>(UINT32_MAX)));
}

// The pigments `units` herbs are expected to give
inline uint32_t MillGives(CraftReagent const& herb, uint64_t units)
{
    double const pigments = std::floor(static_cast<double>(units / herb.Takes) * herb.Yields + YIELD_SLACK);
    return static_cast<uint32_t>(std::min(pigments, static_cast<double>(UINT32_MAX)));
}

// The units of a line's reagent for `casts` casts: a herb's are those the run mills
inline uint32_t RunUnits(uint32_t casts, CraftReagent const& reagent)
{
    return reagent.Takes ? RunUnits(MillCasts(reagent, casts), reagent.Takes) : RunUnits(casts, reagent.PerCast);
}

// The units of an entry the run keeps from the sale; `perCast` what a cast takes of it, `herb` the run's herb (Takes 0
// = none), claimed until it was milled
inline uint32_t RunKeeps(uint32_t casts, uint32_t entry, uint32_t perCast, CraftReagent const& herb, bool milled)
{
    if (herb.Takes && entry == herb.Item)
        return milled ? 0 : RunUnits(casts, herb);
    return RunUnits(casts, perCast);
}

// The units of an entry the run buys: what it keeps, but no pigment it mills, so a house without that pigment does not
// cut its casts
inline uint32_t RunBuys(uint32_t casts, uint32_t entry, uint32_t perCast, CraftReagent const& herb, bool milled)
{
    return herb.Takes && entry == herb.Pigment ? 0 : RunKeeps(casts, entry, perCast, herb, milled);
}

// Economy ED5a: a town run that makes a part of the path's next craft; For 0 = it makes the next craft itself
struct CraftPart
{
    uint32_t For = 0;    // the next craft's recipe
    uint32_t Item = 0;   // the part
    uint32_t Units = 0;  // the units the next craft's casts want: claimed from the sale (KeptPart)
};

// Economy 3 EF2 (EF.4): the casts a town run that stopped early did not make; their reagents stay claimed from the sale
struct CraftKept
{
    uint32_t Recipe = 0;
    uint32_t Casts = 0;
};

// The casts a run still has to make after a visit that made `made` of the `left`; none once the recipe is grey
inline uint32_t CastsUnmade(uint32_t left, uint32_t made, uint32_t skill, uint32_t grey)
{
    return skill >= grey ? 0 : left - std::min(left, made);
}

// What stays kept at a trip's plan: the run that just ended early, else what was kept before; nothing of a recipe that
// teaches nothing more (`teaches`). The recipe's next run takes it over as its craft begins
template <typename Teaches>
CraftKept KeptRun(CraftKept const& before, CraftKept const& ended, Teaches const& teaches)
{
    CraftKept const& kept = ended.Casts ? ended : before;
    return kept.Casts && teaches(kept.Recipe) ? kept : CraftKept{};
}

// Economy EC61: the line a town run that made nothing was planned from; Recipe 0 = none
struct CraftTried
{
    uint32_t Recipe = 0;
    uint32_t Skill = 0;
    bool Known = false;
    bool Carried = false;
    bool BagsFull = false;  // the run ended bags_full: more free slots lift it
    uint32_t FreeSlots = 0;
    std::vector<CraftReagent> Reagents{};
    uint32_t RankBy = 0;  // the rank the run counted on (CraftLine::RankBy)
};
}  // namespace WorldTravel

#endif
