/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_FIGHTCOVER_H
#define _PLAYERBOT_FIGHTCOVER_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "FightCoverRules.h"

class Player;
class Unit;

namespace HiddenRules
{
struct Memory;
}

// The place search on the live map (positioning INTERFACE.md section 1.4, VP12): the floor round the bot, the rays and
// ground questions of FightCoverRules, spread over the bot's steps, and the last answers. Runs in the bot's own step on
// its map's thread. Units are named by guid and looked up in each step.
namespace FightCover
{
// What the caller asks for in this step. A unit that is gone, or an enemy player the bot does not perceive now, is
// never asked about, and its answers go
struct Wants
{
    std::uint64_t mainEnemy = 0;
    std::uint64_t caster = 0;  // whose cast the bot may leave; 0: none
    bool stand = false;        // `here` and `best` too
    std::uint64_t anchor = 0;  // whom a stand must see; 0: the spot Wish::anchor at spotZ
    float spotZ = 0.0f;
    std::uint64_t healer = 0;  // Wish::healer's unit
    bool watches = false;      // Wish::healer is no unit but the point `watch`, looked for over several steps
    FightCoverRules::Cell watch;
    bool standAgain = false;   // the held place failed: solve without waiting for the next sweep
    bool casterAgain = false;  // ... or is seen: sweep the caster anew
    bool exitHeld = false;     // the bot is on its way out already: the exit is not drawn anew from where it stands
    float walk = FightCoverRules::STAND_WALK_YARDS;  // how far a stand may lie at most; Wish::walk: now
    bool underway = false;  // the bot is on a long way to its stand: no new look at the main enemy until it is there
    std::span<FightCoverRules::Circle const> beside;  // what a walk to a stand keeps out of; empty: the shut ground
};

// One enemy's sweep and where the bot stood for it
struct Look
{
    FightCoverRules::Sweep sweep;
    FightCoverRules::Point botAt;
    std::uint32_t beganMs = 0;
    bool live = false;
};

// A floor for a longer walk, asked a ring a step (FightCoverRules::PartOf); the one before serves until it is whole
struct Growth
{
    std::vector<FightCoverRules::Cell> cells;
    FightCoverRules::Cell centre;
    float yards = 0.0f;
    std::size_t part = 0;
    bool live = false;
};

struct Store
{
    FightCoverRules::Floor floor;
    FightCoverRules::Walks walks;
    bool hasFloor = false;
    float floorYards = FightCoverRules::FLOOR_YARDS;
    float searchYards = FightCoverRules::SEARCH_WALK_YARDS;  // the walks of the main enemy's sweep and the stands
    Growth growth;
    std::uint32_t floorMs = 0;
    Look main;
    Look caster;  // a caster that is not the main enemy
    // The stands: of this anchor and main enemy
    bool searched = false;
    std::uint64_t anchor = 0;
    std::uint64_t hidesFrom = 0;
    FightCoverRules::Stand here;
    FightCoverRules::Stand best;
    bool hereDue = false;
    bool bestDue = false;
    FightCoverRules::Solve solve;  // a best place asked over several steps (Wish::sideCost)
    std::uint32_t solvedMs = 0;
    FightCoverRules::Point solvedAt;      // where the bot was then ...
    FightCoverRules::Point solvedAnchor;  // ... and the anchor ...
    std::uint64_t solvedHealer = 0;       // ... and the own healer; 0: none
    FightCoverRules::Point solvedHealerAt;
    float solvedWalk = FightCoverRules::STAND_WALK_YARDS;  // ... and Wish::walk
    std::vector<FightCoverRules::Point> solvedThreats;     // ... and Wish::threats
    // The way out of the caster's sight; not found: there is none
    bool exitKnown = false;
    std::uint64_t exitFrom = 0;
    std::uint32_t exitSweepMs = 0;  // the sweep it was solved from ...
    bool exitWhole = false;         // ... with the rays along its edges ...
    FightCoverRules::Point exitAt;  // ... and where the bot was then
    FightCoverRules::Place exit;

    // The best place is due and its sweep is whole: the next step solves it, if it has the rays
    // (a sweep for a hide alone is waited for too)
    bool SolveWaits() const { return bestDue && (main.live ? main.sweep.done : !hidesFrom); }
};

// One step of the search with at most `rays` rays: what the caller's own looks left of FightCoverRules::RAYS_STEP.
// `anchorSeen`: the bot sees its anchor from where it stands. Returns the rays asked
std::size_t Step(Player* bot, Store& store, Wants const& wants, FightCoverRules::Wish const& wish,
                 std::span<FightCoverRules::Circle const> shut, bool anchorSeen, std::size_t rays, std::uint32_t nowMs);

// How many of the places beside the anchor (FightCoverRules::SidesOf) the bot would not see from `at`; `rays` counts on
std::size_t Unseen(Player* bot, FightCoverRules::Cell const& at, Unit const* anchor, std::size_t& rays);

// Whether the bot would see a place from `from`: from its eye to a yard over the ground there, past trees
bool SeesSpot(Player* bot, FightCoverRules::Cell const& from, FightCoverRules::Cell const& spot);

// ... and stands on its storey: what a stand at a named place needs
bool SeesPlace(Player* bot, FightCoverRules::Cell const& from, FightCoverRules::Cell const& spot);

// The way to the place by the navmesh, for one beyond the search's floor: its first corners, at most WAY_CORNERS.
// `cut`: they end short of the place, so it is asked again there. False: no whole way
bool PathTo(Player* bot, FightCoverRules::Place& way, bool& cut);

// Where the layer is sent on a way now (FightCoverRules::Aim); ground questions, no ray
FightCoverRules::Aimed AimOn(Player* bot, FightCoverRules::Place const& place, float radius);

// The way to the place drawn anew from where the bot stands: something moved it off the old one. False: there is none;
// the way stays as it was. `exact`: it ends on the place itself (EndAt), not on the cell nearest to it
bool DrawAgain(Player* bot, Store& store, FightCoverRules::Place& way, std::span<FightCoverRules::Circle const> shut,
               bool exact);

// The way to a place the bot knows, on the floor round it, asked now if there is none; not found: there is no way
// within a search's walk
FightCoverRules::Place WayTo(Player* bot, Store& store, FightCoverRules::Cell to,
                             std::span<FightCoverRules::Circle const> shut, std::uint32_t nowMs);

// The nearest point from which the bot reaches and sees `target` (FightCoverRules::Nearest, INTERFACE.md section 1.20),
// with the way there; `mate`: whom it serves, or nullptr. At most `rays` rays, counted in `asked`
FightCoverRules::Place TowardEnemy(Player* bot, Store& store, FightCoverRules::Toward const& wish, Unit const* target,
                                   Unit const* mate, FightCoverRules::Refused& refused,
                                   std::span<FightCoverRules::Circle const> shut, std::size_t rays, std::size_t& asked,
                                   std::uint32_t nowMs);

// ---- The nearest place out of the sight of all (positioning INTERFACE.md section 1.11, `HiddenPlace`) ----

constexpr std::size_t HIDDEN_ENEMIES = 5;  // the nearest so many
constexpr float HIDDEN_YARDS = 60.0f;      // of those within this

// One question, asked over several calls: the floor (a larger one a part a call), one sweep after the other, then the
// place
struct Query
{
    Store search;
    float walk = FightCoverRules::SEARCH_WALK_YARDS;  // no place farther than this
    bool healers = true;                              // enemy healers are hidden from too
    bool slices = true;                               // FightCoverRules::Begin's, for higher enemies
    bool floored = false;                             // the floor for that walk is whole
    std::array<FightCoverRules::Sweep, HIDDEN_ENEMIES> sweeps;
    std::array<std::uint64_t, HIDDEN_ENEMIES> enemies{};
    std::size_t count = 0;
    std::size_t begun = 0;  // sweeps begun
    std::size_t rounds = 0;
    bool spoilt = false;
    bool live = false;
    FightCoverRules::Point from;
    std::uint32_t askedMs = 0;
};

enum class Answer : std::uint8_t
{
    Pending,
    None,
    Found
};

// Whether the next Ask needs a Begin: no question runs, it was another one, nobody asked for a second, or the bot has
// left its floor
bool Over(Player* bot, Query const& query, float walk, bool healers, std::uint32_t nowMs);
// `enemies`: the perceived enemy players to hide from, the nearest first; `slices` false: the bot is under fire, and a
// higher enemy costs no more rays than a level one (some short shadows are missed)
void Begin(Player* bot, Query& query, std::span<std::uint64_t const> enemies, float walk, bool healers, bool slices,
           std::uint32_t nowMs);
// Asks on with at most RAYS_STEP rays, counted in `rays`. An enemy that is gone or no longer perceived drops out: from
// then on it is the memory's, whose discs no place may lie in
Answer Ask(Player* bot, Query& query, HiddenRules::Memory const* memory, std::span<FightCoverRules::Circle const> shut,
           FightCoverRules::Place& place, std::size_t& rays, std::uint32_t nowMs);
// The same of one place the bot has: a ray an enemy, no floor and no sweep
FightCoverRules::Held Holds(Player* bot, FightCoverRules::Cell const& at, std::span<std::uint64_t const> enemies,
                            HiddenRules::Memory const* memory, std::span<FightCoverRules::Circle const> shut,
                            std::size_t& rays);
}  // namespace FightCover

#endif
