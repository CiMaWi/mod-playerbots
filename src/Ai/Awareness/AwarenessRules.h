/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_AWARENESSRULES_H
#define _PLAYERBOT_AWARENESSRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string_view>
#include <utility>

// The bot's picture of the units around it, both sides, and the small rules read off it. Game-free for the
// selftest (tests/awareness-rules-selftest.cpp); a rule here decides nothing, its caller chooses.
namespace AwarenessRules
{
// Tuning value: the units one picture holds; AW3's cost rows confirm it
constexpr std::size_t PICTURE_SIZE = 32;
// Tuning values: a picture older than this is rebuilt when read; a fight changes faster than a walk
constexpr std::uint32_t FRESH_IN_FIGHT_MS = 1000;
constexpr std::uint32_t FRESH_OUTSIDE_MS = 3000;

// AT.5: a creature that cannot fly starts no fight past a height difference of 3 yd plus its combat distance, measured
// between the two bodies' edges (WorldObject::GetDistanceZ), so a unit's band holds both sizes too; a flyer's band
// and the default take every height
constexpr float NO_BAND_YARDS = 1.0e9f;

// A unit's link to a unit that is not in the array (fightsIndex)
constexpr std::int16_t NOT_IN_PICTURE = -1;
// A unit's link to the bot itself, which is not in the array: it is Picture::self
constexpr std::int16_t THE_BOT = -2;
// AW50 tuning value (§3.2): the points of a creature's route ahead that its picture entry keeps
constexpr std::size_t PATH_AHEAD_POINTS = 3;

// The side of a unit towards this bot. Each enum ends with Count, which is no value: the selftest loops up to it
enum class Side : std::uint8_t
{
    Enemy,    // attacks the bot on sight, or fights the bot's side
    Ally,     // the two cannot attack each other
    Neither,  // may be attacked, does not attack first
    Count
};

// An ally's kind; None for every other side
enum class Kind : std::uint8_t
{
    None,
    Group,   // a member of the bot's group
    Player,  // another player
    Guard,
    Creature,  // another creature
    Count
};

enum class Rank : std::uint8_t
{
    Normal,
    Elite,
    Rare,
    Boss,
    Count
};

enum class UnitType : std::uint8_t
{
    Creature,
    Player,
    Pet,  // Seen::ownerGuid holds its owner
    Count
};

enum class Busy : std::uint8_t
{
    Idle,
    OnPath,  // moving on a waypoint path
    Evading,
    Dead,
    Fighting,  // the only state whose link (fightsGuid, fightsIndex) is a fight
    Count
};

// A unit's kind of movement: a creature's from the engine's current movement generator, so a wanderer or a patroller
// that pauses keeps its kind; a player or a pet stands or is Other while it moves (AW32b; for the record only)
enum class Motion : std::uint8_t
{
    Standing,
    Wandering,
    Path,     // a waypoint path, an escort or a formation
    Home,     // running home after a fight
    Chasing,  // a fight's chase
    Other,
    Count
};

// How the bot knows of a unit; this plan fills only Seen (AW.4)
enum class Known : std::uint8_t
{
    Seen,        // the engine says the bot sees it now
    Remembered,  // seen and lost: its last place, a disc that grows with time
    Inferred,    // never seen, must exist
    Count
};

enum class Role : std::uint8_t
{
    Tank,
    Healer,
    Melee,
    Ranged,
    Other,
    Count
};

// Why an enemy is in a fight (the fight row's reason)
enum class Reason : std::uint8_t
{
    Target,    // the bot chose it
    Attacker,  // it struck first
    Call,      // an enemy fled and called it
    Assist,    // it stood in the assist radius of an enemy that entered
    Reach,     // the bot or its fight came into its reach
    Path,      // it was moving on a path
    New,       // it was not in the last picture
    Other,
    Count
};

// Literal row words (a log keeps the pointer); "?" for no value
constexpr char const* Word(Side side)
{
    switch (side)
    {
        case Side::Enemy:
            return "enemy";
        case Side::Ally:
            return "ally";
        case Side::Neither:
            return "neither";
        default:
            return "?";
    }
}

constexpr char const* Word(Kind kind)
{
    switch (kind)
    {
        case Kind::None:
            return "none";
        case Kind::Group:
            return "group";
        case Kind::Player:
            return "player";
        case Kind::Guard:
            return "guard";
        case Kind::Creature:
            return "creature";
        default:
            return "?";
    }
}

constexpr char const* Word(Rank rank)
{
    switch (rank)
    {
        case Rank::Normal:
            return "normal";
        case Rank::Elite:
            return "elite";
        case Rank::Rare:
            return "rare";
        case Rank::Boss:
            return "boss";
        default:
            return "?";
    }
}

constexpr char const* Word(UnitType type)
{
    switch (type)
    {
        case UnitType::Creature:
            return "creature";
        case UnitType::Player:
            return "player";
        case UnitType::Pet:
            return "pet";
        default:
            return "?";
    }
}

constexpr char const* Word(Busy busy)
{
    switch (busy)
    {
        case Busy::Idle:
            return "idle";
        case Busy::OnPath:
            return "path";
        case Busy::Evading:
            return "evading";
        case Busy::Dead:
            return "dead";
        case Busy::Fighting:
            return "fighting";
        default:
            return "?";
    }
}

constexpr char const* Word(Motion motion)
{
    switch (motion)
    {
        case Motion::Standing:
            return "standing";
        case Motion::Wandering:
            return "wandering";
        case Motion::Path:
            return "path";
        case Motion::Home:
            return "home";
        case Motion::Chasing:
            return "chasing";
        case Motion::Other:
            return "other";
        default:
            return "?";
    }
}

constexpr char const* Word(Known known)
{
    switch (known)
    {
        case Known::Seen:
            return "seen";
        case Known::Remembered:
            return "remembered";
        case Known::Inferred:
            return "inferred";
        default:
            return "?";
    }
}

constexpr char const* Word(Role role)
{
    switch (role)
    {
        case Role::Tank:
            return "tank";
        case Role::Healer:
            return "healer";
        case Role::Melee:
            return "melee";
        case Role::Ranged:
            return "ranged";
        case Role::Other:
            return "other";
        default:
            return "?";
    }
}

constexpr char const* Word(Reason reason)
{
    switch (reason)
    {
        case Reason::Target:
            return "target";
        case Reason::Attacker:
            return "attacker";
        case Reason::Call:
            return "call";
        case Reason::Assist:
            return "assist";
        case Reason::Reach:
            return "reach";
        case Reason::Path:
            return "path";
        case Reason::New:
            return "new";
        case Reason::Other:
            return "other";
        default:
            return "?";
    }
}

// One unit the bot knows of, enemy or ally
struct Seen
{
    std::uint64_t guid = 0;       // the raw ObjectGuid: unique across creatures, players and pets
    std::uint64_t ownerGuid = 0;  // a pet's owner
    std::uint32_t entry = 0;
    UnitType type = UnitType::Creature;
    std::uint8_t playerClass = 0;  // a player's class, 0 for a creature
    Side side = Side::Neither;
    Kind kind = Kind::None;
    // A creature with the guard flag, of either side: an ally's readers take it from kind, known danger's live check
    // an enemy's (AW36b)
    bool guard = false;
    bool canAttackNow = false;   // a player of the other faction: the two may attack each other now
    std::int16_t levelDiff = 0;  // its level minus the bot's
    Rank rank = Rank::Normal;
    bool casts = false;
    std::uint32_t creatureType = 0;  // the engine's creature type
    float healthPct = 100.0f;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float homeX = 0.0f;  // a creature's home
    float homeY = 0.0f;
    float homeZ = 0.0f;
    float reachYards = 0.0f;  // a creature's aggro reach against this bot; 0 when it would not attack (a player)
    Busy busy = Busy::Idle;
    std::uint64_t fightsGuid = 0;               // whom it fights, 0 for nobody
    std::int16_t fightsIndex = NOT_IN_PICTURE;  // that unit's place in the array, or THE_BOT
    bool taggedByOther = false;
    bool inSight = true;  // line of sight; a unit behind a wall stays in the picture
    Known known = Known::Seen;
    float ageSeconds = 0.0f;      // since it was last seen
    float estimateRadius = 0.0f;  // its place is somewhere within this disc around x, y
    // A creature on a waypoint path: its velocity in yd/s as the engine has it at the fill; 0 and 0 when it stands
    // and for every unit not on a path (AW7)
    float moveX = 0.0f;
    float moveY = 0.0f;
    // AW50: a creature on a waypoint path, its route ahead: up to PATH_AHEAD_POINTS points from its place through the
    // nodes it walks to next, cut where their length reaches PATH_AHEAD_SECONDS at its speed (SetRouteAhead); none
    // for every other unit and for a route the fill cannot follow
    std::uint8_t aheadCount = 0;
    float aheadX[PATH_AHEAD_POINTS] = {};
    float aheadY[PATH_AHEAD_POINTS] = {};
    // AV4a: their heights, and the pace in yd/s it walks the route at, 0 when unknown
    float aheadZ[PATH_AHEAD_POINTS] = {};
    float aheadSpeed = 0.0f;
    Motion motion = Motion::Standing;  // its kind of movement at the fill (AW32b)
    // AW53: a creature that wanders about its home, how far (the engine's wander distance); 0 for every other unit
    float wanderYards = 0.0f;
    // AT1a (AT.5), read by the join on the approach: the height band the engine allows it against this bot; whether
    // the end of the approach being judged (the target's place) sees it, the bot's own place being inSight; a
    // wanderer's pace in yd/s, 0 when unknown. The defaults take every height and sight and the whole wander disc
    float bandYards = NO_BAND_YARDS;
    bool endSees = true;
    float wanderSpeed = 0.0f;
    // Groups-guilds WS16c (WS.43): a member of the bot's group, its learned worth in hundredths as the fill reads it
    // (Awareness::WorthHundredths); 0 for every other unit and for a member whose worth is not known (MemberWorth)
    std::uint32_t worthHundredths = 0;
};

// AW53 (INTERFACE.md §3.9 part 1): the bot's worth at login, before it has learned from a fight of its own; the
// estimate's other numbers stand by STRENGTH
constexpr double WORTH_START = 2.0;

// The bot itself; it is not in the array, so a link to it is THE_BOT
struct Self
{
    std::uint64_t guid = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    std::uint8_t level = 0;
    std::uint8_t playerClass = 0;
    Role role = Role::Other;
    float healthPct = 100.0f;
    float powerPct = 100.0f;
    float avgItemLevel = 0.0f;  // of what it wears
    float speed = 0.0f;         // AT1a: the speed it approaches a target at, yd/s; 0 when unknown
    std::uint64_t fightsGuid = 0;
    std::int16_t fightsIndex = NOT_IN_PICTURE;
    double worth = WORTH_START;  // AW53: its strength at full health, learned from its own fights, by its gear (AU23b)
    // AS.59: its side's pet (Awareness's SidePet; the open fight's pet while a fight is open): the pet's maximum health
    // over the side's, 0 with no pet, and the pet's health in percent, 0 when it died or went
    float petShare = 0.0f;
    float petPct = 0.0f;
};

// AS.59 (§3.9 parts 1 and 2): the health of the bot's side, the bot and its pet, in percent of their maximum health
// together; `petShare` is the pet's maximum health over the side's. AS.63: the worth's health is the lower of that mix
// and the bot's own, so a pet counts while it is the more hurt of the two and never lifts the reading above the bot's
// own (a pet that keeps back leaves the bot's own health to run out). No pet (share 0): the bot's own, exactly
inline float SidePct(float ownPct, float petShare, float petPct)
{
    float const share = std::clamp(petShare, 0.0f, 1.0f);
    float const mix = (1.0f - share) * ownPct + share * petPct;
    return std::clamp(std::min(ownPct, mix), 0.0f, 100.0f);
}

inline float SidePct(Self const& self) { return SidePct(self.healthPct, self.petShare, self.petPct); }

struct Picture
{
    std::array<Seen, PICTURE_SIZE> units{};
    std::uint8_t count = 0;
    std::array<std::uint16_t, static_cast<std::size_t>(Side::Count)> leftOut{};  // per side, when the array was full
    Self self;
    std::uint32_t builtMs = 0;
};

// A link is a fight only on a fighting unit; a dead or idle unit's stale target is no fight
constexpr bool Fights(Seen const& unit)
{
    return unit.busy == Busy::Fighting && (unit.fightsGuid != 0 || unit.fightsIndex != NOT_IN_PICTURE);
}

inline float PlanarDistance(float ax, float ay, float bx, float by) { return std::hypot(ax - bx, ay - by); }

// Every distance rule measures against the disc of the estimate, so a unit known and not seen needs no second rule
inline float DistanceToDisc(Seen const& unit, float x, float y)
{
    return std::max(0.0f, PlanarDistance(unit.x, unit.y, x, y) - unit.estimateRadius);
}

// Its reach covers this point with this margin; a unit without reach (a player) covers nothing
inline bool Covers(Seen const& unit, float x, float y, float margin)
{
    return unit.reachYards > 0.0f && DistanceToDisc(unit, x, y) <= unit.reachYards + margin;
}

// The two discs come within this radius of each other
inline bool Within(Seen const& a, Seen const& b, float radius)
{
    float gap = PlanarDistance(a.x, a.y, b.x, b.y) - a.estimateRadius - b.estimateRadius;
    return std::max(0.0f, gap) <= radius;
}

// Who would join a target, the place part (PLAN §3.1 Joining): when a creature enters a fight, the engine calls
// every creature within its assist radius that would assist it (CallAssistance, CanAssistTo), measured as the engine
// measures: the straight distance between centres in three dimensions, without the units' sizes (AW12). The discs of
// an estimate still widen it: the planar part is the gap between the two discs. Here: a creature hostile to the bot,
// free (not a pet), not dead, evading or engaged already, within `radius` of the target. Faction, civilians, flags and
// the line of sight from the target are the engine's (Awareness::JoinersOf)
inline bool WouldAssistByPlace(Seen const& neighbour, Seen const& target, float radius)
{
    bool const free = neighbour.busy == Busy::Idle || neighbour.busy == Busy::OnPath;
    if (radius <= 0.0f || neighbour.guid == target.guid || neighbour.type != UnitType::Creature ||
        neighbour.side != Side::Enemy || !free)
        return false;
    float const gap =
        PlanarDistance(neighbour.x, neighbour.y, target.x, target.y) - neighbour.estimateRadius - target.estimateRadius;
    return std::hypot(std::max(0.0f, gap), neighbour.z - target.z) <= radius;
}

// A picture of this age is still good; equal to the limit is still fresh
constexpr bool IsFresh(std::uint32_t ageMs, bool inFight)
{
    return ageMs <= (inFight ? FRESH_IN_FIGHT_MS : FRESH_OUTSIDE_MS);
}

// What was known when an enemy entered the fight: from the last picture before it and the facts at that moment. The
// caller measures the radii (the engine's assist and call distances) with Within and Covers
struct EntryFacts
{
    bool inLastPicture = false;
    Busy lastBusy = Busy::Idle;  // its state in the last picture
    bool chosen = false;         // the bot chose it as its target
    bool struckFirst = false;    // it attacked before the bot attacked it
    bool called = false;         // a fleeing enemy of the fight called it
    bool assisted = false;       // an enemy that entered stood within the assist radius of it
    bool reached = false;        // the bot or its fight came within its reach
};

// The stored picture says how a unit stood before it entered the fight only while it is young (the bound outside a
// fight: it was built before this one). Older or never built, it says nothing: neither new nor on a path
constexpr bool PictureTellsEntry(bool built, std::uint32_t ageMs) { return built && IsFresh(ageMs, false); }

// A death counts the last fight's enemies while that fight is open or closed no longer ago than this
constexpr std::uint32_t DEATH_FIGHT_MS = 10000;
constexpr bool DeathReadsFight(bool fightOpen, std::uint32_t sinceCloseMs)
{
    return fightOpen || sinceCloseMs <= DEATH_FIGHT_MS;
}

// The bot's own choice and the enemy's own act come first; then the engine's pulls, the specific call before the
// general assist and reach; a path and a newcomer only explain what nothing else does
constexpr Reason WhyInFight(EntryFacts const& facts)
{
    if (facts.chosen)
        return Reason::Target;
    if (facts.struckFirst)
        return Reason::Attacker;
    if (facts.called)
        return Reason::Call;
    if (facts.assisted)
        return Reason::Assist;
    if (facts.reached)
        return Reason::Reach;
    if (!facts.inLastPicture)
        return Reason::New;
    if (facts.lastBusy == Busy::OnPath)
        return Reason::Path;
    return Reason::Other;
}

// Of two units of one side the nearer to the bot: the smaller distance to its disc, at equal distance the lower guid
inline bool Nearer(Seen const& a, Seen const& b, float x, float y)
{
    float const da = DistanceToDisc(a, x, y);
    float const db = DistanceToDisc(b, x, y);
    return da != db ? da < db : a.guid < b.guid;
}

// The slot of the unit of this guid: THE_BOT for the bot, NOT_IN_PICTURE for nobody or a unit not kept
inline std::int16_t SlotOf(Picture const& picture, std::uint64_t guid)
{
    if (!guid)
        return NOT_IN_PICTURE;
    if (guid == picture.self.guid)
        return THE_BOT;
    for (std::size_t i = 0; i < picture.count; ++i)
        if (picture.units[i].guid == guid)
            return static_cast<std::int16_t>(i);
    return NOT_IN_PICTURE;
}

// Offers one unit to the picture; Picture::self (the bot's place) must be set first. Where more units stand than the
// array holds, the sides take turns: the nearest of each side, then the second nearest of each, and so on (a unit's
// rank is the number of units of its side that are nearer; at equal rank enemy before ally before neither). So a
// town's many allies never crowd out an approaching enemy, a side that runs out leaves its share to the others, and
// the kept units and counts do not depend on the order the units are offered in. When the array is full, the side
// with the most units among the array and the newcomer gives up its farthest one (at equal numbers neither before
// ally before enemy); that unit is counted in leftOut. Slots change, so Admit keeps no link: LinkUp after the last.
// `capacity` below PICTURE_SIZE is for the selftest's small arrays
// The side that gives up a unit when a full array is offered one more, and that side's farthest (may be `unit` itself)
inline std::pair<std::size_t, Seen const*> GiverOf(Picture const& picture, Seen const& unit)
{
    constexpr std::size_t SIDES = static_cast<std::size_t>(Side::Count);
    std::size_t const own = static_cast<std::size_t>(unit.side);
    std::array<std::size_t, SIDES> held{};
    std::array<Seen const*, SIDES> farthest{};
    held[own] = 1;
    farthest[own] = &unit;
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        Seen const& kept = picture.units[i];
        std::size_t const side = static_cast<std::size_t>(kept.side);
        ++held[side];
        if (!farthest[side] || Nearer(*farthest[side], kept, picture.self.x, picture.self.y))
            farthest[side] = &kept;
    }
    std::size_t giver = 0;
    for (std::size_t side = 1; side < SIDES; ++side)
        if (held[side] >= held[giver])
            giver = side;
    return {giver, farthest[giver]};
}

// A full array would not keep this unit: only its side, place and guid are read, so the fill asks before it describes
inline bool LeavesOut(Picture const& picture, Seen const& unit, std::size_t capacity = PICTURE_SIZE)
{
    return picture.count >= std::min(capacity, PICTURE_SIZE) && GiverOf(picture, unit).second == &unit;
}

inline void Admit(Picture& picture, Seen const& unit, std::size_t capacity = PICTURE_SIZE)
{
    if (picture.count < std::min(capacity, PICTURE_SIZE))
    {
        picture.units[picture.count++] = unit;
        return;
    }
    auto const [giver, farthest] = GiverOf(picture, unit);
    ++picture.leftOut[giver];
    if (farthest != &unit)
        picture.units[static_cast<std::size_t>(farthest - picture.units.data())] = unit;
}

// AU62a (§3.10): why the picture cannot stand in for the grid's list of possible targets; None when it can
enum class GridReason : std::uint8_t
{
    None,
    Cap,     // the full array left an enemy or a neutral out: the picture does not hold every unit near
    Player,  // it holds a player of side Enemy or Neither: players stay the grid list's (AU.13, until AV10)
    Count
};

// The engine's creature type of a critter (CREATURE_TYPE_CRITTER): the grid's list never takes one
constexpr std::uint32_t CRITTER_TYPE = 8;

struct CandidateList
{
    GridReason askGrid = GridReason::None;
    std::uint8_t count = 0;
    std::array<std::uint8_t, PICTURE_SIZE> slots{};  // the picture's slots, in the picture's order
};

// The picture's possible targets before the value's own checks (attackable, the player rules, sight): every unit of
// side Enemy or Neither that is neither the bot nor a critter, in the picture's order. A picture that left an enemy or
// a neutral out, or holds such a player, lists nothing and asks the grid (Cap before Player)
inline CandidateList Candidates(Picture const& picture)
{
    CandidateList list;
    std::uint32_t const outside = picture.leftOut[static_cast<std::size_t>(Side::Enemy)] +
                                  picture.leftOut[static_cast<std::size_t>(Side::Neither)];
    if (outside > 0)
    {
        list.askGrid = GridReason::Cap;
        return list;
    }
    for (std::size_t i = 0; i < picture.count; ++i)
        if (picture.units[i].type == UnitType::Player && picture.units[i].side != Side::Ally)
        {
            list.askGrid = GridReason::Player;
            return list;
        }
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        Seen const& unit = picture.units[i];
        if (unit.side == Side::Ally || unit.guid == picture.self.guid || unit.creatureType == CRITTER_TYPE)
            continue;
        list.slots[list.count++] = static_cast<std::uint8_t>(i);
    }
    return list;
}

// Sets every link's slot from its guid, once after the last Admit: the bot is THE_BOT, a unit not kept NOT_IN_PICTURE
inline void LinkUp(Picture& picture)
{
    picture.self.fightsIndex = SlotOf(picture, picture.self.fightsGuid);
    for (std::size_t i = 0; i < picture.count; ++i)
        picture.units[i].fightsIndex = SlotOf(picture, picture.units[i].fightsGuid);
}

// Units of the picture: slots, or THE_BOT
struct UnitList
{
    std::array<std::int16_t, PICTURE_SIZE> refs{};
    std::uint8_t size = 0;
    // AT6a: of a list of joiners, the units the target's formation brings (UnitBit of the slot; JoinFormation)
    std::uint32_t formation = 0;
};

// The two sides of the fight around a unit; the unit itself is in neither list
struct Sides
{
    UnitList beside;   // its own side
    UnitList against;  // the other side
};

// The sides of the fight around a unit (A8): `centre` is a slot or THE_BOT. The members are the bot and every unit
// that is not dead. A link is a member's "fights whom" (Fights; the bot's Self::fightsIndex) and counts when it
// names another member. The fight around the centre is every member reached from it over counting links, each
// followed in either direction; a member an odd number of links away (the fewest) is against it, an even number
// beside it. Only this rule gives a unit and the unit it fights the same two groups, swapped, and has every link
// cross between them; in a ring of three or another odd number of units no split can, and "fewest" makes each
// ring member read its direct opponents as against. Side, kind and distance are not read: whether a unit beside is
// help is the caller's. Nothing is stored per fight; one walk over at most 33 members, each taken once
inline Sides SidesAround(Picture const& picture, std::int16_t centre)
{
    Sides sides;
    int const bot = picture.count;
    auto member = [&picture, bot](int ref)
    {
        if (ref == THE_BOT)
            return bot;
        if (ref >= 0 && ref < bot && picture.units[ref].busy != Busy::Dead)
            return ref;
        return -1;
    };
    int const start = member(centre);
    if (start < 0)
        return sides;
    // Each member's link as a member, -1 where it counts nowhere (the bot is member `bot`). A link to its own holder
    // needs no test: the walk has already taken the holder when it reads that link, so it joins nobody
    std::array<int, PICTURE_SIZE + 1> link{};
    for (int u = 0; u < bot; ++u)
    {
        Seen const& unit = picture.units[u];
        link[u] = unit.busy == Busy::Dead || !Fights(unit) ? -1 : member(unit.fightsIndex);
    }
    link[bot] = member(picture.self.fightsIndex);

    std::array<int, PICTURE_SIZE + 1> steps;
    steps.fill(-1);
    std::array<int, PICTURE_SIZE + 1> queue{};
    int head = 0;
    int tail = 0;
    steps[start] = 0;
    queue[tail++] = start;
    while (head < tail)
    {
        int const u = queue[head++];
        for (int v = 0; v <= bot; ++v)
        {
            if (steps[v] < 0 && (link[u] == v || link[v] == u))
            {
                steps[v] = steps[u] + 1;
                queue[tail++] = v;
            }
        }
    }
    for (int v = 0; v <= bot; ++v)
    {
        if (v == start || steps[v] < 0)
            continue;
        UnitList& list = steps[v] % 2 ? sides.against : sides.beside;
        list.refs[list.size++] = v == bot ? THE_BOT : static_cast<std::int16_t>(v);
    }
    return sides;
}
// How a fight began (the FightScene row, AW5): the bot's own attack on a target it picked, or an enemy's attack
enum class Began : std::uint8_t
{
    Chosen,
    Attacked,
    Count
};

// Whose choice the bot's own attack was: the grind's, the quest work's or another caller's
enum class Caller : std::uint8_t
{
    Grind,
    Quest,
    Other,
    Count
};

// What is known at the fight's enter edge. The note is written by the bot's own attack call (AttackAction::Attack)
// and cleared at every enter and leave edge
struct BeginFacts
{
    std::uint64_t firstEnemy = 0;   // the unit the engine names at the enter edge
    std::uint64_t notedTarget = 0;  // the target of the bot's last own attack call since the last edge, 0 for none
    Caller notedCaller = Caller::Other;
    std::uint64_t victim = 0;     // the bot's attack target at the edge
    std::uint64_t selection = 0;  // the bot's selected unit (an attack the bot defers selects its target first)
};

struct Beginning
{
    Began began = Began::Attacked;
    Caller caller = Caller::Other;
};

// Chosen when the unit that entered is the one the bot's own attack call named and the bot still aims at it (a stale
// note of a target the bot left does not count); otherwise an enemy's attack began it
constexpr Beginning HowBegan(BeginFacts const& facts)
{
    bool const aimed = facts.notedTarget != 0 && facts.notedTarget == facts.firstEnemy &&
                       (facts.victim == facts.firstEnemy || facts.selection == facts.firstEnemy);
    if (!aimed)
        return Beginning{Began::Attacked, Caller::Other};
    return Beginning{Began::Chosen, facts.notedCaller};
}

// The FightScene row's word
constexpr char const* Word(Beginning const& beginning)
{
    if (beginning.began != Began::Chosen)
        return "attacked";
    switch (beginning.caller)
    {
        case Caller::Grind:
            return "chosen_grind";
        case Caller::Quest:
            return "chosen_quest";
        default:
            return "chosen_other";
    }
}

// The caller of an attack by the attack action's name
constexpr Caller CallerOf(std::string_view action)
{
    if (action == "attack anything")
        return Caller::Grind;
    if (action == "new rpg attack quest target")
        return Caller::Quest;
    return Caller::Other;
}

// The note's caller when an attack is noted again: on the same target a caller that chose nothing (melee follows the
// target a chooser set) keeps the first one; a new target or a named chooser takes the note
constexpr Caller KeptCaller(std::uint64_t notedTarget, Caller notedCaller, std::uint64_t target, Caller caller)
{
    return target == notedTarget && caller == Caller::Other ? notedCaller : caller;
}

// The rows' packing (AW5; the world log's id is 32 bits, its amount 64): `.claude/docs/world-log.md`, the rows
// FightScene, FightEnemy and DeathScene, and config/wlog-checks/awareness.sql unpack them
constexpr std::uint32_t ROSE_NONE = 32767;  // seconds since the bot rose: none since the login, or longer
constexpr std::uint32_t YARDS_NONE = 1023;  // yards from the rise place: no rise, another map, or farther
constexpr std::uint32_t HELPER_NONE = 255;  // yards to the nearest helper: none
constexpr std::uint32_t KILLER_NONE = 3;    // the killer's unit type beside UnitType's 0 to 2: none (environment)
constexpr std::uint32_t COUNT_MAX = 127;
constexpr std::uint32_t PERCENT_MAX = 100;

constexpr std::uint64_t Capped(std::uint64_t value, std::uint64_t cap) { return value < cap ? value : cap; }

// A level difference as 7 bits: -64..63 stored plus 64
constexpr std::uint64_t LevelField(int diff) { return static_cast<std::uint64_t>(std::clamp(diff, -64, 63) + 64); }

// The bot and its side at the fight's start
struct SceneRow
{
    std::uint32_t level = 0;
    std::uint32_t healthPct = 0;
    std::uint32_t powerPct = 0;
    std::uint32_t itemLevel = 0;
    std::uint32_t roseSeconds = ROSE_NONE;
    std::uint32_t group = 0;  // members of the bot's group and their pets
    std::uint32_t guards = 0;
    std::uint32_t allies = 0;  // other allies that fight the bot's enemies
    std::uint32_t nearby = 0;  // enemies beside the target whose reach covers the bot or the target
    bool moving = false;       // the bot moved as the fight opened (AW32b)
    bool onLeg = false;        // a leg of its trip was under way
    std::uint32_t worth = 0;   // AW54: the bot's worth in hundredths as the fight opened (0: a row of an older build)
};

// FightScene id: level | health % << 7 | power % << 14 | item level << 21 (7, 7, 7, 9 bits)
constexpr std::uint32_t SceneId(SceneRow const& row)
{
    return static_cast<std::uint32_t>(Capped(row.level, 127) | Capped(row.healthPct, PERCENT_MAX) << 7 |
                                      Capped(row.powerPct, PERCENT_MAX) << 14 | Capped(row.itemLevel, 511) << 21);
}

// FightScene amount: seconds since the bot rose | group << 15 | guards << 22 | allies << 29 | near << 36 |
// moving << 43 | on a leg << 44 | worth in hundredths << 45 (15, then 7, then 1 bit each, then 9 bits)
constexpr std::uint64_t SceneAmount(SceneRow const& row)
{
    return Capped(row.roseSeconds, ROSE_NONE) | Capped(row.group, COUNT_MAX) << 15 |
           Capped(row.guards, COUNT_MAX) << 22 | Capped(row.allies, COUNT_MAX) << 29 |
           Capped(row.nearby, COUNT_MAX) << 36 | std::uint64_t{row.moving} << 43 | std::uint64_t{row.onLeg} << 44 |
           Capped(row.worth, 511) << 45;
}

// One enemy as it entered the fight
struct EnemyRow
{
    std::uint32_t tenths = 0;  // since the fight's start
    int levelDiff = 0;         // its level minus the bot's
    Rank rank = Rank::Normal;
    bool casts = false;
    std::uint32_t creatureType = 0;
    std::uint32_t healthPct = 0;
    UnitType type = UnitType::Creature;
    Motion motion = Motion::Standing;  // its kind of movement as it joined
    bool named = false;                // AW54: among the joiners `target` named at the pull for this fight's target
    std::uint32_t botPct = 0;          // AW57: the bot's health % as the unit joined
};

// The kind of movement an enemy joins a fight with: the engine's live kind, unless that is already the chase; then the
// kind in the last picture before it joined, when that holds the unit and is no older than a picture outside a fight
constexpr Motion MotionAtJoin(Motion live, Seen const* pictured, std::uint32_t pictureAgeMs)
{
    return live == Motion::Chasing && pictured && pictureAgeMs <= FRESH_OUTSIDE_MS ? pictured->motion : live;
}

// FightEnemy amount: tenths | level diff + 64 << 15 | rank << 22 | casts << 25 | creature type << 26 | health % << 31 |
// unit type << 38 | motion + 1 << 40 | named at the pull << 43 | the bot's health % << 44 (15, 7, 3, 1, 5, 7, 2, 3, 1,
// 7 bits; a motion of 0 is a row of an older build, and so is, before AW57, a bot's health of 0)
constexpr std::uint64_t EnemyAmount(EnemyRow const& row)
{
    constexpr std::uint64_t lastMotion = static_cast<std::uint64_t>(Motion::Count) - 1;
    return Capped(row.tenths, 32767) | LevelField(row.levelDiff) << 15 |
           Capped(static_cast<std::uint64_t>(row.rank), 7) << 22 | std::uint64_t{row.casts} << 25 |
           Capped(row.creatureType, 31) << 26 | Capped(row.healthPct, PERCENT_MAX) << 31 |
           Capped(static_cast<std::uint64_t>(row.type), 3) << 38 |
           (Capped(static_cast<std::uint64_t>(row.motion), lastMotion) + 1) << 40 | std::uint64_t{row.named} << 43 |
           Capped(row.botPct, PERCENT_MAX) << 44;
}

// A death: the killer, the fight and the nearest helper
struct DeathRow
{
    int killerLevelDiff = 0;
    Rank killerRank = Rank::Normal;
    std::uint32_t killerType = KILLER_NONE;  // UnitType's value, or KILLER_NONE
    std::uint32_t enemies = 0;               // enemies of the fight still alive
    std::uint32_t roseSeconds = ROSE_NONE;
    std::uint32_t roseYards = YARDS_NONE;
    std::uint32_t helperYards = HELPER_NONE;
};

// DeathScene amount: killer diff + 64 | rank << 7 | enemies << 10 | rose s << 17 | rose yd << 32 | helper yd << 42 |
// killer type << 50 (7, 3, 7, 15, 10, 8, 2 bits)
constexpr std::uint64_t DeathAmount(DeathRow const& row)
{
    return LevelField(row.killerLevelDiff) | Capped(static_cast<std::uint64_t>(row.killerRank), 7) << 7 |
           Capped(row.enemies, COUNT_MAX) << 10 | Capped(row.roseSeconds, ROSE_NONE) << 17 |
           Capped(row.roseYards, YARDS_NONE) << 32 | Capped(row.helperYards, HELPER_NONE) << 42 |
           Capped(row.killerType, KILLER_NONE) << 50;
}

// A helper of the bot against these enemies: an ally of its group (not the bot's own pet), a guard, or another ally
// that fights one of the enemies or a unit that fights the bot
inline bool Helps(Picture const& picture, Seen const& unit, std::uint64_t const* enemies, std::size_t count)
{
    if (unit.side != Side::Ally || (unit.type == UnitType::Pet && unit.ownerGuid == picture.self.guid))
        return false;
    if (unit.kind == Kind::Group || unit.kind == Kind::Guard)
        return true;
    if (!Fights(unit))
        return false;
    for (std::size_t i = 0; i < count; ++i)
        if (enemies[i] != 0 && unit.fightsGuid == enemies[i])
            return true;
    return unit.fightsIndex >= 0 && unit.fightsIndex < picture.count && Fights(picture.units[unit.fightsIndex]) &&
           picture.units[unit.fightsIndex].fightsIndex == THE_BOT;
}

struct SceneCounts
{
    std::uint32_t group = 0;
    std::uint32_t guards = 0;
    std::uint32_t allies = 0;
    std::uint32_t nearby = 0;
};

// The FightScene's counts around the target (the unit that entered first)
inline SceneCounts CountScene(Picture const& picture, std::uint64_t target)
{
    SceneCounts counts;
    std::int16_t const slot = SlotOf(picture, target);
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        Seen const& unit = picture.units[i];
        if (Helps(picture, unit, &target, 1))
        {
            if (unit.kind == Kind::Group)
                ++counts.group;
            else if (unit.kind == Kind::Guard)
                ++counts.guards;
            else
                ++counts.allies;
        }
        // An evading creature would not attack now: its reach is the one it has at home (AW7)
        else if (unit.side == Side::Enemy && unit.guid != target && unit.busy != Busy::Dead &&
                 unit.busy != Busy::Evading &&
                 (Covers(unit, picture.self.x, picture.self.y, 0.0f) ||
                  (slot >= 0 && Covers(unit, picture.units[slot].x, picture.units[slot].y, 0.0f))))
            ++counts.nearby;
    }
    return counts;
}

// worth.py's `helped` at the fight's open (WS.61): a group member or an ally in the scene; a group of more than one
// counts alone only on an instance's map, where the instance keeps its scope (AW.50). A guard alone does not count
constexpr bool FightBeside(SceneCounts const& counts, bool instancedGroup)
{
    return instancedGroup || counts.group > 0 || counts.allies > 0;
}

struct Helper
{
    Kind kind = Kind::None;
    float yards = 0.0f;
    bool found = false;
};

// The nearest helper of the bot against these enemies (the DeathScene's)
inline Helper NearestHelper(Picture const& picture, std::uint64_t const* enemies, std::size_t count)
{
    Helper nearest;
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        Seen const& unit = picture.units[i];
        if (!Helps(picture, unit, enemies, count))
            continue;
        float const yards = DistanceToDisc(unit, picture.self.x, picture.self.y);
        if (!nearest.found || yards < nearest.yards)
            nearest = Helper{unit.kind, yards, true};
    }
    return nearest;
}

// The DeathScene row's word: group, guard, ally (another ally that fights the enemies) or none
constexpr char const* Word(Helper const& helper)
{
    if (!helper.found)
        return "none";
    if (helper.kind == Kind::Group)
        return "group";
    return helper.kind == Kind::Guard ? "guard" : "ally";
}

// AW12: the strength of a unit and of a side, and `sides` (INTERFACE.md §3.8). A strength is kept in thousandths as a
// whole number, 1000 being one ordinary creature of the bot's level at full health; each unit's is rounded once and
// the sums are whole numbers, so no answer depends on the order of the units

// The one table of the rule: no other place holds a number of it, so a later fit changes the table and no logic
struct StrengthTable
{
    // Another player's base (AW.18): an enemy player, an ally outside the group, known danger's typical bot. The bot's
    // own is its learned worth (Self::worth, AW53), a group member's its own (MemberWorth, WS.43)
    double otherPlayer = 2.5;
    double levelStep = 1.2;       // times this for every level a unit stands above the bot, divided for every one below
    std::int16_t levelSpan = 20;  // the level difference is read between -levelSpan and +levelSpan
    std::array<double, static_cast<std::size_t>(Rank::Count)> rank{1.0, 2.0, 2.0, 20.0};  // a creature's base
    double pet = 0.0;                                                                     // a pet is part of its owner
    double healthExponent = 0.5;  // the health share enters by its square root
    // Tuning value: how near an ally of a kind standsBy names must stand to count before it fights; planar, to the
    // far side of its disc
    float helpYards = 30.0f;
    std::array<bool, static_cast<std::size_t>(Kind::Count)> standsBy{false, true, false, false, false};  // group only
};
constexpr StrengthTable STRENGTH{};

// AW53 (INTERFACE.md §3.9 parts 1 and 2): the bot's worth W is the strength whose fight costs it all its health from
// full, a fight of strength F costing (F / W)^2 of it. Learned from its own fights as two decayed sums (Worth), within
// [WORTH_FLOOR, WORTH_TOP]; at login (WORTH_START, above Self) as if one fight had cost WORTH_PRIOR of its health.
// Tuning values: the prior's weight and the decay (about ten fights of memory). The floor keeps one ordinary creature
// of its level takeable with the reserve (1 / sqrt(1 - RESERVE) = 1.22, rounded up); the top is AW.43's
constexpr double WORTH_PRIOR = 0.5;
constexpr double WORTH_DECAY = 0.9;
constexpr double WORTH_FLOOR = 1.25;
constexpr double WORTH_TOP = 4.0;
// The health a take keeps back (AW.34, AW.39): `target` weighs the unit that would attack at its health less this
// share, so it takes a fight it expects to end with a third of its health. Inside the careful stretch after a death
// the larger CARE_RESERVE (AW.36, tuning)
constexpr double RESERVE = 1.0 / 3.0;
constexpr double CARE_RESERVE = 0.5;

// A unit's strength by its health as a share of 1: its base, times levelStep for every level it stands above the bot
// (divided for every one below), times the share (held within 0 and 1) to healthExponent; rounded once
inline double StrengthFull(double base, int levelDiff)
{
    int const span = STRENGTH.levelSpan;
    return 1000.0 * base * std::pow(STRENGTH.levelStep, std::clamp(levelDiff, -span, span));
}

// The same before the rounding; the price (AT4a) reads it, so one unit prices exactly as its strength
inline double StrengthValue(double full, double share)
{
    return full * std::pow(std::clamp(share, 0.0, 1.0), STRENGTH.healthExponent);
}

inline std::uint32_t StrengthByShare(double base, int levelDiff, double share)
{
    return static_cast<std::uint32_t>(std::lround(StrengthValue(StrengthFull(base, levelDiff), share)));
}

// A unit's strength: the same by its health in percent
inline std::uint32_t Strength(double base, int levelDiff, float healthPct)
{
    return StrengthByShare(base, levelDiff, std::clamp(static_cast<double>(healthPct), 0.0, 100.0) / 100.0);
}

// What a take weighs of the unit that would attack: its base at its health less `reserve` (a share of full health)
inline std::uint32_t StrengthKept(double base, int levelDiff, float healthPct, double reserve)
{
    return StrengthByShare(base, levelDiff, std::clamp(static_cast<double>(healthPct), 0.0, 100.0) / 100.0 - reserve);
}

// Groups-guilds WS16c (WS.43): the one weighing of a group member, read by every side awareness judges (BaseOf) and
// by the party's fight strength (EliteQuest::FightStrength). A member's base is its learned worth in hundredths, at
// its health and level as any unit's; 0, a worth not known (a real player, a bot before its store), is the login
// prior WORTH_START. Another player outside the group stays STRENGTH.otherPlayer
inline double MemberWorth(std::uint32_t worthHundredths)
{
    return worthHundredths ? static_cast<double>(worthHundredths) / 100.0 : WORTH_START;
}

// One unit's strength by its health as a share of 1, whole and less RESERVE, `levelDiff` levels above the reader
struct Weighed
{
    std::uint32_t whole{0};
    std::uint32_t kept{0};
};

inline Weighed Weigh(double base, int levelDiff, double share)
{
    return {StrengthByShare(base, levelDiff, share), StrengthByShare(base, levelDiff, share - RESERVE)};
}

// A member weighed: its worth (MemberWorth) whole and less RESERVE
inline Weighed WeighMember(std::uint32_t worthHundredths, int levelDiff, double share)
{
    return Weigh(MemberWorth(worthHundredths), levelDiff, share);
}

// A unit's base: a creature by its rank, a pet's, a group member's worth (MemberWorth), another player's
inline double BaseOf(Seen const& unit)
{
    if (unit.type == UnitType::Pet)
        return STRENGTH.pet;
    if (unit.type == UnitType::Creature)
        return STRENGTH.rank[std::min(static_cast<std::size_t>(unit.rank), STRENGTH.rank.size() - 1)];
    return unit.kind == Kind::Group ? MemberWorth(unit.worthHundredths) : STRENGTH.otherPlayer;
}

// The same rule for every unit, whichever side it is on: a creature by its rank, a player, a pet; a dead unit is 0
inline std::uint32_t StrengthOf(Seen const& unit)
{
    return unit.busy == Busy::Dead ? 0 : Strength(BaseOf(unit), unit.levelDiff, unit.healthPct);
}

// The bot is a unit like the others: its learned worth as its base, level difference 0, its side's health (AS.59)
inline std::uint32_t StrengthOf(Self const& self) { return Strength(self.worth, 0, SidePct(self)); }

// The strength of a slot or THE_BOT; 0 for a ref that names no unit
inline std::uint32_t StrengthAt(Picture const& picture, std::int16_t ref)
{
    if (ref == THE_BOT)
        return StrengthOf(picture.self);
    return ref >= 0 && ref < picture.count ? StrengthOf(picture.units[ref]) : 0;
}

// The same less `reserve` (StrengthKept): the bot at its worth, a slot at its own base; 0 for a dead unit or no unit
inline std::uint32_t StrengthKeptAt(Picture const& picture, std::int16_t ref, double reserve)
{
    if (ref == THE_BOT)
        return StrengthKept(picture.self.worth, 0, SidePct(picture.self), reserve);
    if (ref < 0 || ref >= picture.count || picture.units[ref].busy == Busy::Dead)
        return 0;
    Seen const& unit = picture.units[ref];
    return StrengthKept(BaseOf(unit), unit.levelDiff, unit.healthPct, reserve);
}

// AV4a: the same at full health
inline double StrengthWholeAt(Picture const& picture, std::int16_t ref)
{
    if (ref == THE_BOT)
        return StrengthFull(picture.self.worth, 0);
    if (ref < 0 || ref >= picture.count || picture.units[ref].busy == Busy::Dead)
        return 0.0;
    return StrengthFull(BaseOf(picture.units[ref]), picture.units[ref].levelDiff);
}

// The worth's two decayed sums (kept by Awareness::Store from the login on, AW.40): the strength beaten, squared, and
// the health it cost, as shares. At login they hold the prior alone, so the worth is WORTH_START
struct Worth
{
    double beaten = WORTH_START * WORTH_START * WORTH_PRIOR;
    double spent = WORTH_PRIOR;
};

// W: the root of the two sums' ratio, held within [WORTH_FLOOR, WORTH_TOP]
inline double WorthOf(Worth const& worth)
{
    double const ratio = worth.spent > 0.0 ? worth.beaten / worth.spent : WORTH_TOP * WORTH_TOP;
    return std::clamp(std::sqrt(ratio), WORTH_FLOOR, WORTH_TOP);
}

// AU51a (§3.9): a unit beside the bot in its fight, as the caller reads it (AU51b: FightInputOf): a group member at
// its learned worth (MemberWorth), another player at STRENGTH.otherPlayer, each at its health; a dead one at 0
constexpr std::size_t FIGHT_MEMBERS_MAX = 8;

struct FightMember
{
    std::uint32_t worthHundredths = 0;  // a group member's learned worth; 0 not known (a real player): the prior
    float healthPct = 0.0f;             // its health; 0 dead
    bool inGroup = false;               // of the bot's group; else another player, at STRENGTH.otherPlayer
    bool fights = false;                // it fights the bot's enemies (the judgement: now; the lesson: it fought)
    bool standsBy = false;              // StandsBy the bot (STRENGTH.standsBy names group members only)
};

// Its strength squared at its health, e = W^2 h: the square of StrengthOf's W h^0.5, written as W W h so that a
// unit's term is exact (the square of a root is not)
inline double MemberTerm(FightMember const& member)
{
    double const base = member.inGroup ? MemberWorth(member.worthHundredths) : STRENGTH.otherPlayer;
    return base * base * (std::clamp(static_cast<double>(member.healthPct), 0.0, 100.0) / 100.0);
}

// A fight as it closed, what the worth reads of it (Awareness::OnFightClose fills it). AS.59: the healths are the
// side's (SidePct): the bot and the pet out and alive at the open, at its maximum health then; a pet that died or went
// in the fight counts with 0 health, so a pet lost in a fight the bot lives through makes it a dear won fight
struct FightLesson
{
    bool closed = false;      // it ended alive or died: not split by running or a logout
    bool died = false;        // it ended in the bot's death
    bool fled = false;        // AU3c: it had a flight (Store::fled), a loss taught at the flight's take
    float startPct = 100.0f;  // the side's health as the fight began
    float lowestPct = -1.0f;  // its lowest health in the fight; below 0 when not known
    float takePct = -1.0f;    // AU3c: the side's health at the flight's take; below 0 when not known
    // An ally beside the bot whose strength is not known (AU51a, AU51b: a striker the picture does not weigh at any
    // judgement of the fight; a group member or another player is a member)
    bool beside = false;
    std::uint8_t enemies = 0;    // the fight's enemies
    bool creaturesOnly = true;   // every enemy a creature (no player, no pet)
    std::uint32_t strength = 0;  // F: the enemies' price (Price) as each entered (thousandths)
    std::uint32_t still = 0;     // AU3c: T, the price of what still stood at the take (the leave's `theirs`)
    bool instanced = false;      // AU51a (AU.11): fought in a dungeon, raid, battleground or arena
    // AU51a: the units beside the bot, the first memberCount, at their worth and health as they entered (the credit
    // counts those that fought)
    std::array<FightMember, FIGHT_MEMBERS_MAX> members{};
    std::uint8_t memberCount = 0;
    double gear = 1.0;  // AU23b: GearLevelRules::GearFactor as the fight began
};

// What the worth learns from (§3.9 part 1, AU.8): a fight closed alive or died, with no ally of unknown strength
// beside the bot (AU51a: members beside it share the credit, LessonShare), outside an instance (AU.11) and with only
// creatures among its enemies. A won fight (alive, no flight) also begun at LEARN_FROM_PCT or more, with its lowest
// health known; a lost one (a death or a flight) from any start, when it cost LOSS_COST_MIN of the side's health or
// more (PLAN's C_MIN, tuning: a leave that cost almost nothing teaches nothing)
constexpr float LEARN_FROM_PCT = 90.0f;
constexpr double LOSS_COST_MIN = 0.05;

constexpr bool Lost(FightLesson const& fight) { return fight.died || fight.fled; }

// The health a lost fight cost, as a share of the side's: from the start to the flight's take (a flight that ended in
// a death too: the take is where the fight was lost), the whole start at a death; below 0 when the take's is not known
constexpr double LossCost(FightLesson const& fight)
{
    double const start = std::clamp(static_cast<double>(fight.startPct), 0.0, 100.0) / 100.0;
    if (!fight.fled)
        return start;
    return fight.takePct < 0.0f
               ? -1.0
               : std::max(0.0, start - std::clamp(static_cast<double>(fight.takePct), 0.0, 100.0) / 100.0);
}

constexpr bool LearnsFrom(FightLesson const& fight)
{
    if (!fight.closed || fight.beside || fight.instanced || fight.enemies == 0 || !fight.creaturesOnly)
        return false;
    if (Lost(fight))
        return LossCost(fight) >= LOSS_COST_MIN;
    return fight.startPct >= LEARN_FROM_PCT && fight.lowestPct >= 0.0f;
}

// AU51a (§3.9): the bot's share of a fight's credit, sigma = e_bot / the sum of e over the bot and the units that
// fought beside it (MemberTerm): the bot at the worth it fought with (AU23b: its gear's factor in) and the side's
// start, each unit at its worth and health as it entered. A won fight spent as the side's strength predicts costs unit
// j h_j F^2 / A, so a credit of F^2 sigma leaves each member's worth where it was (AU3c's I2, per member). A unit that
// only stood by takes no share; another player's goes to nobody: no credit is created. 1 with nobody, by branch: the
// lone lesson is as before
inline double LessonShare(Worth const& worth, FightLesson const& fight)
{
    double others = 0.0;
    std::size_t const count = std::min<std::size_t>(fight.memberCount, FIGHT_MEMBERS_MAX);
    for (std::size_t i = 0; i < count; ++i)
        if (fight.members[i].fights)
            others += MemberTerm(fight.members[i]);
    if (others <= 0.0)
        return 1.0;
    double const w = WorthOf(worth) * fight.gear;
    double const own = w * w * (std::clamp(static_cast<double>(fight.startPct), 0.0, 100.0) / 100.0);
    return own / (own + others);
}

// AT61 (§3.13 rule 2, AU.8): the bot's own time for a fight against one creature, what a way past is weighed against:
// the plain mean of its closed fights against one (won, died or fled: a fled fight closes after the flight, so its
// seconds hold the flight), FIGHT_SECONDS_FIRST before the first; from the login on (Awareness::Store, no table)
constexpr float FIGHT_SECONDS_FIRST = 10.0f;  // the worlds' median fight is 9.5 s

struct FightTime
{
    double seconds = 0.0;
    std::uint32_t fights = 0;
};

constexpr bool TimesFight(FightLesson const& fight)
{
    return fight.closed && fight.enemies == 1 && fight.creaturesOnly;
}

inline FightTime Timed(FightTime time, FightLesson const& fight, std::uint32_t ms)
{
    if (TimesFight(fight))
    {
        time.seconds += static_cast<double>(ms) / 1000.0;
        ++time.fights;
    }
    return time;
}

inline float FightSecondsOf(FightTime const& time)
{
    return time.fights ? static_cast<float>(time.seconds / time.fights) : FIGHT_SECONDS_FIRST;
}

// AV4a: what a fight costs a walk (awareness-supervised INTERFACE.md §2, AV.25), in seconds: the fight, then the rest
// that gives back `healthLost` (TargetAnswer), a share of the bot's health, at `pace`, that share a second. A bot that
// gives back next to nothing rests at MEAL_PACE_LEAST, so a fight it takes always has a price
constexpr float MEAL_PACE_LEAST = 1.0f / 600.0f;

inline float FightPriceOf(float fightSeconds, float healthLost, float pace)
{
    return fightSeconds + healthLost / std::max(pace, MEAL_PACE_LEAST);
}

// The sums after a fight: unchanged for a fight it does not learn from; else both decay and the health it cost is
// added. A won fight adds F^2 sigma to the strength beaten (sigma the bot's share, LessonShare: 1 alone). A lost one
// (PLAN §3.3) adds min((F^2 - T^2) sigma, W^2 cost) with W as it stood, T what still stood at the take (0 at a death):
// an upper bound on the worth, so a loss never raises it and one that went exactly as W predicted leaves it unchanged.
// AU23b (AU.25): F and T are divided by the gear's factor, so a fight in broken gear teaches the whole-geared worth
inline Worth Learned(Worth const& worth, FightLesson const& fight)
{
    if (!LearnsFrom(fight))
        return worth;
    double const w = WorthOf(worth);
    double const f = static_cast<double>(fight.strength) / 1000.0 / fight.gear;
    double const share = LessonShare(worth, fight);
    double cost = 0.0;
    double beaten = f * f * share;
    if (Lost(fight))
    {
        double const t = fight.fled ? static_cast<double>(fight.still) / 1000.0 / fight.gear : 0.0;
        cost = LossCost(fight);
        beaten = std::min(std::max(0.0, (f * f - t * t) * share), w * w * cost);
    }
    else
    {
        double const start = std::clamp(static_cast<double>(fight.startPct), 0.0, 100.0) / 100.0;
        double const lowest = std::clamp(static_cast<double>(fight.lowestPct), 0.0, 100.0) / 100.0;
        cost = std::max(0.0, start - lowest);
    }
    Worth next;
    next.beaten = WORTH_DECAY * worth.beaten + beaten;
    next.spent = WORTH_DECAY * worth.spent + cost;
    return next;
}

// AS.59: the `FightLesson` row of every closed fight. Its word: `learned` (a won fight), `lost` (AU3c: a death or a
// flight it learned from), else the first gate that kept the worth from learning: `fled` (a flight that taught
// nothing), `many` (more enemies than the store keeps), `split`, `logout`, `hurt` (a won fight begun below
// LEARN_FROM_PCT, a death below LOSS_COST_MIN), `instance` (AU51a, AU.11), `beside` (an ally of unknown strength),
// `player` (not creatures only), `unknown` (no enemy or no lowest health). A grouped fight that learned is `learned`
inline char const* LessonWord(FightLesson const& fight, bool many, bool split, bool logout)
{
    if (!many && Lost(fight) && LearnsFrom(fight))
        return "lost";
    if (fight.fled)
        return "fled";
    if (many)
        return "many";
    if (split)
        return "split";
    if (logout)
        return "logout";
    if (fight.died ? LossCost(fight) < LOSS_COST_MIN : fight.startPct < LEARN_FROM_PCT)
        return "hurt";
    if (fight.instanced)
        return "instance";
    if (fight.beside)
        return "beside";
    if (!fight.creaturesOnly)
        return "player";
    return LearnsFrom(fight) ? "learned" : "unknown";
}

// Its id: the side's start % | the side's lowest % << 7 | the pet's share % << 14 | died << 21 (7 bits each, then 1)
inline std::uint32_t LessonId(FightLesson const& fight, float petShare)
{
    auto pct = [](float value) { return static_cast<std::uint32_t>(std::lround(std::clamp(value, 0.0f, 100.0f))); };
    return pct(fight.startPct) | pct(std::max(0.0f, fight.lowestPct)) << 7 | pct(petShare * 100.0f) << 14 |
           std::uint32_t{fight.died} << 21;
}

// Its amount: F in thousandths (24 bits) | the worth after it in hundredths << 24 (9 bits) | the bot's own start %
// << 33 | its own lowest % << 40 (7 bits each): the own healths are the old rule's cost, for a replay
inline std::uint64_t LessonAmount(FightLesson const& fight, double worthAfter, float ownStartPct, float ownLowestPct)
{
    auto pct = [](float value) { return static_cast<std::uint64_t>(std::lround(std::clamp(value, 0.0f, 100.0f))); };
    std::uint64_t const worth = static_cast<std::uint64_t>(std::lround(std::clamp(worthAfter * 100.0, 0.0, 511.0)));
    return std::min<std::uint64_t>(fight.strength, 0xFFFFFF) | worth << 24 | pct(ownStartPct) << 33 |
           pct(ownLowestPct) << 40;
}

// A side's strength: the sum of its units'
inline std::uint32_t StrengthOf(Picture const& picture, UnitList const& list)
{
    std::uint32_t sum = 0;
    for (std::uint8_t i = 0; i < list.size; ++i)
        sum += StrengthAt(picture, list.refs[i]);
    return sum;
}

// AT4a (§3.3, AT.6): whether an enemy can act. One that flees (the engine's fleeing state, or its generators for
// fear, timed flight and running for help) or that a control effect holds costs nothing while that lasts
enum class Acting : std::uint8_t
{
    Acts,
    Flees,
    Held
};

constexpr char const* Word(Acting acting)
{
    switch (acting)
    {
        case Acting::Acts:
            return "acts";
        case Acting::Flees:
            return "flees";
        case Acting::Held:
            return "held";
        default:
            return "?";
    }
}

// AT5a: the engine's signs that an enemy cannot act (Awareness::StatesOf), one bit each: the fleeing unit state and
// the generators of fear, timed flight and running for help; a stun or confusion (state or aura), a fear aura, and a
// melee creature rooted out of the bot's reach
enum class EnemyState : std::uint8_t
{
    Fleeing,
    FearMotion,
    TimedFlight,
    SeeksHelp,
    Stunned,
    Confused,
    Feared,
    RootedAway,
    Count
};

constexpr std::uint16_t StateBit(EnemyState state)
{
    return static_cast<std::uint16_t>(1u << static_cast<unsigned>(state));
}

constexpr char const* Word(EnemyState state)
{
    switch (state)
    {
        case EnemyState::Fleeing:
            return "fleeing";
        case EnemyState::FearMotion:
            return "fear-motion";
        case EnemyState::TimedFlight:
            return "timed-flight";
        case EnemyState::SeeksHelp:
            return "seeks-help";
        case EnemyState::Stunned:
            return "stunned";
        case EnemyState::Confused:
            return "confused";
        case EnemyState::Feared:
            return "feared";
        case EnemyState::RootedAway:
            return "rooted-away";
        default:
            return "?";
    }
}

// A control effect holds the enemy before it counts as fleeing (a feared one runs by the fear's generator too)
constexpr Acting ActingOf(std::uint16_t states)
{
    std::uint16_t const held = StateBit(EnemyState::Stunned) | StateBit(EnemyState::Confused) |
                               StateBit(EnemyState::Feared) | StateBit(EnemyState::RootedAway);
    if (states & held)
        return Acting::Held;
    return states ? Acting::Flees : Acting::Acts;
}

// A unit as the fight's price reads it: its strength at full health and at its health (unrounded), whether it acts
struct PricedUnit
{
    double full = 0.0;
    double strength = 0.0;
    bool acts = true;
};

inline PricedUnit PricedOf(double base, int levelDiff, float healthPct, bool acts = true)
{
    double const full = StrengthFull(base, levelDiff);
    return {full, StrengthValue(full, std::clamp(static_cast<double>(healthPct), 0.0, 100.0) / 100.0), acts};
}

inline PricedUnit PricedOf(Seen const& unit)
{
    return unit.busy == Busy::Dead ? PricedUnit{} : PricedOf(BaseOf(unit), unit.levelDiff, unit.healthPct);
}

// The fight's price squared (thousandths squared), W^2 times the health it costs. Each acting enemy costs its strength
// for as long as it lives, killed one after another in the order by health share, lowest first: of all orders the one
// that costs least, so neither the input's order nor a rise of one enemy's health can lower it. The bot itself kills
// the lowest absolute health first (DpsTargetValue), the same order for enemies of equal maximum health. An enemy that
// cannot act comes after them, for its own kill alone; when it acts again the fight is judged again
inline double PriceSquared(PricedUnit const* units, std::size_t count)
{
    std::array<PricedUnit, PICTURE_SIZE> sorted{};
    count = std::min(count, sorted.size());
    std::copy(units, units + count, sorted.begin());
    // Its kill's length is full x share, and share orders as strength / full; the full order makes ties exact
    auto const ratio = [](PricedUnit const& unit) { return unit.full > 0.0 ? unit.strength / unit.full : 0.0; };
    std::sort(sorted.begin(), sorted.begin() + count,
              [&ratio](PricedUnit const& a, PricedUnit const& b)
              {
                  if (a.acts != b.acts)
                      return a.acts;
                  if (ratio(a) != ratio(b))
                      return ratio(a) < ratio(b);
                  return a.full != b.full ? a.full < b.full : a.strength < b.strength;
              });
    double squared = 0.0;
    double killed = 0.0;  // the acting enemies' kills so far, each full x share (thousandths)
    for (std::size_t i = 0; i < count; ++i)
    {
        PricedUnit const& unit = sorted[i];
        if (unit.full <= 0.0 || unit.strength <= 0.0)
            continue;
        if (!unit.acts)
        {
            squared += unit.strength * unit.strength;
            continue;
        }
        killed += unit.strength * unit.strength / unit.full;
        squared += unit.full * killed;
    }
    return squared;
}

// The price as a strength (thousandths), comparable with `ours` (Takes) and written in rows as `theirs`; W cancels,
// so it needs no worth of the side it prices. One enemy prices exactly as its Strength, so a single fight's lesson
// and verdict stand as before
inline std::uint32_t Price(PricedUnit const* units, std::size_t count)
{
    std::size_t priced = 0;
    std::size_t last = 0;
    for (std::size_t i = 0; i < count; ++i)
    {
        if (units[i].full > 0.0 && units[i].strength > 0.0)
        {
            ++priced;
            last = i;
        }
    }
    if (priced == 1)
        return static_cast<std::uint32_t>(std::lround(units[last].strength));
    return static_cast<std::uint32_t>(std::lround(std::sqrt(PriceSquared(units, count))));
}

// A side's price on the picture (`target`): the picture knows no unit's state, so every unit acts
inline std::uint32_t PriceOf(Picture const& picture, UnitList const& list)
{
    std::array<PricedUnit, PICTURE_SIZE> units{};
    std::size_t count = 0;
    for (std::uint8_t i = 0; i < list.size && count < units.size(); ++i)
    {
        std::int16_t const ref = list.refs[i];
        if (ref == THE_BOT)
            units[count++] = PricedOf(picture.self.worth, 0, SidePct(picture.self));
        else if (ref >= 0 && ref < picture.count)
            units[count++] = PricedOf(picture.units[ref]);
    }
    return Price(units.data(), count);
}

// It stands by this place (§3.8 `target` step 3 and the point's support): a living ally of a kind standsBy names
// within helpYards, planar and to the far side of its disc, so an ally known less exactly never counts sooner
inline bool StandsBy(Seen const& unit, float x, float y)
{
    std::size_t const kind = static_cast<std::size_t>(unit.kind);
    return unit.side == Side::Ally && kind < STRENGTH.standsBy.size() && STRENGTH.standsBy[kind] &&
           unit.busy != Busy::Dead && PlanarDistance(unit.x, unit.y, x, y) + unit.estimateRadius <= STRENGTH.helpYards;
}

// The fight as it stands around a unit; strengths in thousandths
struct SidesAnswer
{
    bool holds = true;
    std::uint32_t ours = 0;    // the unit's strength and that of every unit beside it
    std::uint32_t theirs = 0;  // that of every unit against it
    UnitList helpers;          // the units beside it
    UnitList enemies;          // the units against it
};

// `sides` (§3.8): around a slot or THE_BOT, from the links alone (SidesAround). Whoever fights one of the unit's
// opponents is beside it, whatever its colour and distance, and nobody else is; a unit that only stands near is not
// in the fight. A unit in no fight holds with theirs 0. Reads nothing learned
inline SidesAnswer JudgeSides(Picture const& picture, std::int16_t unit)
{
    Sides const sides = SidesAround(picture, unit);
    SidesAnswer answer;
    answer.helpers = sides.beside;
    answer.enemies = sides.against;
    answer.ours = StrengthAt(picture, unit) + StrengthOf(picture, sides.beside);
    answer.theirs = StrengthOf(picture, sides.against);
    answer.holds = answer.ours >= answer.theirs;
    return answer;
}

constexpr char const* Word(SidesAnswer const& answer) { return answer.holds ? "holds" : "outweighed"; }

// AW7: the point judgement and the safe-point search (INTERFACE.md §3.2, §3.3). A judgement decides nothing; its
// caller chooses

// The picture's radius, planar: the fill's sight range, so a rule can say what the picture cannot vouch for
constexpr float PICTURE_YARDS = 100.0f;
// Tuning values (§3.2): what a walking creature covers in the picture's 1000 ms, rounded up; the time a risen bot
// needs to be on its feet; the reach of a creature the picture does not hold (5 levels above, detection range 20)
constexpr float POINT_MARGIN_YARDS = 3.0f;
constexpr float PATH_AHEAD_SECONDS = 10.0f;
constexpr float UNSEEN_REACH_YARDS = 25.0f;
// The clearance when no unit counts
constexpr float CLEARANCE_NONE = 1000.0f;
// Tuning values (§3.3): the rings' step, the room that makes every clear point equally good, the walkable tests of
// one call, the ground's height against the centre's, and how much longer than the straight line a path may be
constexpr float RING_STEP_YARDS = 7.75f;
constexpr float COMFORT_YARDS = 10.0f;
constexpr std::uint32_t WALK_TESTS_MAX = 8;
constexpr float WALK_Z_YARDS = 15.0f;
constexpr float WALK_DETOUR = 2.0f;
constexpr float WALK_DETOUR_YARDS = 5.0f;
// AS9: a bot wades water up to this deep (engine depth `level - ground`, AS8 T3: wading read 0.13 to 0.98, a pond 1.55
// and more) and swims deeper
constexpr float WADE_YARDS = 1.2f;
constexpr bool WadeOk(float waterLevel, float ground) { return waterLevel <= ground + WADE_YARDS; }
// The most candidates one search judges: the centre and 6 rings, a radius up to 46.5 yd
constexpr std::size_t CANDIDATES_MAX = 127;

// Who reaches a point, and how far outside every reach it lies
struct PointAnswer
{
    bool clear = true;                 // no counting unit reaches it
    std::uint32_t reaching = 0;        // how many reach it
    std::uint64_t nearest = 0;         // the reaching unit with the smallest over, 0 for none
    float clearance = CLEARANCE_NONE;  // the smallest over of all counting units; negative inside a reach
    std::int16_t topLevelDiff = 0;     // the highest level difference among the reaching units
    Rank topRank = Rank::Normal;       // and the highest rank
    bool inView = false;               // the picture can vouch for the point
    std::uint32_t weight = 0;          // AW12: the strength of the units that reach it
    std::uint32_t support = 0;         // AW12: the strength of the allies that stand by it (StandsBy)
};

inline bool operator==(PointAnswer const& a, PointAnswer const& b)
{
    return a.clear == b.clear && a.reaching == b.reaching && a.nearest == b.nearest && a.clearance == b.clearance &&
           a.topLevelDiff == b.topLevelDiff && a.topRank == b.topRank && a.inView == b.inView && a.weight == b.weight &&
           a.support == b.support;
}

// It counts for a point: a living hostile creature that would attack this bot on sight, whatever it is busy with
constexpr bool CountsForPoint(Seen const& unit)
{
    return unit.side == Side::Enemy && unit.type == UnitType::Creature && unit.reachYards > 0.0f &&
           unit.busy != Busy::Dead;
}

// AW50 (§3.2): a creature's route ahead, from its place through the `nodes` points (`xs`, `ys`) in the order it walks
// them, cut where the summed length reaches `yards`: at most PATH_AHEAD_POINTS points, a point within 0.1 yd of the
// one before skipped. A wait at a node counts as no time. `zs`: the nodes' heights, else the unit's own
inline void SetRouteAhead(Seen& unit, float const* xs, float const* ys, std::size_t nodes, float yards,
                          float const* zs = nullptr)
{
    unit.aheadCount = 0;
    float fromX = unit.x;
    float fromY = unit.y;
    float fromZ = unit.z;
    float left = yards;
    for (std::size_t i = 0; i < nodes && left > 0.0f && unit.aheadCount < PATH_AHEAD_POINTS; ++i)
    {
        float const step = PlanarDistance(fromX, fromY, xs[i], ys[i]);
        if (step < 0.1f)
            continue;
        float const part = std::min(1.0f, left / step);
        unit.aheadX[unit.aheadCount] = fromX + part * (xs[i] - fromX);
        unit.aheadY[unit.aheadCount] = fromY + part * (ys[i] - fromY);
        float const toZ = zs ? zs[i] : unit.z;
        unit.aheadZ[unit.aheadCount] = fromZ + part * (toZ - fromZ);
        ++unit.aheadCount;
        left -= step;
        fromX = xs[i];
        fromY = ys[i];
        fromZ = toZ;
    }
}

// The planar distance from a point to the segment from a to b (to a where the two are one point)
inline float SegmentDistance(float ax, float ay, float bx, float by, float x, float y)
{
    double const dx = double(bx) - ax;
    double const dy = double(by) - ay;
    double const lengthSq = dx * dx + dy * dy;
    double const along =
        lengthSq > 0.0 ? std::clamp(((double(x) - ax) * dx + (double(y) - ay) * dy) / lengthSq, 0.0, 1.0) : 0.0;
    return static_cast<float>(std::hypot(ax + along * dx - x, ay + along * dy - y));
}

// The planar distance from a unit's ground to a point: an evading creature's home; a creature on a path along its
// route ahead (AW50), without one along the stretch its velocity walks in PATH_AHEAD_SECONDS; every other unit's
// place. A point behind a creature on a path measures from its place
inline float GroundDistance(Seen const& unit, float x, float y)
{
    if (unit.busy == Busy::Evading)
        return PlanarDistance(unit.homeX, unit.homeY, x, y);
    if (unit.busy == Busy::OnPath && unit.aheadCount > 0)
    {
        float distance = SegmentDistance(unit.x, unit.y, unit.aheadX[0], unit.aheadY[0], x, y);
        for (std::size_t i = 1; i < unit.aheadCount && i < PATH_AHEAD_POINTS; ++i)
            distance = std::min(distance, SegmentDistance(unit.aheadX[i - 1], unit.aheadY[i - 1], unit.aheadX[i],
                                                          unit.aheadY[i], x, y));
        return distance;
    }
    if (unit.busy != Busy::OnPath || (unit.moveX == 0.0f && unit.moveY == 0.0f))
        return PlanarDistance(unit.x, unit.y, x, y);
    double const dx = double(unit.moveX) * PATH_AHEAD_SECONDS;
    double const dy = double(unit.moveY) * PATH_AHEAD_SECONDS;
    double const along = ((double(x) - unit.x) * dx + (double(y) - unit.y) * dy) / (dx * dx + dy * dy);
    // A point behind it measures from its place, exactly as for a unit that stands
    if (along <= 0.0)
        return PlanarDistance(unit.x, unit.y, x, y);
    double const t = std::min(along, 1.0);
    return static_cast<float>(std::hypot(unit.x + t * dx - x, unit.y + t * dy - y));
}

// How many yards the point lies outside the unit's reach, measured against its estimate's disc (negative inside)
inline float OverOf(Seen const& unit, float x, float y)
{
    return std::max(0.0f, GroundDistance(unit, x, y) - unit.estimateRadius) - unit.reachYards;
}

// A mark per slot of a picture (AW56: the units JudgePoint skips)
using UnitMask = std::array<bool, PICTURE_SIZE>;

// How far from the bot the picture holds every creature: PICTURE_YARDS, or while enemies were left out the farthest
// kept enemy, since Admit keeps each side's nearest
inline float ViewYards(Picture const& picture)
{
    if (!picture.leftOut[static_cast<std::size_t>(Side::Enemy)])
        return PICTURE_YARDS;
    float farthest = 0.0f;
    for (std::size_t i = 0; i < picture.count; ++i)
        if (picture.units[i].side == Side::Enemy)
            farthest = std::max(farthest, DistanceToDisc(picture.units[i], picture.self.x, picture.self.y));
    return std::min(PICTURE_YARDS, farthest);
}

// Who reaches this point (§3.2): every counting unit whose over is at most POINT_MARGIN_YARDS. In view when the
// bot's distance to the point plus the larger of UNSEEN_REACH_YARDS and the largest counting reach plus the margin
// stays within what the picture covers (ViewYards).
// Its strengths (§3.8): `weight` of the units that reach it, `support` of the allies that stand by it.
// AW56: the slots `skip` marks (a retreat's chasers, §3.10 part 3) count for neither the reach nor the clearance; the
// view stays the whole picture's
inline PointAnswer JudgePoint(Picture const& picture, float x, float y, UnitMask const* skip = nullptr)
{
    PointAnswer answer;
    float nearestOver = 0.0f;
    float unseenReach = UNSEEN_REACH_YARDS;
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        Seen const& unit = picture.units[i];
        if (StandsBy(unit, x, y))
            answer.support += StrengthOf(unit);
        if (!CountsForPoint(unit))
            continue;
        unseenReach = std::max(unseenReach, unit.reachYards);
        if (skip && (*skip)[i])
            continue;
        float const over = OverOf(unit, x, y);
        answer.clearance = std::min(answer.clearance, over);
        if (over > POINT_MARGIN_YARDS)
            continue;
        if (!answer.reaching || over < nearestOver || (over == nearestOver && unit.guid < answer.nearest))
        {
            nearestOver = over;
            answer.nearest = unit.guid;
        }
        answer.topLevelDiff = answer.reaching ? std::max(answer.topLevelDiff, unit.levelDiff) : unit.levelDiff;
        answer.topRank = answer.reaching ? std::max(answer.topRank, unit.rank) : unit.rank;
        answer.weight += StrengthOf(unit);
        ++answer.reaching;
    }
    answer.clear = answer.reaching == 0;
    answer.inView =
        PlanarDistance(picture.self.x, picture.self.y, x, y) + unseenReach + POINT_MARGIN_YARDS <= ViewYards(picture);
    return answer;
}

// Why `target` leaves a target
enum class TargetReason : std::uint8_t
{
    None,     // it takes it
    Strong,   // the target alone is stronger than the bot's side
    Many,     // the fight with those that join is
    Unknown,  // the target is not a living unit of the picture
    Count
};

constexpr char const* Word(TargetReason reason)
{
    switch (reason)
    {
        case TargetReason::None:
            return "none";
        case TargetReason::Strong:
            return "strong";
        case TargetReason::Many:
            return "many";
        case TargetReason::Unknown:
            return "unknown";
        default:
            return "?";
    }
}

// AT2a: why a unit joins the fight `target` judges: the engine's call at the pull, or the clause of the approach that
// matched it (ApproachClause; a creature on a path has no clause of its own, AW.44: its route ahead is its ground).
// AT6a: Formation, the target's formation brings it (JoinFormation)
enum class JoinClause : std::uint8_t
{
    None,
    Call,
    Reach,
    Wander,
    Formation
};

constexpr char const* Word(JoinClause clause)
{
    switch (clause)
    {
        case JoinClause::Call:
            return "call";
        case JoinClause::Formation:
            return "formation";
        case JoinClause::Reach:
            return "reach";
        case JoinClause::Wander:
            return "wander";
        default:
            return "none";
    }
}

// AT2a: the joiners a left target's row names; more are only counted
constexpr std::size_t JOINERS_NAMED = 3;

struct Joiner
{
    std::uint32_t entry = 0;  // a player's is 0
    JoinClause clause = JoinClause::None;
};

// The fight as it would stand; strengths in thousandths
struct TargetAnswer
{
    bool take = false;
    TargetReason reason = TargetReason::Unknown;
    std::uint32_t ours = 0;
    std::uint32_t weight = 0;  // the fight's strength: `theirs` of that picture
    UnitList joins;            // the units given the bot in step 2, slots of the picture asked
    std::uint8_t others = 0;   // AT2a: the enemies beside the target, the joiners and those already fighting
    std::array<Joiner, JOINERS_NAMED> named{};  // AT2a: the first of `joins`
    // AV4a (AV.25): the share of its health the bot's side loses in this fight, at most 1: (`weight` / the side's
    // strength at full health) squared, the worth's own equation (WorthOf). 0 for an unknown target
    float healthLost = 0.0f;
};

constexpr char const* Word(TargetAnswer const& answer) { return answer.take ? "take" : "leave"; }

// AW14: a caller's row about a candidate it leaves comes at most once per candidate and this many seconds
constexpr std::int64_t TARGET_ROW_SECONDS = 60;

// Whether that row is due: never written (last 0) or written at least TARGET_ROW_SECONDS before now (seconds)
constexpr bool RowDue(std::int64_t lastWrite, std::int64_t now)
{
    return lastWrite == 0 || now - lastWrite >= TARGET_ROW_SECONDS;
}

// AW53 (§3.9 part 3): the approach, the segment from the place of the unit that would attack to the place it fights
// from (the target's, until phase D's pull place replaces that end); its height runs linear from one end's to the
// other's
struct Approach
{
    float fromX = 0.0f;
    float fromY = 0.0f;
    float fromZ = 0.0f;
    float toX = 0.0f;
    float toY = 0.0f;
    float toZ = 0.0f;
    float seconds = 0.0f;  // AT1a: how long the approach takes; 0 when unknown
};

// The planar distance between the segments a-b and c-d (either may be one point): 0 where they cross, else the least
// of each end's distance to the other segment
inline float SegmentsDistance(float ax, float ay, float bx, float by, float cx, float cy, float dx, float dy)
{
    auto cross = [](double ox, double oy, double px, double py, double qx, double qy)
    { return (px - ox) * (qy - oy) - (py - oy) * (qx - ox); };
    double const c1 = cross(ax, ay, bx, by, cx, cy);
    double const c2 = cross(ax, ay, bx, by, dx, dy);
    double const c3 = cross(cx, cy, dx, dy, ax, ay);
    double const c4 = cross(cx, cy, dx, dy, bx, by);
    if (((c1 < 0.0 && c2 > 0.0) || (c1 > 0.0 && c2 < 0.0)) && ((c3 < 0.0 && c4 > 0.0) || (c3 > 0.0 && c4 < 0.0)))
        return 0.0f;
    return std::min(std::min(SegmentDistance(ax, ay, bx, by, cx, cy), SegmentDistance(ax, ay, bx, by, dx, dy)),
                    std::min(SegmentDistance(cx, cy, dx, dy, ax, ay), SegmentDistance(cx, cy, dx, dy, bx, by)));
}

// The steps of the search along the approach: the bracket shrinks to 0.618^steps of the approach's length
constexpr int APPROACH_STEPS = 40;

// Whether a ground piece reaches the approach: the planar segment a-b (a creature's route ahead, or one point) at the
// height `z`, widened on the map by `radius`, comes within `reach` plus POINT_MARGIN_YARDS of a point of the approach,
// straight in three dimensions. That distance is a point's distance to a flat set, convex along the approach, so a
// golden-section search finds its least; a piece farther on the map than that is not searched.
// AT1a: only a point of the approach within `band` of `z` in height counts. The approach's height is linear, so those
// points are one stretch of it, and the search runs over that stretch alone; with no such point nothing reaches
inline bool PieceReaches(Approach const& approach, float ax, float ay, float bx, float by, float z, float radius,
                         float reach, float band)
{
    float const limit = reach + POINT_MARGIN_YARDS;
    float const planar = SegmentsDistance(ax, ay, bx, by, approach.fromX, approach.fromY, approach.toX, approach.toY);
    if (planar - radius > limit + 0.01f)
        return false;
    double low = 0.0;
    double high = 1.0;
    double const rise = double(approach.toZ) - approach.fromZ;
    double const bottom = double(z) - band - approach.fromZ;
    double const top = double(z) + band - approach.fromZ;
    if (rise == 0.0)
    {
        if (bottom > 0.0 || top < 0.0)
            return false;
    }
    else
    {
        low = std::max(low, std::min(bottom / rise, top / rise));
        high = std::min(high, std::max(bottom / rise, top / rise));
        if (low > high)
            return false;
    }
    auto over = [&](double t)
    {
        float const x = static_cast<float>(approach.fromX + t * (double(approach.toX) - approach.fromX));
        float const y = static_cast<float>(approach.fromY + t * (double(approach.toY) - approach.fromY));
        double const height = approach.fromZ + t * rise;
        double const flat = std::max(0.0f, SegmentDistance(ax, ay, bx, by, x, y) - radius);
        return std::hypot(flat, double(z) - height) - limit;
    };
    constexpr double GOLDEN = 0.6180339887498949;
    double c = high - GOLDEN * (high - low);
    double d = low + GOLDEN * (high - low);
    double overC = over(c);
    double overD = over(d);
    for (int step = 0; step < APPROACH_STEPS && overC > 0.0 && overD > 0.0; ++step)
    {
        if (overC <= overD)
        {
            high = d;
            d = c;
            overD = overC;
            c = high - GOLDEN * (high - low);
            overC = over(c);
        }
        else
        {
            low = c;
            c = d;
            overC = overD;
            d = low + GOLDEN * (high - low);
            overD = over(d);
        }
    }
    return std::min(overC, overD) <= 0.0;
}

// The unit's ground at the approach's end, as §3.8's join by reach measured it (GroundDistance, its estimate's disc),
// within its height band (AT1a)
inline bool ReachesEnd(Seen const& unit, float x, float y, float z)
{
    float const planar = std::max(0.0f, GroundDistance(unit, x, y) - unit.estimateRadius);
    float const groundZ = unit.busy == Busy::Evading ? unit.homeZ : unit.z;
    return std::fabs(groundZ - z) <= unit.bandYards &&
           std::hypot(planar, groundZ - z) - unit.reachYards <= POINT_MARGIN_YARDS;
}

// AT1a: whether a wanderer can be near the approach by its end: the disc about its place that its pace covers in the
// approach's time (its estimate's disc added) comes within its reach plus POINT_MARGIN_YARDS of the approach on the
// map. An unknown pace or time: it can, from anywhere in its wander disc
inline bool WanderArrives(Seen const& unit, Approach const& approach)
{
    if (unit.wanderSpeed <= 0.0f || approach.seconds <= 0.0f)
        return true;
    float const radius = unit.estimateRadius + unit.wanderSpeed * approach.seconds;
    return SegmentDistance(approach.fromX, approach.fromY, approach.toX, approach.toY, unit.x, unit.y) - radius <=
           unit.reachYards + POINT_MARGIN_YARDS;
}

// `target` step 2 by place (§3.9 part 3): a unit that counts for a point (§3.2) and that the bot's place or the
// approach's end sees (AT1a: inSight, endSees) joins when
// - reach: from its ground as §3.2 gives it (an evading creature's home at its home's height, a creature on a path
//   along its route ahead, else its place; the planar part against its estimate's disc) its reach plus
//   POINT_MARGIN_YARDS covers a point of the approach within its height band of that ground (bandYards), the end
//   included; the bot's own place is no end of its own (AT1a), only the approach's first point;
// - wander: it wanders (wanderYards above 0), its wander disc about its home, at its home's height, grown by its reach
//   plus the margin, meets the approach within its band, and with its pace known it can get there in time
//   (WanderArrives; the two discs are tested apart, which counts the wanderer wherever it can be and maybe more).
// A creature on a path has no clause of its own (AW.44): its stored route ahead is its ground. Speed enters only the
// wander's pace. AT1b: `endSees` stands for the unit's own, the end's sight being the judged target's. AT2a: the clause
// that matched first, None when it does not join
inline JoinClause ApproachClause(Seen const& unit, Approach const& approach, bool endSees)
{
    if (!CountsForPoint(unit) || (!unit.inSight && !endSees))
        return JoinClause::None;
    if (ReachesEnd(unit, approach.toX, approach.toY, approach.toZ))
        return JoinClause::Reach;
    float const band = unit.bandYards;
    float const reach = unit.reachYards;
    if (unit.wanderYards > 0.0f &&
        PieceReaches(approach, unit.homeX, unit.homeY, unit.homeX, unit.homeY, unit.homeZ, unit.wanderYards, reach,
                     band) &&
        WanderArrives(unit, approach))
        return JoinClause::Wander;
    float const radius = unit.estimateRadius;
    auto const reached = [](bool met) { return met ? JoinClause::Reach : JoinClause::None; };
    if (unit.busy == Busy::Evading)
        return reached(
            PieceReaches(approach, unit.homeX, unit.homeY, unit.homeX, unit.homeY, unit.homeZ, radius, reach, band));
    if (unit.busy == Busy::OnPath && unit.aheadCount > 0)
    {
        if (PieceReaches(approach, unit.x, unit.y, unit.aheadX[0], unit.aheadY[0], unit.z, radius, reach, band))
            return JoinClause::Reach;
        for (std::size_t i = 1; i < unit.aheadCount && i < PATH_AHEAD_POINTS; ++i)
            if (PieceReaches(approach, unit.aheadX[i - 1], unit.aheadY[i - 1], unit.aheadX[i], unit.aheadY[i], unit.z,
                             radius, reach, band))
                return JoinClause::Reach;
        return JoinClause::None;
    }
    if (unit.busy == Busy::OnPath && (unit.moveX != 0.0f || unit.moveY != 0.0f))
        return reached(PieceReaches(approach, unit.x, unit.y, unit.x + unit.moveX * PATH_AHEAD_SECONDS,
                                    unit.y + unit.moveY * PATH_AHEAD_SECONDS, unit.z, radius, reach, band));
    return reached(PieceReaches(approach, unit.x, unit.y, unit.x, unit.y, unit.z, radius, reach, band));
}

inline bool JoinsOnApproach(Seen const& unit, Approach const& approach, bool endSees)
{
    return ApproachClause(unit, approach, endSees) != JoinClause::None;
}

inline bool JoinsOnApproach(Seen const& unit, Approach const& approach)
{
    return JoinsOnApproach(unit, approach, unit.endSees);
}

// The approach `target` judges: from `self` (THE_BOT or a slot) to the target's place; its time from the bot's speed
// (AT1a), a slot's not known
inline Approach ApproachOf(Picture const& picture, std::int16_t self, std::int16_t target)
{
    bool const bot = self == THE_BOT;
    Seen const& aim = picture.units[target];
    float const selfX = bot ? picture.self.x : picture.units[self].x;
    float const selfY = bot ? picture.self.y : picture.units[self].y;
    float const selfZ = bot ? picture.self.z : picture.units[self].z;
    Approach approach{selfX, selfY, selfZ, aim.x, aim.y, aim.z};
    if (bot && picture.self.speed > 0.0f)
        approach.seconds = std::sqrt((aim.x - selfX) * (aim.x - selfX) + (aim.y - selfY) * (aim.y - selfY) +
                                     (aim.z - selfZ) * (aim.z - selfZ)) /
                           picture.self.speed;
    return approach;
}

// AT1b: a picture's units as bits, for the end's sight of one judgement (AsTaken's `endBlind`)
static_assert(PICTURE_SIZE <= 32, "a unit's bit must fit in 32 bits");
constexpr std::uint32_t UnitBit(std::size_t slot) { return std::uint32_t(1) << slot; }

// AT6a (AT.9): the engine's formation rule, two bits of the formation row's groupAI (core CreatureGroups.h,
// GroupAIFlags)
constexpr std::uint16_t FORMATION_MEMBERS_ASSIST_LEADER = 0x001;
constexpr std::uint16_t FORMATION_LEADER_ASSISTS_MEMBERS = 0x002;

// Whether the target's formation enters the target's fight (core CreatureGroup::MemberEngagingTarget): the leader
// engaged calls the members under MEMBER_ASSIST_LEADER, another member engaged calls the rest and the leader under
// LEADER_ASSIST_MEMBER. `groupAI` is the engaged unit's own formation row's
constexpr bool FormationCalls(std::uint16_t groupAI, bool targetLeads)
{
    return (groupAI & (targetLeads ? FORMATION_MEMBERS_ASSIST_LEADER : FORMATION_LEADER_ASSISTS_MEMBERS)) != 0;
}

// AT6a: `joins` (the engine's call at the target's place) with the target's formation. `members` are the slots of
// the target's formation members the engine lets attack the bot (the caller asks it; a member outside the picture
// cannot be counted). When the formation calls, each of them that lives and fights nobody (the engine: no victim)
// joins, whatever its side, place and sight: added once and marked in `joins.formation`; one the place already named
// is only marked. Otherwise `joins` stays as it is
inline void JoinFormation(Picture const& picture, std::int16_t target, UnitList& joins, UnitList const& members,
                          std::uint16_t groupAI, bool targetLeads)
{
    if (!FormationCalls(groupAI, targetLeads))
        return;
    for (std::uint8_t i = 0; i < members.size; ++i)
    {
        std::int16_t const ref = members.refs[i];
        if (ref < 0 || ref >= picture.count || ref == target)
            continue;
        Seen const& unit = picture.units[ref];
        std::uint32_t const bit = UnitBit(static_cast<std::size_t>(ref));
        if (unit.busy == Busy::Dead || Fights(unit) || (joins.formation & bit))
            continue;
        joins.formation |= bit;
        bool named = false;
        for (std::uint8_t k = 0; k < joins.size; ++k)
            named = named || joins.refs[k] == ref;
        if (!named && joins.size < PICTURE_SIZE)
            joins.refs[joins.size++] = ref;
    }
}

// AT1b (AT.5): the units whose join on the bot's approach to `target` hangs on whether the approach's end sees them:
// the bot does not see them, and they join when the end does (JoinsOnApproach). Of these alone the caller asks the
// engine (Awareness::EndBlindIn); for every other unit the end's sight changes no join. None for a target that is no
// creature (no approach is read) and none `joins` already brings
inline std::uint32_t EndRaysWanted(Picture const& picture, std::int16_t target, UnitList const& joins)
{
    if (target < 0 || target >= picture.count || picture.units[target].type != UnitType::Creature)
        return 0;
    std::uint32_t named = 0;
    for (std::uint8_t i = 0; i < joins.size; ++i)
        if (joins.refs[i] >= 0 && joins.refs[i] < picture.count)
            named |= UnitBit(static_cast<std::size_t>(joins.refs[i]));
    Approach const approach = ApproachOf(picture, THE_BOT, target);
    std::uint32_t wanted = 0;
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        Seen const& unit = picture.units[i];
        if (static_cast<std::int16_t>(i) == target || (named & UnitBit(i)) || unit.inSight || !unit.endSees ||
            unit.busy == Busy::Dead || Fights(unit))
            continue;
        if (JoinsOnApproach(unit, approach, true))
            wanted |= UnitBit(i);
    }
    return wanted;
}

// `target` steps 1 to 3 (§3.8, step 2 as §3.9 part 3 has it): the picture as it would be if `self` (THE_BOT or a slot)
// attacked `target`, a living unit of the picture other than `self`. Slots stay as they are; `joined` receives the
// units given `self` in step 2.
// 1. `self` fights the target; the target, when it fights nobody, fights `self`.
// 2. Unless the target is a player or a pet (what comes to a player's help is not read), each unit that fights nobody
//    is given `self`, once however often it is named: the units of `joins` (the engine's call at the pull,
//    Awareness::JoinersOf) and every unit that joins on the approach from `self` to the target (JoinsOnApproach).
// 3. Each ally that stands by `self` (StandsBy) and fights nobody is given the target
// AT1b: the units of `endBlind` (UnitBit) are not seen from the approach's end (EndRaysWanted, Awareness::EndBlindIn).
// AT2a: `clauses`, when given, gets each unit of `joined` its clause at the same index; AT6a: a unit of `joins` marked
// in `joins.formation` joins as Formation, the others of `joins` as Call
inline Picture AsTaken(Picture const& picture, std::int16_t self, std::int16_t target, UnitList const& joins,
                       UnitList& joined, std::uint32_t endBlind = 0, JoinClause* clauses = nullptr)
{
    Picture taken = picture;
    bool const bot = self == THE_BOT;
    Seen const& aim = picture.units[target];
    std::uint64_t const selfGuid = bot ? picture.self.guid : picture.units[self].guid;
    float const selfX = bot ? picture.self.x : picture.units[self].x;
    float const selfY = bot ? picture.self.y : picture.units[self].y;
    auto setFight = [&taken](std::size_t slot, std::uint64_t guid, std::int16_t ref)
    {
        taken.units[slot].busy = Busy::Fighting;
        taken.units[slot].fightsGuid = guid;
        taken.units[slot].fightsIndex = ref;
    };
    std::array<bool, PICTURE_SIZE> given{};
    given[static_cast<std::size_t>(target)] = true;
    if (bot)
    {
        taken.self.fightsGuid = aim.guid;
        taken.self.fightsIndex = target;
    }
    else
    {
        given[static_cast<std::size_t>(self)] = true;
        setFight(static_cast<std::size_t>(self), aim.guid, target);
    }
    if (!Fights(aim))
        setFight(static_cast<std::size_t>(target), selfGuid, self);
    if (aim.type == UnitType::Creature)
    {
        auto join = [&](std::size_t slot, JoinClause clause)
        {
            Seen const& unit = picture.units[slot];
            if (given[slot] || unit.busy == Busy::Dead || Fights(unit))
                return;
            given[slot] = true;
            setFight(slot, selfGuid, self);
            if (clauses)
                clauses[joined.size] = clause;
            if (clause == JoinClause::Formation)
                joined.formation |= UnitBit(slot);
            joined.refs[joined.size++] = static_cast<std::int16_t>(slot);
        };
        for (std::uint8_t i = 0; i < joins.size; ++i)
            if (joins.refs[i] >= 0 && joins.refs[i] < picture.count)
            {
                std::size_t const slot = static_cast<std::size_t>(joins.refs[i]);
                join(slot, (joins.formation & UnitBit(slot)) ? JoinClause::Formation : JoinClause::Call);
            }
        Approach const approach = ApproachOf(picture, self, target);
        for (std::size_t i = 0; i < picture.count; ++i)
        {
            if (given[i] || Fights(picture.units[i]))
                continue;
            JoinClause const clause =
                ApproachClause(picture.units[i], approach, picture.units[i].endSees && !(endBlind & UnitBit(i)));
            if (clause != JoinClause::None)
                join(i, clause);
        }
    }
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        Seen const& unit = picture.units[i];
        if (!given[i] && !Fights(unit) && StandsBy(unit, selfX, selfY))
        {
            given[i] = true;
            setFight(i, aim.guid, target);
        }
    }
    return taken;
}

// AS.65: a walk to one target among others (a quest order's held creature, a gathering stop) that finds no way round
// passes that target over and the caller picks another; it ends its order or status at this many in one of them
constexpr std::uint8_t WAY_BLOCKED_PASSES = 3;

// Whether this blocked walk passes its target over (true) or ends the order or status. A walk to a target, or to an
// order's field spot (AV.27), counts in `passes`, which the caller keeps per order or status; a walk to any other place
// of its own ends it at once
constexpr bool PassesBlocked(bool toTarget, std::uint8_t& passes)
{
    if (!toTarget)
        return false;
    if (passes < 255)
        ++passes;
    return passes < WAY_BLOCKED_PASSES;
}

// `target`'s predicate (§3.9 part 2), one function for both callers: the bot's side at its health less the reserve
// holds the fight's weight. JudgeTarget asks it of a fight it would start, JudgeFight (§3.10 part 1, rule (a)) of the
// fight it is in
constexpr bool Takes(std::uint32_t ours, std::uint32_t weight) { return ours >= weight; }

// `target` (§3.8, §3.9 part 2): the sides around `self` on the picture as it would be (AsTaken), with `self` weighed at
// its health less RESERVE (StrengthKeptAt; whoever stands beside it whole): it takes when `ours` holds the fight's
// `weight`. `careful` (the stretch after a death, set by the caller) keeps CARE_RESERVE instead and takes only a fight
// with the target alone: one enemy on the picture as it would be. `reason` is Strong when the target's own strength is
// above `ours`, else Many; Unknown (leave) when the target is not a living unit of the picture other than `self`.
// `joins` are slots of this picture; `endBlind` the units the approach's end does not see (AsTaken)
inline TargetAnswer JudgeTarget(Picture const& picture, std::int16_t self, std::int16_t target, UnitList const& joins,
                                bool careful = false, std::uint32_t endBlind = 0)
{
    TargetAnswer answer;
    bool const selfLiving =
        self == THE_BOT || (self >= 0 && self < picture.count && picture.units[self].busy != Busy::Dead);
    if (!selfLiving || target < 0 || target >= picture.count || target == self ||
        picture.units[target].busy == Busy::Dead)
        return answer;
    std::array<JoinClause, PICTURE_SIZE> clauses{};
    Picture const taken = AsTaken(picture, self, target, joins, answer.joins, endBlind, clauses.data());
    for (std::size_t i = 0; i < answer.joins.size && i < JOINERS_NAMED; ++i)
        answer.named[i] = {picture.units[answer.joins.refs[i]].entry, clauses[i]};
    Sides const sides = SidesAround(taken, self);
    bool const alone = sides.against.size == 1 && sides.against.refs[0] == target;
    answer.others = static_cast<std::uint8_t>(sides.against.size > 0 ? sides.against.size - 1 : 0);
    answer.ours = StrengthKeptAt(taken, self, careful ? CARE_RESERVE : RESERVE) + StrengthOf(taken, sides.beside);
    answer.weight = PriceOf(taken, sides.against);
    double full = StrengthWholeAt(taken, self);
    for (std::uint8_t i = 0; i < sides.beside.size; ++i)
        full += StrengthWholeAt(taken, sides.beside.refs[i]);
    double const share = full > 0.0 ? answer.weight / full : 1.0;
    answer.healthLost = static_cast<float>(std::min(1.0, share * share));
    answer.take = Takes(answer.ours, answer.weight) && (!careful || alone);
    if (!answer.take)
        answer.reason = StrengthAt(picture, target) > answer.ours ? TargetReason::Strong : TargetReason::Many;
    else
        answer.reason = TargetReason::None;
    return answer;
}

// A candidate of the search
struct Spot
{
    float x = 0.0f;
    float y = 0.0f;
};

// The search's candidates around a centre (§3.3): the centre, then rings every RING_STEP_YARDS out to the radius, ring
// k holding 6k points at even angles from angle 0; a ring that does not fit into `max` is left out whole. AW56: from
// ring `firstRing` on, the centre being ring 0 (the retreat's rings 5 to 7, §3.10 part 3)
inline std::size_t RingSpots(float centreX, float centreY, float radius, Spot* out, std::size_t max, int firstRing = 0)
{
    if (max == 0)
        return 0;
    std::size_t count = 0;
    if (firstRing <= 0)
        out[count++] = Spot{centreX, centreY};
    for (int k = std::max(1, firstRing); static_cast<float>(k) * RING_STEP_YARDS <= radius; ++k)
    {
        std::size_t const points = static_cast<std::size_t>(6 * k);
        if (count + points > max)
            break;
        float const yards = static_cast<float>(k) * RING_STEP_YARDS;
        for (std::size_t j = 0; j < points; ++j)
        {
            double const angle = 6.283185307179586 * static_cast<double>(j) / static_cast<double>(points);
            out[count++] = Spot{centreX + static_cast<float>(yards * std::cos(angle)),
                                centreY + static_cast<float>(yards * std::sin(angle))};
        }
    }
    return count;
}

// A candidate's walkable test: Unknown when it was not tested and no test was allowed
enum class Walk : std::uint8_t
{
    Unknown,
    Yes,
    No
};

// The answer of the caller's walkable test: whether a new test was made for it, and the ground's height there
struct WalkAnswer
{
    Walk walk = Walk::Unknown;
    bool tested = false;
    float z = 0.0f;
};

// Where within a disc nobody reaches
struct SafePoint
{
    bool found = false;  // a walkable candidate in view
    bool clear = false;  // and it is clear
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;           // from the walkable test
    std::int16_t index = -1;  // the winner's candidate index
    PointAnswer answer;
    std::uint32_t unseen = 0;  // candidates not in view
    std::uint32_t tests = 0;   // new walkable tests this call made
    bool outOfTests = false;   // the call stopped at a candidate it could not test; the next call goes on
};

// The search's order (§3.3): a clear candidate by the larger clearance capped at COMFORT_YARDS, else the least
// reached (AW50, Addendum 3: the lower weight, which the ghost's tests after the wait read; then fewer reaching, lower
// top level, larger clearance); then the nearer to `from`, then the lower index
inline bool Safer(PointAnswer const& a, float aYards, std::size_t aIndex, PointAnswer const& b, float bYards,
                  std::size_t bIndex)
{
    if (a.clear != b.clear)
        return a.clear;
    if (a.clear)
    {
        float const aRoom = std::min(a.clearance, COMFORT_YARDS);
        float const bRoom = std::min(b.clearance, COMFORT_YARDS);
        if (aRoom != bRoom)
            return aRoom > bRoom;
    }
    else
    {
        if (a.weight != b.weight)
            return a.weight < b.weight;
        if (a.reaching != b.reaching)
            return a.reaching < b.reaching;
        if (a.topLevelDiff != b.topLevelDiff)
            return a.topLevelDiff < b.topLevelDiff;
        if (a.clearance != b.clearance)
            return a.clearance > b.clearance;
    }
    if (aYards != bYards)
        return aYards < bYards;
    return aIndex < bIndex;
}

// The safe-point search (§3.3) over the given candidates (at most CANDIDATES_MAX): each judged by JudgePoint, one
// not in view never returned; `walkable(index, mayTest)` asked lazily in winning order until one passes, a new test
// allowed while fewer than `testsMax` were made; the first candidate it cannot answer ends the call (outOfTests)
template <typename Walkable>
SafePoint FindSafePoint(Picture const& picture, float fromX, float fromY, Spot const* candidates, std::size_t count,
                        Walkable&& walkable, std::uint32_t testsMax = WALK_TESTS_MAX)
{
    SafePoint safe;
    count = std::min(count, CANDIDATES_MAX);
    std::array<PointAnswer, CANDIDATES_MAX> answers{};
    std::array<float, CANDIDATES_MAX> yards{};
    std::array<std::uint8_t, CANDIDATES_MAX> order{};
    std::size_t inView = 0;
    for (std::size_t i = 0; i < count; ++i)
    {
        answers[i] = JudgePoint(picture, candidates[i].x, candidates[i].y);
        if (!answers[i].inView)
        {
            ++safe.unseen;
            continue;
        }
        yards[i] = PlanarDistance(fromX, fromY, candidates[i].x, candidates[i].y);
        order[inView++] = static_cast<std::uint8_t>(i);
    }
    std::sort(order.begin(), order.begin() + inView, [&answers, &yards](std::uint8_t a, std::uint8_t b)
              { return Safer(answers[a], yards[a], a, answers[b], yards[b], b); });
    for (std::size_t k = 0; k < inView; ++k)
    {
        std::size_t const i = order[k];
        WalkAnswer const walk = walkable(i, safe.tests < testsMax);
        if (walk.tested)
            ++safe.tests;
        if (walk.walk == Walk::Unknown)
        {
            safe.outOfTests = true;
            break;
        }
        if (walk.walk == Walk::No)
            continue;
        safe.found = true;
        safe.clear = answers[i].clear;
        safe.x = candidates[i].x;
        safe.y = candidates[i].y;
        safe.z = walk.z;
        safe.index = static_cast<std::int16_t>(i);
        safe.answer = answers[i];
        break;
    }
    return safe;
}

// AW56: the retreat (INTERFACE.md §3.10, AW.46 to AW.56). A bot leaves a fight with creatures that it would not start
// now when running keeps it more health than staying, walks to one point beyond the chasers' leash whose way pulls
// nothing, and the flight ends when the chasers reset. Pure: the caller (Awareness) builds the inputs.

// Tuning values (§3.10 part 2)
// A fall of the bot's health by this share since the last judgement is a new moment of the fight
constexpr double FIGHT_JUDGE_STEP = 0.05;
// The core's leash timer (Creature::GetLeashTimer): 11 s, one more for every 10 levels from level 30
constexpr std::uint32_t LEASH_TIMER_SECONDS = 11;
// The bot's pace where a FightInput gives none: the core's run speed (baseMoveSpeed[MOVE_RUN]), yd/s
constexpr float FLIGHT_RUN_YARDS = 7.0f;

// A creature's leash timer in seconds at its level (at least 1)
constexpr std::uint32_t LeashTimerSeconds(int level)
{
    return LEASH_TIMER_SECONDS + static_cast<std::uint32_t>(std::max(0, std::max(1, level) / 10 - 2));
}

// Whether a fall of the bot's health from the last judgement's to now is a new moment (§3.10 part 1)
constexpr bool FallJudged(float lastPct, float nowPct)
{
    return static_cast<double>(lastPct) - static_cast<double>(nowPct) >= FIGHT_JUDGE_STEP * 100.0 - 1e-6;
}

enum class FightVerdict : std::uint8_t
{
    Stay,
    Leave,
    Count
};

// The moment that asked: the fight's open, a join, a fall of health, a drop of the units fighting the bot (AW17), an
// enemy that could not act at the last judgement acts again (AT5a)
enum class FightWhy : std::uint8_t
{
    Open,
    Joined,
    Hurt,
    Fewer,
    Acts,
    Count
};

// What the rule judges; each other value answers stay before the rule (§3.10 part 1, Scope)
enum class FightScope : std::uint8_t
{
    Judged,
    Player,    // a player or a player's pet among the enemies: world PvP's flee
    Helped,    // anyone fighting beside the bot: a group's retreat is the dungeon plan's (AW.50)
    Instance,  // an instanced map: no flight there
    Fled,      // this fight had its flight
    Count
};

constexpr char const* Word(FightVerdict verdict)
{
    switch (verdict)
    {
        case FightVerdict::Stay:
            return "stay";
        case FightVerdict::Leave:
            return "leave";
        default:
            return "?";
    }
}

constexpr char const* Word(FightWhy why)
{
    switch (why)
    {
        case FightWhy::Open:
            return "open";
        case FightWhy::Joined:
            return "joined";
        case FightWhy::Hurt:
            return "hurt";
        case FightWhy::Fewer:
            return "fewer";
        case FightWhy::Acts:
            return "acts";
        default:
            return "?";
    }
}

// The change of the units fighting the bot that asks the fight judgement again (§3.10 part 1, AW17): a join (an enemy
// entered, or more combat references than at the last tick), else a drop (fewer references: an enemy died, evaded or
// went); Count when nothing changed
constexpr FightWhy UnitsChanged(std::uint32_t lastRefs, std::uint32_t refs, bool entered)
{
    if (entered || refs > lastRefs)
        return FightWhy::Joined;
    return refs < lastRefs ? FightWhy::Fewer : FightWhy::Count;
}

constexpr char const* Word(FightScope scope)
{
    switch (scope)
    {
        case FightScope::Judged:
            return "judged";
        case FightScope::Player:
            return "player";
        case FightScope::Helped:
            return "helped";
        case FightScope::Instance:
            return "instance";
        case FightScope::Fled:
            return "fled";
        default:
            return "?";
    }
}

// A creature that fights the bot now: alive, not evading, on the bot's hostile references
struct FightUnit
{
    std::uint64_t guid = 0;
    std::int16_t levelDiff = 0;
    Rank rank = Rank::Normal;
    float healthPct = 100.0f;
    float homeX = 0.0f;  // its home, the centre of its leash
    float homeY = 0.0f;
    float x = 0.0f;  // its place (AS11b: the forecast's lead from its home)
    float y = 0.0f;
    // AS28 (AS.43, S1): one the engine keeps at a spell's range (Awareness::CastingOf), its strike reach (that spell's
    // range, else its melee range) and its run pace in yd/s, 0 unknown
    bool casts = false;
    float reachYards = 0.0f;
    float pace = 0.0f;
    Acting acting = Acting::Acts;  // AT4a: one that cannot act is priced for its own kill alone
};

constexpr std::size_t FIGHT_UNITS_MAX = PICTURE_SIZE;

inline PricedUnit PricedOf(FightUnit const& unit)
{
    double const base = STRENGTH.rank[std::min(static_cast<std::size_t>(unit.rank), STRENGTH.rank.size() - 1)];
    return PricedOf(base, unit.levelDiff, unit.healthPct, unit.acting == Acting::Acts);
}

constexpr std::size_t FIGHT_COOLDOWNS_MAX = 4;   // AU22a: a spec has 1 to 4 big Damage rows
constexpr std::uint8_t COOLDOWN_USE_DAMAGE = 0;  // the table row's CooldownUse::Damage (SpecTable.h, not included here)

// AU22a (§3.9): one of the bot's big cooldowns as the caller reads it. `presses`: CooldownRules::Decide answers use on
// item use's knowledge as it stands, a fight not sampled yet asked as hard at its floor length, so only a guarded
// target holds (AU22b); a hold counts nothing
struct FightCooldown
{
    std::uint8_t use = COOLDOWN_USE_DAMAGE;  // the row's CooldownUse
    bool ready = false;                      // off its cooldown
    bool castable = false;
    bool running = false;  // its effect is on the bot already
    bool presses = false;
};

struct FightInput
{
    FightWhy why = FightWhy::Open;
    float healthPct = 100.0f;    // the bot's
    double worth = WORTH_START;  // W, the store's (WorthOf)
    double gear = 1.0;           // AU23b: GearLevelRules::GearFactor now
    // AS.59: the side's pet as in Self (the open fight's pet): its share of the side's maximum health and its health
    float petShare = 0.0f;
    float petPct = 0.0f;
    std::uint8_t playerClass = 0;
    std::uint8_t level = 1;
    std::array<FightUnit, FIGHT_UNITS_MAX> units{};
    std::uint8_t count = 0;
    bool player = false;  // a player or a player's pet among the enemies
    // An ally whose strength is not known fights beside the bot now (its own pet is the bot's side; AU51a, AU51b: a
    // striker the picture does not weigh; a group member or another player is a member)
    bool helped = false;
    bool instanced = false;  // dungeon, raid, battleground or arena
    bool fled = false;       // this fight had a flight
    // AS11b: the bot's pace for the forecast (FlightSelf): its speed on foot without a slow, and a slow on it now
    float speed = FLIGHT_RUN_YARDS;
    float slowShare = 0.0f;
    std::uint32_t slowMs = 0;
    float x = 0.0f;  // AS28: the bot's place, from which a caster's reach is measured
    float y = 0.0f;
    std::uint64_t target = 0;  // AT5a: the bot's target (its victim, else its selection), 0 none
    // AT5a: the finishing wait this fight has had (KeptWait): the unit it began on (0: none) and the time since then
    std::uint64_t waitTarget = 0;
    std::uint32_t waitedMs = 0;
    // AU22a: the bot's big cooldowns, the first cooldownCount (AU22b: the table's big Damage rows, FightInputOf)
    std::array<FightCooldown, FIGHT_COOLDOWNS_MAX> cooldowns{};
    std::uint8_t cooldownCount = 0;
    // AU51a: the units beside the bot, the first memberCount (AU51b: FightInputOf, from the picture)
    std::array<FightMember, FIGHT_MEMBERS_MAX> members{};
    std::uint8_t memberCount = 0;
};

static_assert(FIGHT_UNITS_MAX <= 32, "FightAnswer::still holds one bit per chaser");

struct FightAnswer
{
    FightVerdict verdict = FightVerdict::Stay;
    FightWhy why = FightWhy::Open;
    FightScope scope = FightScope::Judged;
    double stayEnd = 0.0;            // the side's health as a share at the end of staying, h - S; signed (AS.59)
    double leaveEnd = 0.0;           // and at the end of a flight, h - ownShare x C
    double ownShare = 1.0;           // AS.59: the bot's maximum health over the side's (1 with no pet)
    double petPart = 0.0;            // and the pet's health as a share of the side's (0 with no pet)
    std::uint32_t theirs = 0;        // the units' price (PriceOf), thousandths
    std::uint32_t ours = 0;          // the bot's worth at its side's health less RESERVE, thousandths
    double cost = 0.0;               // C, the forecast's loss until the chasers' resets as a share of health
    std::uint32_t timerSeconds = 0;  // T, the highest leash timer among the chasers
    std::array<std::uint64_t, FIGHT_UNITS_MAX> chasers{};  // the units' guids, ascending
    std::uint8_t chaserCount = 0;
    bool finishing = false;   // AT5a: a leave that waits for the kill of the bot's target (the verdict is stay)
    std::uint32_t still = 0;  // AT5a: the chasers (bit i: chasers[i]) that could not act, watched for the edge `acts`
    bool owed = false;        // AU22b: a stay the counted cooldowns make: without them the same input leaves

    bool operator==(FightAnswer const&) const = default;
};

// The chasers: the fight's units, their guids ascending (both the answer and the goal hold them so)
inline std::uint8_t ChasersOf(FightInput const& fight, std::array<std::uint64_t, FIGHT_UNITS_MAX>& out)
{
    std::uint8_t const count = static_cast<std::uint8_t>(std::min<std::size_t>(fight.count, FIGHT_UNITS_MAX));
    for (std::uint8_t i = 0; i < count; ++i)
        out[i] = fight.units[i].guid;
    std::sort(out.begin(), out.begin() + count);
    return count;
}

// T: the highest leash timer among the fight's units, each at the bot's level plus its difference
inline std::uint32_t FlightTimerSeconds(FightInput const& fight)
{
    std::uint32_t timer = 0;
    std::size_t const count = std::min<std::size_t>(fight.count, FIGHT_UNITS_MAX);
    for (std::size_t i = 0; i < count; ++i)
        timer = std::max(timer, LeashTimerSeconds(static_cast<int>(fight.level) + fight.units[i].levelDiff));
    return timer;
}

// The clock of a flight, taken at its take (§3.10 part 3): when it began, the bound it ends at the latest, and how many
// creatures chased the bot
struct FlightClock
{
    std::uint32_t takeMs = 0;
    std::uint32_t boundMs = 0;
    std::uint8_t chaserCount = 0;
};

// LT1b: the bot's own way back. A player in a camp runs back over the ground it crossed a moment ago (it feeds the
// flight's entry, FlightTrailStep). A place is kept each TRAIL_STEP_YARDS walked on one map, the last TRAIL_POINTS of
// them
constexpr std::size_t TRAIL_POINTS = 8;
constexpr float TRAIL_STEP_YARDS = 10.0f;
constexpr std::uint32_t TRAIL_AGE_MS = 120000;

struct TrailPoint
{
    float x = 0.0f;
    float y = 0.0f;
    std::uint32_t ms = 0;
};

struct Trail
{
    std::array<TrailPoint, TRAIL_POINTS> points{};  // a ring: `next` is the slot the next place takes
    std::uint8_t count = 0;
    std::uint8_t next = 0;
    std::uint32_t mapId = 0;
};

// Keeps the place once the bot stands TRAIL_STEP_YARDS or more from the newest kept one; another map starts it again
inline void KeepOnTrail(Trail& trail, std::uint32_t mapId, float x, float y, std::uint32_t nowMs)
{
    if (trail.count && trail.mapId != mapId)
        trail = Trail{};
    if (trail.count)
    {
        TrailPoint const& newest = trail.points[(trail.next + TRAIL_POINTS - 1) % TRAIL_POINTS];
        if (PlanarDistance(newest.x, newest.y, x, y) < TRAIL_STEP_YARDS)
            return;
    }
    trail.mapId = mapId;
    trail.points[trail.next] = TrailPoint{x, y, nowMs};
    trail.next = static_cast<std::uint8_t>((trail.next + 1) % TRAIL_POINTS);
    trail.count = static_cast<std::uint8_t>(std::min<std::size_t>(trail.count + 1u, TRAIL_POINTS));
}

// The flight on the layer (AS11a; INTERFACE.md §19.2, AS.26, AS.27): its entries, the forecast of the chasers' reset,
// the take and the ends

#ifdef AWARENESS_FLIGHT_MUTANTS
// The selftest's wrong rules (PLAN AS11a), switched at run time; none of it exists outside the test's build
enum class FlightMutant : std::uint8_t
{
    None,
    SlowForEver,    // a slow on the bot counted for the whole forecast
    TimerFromBlow,  // the timer restarted by the chaser's own blows (a chaser within its strike reach of the bot)
    HomeAsRange,    // AS27b's wrong rule: a chaser's home stays a ranked range (the leash radius), not the filter
    PullFromNow,    // a pulled creature costs from its pull, its head start not counted
    PullDelaysAll,  // a pull's head start delays every chaser's cost
    PullChasedFromBehind,  // AS27b's as-built catch-up: a straight chase from the pass at the pace difference
    CasterAsMelee,         // AS28: a chaser that casts priced as a melee chaser, whatever its pace
    // PLAN AS13's wrong rules of the danger after a flight (RaisesDanger)
    DangerFirstFlight,  // danger raised on the first flight
    DangerEveryFlight,  // danger raised at every flight
    // AS.37's wrong rules of an order's danger (RaisesDanger, RaiseForOrder)
    DangerStretchOnly,    // wait_out and no_target raised only inside a careful stretch, as fled_twice is
    DangerTwicePerOrder,  // an order's danger raised (and rowed) at every ask, not once per order
    // AS.58's wrong rules of the recovery: it waits without end (RecoveryStep)
    RecoverNoNet,        // no net
    RecoverNetFromFlag,  // the net counts only once the combat flag has fallen, a moment that may never come
    // AU5b's wrong rule of the take's call (CallChain): the call stops after the target's own hop
    CallOneHop,
    // AU5c's wrong rules of the call asked as if the bot were seen (AnswersAsSeen)
    HiddenAsEngine,  // AU5b's rule: the hidden bot asked with the engine's sight, so its helpers are not counted
    SightIgnored,    // the sight clause dropped whole, so a bot the callee could never see (another phase) counts
    // awareness-supervised AV6a's wrong rules of a run past
    PassHomeKept,       // the chaser's home stays the filter
    PassNothingBehind,  // no filter row at all
    PassPointsReached,  // a point is passed only within FLIGHT_TRAIL_YARDS of it
    PassLivesOnly,      // it begins when the bot lives, whatever health is left
    PassOpensStretch,   // one that shook the creature off counts as a lost fight
};
inline FlightMutant flightMutant = FlightMutant::None;
#endif

// AU5b (AU.15): how far a take follows the engine's calls (CallChain): the target's own call at its place (the flight's
// turn), or every creature the calls can reach (the take)
enum class CallReach : std::uint8_t
{
    OneHop,
    Chain
};

// AU5b (AU.15): the creatures the engine's calls bring into a fight on `target`, each once, in the order they are
// reached. The target calls at its place as it enters the fight (CallAssistance) and again from where it stands later
// (F5): with `fromBot` also from the bot's place, where it runs when the bot opens from range; a caster that may stand
// or close in (F8) is covered by the union of the two places. A creature called calls in turn from its own place (F4),
// so the chain asks a joiner's neighbours from the joiner's picture place. The place part is WouldAssistByPlace (wider
// than the engine's centre-to-centre test, never narrower); the engine's part is `asks(caller, callee, atBot)`: may the
// slot `callee` answer the call of the slot `caller` (`atBot`: the caller standing at the bot's place), asked once per
// pair that passes the place part. The list is its own queue and a creature enters it once, so the chain ends within
// the picture's size and asks fewer than count x count pairs. OneHop is the target's call at its place alone, as the
// engine's call at the target was read before AU5b
template <typename Asks>
inline UnitList CallChain(Picture const& picture, std::int16_t target, float radius, CallReach reach, bool fromBot,
                          Asks&& asks)
{
    UnitList joiners;
    if (target < 0 || target >= picture.count)
        return joiners;
    std::uint32_t counted = UnitBit(static_cast<std::size_t>(target));
    auto callFrom = [&](Seen const& place, std::int16_t caller, bool atBot)
    {
        for (std::size_t i = 0; i < picture.count; ++i)
        {
            if ((counted & UnitBit(i)) || !WouldAssistByPlace(picture.units[i], place, radius))
                continue;
            if (asks(caller, static_cast<std::int16_t>(i), atBot))
            {
                counted |= UnitBit(i);
                joiners.refs[joiners.size++] = static_cast<std::int16_t>(i);
            }
        }
    };
    Seen const& aim = picture.units[target];
    callFrom(aim, target, false);
    if (reach == CallReach::OneHop)
        return joiners;
    if (fromBot)
    {
        Seen atBot = aim;
        atBot.x = picture.self.x;
        atBot.y = picture.self.y;
        atBot.z = picture.self.z;
        callFrom(atBot, target, true);
    }
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::CallOneHop)
        return joiners;
#endif
    for (std::uint8_t head = 0; head < joiners.size; ++head)
    {
        std::int16_t const caller = joiners.refs[head];
        callFrom(picture.units[caller], caller, false);
    }
    return joiners;
}

// AU5c (AU.15): the clauses of the engine's assist test (Creature::CanAssistTo with its faction check, in its order),
// each read by the caller from the creatures: may `callee` answer `caller`'s call for help against the enemy (the bot)
struct AssistClauses
{
    bool aggressive = false;      // REACT_AGGRESSIVE
    bool alive = false;           // alive
    bool evading = false;         // the callee in evade mode
    bool enemyEvading = false;    // the enemy a creature in evade mode
    bool civilian = false;        // a civilian
    bool unselectable = false;    // NON_ATTACKABLE or NOT_SELECTABLE, or immune to NPCs
    bool engaged = false;         // in a fight already
    bool owned = false;           // a charmer or an owner
    bool ignoresCalls = false;    // CREATURE_FLAG_EXTRA_IGNORE_ALL_ASSISTANCE_CALLS
    bool answersFaction = false;  // the caller's faction, and that faction responds to a call for help
    bool hostile = false;         // hostile to the enemy
    bool sees = false;            // CanSeeOrDetect(enemy)
    bool seesUnhidden = false;    // CanSeeOrDetect(enemy, ignoreStealth): stealth and invisibility left out
};

// AU5c: the engine's answer (`asIfSeen` false), or the answer as if the bot were seen: a take judged while the bot is
// stealthed or invisible counts the helpers the engine would call once its attack has broken that state (AU5c's fact:
// the hidden bot's helpers are refused by the sight clause, and join the fight it opens). Only the sight clause
// changes; a bot the callee could not see unhidden (another phase or map) still counts no helper
inline bool AnswersAsSeen(AssistClauses const& c, bool asIfSeen)
{
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::HiddenAsEngine)
        asIfSeen = false;
    bool sight = asIfSeen ? c.seesUnhidden : c.sees;
    if (flightMutant == FlightMutant::SightIgnored && asIfSeen)
        sight = true;
#else
    bool const sight = asIfSeen ? c.seesUnhidden : c.sees;
#endif
    return c.aggressive && c.alive && !c.evading && !c.enemyEvading && !c.civilian && !c.unselectable && !c.engaged &&
           !c.owned && !c.ignoresCalls && c.answersFaction && c.hostile && sight;
}

// AU5b: the bot opens from range unless it fights in melee (a tank or a melee role); a role the picture cannot tell
// counts as from range, which can only add the bot's place to the call (CallChain's `fromBot`)
constexpr bool OpensFromRange(Role role) { return role != Role::Melee && role != Role::Tank; }

// The core's CreatureLeashRadius (30): a creature farther than this from its home (planar, its own place) gives up
// once its timer has run (Creature::CanCreatureAttack)
constexpr float FLIGHT_LEASH_RADIUS_YARDS = 30.0f;
// Tuning value: the trail's entry is met within this many yards of its point, and the point before it is taken
constexpr float FLIGHT_TRAIL_YARDS = 3.0f;
// The ready tools a forecast counts (AS.28; AS12b fills the list)
constexpr std::size_t FLIGHT_TOOLS_MAX = 8;
// A length the bot never covers (no speed)
constexpr std::uint32_t FLIGHT_NEVER_MS = 0xFFFFFFFFu;

// The flight's rows of the layer's rank table, highest first; AS11b maps them into Steering::Rank below the layer's
// default keep-out (AS.26 (1))
enum class FlightRank : std::uint8_t
{
    Home,   // AS.40: each chaser's home as the filter (AwayFrom): no range, measured at no rank
    Reach,  // AS.26 (3): farther than each chaser's strike reach or shooting range
    Trail,  // AS.26 (4), AS.7: within FLIGHT_TRAIL_YARDS of the next point of the way the bot came
    Count
};

enum class FlightAnchor : std::uint8_t
{
    Unit,
    Point
};

enum class FlightKind : std::uint8_t
{
    FartherThan,
    Within,
    AwayFrom  // AS.39, AS.40: the bot flees from this home (Steering's Kind::AwayFrom, the filter)
};

// One entry of the flight: Steering::Entry's shape (SteeringRules.h), which AS11b converts it to
struct FlightEntry
{
    FlightAnchor anchor = FlightAnchor::Point;
    std::uint64_t unitId = 0;
    float x = 0.0f;
    float y = 0.0f;
    FlightKind kind = FlightKind::FartherThan;
    float range = 0.0f;
    FlightRank rank = FlightRank::Count;
    std::uint32_t endsAtMs = 0;
};

struct FlightEntries
{
    std::array<FlightEntry, 2 * FIGHT_UNITS_MAX + 1> entries{};
    std::uint8_t count = 0;
};

// A creature that fought the bot at the take, or joined since
struct FlightChaser
{
    std::uint64_t guid = 0;
    float x = 0.0f;  // its place
    float y = 0.0f;
    float homeX = 0.0f;  // where it gives up from: a patrol's reset point, else its home
    float homeY = 0.0f;
    float reachYards = 0.0f;  // its strike reach, or its shooting range for one that attacks from range
    bool fightsBot = true;    // one that fights someone else gets no entry and counts in no forecast
    std::uint32_t timerSeconds = LEASH_TIMER_SECONDS;  // LeashTimerSeconds of its template's minlevel, as the core
    std::uint32_t lastStrikeMs = 0;  // the bot's last strike on it: the take, or a later tool that damaged it
    double costPerSecond = 0.0;      // the share of the bot's health it costs per second while it chases
    // A pull (AS.41, AS27b): the ms from its pull (lastStrikeMs) until it has caught up with the bot, FLIGHT_NEVER_MS
    // never; 0 for a chaser that fights the bot, which costs from now
    std::uint32_t catchMs = 0;
    // AS28 (AS.43): one the engine keeps at a spell's range (reachYards is then that range) and its run pace in yd/s,
    // 0 unknown (FlightKeepsRange); a pull keeps both unset, its price is its catch-up (AS.41)
    bool casts = false;
    float pace = 0.0f;
};

struct FlightChasers
{
    std::array<FlightChaser, FIGHT_UNITS_MAX> units{};
    std::uint8_t count = 0;
};

enum class FlightToolKind : std::uint8_t
{
    Hold,    // a root, stun, fear or disorient on a chaser: it costs nothing for its length
    Speed,   // the bot's speed raised by `amount` (a share) for its length
    Health,  // a shield or heal: `amount` of the bot's health as a share
    Strike,  // AS12b: a hostile spell on a chaser that holds nothing (a snare, a knock back): its timer restarts
    Free,    // AS12b: a get-free tool: the slow or root on the bot ends at once
};

// A ready tool, counted as used at once (AS.28). AS12b (AS.36, tentative; one place to change it): a tool that
// `strikes` restarts its chaser's timer at the cast, as the core restarts it for any hostile spell that hits a creature
// (Spell.cpp, Unit::AtTargetAttacked); one that `pauses` (a stun, fear or disorient) also holds that timer still for
// `ms`, as Creature::Update extends the leash while UNIT_STATE_LOST_CONTROL; a root does not pause it. A hold read
// after its cast (no strike) leaves the timer to the chaser's own last strike
struct FlightTool
{
    FlightToolKind kind = FlightToolKind::Hold;
    std::uint8_t chaser = 0;  // Hold and Strike: the chaser's index in FlightChasers
    std::uint32_t ms = 0;     // Hold and Speed: its length from now
    float amount = 0.0f;
    bool strikes = false;
    bool pauses = false;
};

struct FlightTools
{
    std::array<FlightTool, FLIGHT_TOOLS_MAX> tools{};
    std::uint8_t count = 0;
};

// AS31: the casts of a flight by spell, the end's `Retreat tool` rows. A spell past the list is not noted (the gate
// lets only tools, heals and survive actions through, so a flight uses few)
constexpr std::size_t FLIGHT_CASTS_MAX = 8;

struct FlightCasts
{
    std::array<std::uint32_t, FLIGHT_CASTS_MAX> spells{};
    std::array<std::uint16_t, FLIGHT_CASTS_MAX> casts{};
    std::uint8_t count = 0;
};

constexpr void NoteFlightCast(FlightCasts& flight, std::uint32_t spell)
{
    std::size_t i = 0;
    while (i < flight.count && flight.spells[i] != spell)
        ++i;
    if (i == FLIGHT_CASTS_MAX)
        return;
    if (i == flight.count)
    {
        flight.spells[i] = spell;
        ++flight.count;
    }
    ++flight.casts[i];
}

// A tool onto the list; false when the list is full
constexpr bool AddFlightTool(FlightTools& tools, FlightTool const& tool)
{
    if (tools.count >= FLIGHT_TOOLS_MAX)
        return false;
    tools.tools[tools.count++] = tool;
    return true;
}

// The bot as the forecast reads it
struct FlightSelf
{
    float x = 0.0f;
    float y = 0.0f;
    double health = 1.0;       // a share of its maximum
    float speed = 0.0f;        // yd/s on foot, a slow on it not counted
    float slowShare = 0.0f;    // the share of its speed a slow on it takes (1 for a root)
    std::uint32_t slowMs = 0;  // and the slow's remaining length; no slow to come is assumed
};

// Per chaser the ms until it resets, and whether the bot lives through those resets
struct FlightForecast
{
    std::array<std::uint32_t, FIGHT_UNITS_MAX> resetMs{};  // from now; 0 for a unit that does not fight the bot
    std::uint32_t nextResetMs = 0;                         // the soonest among the chasers that fight the bot
    std::uint32_t lastResetMs = 0;                         // and the latest
    std::uint8_t chasing = 0;                              // the chasers that fight the bot
    std::uint8_t pulled = 0;                               // the pulls counted (AS.41)
    double lost = 0.0;       // the health share the chasers cost, each until its own reset
    double healthEnd = 0.0;  // the bot's health and its tools' less `lost`
    bool lives = false;      // healthEnd above 0
};

// The bot's speed at `atMs` from now: less a slow's share while it lasts, raised by the strongest speed tool running
inline double FlightPaceAt(FlightSelf const& self, FlightTools const& tools, double atMs)
{
    double pace = std::max(0.0f, self.speed);
    bool slowed = atMs < self.slowMs;
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::SlowForEver)
        slowed = self.slowMs > 0;
#endif
    if (slowed)
        pace *= 1.0 - std::clamp(static_cast<double>(self.slowShare), 0.0, 1.0);
    double boost = 0.0;
    for (std::size_t i = 0; i < std::min<std::size_t>(tools.count, FLIGHT_TOOLS_MAX); ++i)
        if (tools.tools[i].kind == FlightToolKind::Speed && atMs < tools.tools[i].ms)
            boost = std::max(boost, static_cast<double>(tools.tools[i].amount));
    return pace * (1.0 + boost);
}

// The ms the bot needs to cover `yards` at its pace (FlightPaceAt), which changes only where the slow or a speed tool
// ends; FLIGHT_NEVER_MS when it cannot
inline std::uint32_t FlightCoverMs(double yards, FlightSelf const& self, FlightTools const& tools)
{
    if (yards <= 0.0)
        return 0;
    std::array<double, FLIGHT_TOOLS_MAX + 2> ends{};
    std::size_t count = 0;
    ends[count++] = self.slowMs;
    for (std::size_t i = 0; i < std::min<std::size_t>(tools.count, FLIGHT_TOOLS_MAX); ++i)
        if (tools.tools[i].kind == FlightToolKind::Speed)
            ends[count++] = tools.tools[i].ms;
    std::sort(ends.begin(), ends.begin() + count);
    ends[count++] = static_cast<double>(FLIGHT_NEVER_MS);
    double covered = 0.0;
    double atMs = 0.0;
    for (std::size_t i = 0; i < count; ++i)
    {
        if (ends[i] <= atMs)
            continue;
        double const pace = FlightPaceAt(self, tools, atMs);
        if (pace > 0.0)
        {
            double const reachedMs = atMs + (yards - covered) / pace * 1000.0;
            if (reachedMs <= ends[i])
                return static_cast<std::uint32_t>(std::min(std::ceil(reachedMs), static_cast<double>(FLIGHT_NEVER_MS)));
            covered += pace * (ends[i] - atMs) / 1000.0;
        }
        atMs = ends[i];
    }
    return FLIGHT_NEVER_MS;
}

// AS.27: the ms until a chaser resets, the later of (a) the bot has led it FLIGHT_LEASH_RADIUS_YARDS from its home at
// the bot's pace (it follows the bot straight away from its home) and (b) its timer, counted from the bot's last strike
// on it. The core restarts the timer only when the creature is struck or attacked (Unit.cpp DealDamage, Unit::Attack,
// AtTargetAttacked), never by its own blows
// AS28 (AS.43, AS28a's table): a chaser that casts or shoots and is slower than the bot keeps its range: it stands and
// casts while the bot is within its reach and follows only to its leash, so it costs only while the bot is in reach and
// is led out once the bot is the leash radius plus its reach from its home. One as fast as the bot or faster (an archer
// at 8 against 7 yd/s) closes to melee and strikes until its reset, as a melee chaser; so does one of unknown pace
inline bool FlightKeepsRange(FlightChaser const& chaser, FlightSelf const& self, FlightTools const& tools)
{
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::CasterAsMelee)
        return false;
#endif
    return chaser.casts && chaser.pace > 0.0f && chaser.pace < FlightPaceAt(self, tools, 0.0);
}

// AS28: the ms the bot stays within the strike reach of a chaser that keeps its range (FlightKeepsRange), which stands
inline std::uint32_t FlightInReachMs(FlightChaser const& chaser, FlightSelf const& self, FlightTools const& tools)
{
    return FlightCoverMs(chaser.reachYards - PlanarDistance(chaser.x, chaser.y, self.x, self.y), self, tools);
}

inline std::uint32_t FlightResetMs(FlightChaser const& chaser, FlightSelf const& self, FlightTools const& tools,
                                   std::uint32_t nowMs)
{
    double const home = PlanarDistance(chaser.x, chaser.y, chaser.homeX, chaser.homeY);
    double const left =
        FlightKeepsRange(chaser, self, tools) && home < FLIGHT_LEASH_RADIUS_YARDS
            ? FLIGHT_LEASH_RADIUS_YARDS + chaser.reachYards - PlanarDistance(self.x, self.y, chaser.homeX, chaser.homeY)
            : FLIGHT_LEASH_RADIUS_YARDS - home;
    std::uint32_t const lead = FlightCoverMs(left, self, tools);
    std::int64_t from = chaser.lastStrikeMs;
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::TimerFromBlow &&
        PlanarDistance(chaser.x, chaser.y, self.x, self.y) <= chaser.reachYards)
        from = nowMs;
#endif
    std::int64_t const timer = std::clamp<std::int64_t>(
        from + static_cast<std::int64_t>(chaser.timerSeconds) * 1000 - static_cast<std::int64_t>(nowMs), 0,
        FLIGHT_NEVER_MS);
    return std::max(lead, static_cast<std::uint32_t>(timer));
}

// A pull that does not fight the bot this long after it was pulled did not come: it leaves the forecast
constexpr std::uint32_t FLIGHT_PULL_KEEP_MS = 1500;

// AS.41 (AS27c): when a creature the bot's step pulled has caught up with it, from the pull: once it has run at its own
// `pace` from where it stands to where the step passes it (`yards`, the nearest pass), less its `reach`; at once for
// one that casts, never for one that cannot move. The bot's pace does not enter: AS27c's table shows a melee creature
// cutting across and striking 1 to 4 s after the entry, slower than the bot or not. No reaction is added: the pull is
// registered when the step's stretch first enters the radius, before the bot is inside it
inline std::uint32_t FlightCatchMs(float yards, float reach, float pace, bool casts)
{
    if (casts)
        return 0;
    if (!(pace > 0.0f))
        return FLIGHT_NEVER_MS;
    double ms = std::max(0.0f, yards - reach) / static_cast<double>(pace) * 1000.0;
#ifdef AWARENESS_FLIGHT_MUTANTS
    constexpr double MUTANT_BOT_PACE = 7.0;  // the pool bot's run pace (AS2), the chased bot of the as-built rule
    if (flightMutant == FlightMutant::PullChasedFromBehind)
    {
        if (pace <= MUTANT_BOT_PACE)
            return FLIGHT_NEVER_MS;
        ms = std::max(0.0f, yards) / (pace - MUTANT_BOT_PACE) * 1000.0;
    }
#endif
    return static_cast<std::uint32_t>(std::min(std::ceil(ms), static_cast<double>(FLIGHT_NEVER_MS - 1)));
}

// The ms from now until a chaser or pull has caught up: 0 for a chaser that fights the bot
inline std::uint32_t FlightCatchLeftMs(FlightChaser const& chaser, std::uint32_t nowMs)
{
    if (chaser.catchMs == 0 || chaser.catchMs == FLIGHT_NEVER_MS)
        return chaser.catchMs;
    return chaser.catchMs - std::min(chaser.catchMs, nowMs - chaser.lastStrikeMs);
}

// The pulls the forecast counts now: those not yet among the chasers that fight the bot (one that joined is a chaser as
// built) and pulled less than FLIGHT_PULL_KEEP_MS ago
inline FlightChasers PullsLive(FlightChasers const& pulls, FlightChasers const& chasers, std::uint32_t nowMs)
{
    FlightChasers live;
    for (std::size_t i = 0; i < std::min<std::size_t>(pulls.count, FIGHT_UNITS_MAX); ++i)
    {
        FlightChaser const& pull = pulls.units[i];
        bool joined = false;
        for (std::size_t c = 0; c < std::min<std::size_t>(chasers.count, FIGHT_UNITS_MAX) && !joined; ++c)
            joined = chasers.units[c].guid == pull.guid && chasers.units[c].fightsBot;
        if (!joined && nowMs - pull.lastStrikeMs < FLIGHT_PULL_KEEP_MS)
            live.units[live.count++] = pull;
    }
    return live;
}

// The forecast (AS.27): each chaser that fights the bot costs its share per second until its own reset (one that keeps
// its range, AS28: only while the bot is within its reach), less the time a hold keeps it out; the bot's health and its
// health tools against that sum. A pull (AS.41) is one more chaser that
// costs from the moment it has caught up until its own reset; it adds to `lost` and never takes from it
inline FlightForecast ForecastFlight(FlightChasers const& chasers, FlightSelf const& self, FlightTools const& tools,
                                     std::uint32_t nowMs, FlightChasers const* pulls = nullptr)
{
    FlightForecast forecast;
    double health = std::max(0.0, self.health);
    FlightSelf freed = self;
    std::size_t const toolCount = std::min<std::size_t>(tools.count, FLIGHT_TOOLS_MAX);
    for (std::size_t t = 0; t < toolCount; ++t)
        if (tools.tools[t].kind == FlightToolKind::Health)
            health += std::max(0.0f, tools.tools[t].amount);
        else if (tools.tools[t].kind == FlightToolKind::Free)
            freed.slowMs = 0;
    std::size_t const count = std::min<std::size_t>(chasers.count, FIGHT_UNITS_MAX);
    for (std::size_t i = 0; i < count; ++i)
    {
        FlightChaser struck = chasers.units[i];
        if (!struck.fightsBot)
            continue;
        std::uint32_t held = 0;
        bool hit = false;
        std::uint32_t pause = 0;
        for (std::size_t t = 0; t < toolCount; ++t)
        {
            FlightTool const& tool = tools.tools[t];
            if ((tool.kind != FlightToolKind::Hold && tool.kind != FlightToolKind::Strike) || tool.chaser != i)
                continue;
            if (tool.kind == FlightToolKind::Hold)
                held = std::max(held, tool.ms);
            hit = hit || tool.strikes;
            if (tool.strikes && tool.pauses)
                pause = std::max(pause, tool.ms);
        }
        if (hit)
            struck.lastStrikeMs = nowMs + pause;
        std::uint32_t const reset = FlightResetMs(struck, freed, tools, nowMs);
        forecast.resetMs[i] = reset;
        forecast.nextResetMs = forecast.chasing ? std::min(forecast.nextResetMs, reset) : reset;
        forecast.lastResetMs = std::max(forecast.lastResetMs, reset);
        ++forecast.chasing;
#ifdef AWARENESS_FLIGHT_MUTANTS
        if (flightMutant == FlightMutant::PullDelaysAll && pulls)
            for (std::size_t p = 0; p < std::min<std::size_t>(pulls->count, FIGHT_UNITS_MAX); ++p)
                if (FlightCatchLeftMs(pulls->units[p], nowMs) != FLIGHT_NEVER_MS)
                    held = std::max(held, FlightCatchLeftMs(pulls->units[p], nowMs));
#endif
        std::uint32_t const costMs =
            FlightKeepsRange(struck, freed, tools) ? std::min(reset, FlightInReachMs(struck, freed, tools)) : reset;
        forecast.lost += std::max(0.0, struck.costPerSecond) * (costMs - std::min(costMs, held)) / 1000.0;
    }
    std::size_t const pullCount = pulls ? std::min<std::size_t>(pulls->count, FIGHT_UNITS_MAX) : 0;
    for (std::size_t i = 0; i < pullCount; ++i)
    {
        FlightChaser const& pull = pulls->units[i];
        if (!pull.fightsBot)
            continue;
        ++forecast.pulled;
        std::uint32_t caught = FlightCatchLeftMs(pull, nowMs);
#ifdef AWARENESS_FLIGHT_MUTANTS
        if (flightMutant == FlightMutant::PullFromNow)
            caught = 0;
#endif
        std::uint32_t const reset = FlightResetMs(pull, freed, tools, nowMs);
        if (caught >= reset)
            continue;  // it never catches up before it gives up: it costs nothing and lengthens nothing
        forecast.lastResetMs = std::max(forecast.lastResetMs, reset);
        forecast.lost += std::max(0.0, pull.costPerSecond) * (reset - caught) / 1000.0;
    }
    forecast.healthEnd = health - forecast.lost;
    forecast.lives = forecast.healthEnd > 0.0;
    return forecast;
}

// The forecast of a run past `creature` (awareness-supervised INTERFACE.md §4), at the moment it notices the bot: a
// pull (AS.41) that runs from its place to the way's nearest pass, `passYards` off. `creature` as a chaser is read,
// with its run pace; `self` moves as it does now
inline FlightForecast ForecastPass(FlightChaser creature, float passYards, FlightSelf const& self,
                                   FlightTools const& tools, std::uint32_t nowMs)
{
    creature.fightsBot = true;
    creature.lastStrikeMs = nowMs;
    creature.catchMs = FlightCatchMs(passYards, creature.reachYards, creature.pace, creature.casts);
    creature.casts = false;
    creature.pace = 0.0f;
    FlightChasers pulls;
    pulls.units[pulls.count++] = creature;
    return ForecastFlight(FlightChasers{}, self, tools, nowMs, &pulls);
}

// Whether a run past may begin (AV.42): it leaves the health a take keeps. At the notice only `lives` is asked
inline bool PassBegins(FlightForecast const& forecast, bool careful)
{
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::PassLivesOnly)
        return forecast.lives;
#endif
    return forecast.lives && forecast.healthEnd >= (careful ? CARE_RESERVE : RESERVE);
}

// The forecast's cost per second (AS11b moved it here from the leave judgement's fixed price, AS.27): thousandths of
// the maximum health lost per chaser-second to a normal creature of the bot's level while it flees, by class id.
// Measured from the nights' real flights (AU.14, AU6a: 86,303 flights of two sessions, a death counted as all the
// health the bot had at the take; per class the sum of the health lost over the sum of seconds x strength, which
// weights the long flights). The death knight takes the warrior's, an id without a class of its own the mage's
constexpr std::array<double, 12> FLIGHT_RATE{12.2, 10.8, 9.7, 7.7, 14.1, 11.0, 10.8, 12.2, 12.2, 7.8, 12.2, 8.8};

inline double FlightRate(std::uint8_t playerClass)
{
    return FLIGHT_RATE[playerClass < FLIGHT_RATE.size() ? playerClass : 0];
}

// The cost per second of one chaser: the class's rate by the chaser's strength at full health (a hurt creature strikes
// as hard as a whole one). AS11a's replay of AS2's chases took it over the loss seen in the flight
// (scratchpad/awareness-2/AS11a-record.md)
inline double FlightCostEstimate(std::uint8_t playerClass, Rank rank, int levelDiff)
{
    double const base = STRENGTH.rank[std::min(static_cast<std::size_t>(rank), STRENGTH.rank.size() - 1)];
    return FlightRate(playerClass) / 1000.0 * StrengthByShare(base, levelDiff, 1.0) / 1000.0;
}

// The take (AS.27): the judgement's leave (JudgeFight) with the forecast in place of the fixed flight price per
// class: rule (a), the units would not be taken, and (b), the flight keeps more health than staying; (b) holds only
// when the forecast says the bot lives through the resets
// AS.59: the side's health at a flight's end: the forecast models the blows on the bot (the pet is called back), so the
// bot's own end weighs by its share and the pet keeps its health; with no pet it is the forecast's end, exactly.
// AS.63: never above the bot's own end, as the worth's health is never above the bot's own (SidePct)
inline double SideLeaveEnd(FightAnswer const& judged, FlightForecast const& forecast)
{
    return std::min(forecast.healthEnd, judged.ownShare * forecast.healthEnd + judged.petPart);
}

// AT5a (§3.4, AT.2): staying is lost when it is forecast to end at or below this share of the side's health (a tuning
// value read on the nights). It lies below RESERVE, so a fight left is never one the flight's turn takes again
constexpr double LEAVE_MARGIN = 0.05;
// AT5a: the bot's target is about to die at or below this health in % (about one more of the bot's blows)
constexpr float FINISH_PCT = 10.0f;
// AT5a: a finishing wait lasts at most this long (one swing of the slowest weapon, 3.8 s, and some); a target that
// runs for help or stays out of reach holds a due leave no longer
constexpr std::uint32_t FINISH_WAIT_MS = 5000;
static_assert(LEAVE_MARGIN < RESERVE, "a left fight would be taken again at once");

// The leave (AS11b, AT5a): judged, staying forecast to end at or below the margin, and the flight forecast to live
// through the resets and to keep more than staying. AT5a dropped rule (a) (the reserve not kept)
inline bool TakesFlight(FightAnswer const& judged, FlightForecast const& forecast)
{
    if (judged.scope != FightScope::Judged || judged.chaserCount == 0 || judged.stayEnd > LEAVE_MARGIN)
        return false;
    return forecast.lives && std::max(0.0, SideLeaveEnd(judged, forecast)) > std::max(0.0, judged.stayEnd);
}

// A leave the forecast refused (AS11b): the answer is stay, but staying ends at or below the margin and no finishing
// wait holds it; so the bot would have left, had the flight lived through the resets and kept more than staying.
// TakeFlight turns a Leave answer to stay too, so the same state marks its refusal: a row is written when this turns
// true
inline bool LeaveRefused(FightAnswer const& judged)
{
    return judged.verdict == FightVerdict::Stay && judged.scope == FightScope::Judged && judged.chaserCount > 0 &&
           !judged.finishing && judged.stayEnd <= LEAVE_MARGIN;
}

// The fight's unit of this guid, null for none and for guid 0
inline FightUnit const* UnitOf(FightInput const& fight, std::uint64_t guid)
{
    std::size_t const count = std::min<std::size_t>(fight.count, FIGHT_UNITS_MAX);
    for (std::size_t i = 0; guid && i < count; ++i)
        if (fight.units[i].guid == guid)
            return &fight.units[i];
    return nullptr;
}

// AT5a (§3.4): the bot's target is one of the fight's units and about to die; a leave waits for its kill, where the
// edge `fewer` judges the fight again with one chaser fewer. No wait outlives FINISH_WAIT_MS: while the unit it began
// on is in the fight, its clock runs on whatever the target or its health does; once that unit is gone, the next wait
// has its own
inline bool Finishing(FightInput const& fight)
{
    FightUnit const* target = UnitOf(fight, fight.target);
    if (!target || target->healthPct > FINISH_PCT)
        return false;
    return fight.waitedMs < FINISH_WAIT_MS || !UnitOf(fight, fight.waitTarget);
}

// The finishing wait kept after a judgement: the unit it began on and when
struct FinishWait
{
    std::uint64_t target = 0;
    std::uint32_t sinceMs = 0;
};

inline FinishWait KeptWait(FinishWait wait, FightInput const& fight, bool finishing, std::uint32_t nowMs)
{
    if (!UnitOf(fight, wait.target))
        wait = finishing ? FinishWait{fight.target, nowMs} : FinishWait{};
    return wait;
}

// AT5a: the bits of the answer's chasers (guids ascending) that could not act
inline std::uint32_t StillOf(FightInput const& fight, FightAnswer const& answer)
{
    std::uint32_t still = 0;
    std::size_t const count = std::min<std::size_t>(fight.count, FIGHT_UNITS_MAX);
    auto const end = answer.chasers.begin() + answer.chaserCount;
    for (std::size_t i = 0; i < count; ++i)
        if (fight.units[i].acting != Acting::Acts)
            still |=
                1u << (std::lower_bound(answer.chasers.begin(), end, fight.units[i].guid) - answer.chasers.begin());
    return still;
}

// The judgement's chasers (AS11b): each unit at its place and home, just struck (the bot fights it), its leash timer at
// its level, the class's rate by its strength as its cost per second, its reach, pace and casting (AS28); in guid
// order, so the forecast's sum does not depend on the units' order
inline FlightChasers JudgedChasers(FightInput const& fight)
{
    FlightChasers chasers;
    std::size_t const count = std::min<std::size_t>(fight.count, FIGHT_UNITS_MAX);
    std::array<std::uint8_t, FIGHT_UNITS_MAX> order{};
    for (std::size_t i = 0; i < count; ++i)
        order[i] = static_cast<std::uint8_t>(i);
    std::sort(order.begin(), order.begin() + count,
              [&fight](std::uint8_t a, std::uint8_t b) { return fight.units[a].guid < fight.units[b].guid; });
    for (std::size_t i = 0; i < count; ++i)
    {
        FightUnit const& unit = fight.units[order[i]];
        FlightChaser& chaser = chasers.units[chasers.count++];
        chaser.guid = unit.guid;
        chaser.x = unit.x;
        chaser.y = unit.y;
        chaser.homeX = unit.homeX;
        chaser.homeY = unit.homeY;
        chaser.timerSeconds = LeashTimerSeconds(static_cast<int>(fight.level) + unit.levelDiff);
        chaser.costPerSecond = FlightCostEstimate(fight.playerClass, unit.rank, unit.levelDiff);
        chaser.reachYards = unit.reachYards;
        chaser.casts = unit.casts;
        chaser.pace = unit.pace;
    }
    return chasers;
}

inline FlightSelf JudgedSelf(FightInput const& fight)
{
    FlightSelf self;
    self.health = std::clamp(static_cast<double>(fight.healthPct), 0.0, 100.0) / 100.0;
    self.speed = fight.speed;
    self.slowShare = fight.slowShare;
    self.slowMs = fight.slowMs;
    self.x = fight.x;
    self.y = fight.y;
    return self;
}

// The fight judgement (§3.10 part 1, AW.48 as AW.54 reads it; AS.27): stay costs S = (theirs / W)^2, a flight what the
// forecast says its chasers cost until their resets (JudgedChasers), in place of a fixed price per class; leave exactly
// when TakesFlight: (a) `target` would not take these units at this health (Takes with RESERVE) and (b) the bot lives
// through the resets and keeps more health than staying, an end at or below 0 being death. The scope's cases answer
// stay first; so does a fight with no unit. AS.59: both ends, the health and `ours` are the side's (SidePct), staying
// ending at side - S and leaving at side - ownShare x C (SideLeaveEnd); the forecast stays in the bot's own health
// The fight's units by their price (§3.3), each in its state
inline std::uint32_t PriceOf(FightInput const& fight)
{
    std::array<PricedUnit, FIGHT_UNITS_MAX> units{};
    std::size_t const count = std::min<std::size_t>(fight.count, FIGHT_UNITS_MAX);
    for (std::size_t i = 0; i < count; ++i)
        units[i] = PricedOf(fight.units[i]);
    return Price(units.data(), count);
}

// AU22a (§3.9): the worth gained per big damage cooldown counted, a tuning value read on the nights. Source: such a
// cooldown adds about 20 % damage (Avenging Wrath, Death Wish, Arcane Power, Icy Veins) over most of a fight; the stay
// costs (T / W)^2, so W^2 is damage over health lost, and W grows by sqrt(1.2), about 1.1
constexpr double COOLDOWN_DAMAGE_GAIN = 0.1;

inline double CooldownGain(std::uint8_t use) { return use == COOLDOWN_USE_DAMAGE ? COOLDOWN_DAMAGE_GAIN : 0.0; }

// AU22a: an entry counts when it is ready, castable, not running, pressed now and of a kind with a gain (Damage only)
inline bool CooldownCounts(FightCooldown const& cooldown)
{
    return cooldown.ready && cooldown.castable && !cooldown.running && cooldown.presses &&
           CooldownGain(cooldown.use) > 0.0;
}

inline std::uint8_t CountedCooldowns(FightInput const& fight)
{
    std::size_t const count = std::min<std::size_t>(fight.cooldownCount, FIGHT_COOLDOWNS_MAX);
    return static_cast<std::uint8_t>(
        std::count_if(fight.cooldowns.begin(), fight.cooldowns.begin() + count, CooldownCounts));
}

// AU22a: the worth the fight is fought with: the learned worth held, times (1 + g) per counted cooldown (their damage
// multiplies, so do their gains), held at WORTH_TOP. With none counted it is the learned worth held, as before. AU23b:
// then times the gear's factor, after the holds, which would undo it
inline double FoughtWorth(FightInput const& fight)
{
    double worth = std::clamp(fight.worth, WORTH_FLOOR, WORTH_TOP);
    std::size_t const count = std::min<std::size_t>(fight.cooldownCount, FIGHT_COOLDOWNS_MAX);
    for (std::size_t i = 0; i < count; ++i)
        if (CooldownCounts(fight.cooldowns[i]))
            worth *= 1.0 + CooldownGain(fight.cooldowns[i].use);
    return std::min(worth, WORTH_TOP) * fight.gear;
}

// AU51a: who the leave counts beside the bot: a unit that fights and a group member that stands by
inline bool JudgedBeside(FightMember const& member) { return member.fights || member.standsBy; }

// AU51a (§3.9): the bot's share of its side's strength squared, sigma_0 = e_0 / A, A the sum of e = W^2 h over the
// side the leave counts: the bot at the worth it fights with (FoughtWorth) and the side's health, the units beside it
// (JudgedBeside, MemberTerm). Staying against T uses T^2 of A; split in proportion, every unit ends at the same share
// of its health, h (1 - T^2 / A), so the bot's stay is (T / W)^2 sigma_0. 1 with nobody, by branch: the lone
// judgement is as before
inline double StayShare(FightInput const& fight, double worth, double health)
{
    double others = 0.0;
    std::size_t const count = std::min<std::size_t>(fight.memberCount, FIGHT_MEMBERS_MAX);
    for (std::size_t i = 0; i < count; ++i)
        if (JudgedBeside(fight.members[i]))
            others += MemberTerm(fight.members[i]);
    if (others <= 0.0)
        return 1.0;
    double const own = worth * worth * health;
    return own / (own + others);
}

// The judgement without `owed` (JudgeFight names the stay the cooldowns make)
inline FightAnswer JudgeFightPlain(FightInput const& fight)
{
    FightAnswer answer;
    answer.why = fight.why;
    double const worth = FoughtWorth(fight);
    float const sidePct = SidePct(fight.healthPct, fight.petShare, fight.petPct);
    double const health = static_cast<double>(sidePct) / 100.0;
    double const petShare = std::clamp(static_cast<double>(fight.petShare), 0.0, 1.0);
    answer.ownShare = 1.0 - petShare;
    answer.petPart = petShare * std::clamp(static_cast<double>(fight.petPct), 0.0, 100.0) / 100.0;
    answer.theirs = PriceOf(fight);
    answer.timerSeconds = FlightTimerSeconds(fight);
    answer.chaserCount = ChasersOf(fight, answer.chasers);
    double const stay =
        (answer.theirs / 1000.0 / worth) * (answer.theirs / 1000.0 / worth) * StayShare(fight, worth, health);
    FlightForecast const forecast = ForecastFlight(JudgedChasers(fight), JudgedSelf(fight), FlightTools{}, 0);
    answer.cost = forecast.lost;
    answer.stayEnd = health - stay;
    answer.leaveEnd = SideLeaveEnd(answer, forecast);
    answer.ours = StrengthKept(worth, 0, sidePct, RESERVE);
    if (fight.player)
        answer.scope = FightScope::Player;
    else if (fight.helped)
        answer.scope = FightScope::Helped;
    else if (fight.instanced)
        answer.scope = FightScope::Instance;
    else if (fight.fled)
        answer.scope = FightScope::Fled;
    answer.still = StillOf(fight, answer);
    if (TakesFlight(answer, forecast))
    {
        answer.finishing = Finishing(fight);
        answer.verdict = answer.finishing ? FightVerdict::Stay : FightVerdict::Leave;
    }
    return answer;
}

// AU22b: the judgement, and whether its stay is owed to the counted cooldowns (one more judgement, only with one
// counted; the verdict is the plain one)
inline FightAnswer JudgeFight(FightInput const& fight)
{
    FightAnswer answer = JudgeFightPlain(fight);
    if (answer.verdict == FightVerdict::Stay && answer.scope == FightScope::Judged && !answer.finishing &&
        CountedCooldowns(fight) > 0)
    {
        FightInput bare = fight;
        bare.cooldownCount = 0;
        answer.owed = JudgeFightPlain(bare).verdict == FightVerdict::Leave;
    }
    return answer;
}

// The trail's point `step` places back from its newest
inline TrailPoint const& TrailBack(Trail const& trail, std::uint8_t step)
{
    return trail.points[(trail.next + 2 * TRAIL_POINTS - 1 - step % TRAIL_POINTS) % TRAIL_POINTS];
}

// The step of the way the bot came after it stands at (x, y): back past every point within FLIGHT_TRAIL_YARDS of it.
// `taken` is the trail as kept at the take, so the flight's own way adds no point to it
inline std::uint8_t FlightTrailStep(Trail const& taken, std::uint8_t step, float x, float y)
{
    while (step < taken.count &&
           PlanarDistance(TrailBack(taken, step).x, TrailBack(taken, step).y, x, y) <= FLIGHT_TRAIL_YARDS)
        ++step;
    return step;
}

// A run past (awareness-supervised INTERFACE.md §4, AV.43) names a point of the route each this many yards
constexpr float PASS_STEP_YARDS = 12.0f;
constexpr float PASS_BEHIND_YARDS = 30.0f;  // and flees from a place this far behind the bot

// The route from `route`'s first place, the bot's, as the trail of a run past: its step 0 is the next point. The last
// point is the route's end when that comes first
template <class Place>
Trail TrailAhead(std::uint32_t mapId, std::span<Place const> route, std::uint32_t takeMs)
{
    std::array<TrailPoint, TRAIL_POINTS> ahead{};
    std::size_t count = 0;
    float next = PASS_STEP_YARDS;
    for (std::size_t i = 1; i < route.size() && count < ahead.size(); ++i)
    {
        Place const& a = route[i - 1];
        Place const& b = route[i];
        float const length = PlanarDistance(a.x, a.y, b.x, b.y);
        for (; next <= length && count < ahead.size(); next += PASS_STEP_YARDS)
        {
            float const share = next / length;
            ahead[count++] = TrailPoint{a.x + (b.x - a.x) * share, a.y + (b.y - a.y) * share, takeMs};
        }
        next -= length;
        if (i + 1 == route.size() && count < ahead.size() && next < PASS_STEP_YARDS)
            ahead[count++] = TrailPoint{b.x, b.y, takeMs};
    }
    Trail trail;
    trail.mapId = mapId;
    trail.count = static_cast<std::uint8_t>(count);
    trail.next = static_cast<std::uint8_t>(count % TRAIL_POINTS);
    for (std::size_t i = 0; i < count; ++i)
        trail.points[count - 1 - i] = ahead[i];
    return trail;
}

// The step of TrailAhead's points once the bot is at (x, y), from where the run past began (fromX, fromY): past every
// point that its nearest place on that way has reached, however far aside the bot is
inline std::uint8_t PassTrailStep(Trail const& ahead, std::uint8_t step, float fromX, float fromY, float x, float y)
{
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::PassPointsReached)
        return FlightTrailStep(ahead, step, x, y);
#endif
    float ax = step ? TrailBack(ahead, static_cast<std::uint8_t>(step - 1)).x : fromX;
    float ay = step ? TrailBack(ahead, static_cast<std::uint8_t>(step - 1)).y : fromY;
    float least = std::numeric_limits<float>::infinity();
    std::uint8_t passed = step;
    for (std::uint8_t i = step; i < ahead.count; ++i)
    {
        TrailPoint const& b = TrailBack(ahead, i);
        float const dx = b.x - ax;
        float const dy = b.y - ay;
        float const length2 = dx * dx + dy * dy;
        float const share = length2 > 0.0f ? std::clamp(((x - ax) * dx + (y - ay) * dy) / length2, 0.0f, 1.0f) : 1.0f;
        float const off = PlanarDistance(ax + dx * share, ay + dy * share, x, y);
        if (off < least)
        {
            least = off;
            passed = static_cast<std::uint8_t>(share < 1.0f ? i : i + 1);
        }
        ax = b.x;
        ay = b.y;
    }
    return passed;
}

// The flight's entries (AS.26, AS.40): the home of each chaser that fights the bot as the filter (AwayFrom: the bot
// flees; no range, so no distance meets it), farther than each one's strike reach, then within FLIGHT_TRAIL_YARDS of
// the trail's point `step` when there is one kept on `mapId` at most TRAIL_AGE_MS before the take. A creature that
// fights someone else gets none. passes: the bot's place in a run past, whose trail is TrailAhead's: while a point is
// left the filter is one place behind the bot, straight opposite that point, for the home lies ahead (AV.43)
inline void FlightEntriesOf(FlightEntries& out, FlightChasers const& chasers, Trail const& taken, std::uint8_t step,
                            std::uint32_t mapId, std::uint32_t takeMs, std::uint32_t endsAtMs,
                            Spot const* passes = nullptr)
{
    bool const named = step < taken.count && taken.mapId == mapId && takeMs - TrailBack(taken, step).ms <= TRAIL_AGE_MS;
    TrailPoint const point = named ? TrailBack(taken, step) : TrailPoint{};
    float const pointYards = named && passes ? PlanarDistance(point.x, point.y, passes->x, passes->y) : 0.0f;
    bool const behind = pointYards > 0.0f;
    bool homes = !behind;
#ifdef AWARENESS_FLIGHT_MUTANTS
    homes = homes || flightMutant == FlightMutant::PassHomeKept;
#endif
    FlightKind homeKind = FlightKind::AwayFrom;
    float homeRange = 0.0f;
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::HomeAsRange)
    {
        homeKind = FlightKind::FartherThan;
        homeRange = FLIGHT_LEASH_RADIUS_YARDS;
    }
#endif
    out.count = 0;
    if (!homes)
#ifdef AWARENESS_FLIGHT_MUTANTS
        if (flightMutant != FlightMutant::PassNothingBehind)
#endif
        {
            float const share = PASS_BEHIND_YARDS / pointYards;
            out.entries[out.count++] = FlightEntry{FlightAnchor::Point,
                                                   0,
                                                   passes->x - (point.x - passes->x) * share,
                                                   passes->y - (point.y - passes->y) * share,
                                                   FlightKind::AwayFrom,
                                                   0.0f,
                                                   FlightRank::Home,
                                                   endsAtMs};
        }
    std::size_t const count = std::min<std::size_t>(chasers.count, FIGHT_UNITS_MAX);
    for (std::size_t i = 0; i < count; ++i)
    {
        FlightChaser const& chaser = chasers.units[i];
        if (homes && chaser.fightsBot)
            out.entries[out.count++] = FlightEntry{
                FlightAnchor::Point, 0, chaser.homeX, chaser.homeY, homeKind, homeRange, FlightRank::Home, endsAtMs};
    }
    for (std::size_t i = 0; i < count; ++i)
    {
        FlightChaser const& chaser = chasers.units[i];
        if (chaser.fightsBot)
            out.entries[out.count++] =
                FlightEntry{FlightAnchor::Unit, chaser.guid,       0.0f,    0.0f, FlightKind::FartherThan,
                            chaser.reachYards,  FlightRank::Reach, endsAtMs};
    }
    if (!named)
        return;
    out.entries[out.count++] = FlightEntry{
        FlightAnchor::Point, 0, point.x, point.y, FlightKind::Within, FLIGHT_TRAIL_YARDS, FlightRank::Trail, endsAtMs};
}

// How a flight ends; On while it goes on
enum class FlightOutcome : std::uint8_t
{
    On,
    Reset,  // no creature fights the bot any more
    Died,
    Ground,  // the ground leaves the fleeing bot no step (AS.39: no way, or no ground under it): it turns and the
             // fight is judged again. AT.7: a forecast after the take ends nothing (builds before AT6b wrote
             // `caught`, for a forecast that turned too)
    Bound,   // the take's forecast to the last reset and one leash timer more have passed (AS29): it turns as at ground
    Turned,  // AS29b (AS.46): the fight judged again would be taken (JudgeTurn): the bot fights what follows it
    Count
};

constexpr char const* Word(FlightOutcome outcome)
{
    switch (outcome)
    {
        case FlightOutcome::On:
            return "on";
        case FlightOutcome::Reset:
            return "reset";
        case FlightOutcome::Died:
            return "died";
        case FlightOutcome::Ground:
            return "ground";
        case FlightOutcome::Bound:
            return "bound";
        case FlightOutcome::Turned:
            return "turned";
        default:
            return "?";
    }
}

// AS29 (AS.42): a flight ends by reset only this long after the last creature stopped fighting the bot
constexpr std::uint32_t FLIGHT_QUIET_MS = 1000;

// The flight as its next step reads it, the chasers read again
struct FlightNow
{
    bool dead = false;
    std::uint8_t fighting = 0;  // creatures that fight the bot now; a joiner is a chaser under the same bound
    bool noGround = false;      // the layer's last step found no way on the ground, or no ground under the bot (AS.39)
    std::uint32_t takeMs = 0;
    std::uint32_t boundMs = 0;  // FlightBoundOf at the take
    std::uint32_t nowMs = 0;
    std::uint32_t foughtMs = 0;  // the take, or the last step at which a creature fought the bot
    bool turns = false;  // AS29b: the turn's answer at this step (JudgeTurn), when the step asked it (TurnAsked)
};

// The bound of a flight (AS29): the take's forecast ms to the last reset plus one timer, the longest among the chasers;
// a forecast that never resets counts that timer in its place
inline std::uint32_t FlightBoundOf(FlightChasers const& chasers, std::uint32_t lastResetMs)
{
    std::uint32_t timer = 0;
    for (std::size_t i = 0; i < std::min<std::size_t>(chasers.count, FIGHT_UNITS_MAX); ++i)
        if (chasers.units[i].fightsBot)
            timer = std::max(timer, chasers.units[i].timerSeconds);
    std::uint32_t const timerMs = timer * 1000;
    return (lastResetMs == FLIGHT_NEVER_MS ? timerMs : lastResetMs) + timerMs;
}

// AT.7: the forecast is the take's gate and nothing else. A taken flight ends by a death, a reset, a turn, the ground
// or its bound; a forecast that fails after the take (a creature that joins from far behind, a blow) ends nothing, and
// the bound ends every flight a creature keeps fighting
constexpr FlightOutcome FlightNext(FlightNow const& now)
{
    if (now.dead)
        return FlightOutcome::Died;
    // Nobody fights it: on for one quiet second, whatever the ground says, then reset
    if (now.fighting == 0)
        return now.nowMs - now.foughtMs >= FLIGHT_QUIET_MS ? FlightOutcome::Reset : FlightOutcome::On;
    // AS29b: a fight the bot would take ends the flight before ground that leaves no step (both fight; the word says
    // why)
    if (now.turns)
        return FlightOutcome::Turned;
    if (now.noGround)
        return FlightOutcome::Ground;
    if (now.nowMs - now.takeMs >= now.boundMs)
        return FlightOutcome::Bound;
    return FlightOutcome::On;
}

// AS29b (AS.46): a flight asks whether to turn when its chasers changed, else this often
constexpr std::uint32_t FLIGHT_TURN_ASK_MS = 1000;

constexpr bool TurnAsked(bool chasersChanged, std::uint32_t askedMs, std::uint32_t nowMs)
{
    return chasersChanged || nowMs - askedMs >= FLIGHT_TURN_ASK_MS;
}

// AS29b (AS.46, S3): the turn. While the bot flees, the fight is judged again as `target` judges a fight it would start
// (JudgeTarget): on `aim`, the nearest creature that still fights the bot, on the picture at the bot's health and place
// now, with what would join there (`joins`, the engine's call at this place as Awareness::JoinersIn gives it, and the
// approach's joiners) and the careful stretch as that judgement keeps it (`careful`). The flight turns when that takes
// the fight. Never for a flight of the engine rule's leave (`unfightable`: it fled from creatures the bot cannot fight,
// and a turn would loop with the engine's retry), on an aim that is not a living unit fighting the bot, or while the
// picture holds fewer units against the bot than `fighting`, the chasers that fight it now (one the picture misses
// would weigh nothing). A turned fight takes no second flight (MayTakeFlight): it is judged as after `ground`
inline TargetAnswer JudgeTurn(Picture const& picture, std::int16_t aim, UnitList const& joins, std::uint8_t fighting,
                              bool careful, bool unfightable)
{
    if (unfightable || fighting == 0 || aim < 0 || aim >= picture.count)
        return TargetAnswer{};
    Seen const& unit = picture.units[aim];
    if (unit.busy == Busy::Dead || !Fights(unit) || unit.fightsIndex != THE_BOT ||
        SidesAround(picture, THE_BOT).against.size < fighting)
        return TargetAnswer{};
    return JudgeTarget(picture, THE_BOT, aim, joins, careful);
}

// The take's guard (AS.27, S3): one flight per fight; only the engine rule's leave (unfightable) is taken in a fight
// that had one. None while a spell's movement carries the bot (AT.8): the next tick judges it landed
constexpr bool MayTakeFlight(bool fled, bool unfightable, bool carried) { return !carried && (!fled || unfightable); }

// What the moments of active fleeing read (§3.10 part 5)
struct FleeFacts
{
    bool fleeing = false;        // a flight is under way: from the take to its end
    bool chaserInReach = false;  // a chaser's strike-reach entry is broken: the bot stands within that reach
};

struct FleeMoments
{
    bool fleeing = false;
    bool inReach = false;

    bool operator==(FleeMoments const&) const = default;
};

// The two moments (AS.28's triggers `fleeing` and `fleeing in reach`), false outside a flight
constexpr FleeMoments MomentsOf(FleeFacts const& facts)
{
    return FleeMoments{facts.fleeing, facts.fleeing && facts.chaserInReach};
}

// The `Retreat` end row's id (AW17): the yards walked (whole, at most 65535) | the whole seconds since the take (at
// most 65535) << 16
constexpr std::uint32_t RetreatEndId(float yards, std::uint32_t ms)
{
    std::uint32_t const whole = yards <= 0.0f       ? 0u
                                : yards >= 65535.0f ? 65535u
                                                    : static_cast<std::uint32_t>(yards + 0.5f);
    return whole | (std::min<std::uint32_t>(ms / 1000, 0xFFFFu) << 16);
}

// Its amount: the health lost from the take to the lowest since, in whole % of the maximum (0 with no maximum)
constexpr std::int64_t RetreatLostPct(std::uint32_t startHealth, std::uint32_t lowestHealth, std::uint32_t maxHealth)
{
    if (maxHealth == 0 || lowestHealth >= startHealth)
        return 0;
    return static_cast<std::int64_t>((static_cast<std::uint64_t>(startHealth - lowestHealth) * 100 + maxHealth / 2) /
                                     maxHealth);
}

// AT5b: the `Retreat refused` row's amount, one int64: the forecast's health at the end of leaving, then of staying
// (whole % of the maximum, signed, each offset by 32768, 16 bits each), the units' price (thousandths, 16 bits) and the
// bot's worth (hundredths, 12 bits)
inline std::int64_t RetreatRefusedAmount(double leaveEnd, double stayEnd, std::uint32_t theirs, double worth)
{
    auto const pct = [](double share)
    { return static_cast<std::int64_t>(std::lround(std::clamp(share * 100.0, -32768.0, 32767.0))) + 32768; };
    std::int64_t const price = std::min<std::uint32_t>(theirs, 0xFFFF);
    std::int64_t const hundredths = std::lround(std::clamp(worth * 100.0, 0.0, 4095.0));
    return pct(leaveEnd) | (pct(stayEnd) << 16) | (price << 32) | (hundredths << 48);
}

// AS27b (F1 settled 2): the `Retreat moves` row written with every end. Its id: the turns of more than 90 degrees | the
// creatures pulled << 16, each at most 65535
constexpr std::uint32_t RetreatMovesId(std::uint32_t turns, std::uint32_t pulled)
{
    return std::min<std::uint32_t>(turns, 0xFFFFu) | (std::min<std::uint32_t>(pulled, 0xFFFFu) << 16);
}

// Its amount: the nearest the bot came to the centre of a creature whose radius a decided step entered while it did
// not fight the bot, whole yards (rounded down, 0 to 254); RETREAT_NONE_ENTERED when no step entered one (yards < 0)
constexpr std::int64_t RETREAT_NONE_ENTERED = 255;

constexpr std::int64_t RetreatNearestAmount(float yards)
{
    if (yards < 0.0f)
        return RETREAT_NONE_ENTERED;
    return yards >= 254.0f ? 254 : static_cast<std::int64_t>(yards);
}

// AS27b (F1 settled 2, 3): what the flight's ticks watch. The turn: the way walked in each FLIGHT_TURN_MS (at least
// FLIGHT_TURN_YARDS) against the last such way; more than 90 degrees between them is one turn. The slow: the bot's
// places in a ring, one each FLIGHT_SAMPLE_MS; the first moment its way (planar, place to place: a run out and back is
// not slow, the turn counts it) since its newest place at least FLIGHT_SLOW_MS old is under FLIGHT_SLOW_YARDS, while
// nothing held it in that window (the take counts as held)
constexpr std::uint32_t FLIGHT_TURN_MS = 1000;
constexpr float FLIGHT_TURN_YARDS = 1.0f;
constexpr std::uint32_t FLIGHT_SLOW_MS = 3000;
constexpr float FLIGHT_SLOW_YARDS = 3.0f;
constexpr std::uint32_t FLIGHT_SAMPLE_MS = 250;
constexpr std::size_t FLIGHT_SAMPLES = 16;  // 4 s of places: the window and a late tick
static_assert(FLIGHT_SAMPLES * FLIGHT_SAMPLE_MS > FLIGHT_SLOW_MS, "the ring holds the whole window");

struct FlightWatch
{
    std::array<TrailPoint, FLIGHT_SAMPLES> samples{};
    std::uint8_t next = 0;
    std::uint8_t count = 0;
    float turnX = 0.0f;  // the place the current way started at, and when
    float turnY = 0.0f;
    std::uint32_t turnMs = 0;
    float wayX = 0.0f;  // the last way's direction (unit length) once there is one
    float wayY = 0.0f;
    bool hasWay = false;
    std::uint32_t heldMs = 0;  // the last moment something held the bot
    std::uint32_t turns = 0;
    bool slow = false;  // the slow was seen (once per flight)
};

inline FlightWatch WatchFrom(float x, float y, std::uint32_t takeMs)
{
    FlightWatch watch;
    watch.samples[0] = TrailPoint{x, y, takeMs};
    watch.next = 1;
    watch.count = 1;
    watch.turnX = x;
    watch.turnY = y;
    watch.turnMs = takeMs;
    watch.heldMs = takeMs;
    return watch;
}

// One tick of the flight at the bot's place; true at the moment the slow is first seen, `advanced` the window's yards
inline bool WatchStep(FlightWatch& watch, float x, float y, std::uint32_t nowMs, bool held, float& advanced)
{
    if (held)
        watch.heldMs = nowMs;
    if (nowMs - watch.turnMs >= FLIGHT_TURN_MS)
    {
        float const dx = x - watch.turnX;
        float const dy = y - watch.turnY;
        float const yards = std::hypot(dx, dy);
        if (yards >= FLIGHT_TURN_YARDS)
        {
            if (watch.hasWay && dx * watch.wayX + dy * watch.wayY < 0.0f)
                ++watch.turns;
            watch.wayX = dx / yards;
            watch.wayY = dy / yards;
            watch.hasWay = true;
        }
        watch.turnX = x;
        watch.turnY = y;
        watch.turnMs = nowMs;
    }
    TrailPoint const& newest = watch.samples[(watch.next + FLIGHT_SAMPLES - 1) % FLIGHT_SAMPLES];
    if (!watch.count || nowMs - newest.ms >= FLIGHT_SAMPLE_MS)
    {
        watch.samples[watch.next] = TrailPoint{x, y, nowMs};
        watch.next = static_cast<std::uint8_t>((watch.next + 1) % FLIGHT_SAMPLES);
        watch.count = static_cast<std::uint8_t>(std::min<std::size_t>(watch.count + 1u, FLIGHT_SAMPLES));
    }
    if (watch.slow || nowMs - watch.heldMs < FLIGHT_SLOW_MS)
        return false;
    float walked = 0.0f;
    float lastX = x;
    float lastY = y;
    for (std::size_t k = 0; k < watch.count; ++k)
    {
        TrailPoint const& at = watch.samples[(watch.next + FLIGHT_SAMPLES - 1 - k) % FLIGHT_SAMPLES];
        walked += std::hypot(lastX - at.x, lastY - at.y);
        lastX = at.x;
        lastY = at.y;
        if (nowMs - at.ms < FLIGHT_SLOW_MS)
            continue;
        advanced = walked;
        watch.slow = walked < FLIGHT_SLOW_YARDS;
        return watch.slow;
    }
    return false;
}

// AW8: the rule of the dead (INTERFACE.md §3.4). How far from the corpse a leader counts (the core's reclaim radius
// of 39 yd less 5; less ARRIVE_YARDS the search's radius); tuning values: where a ghost starts to judge, when it
// stands at a point, the wait without a clear point, the bound of one return, the death in a row that takes the healer.
// AW30b: a search for the spirit healer that finds none counts as the grave's (graveWithoutHealer) only within
// GRAVE_SEARCH_YARDS of its point: the search is made around the ghost, which sees the grave from 100 yd off
constexpr float RISE_YARDS = 34.0f;
constexpr float GHOST_LOOK_YARDS = 60.0f;
constexpr float ARRIVE_YARDS = 3.0f;
constexpr float GRAVE_SEARCH_YARDS = 20.0f;
constexpr std::uint32_t UNCLEAR_WAIT_SECONDS = 30;
// AW50: how long a ghost keeps its waiting point before a better one may replace it (MovesOn; tuning: half the wait,
// so within it the point changes at most once after the first choice)
constexpr std::uint32_t POINT_HOLD_SECONDS = 15;
constexpr std::uint32_t GHOST_BOUND_SECONDS = 600;
constexpr std::uint32_t ROW_HEALER_AT = 3;
// AW33b: a walk of the dead that comes less than WALK_PROGRESS_YARDS nearer its target within WALK_PROGRESS_SECONDS
// counts as one that cannot start (walkStalled; tuning: a ghost runs about 630 yd in a minute)
constexpr std::uint32_t WALK_PROGRESS_SECONDS = 60;
constexpr float WALK_PROGRESS_YARDS = 30.0f;
// AW38a: the death in a row at a corpse in deadly ground that takes the healer where its grave's ground is not deadly;
// the health the core's reclaim gives (ResurrectPlayer(0.5f)), at which a bot holds a point on a closed healer's way
constexpr std::uint32_t ROW_DEADLY_AT = 2;
constexpr float RISE_HEALTH_PCT = 50.0f;
// AS.64 (filling in AS.60): how long a ghost whose healer's way the grave's deadly ground closed waits for a clear
// point, on the wait's own clock (unclearSeconds); then it chooses once between its body and the healer (tuning: the
// user's "about one minute")
constexpr std::uint32_t GRAVE_DANGER_WAIT_SECONDS = 60;
static_assert(GRAVE_DANGER_WAIT_SECONDS >= UNCLEAR_WAIT_SECONDS, "the danger wait ends after the wait for a point");

// Known danger's judgement of a place for a bot (INTERFACE.md §4.2; DangerRules::JudgeGround), ordered: a larger value
// is more dangerous. Here so the rule of the dead reads it game-free; DangerRules::Ground names this type
enum class Ground : std::uint8_t
{
    Quiet,
    Passable,
    Deadly
};

// World PvP's answer for a corpse an enemy player stands at (a fact here, AW.12)
enum class PlayerHold : std::uint8_t
{
    None,
    Wait,
    Healer
};

// What the rule knows of a dead bot (INTERFACE.md §3.4, the table of facts)
struct DeadFacts
{
    bool inBattleground = false;
    bool released = true;            // a ghost, not a body
    std::uint32_t ghostSeconds = 0;  // the smaller of the seconds since the death and since the login
    bool corpseHere = true;          // a corpse on the ghost's map
    float corpseYards = 0.0f;
    bool reclaimHere = false;       // the core's distance test of a reclaim passes here
    std::uint32_t deathsInRow = 1;  // 1 for a first death
    bool ownedByPlayer = false;     // the bot's master is a real player
    PlayerHold playerHold = PlayerHold::None;
    bool leaderAtCorpse = false;       // the living leader stands within RISE_YARDS of the corpse
    bool atLeader = false;             // within spell distance of it
    bool leaderDown = false;           // the real player leading the bot lies dead near it
    PointAnswer own;                   // the ghost's own place; filled within GHOST_LOOK_YARDS of the corpse
    SafePoint best;                    // the search around the corpse; filled within GHOST_LOOK_YARDS
    bool atBest = false;               // within ARRIVE_YARDS of best
    std::uint32_t unclearSeconds = 0;  // since the first look without a clear point, 0 for none
    bool corpseWalkFailed = false;     // the walk to the corpse or the point could not start this tick
    bool healerChosen = false;         // this death already took the healer's way
    bool dangerHealer = false;         // AS.64: and took it at the danger wait's end (the memo's cause grave_danger)
    bool boundTaken = false;           // AW50: this death already took the bound's steps where no way was left
    bool lookedAround = false;  // AW50: a look of this death had every candidate in view or was made at the corpse
    bool winnerRises = false;   // AW50, Addendum 3: this look's search found a point to rise at now (WinnerRises)
    bool graveKnown = true;
    bool atGravePoint = false;  // AW33b: within GRAVE_SEARCH_YARDS of the grave's point (planar), where it revives
    bool healerInRange = false;
    bool graveWithoutHealer = false;  // this death's ghost stood at its grave and a search there found no healer
    bool graveWalkFailed = false;
    bool teleportSeen = false;  // a real player would see a teleport to the grave
    // AW38a: the corpse's ground for the bot healthy (Quiet without a corpse here) and the ground of the grave the
    // facts describe for the bot as that revive leaves it (sick, or at half health where the resurrection is granted)
    Ground corpseGround = Ground::Quiet;
    Ground graveGround = Ground::Quiet;
    double worth = WORTH_START;  // AW55: the worth it fights with (Self::worth), the rise's line (RiseLine)
};

// The steps: none; the corpse's way; the healer's way; the bound's
enum class DeadAct : std::uint8_t
{
    None,
    WalkCorpse,
    WalkPoint,
    Wait,
    Rise,
    WalkGrave,
    WaitGrave,
    HealerRevive,
    TeleportGrave,
    ReviveGrave,
    ReviveHere,
    Count
};

enum class DeadReason : std::uint8_t
{
    None,
    Clear,
    ReachedOne,
    Leader,
    Player,
    LeaderDown,
    NoClearPoint,
    CorpseAway,
    CorpseRunsExhausted,
    CorpseCamped,
    NoPath,
    NoGrave,
    NoHealer,
    Seen,
    WaitEnded,
    DeadlyGround,  // AW38a: a second death in a row at a corpse in deadly ground takes the healer
    GraveDanger,   // AW38a: the wait of a healer's way closed by the grave's deadly ground
    ReachedHolds,  // AW38a: the rise on a closed healer's way where the bot holds what reaches the point
    NoWay,         // AW50: the bound's steps before the bound, where no way is left (NoWayLeft) and from then on
    Count
};

struct DeadStep
{
    DeadAct act = DeadAct::None;
    DeadReason reason = DeadReason::None;
};

constexpr bool operator==(DeadStep const& a, DeadStep const& b) { return a.act == b.act && a.reason == b.reason; }

constexpr char const* Word(DeadAct act)
{
    switch (act)
    {
        case DeadAct::None:
            return "none";
        case DeadAct::WalkCorpse:
            return "walk_corpse";
        case DeadAct::WalkPoint:
            return "walk_point";
        case DeadAct::Wait:
            return "wait";
        case DeadAct::Rise:
            return "rise";
        case DeadAct::WalkGrave:
            return "walk_grave";
        case DeadAct::WaitGrave:
            return "wait_grave";
        case DeadAct::HealerRevive:
            return "healer_revive";
        case DeadAct::TeleportGrave:
            return "teleport_grave";
        case DeadAct::ReviveGrave:
            return "revive_grave";
        case DeadAct::ReviveHere:
            return "revive_here";
        default:
            return "?";
    }
}

constexpr char const* Word(DeadReason reason)
{
    switch (reason)
    {
        case DeadReason::None:
            return "none";
        case DeadReason::Clear:
            return "clear";
        case DeadReason::ReachedOne:
            return "reached_one";
        case DeadReason::Leader:
            return "leader";
        case DeadReason::Player:
            return "player";
        case DeadReason::LeaderDown:
            return "leader_down";
        case DeadReason::NoClearPoint:
            return "no_clear_point";
        case DeadReason::CorpseAway:
            return "corpse_away";
        case DeadReason::CorpseRunsExhausted:
            return "corpse_runs_exhausted";
        case DeadReason::CorpseCamped:
            return "corpse_camped";
        case DeadReason::NoPath:
            return "no_path";
        case DeadReason::NoGrave:
            return "no_grave";
        case DeadReason::NoHealer:
            return "no_healer";
        case DeadReason::Seen:
            return "seen";
        case DeadReason::WaitEnded:
            return "wait_ended";
        case DeadReason::DeadlyGround:
            return "deadly_ground";
        case DeadReason::GraveDanger:
            return "grave_danger";
        case DeadReason::ReachedHolds:
            return "reached_holds";
        case DeadReason::NoWay:
            return "no_way";
        default:
            return "?";
    }
}

// AW55 (AW.41, INTERFACE.md §3.9): the rise's one line, for every way and every bot. The bot's own worth W at the
// health it rises with (RISE_HEALTH_PCT) less the take's RESERVE: W x sqrt(0.5 - 1/3) = 0.41 W (0.82 at the start
// worth 2.0, 1.02 at 2.5, 0.51 at the floor)
inline std::uint32_t RiseLine(double worth) { return StrengthKept(worth, 0, RISE_HEALTH_PCT, RESERVE); }

// In view, at least one unit reaches the point and their weight is within the rise's line: what the ghost rises
// beside after the wait (line 8), on an open or a closed way, a player's bot alike
inline bool TakeableAtRise(PointAnswer const& answer, double worth)
{
    return answer.inView && answer.reaching > 0 && answer.weight <= RiseLine(worth);
}

// AS.64: at the danger wait's end the body is the less bad of two deadly places where the bot, rising at half health,
// outlives what reaches the point by its own worth: the point in view and its weight below W x sqrt(0.5), the take's
// test at the rise's health without the reserve (1.41 at the start worth: one ordinary creature up to a level above)
inline bool SurvivesAtRise(PointAnswer const& answer, double worth)
{
    return answer.inView && answer.weight < Strength(worth, 0, RISE_HEALTH_PCT);
}

// A step of the corpse's way; of the healer's way (a step of the bound has the reason wait_ended); a revive
constexpr bool CorpseWay(DeadAct act)
{
    return act == DeadAct::WalkCorpse || act == DeadAct::WalkPoint || act == DeadAct::Wait || act == DeadAct::Rise;
}

constexpr bool HealerWay(DeadAct act)
{
    return act == DeadAct::WalkGrave || act == DeadAct::WaitGrave || act == DeadAct::HealerRevive ||
           act == DeadAct::TeleportGrave;
}

constexpr bool Revives(DeadAct act)
{
    return act == DeadAct::HealerRevive || act == DeadAct::ReviveGrave || act == DeadAct::ReviveHere;
}

// The step that sets the memo's healerChosen (rule line 3): a step of the healer's way, not of the bound (AW50: nor of
// the bound taken where no way is left)
constexpr bool ChoosesHealer(DeadStep const& step)
{
    return HealerWay(step.act) && step.reason != DeadReason::WaitEnded && step.reason != DeadReason::NoWay;
}

// AW38a: a closed healer's way (the corpse lies here and its grave had no healer or lies in deadly ground), not for a
// player's bot. AW55: it no longer changes the rise's test (one line, TakeableAtRise); it names the rise's reason
// (reached_holds) and closes the way where a walk failed (NoWayLeft)
constexpr bool ClosedRise(DeadFacts const& facts)
{
    return facts.corpseHere && (facts.graveWithoutHealer || facts.graveGround == Ground::Deadly) &&
           !facts.ownedByPlayer;
}

// AW50, the kept point (INTERFACE.md §3.4, AW50). The ghost may rise at a point now: in view and clear, or after the
// wait within the rise's line (AW55: TakeableAtRise at the bot's worth, one test for every way)
inline bool RisesAt(PointAnswer const& answer, bool afterWait, double worth)
{
    if (!answer.inView)
        return false;
    if (answer.clear)
        return true;
    return afterWait && TakeableAtRise(answer, worth);
}

// AW50, Addendum 3: the fact winnerRises. This look's search found a point the ghost may rise at now (RisesAt on its
// winner, at the clock as it stood before this look), or stopped for its walkable tests before it found one (a search
// that ran out of tests does not say no)
inline bool WinnerRises(SafePoint const& searched, bool afterWait, double worth)
{
    return searched.found ? RisesAt(searched.answer, afterWait, worth) : searched.outOfTests;
}

// AW50, at the point the point's answer (after AW50e): within ARRIVE_YARDS of its kept point the ghost rises by the
// point's answer, not its own place's. JudgePoint is planar and pads every reach by POINT_MARGIN_YARDS, so a unit the
// point's answer leaves out is beyond its reach from anywhere within ARRIVE_YARDS of the point
static_assert(ARRIVE_YARDS <= POINT_MARGIN_YARDS, "the rise at the kept point reads the point's answer");

// AW50 (after AW50e): the walk to the corpse or the point has failed: it could not start, or it ended at the kept point
// out of the reclaim's reach (a walk that ended on another floor). Read wherever the rule reads a failed corpse walk
constexpr bool WalkFailed(DeadFacts const& facts)
{
    return facts.corpseWalkFailed || (facts.atBest && !facts.reclaimHere);
}

// The facts a walk of the dead that could not start or stalled is asked again with (Awareness::NextOfDeadWalkFailed).
// AW50, Addendum 3: line 8's walk to look from the corpse is the look (the ghost looked from as near as it got): the
// death has looked around and the walk has not failed; every other walk has
inline DeadFacts AfterWalkFailed(DeadFacts facts, DeadStep const& last)
{
    if (last == DeadStep{DeadAct::WalkCorpse, DeadReason::NoClearPoint})
        facts.lookedAround = true;
    else
        facts.corpseWalkFailed = true;
    return facts;
}

// AS33 (AS32 fault 6): MovementAction::MoveTo seeks its path only to the map's height under the target
// (SearchForBestPath), and finds none at a corpse off the mesh (in a hole of it, as at the Kolkar pools: the corpse
// half a yard above that height, every probe the same height), even where the walk's own path search reaches the
// corpse or a point beside it. A corpse walk MoveTo refuses goes, by that path search, to the first of these points
// it reaches: the corpse, then points on the line to the ghost CORPSE_NEAR_STEP_YARDS apart. A path (normal or
// incomplete) that ends within CORPSE_NEAR_YARDS of the corpse is a way to it: the rule rises there (the reclaim's
// reach) or looks from as near as it got
constexpr float CORPSE_NEAR_STEP_YARDS = 6.0f;
constexpr std::uint32_t CORPSE_NEAR_POINTS = 6;
constexpr float CORPSE_NEAR_YARDS = RISE_YARDS - ARRIVE_YARDS;
static_assert(CORPSE_NEAR_STEP_YARDS * (CORPSE_NEAR_POINTS - 1) <= CORPSE_NEAR_YARDS,
              "every point of the corpse's line lies within the reclaim's reach");

// The n-th point of that line (0: the corpse), never past the ghost
inline Spot CorpseNearPoint(float corpseX, float corpseY, float ghostX, float ghostY, std::uint32_t n)
{
    float const yards = PlanarDistance(corpseX, corpseY, ghostX, ghostY);
    if (yards <= 0.0f)
        return {corpseX, corpseY};
    float const along = std::min(yards, CORPSE_NEAR_STEP_YARDS * static_cast<float>(n));
    return {corpseX + (ghostX - corpseX) * along / yards, corpseY + (ghostY - corpseY) * along / yards};
}

// The path search's answer is a way to the corpse: a path whose end lies within CORPSE_NEAR_YARDS of it
constexpr bool ReachesCorpse(bool pathFound, float endCorpseYards)
{
    return pathFound && endCorpseYards <= CORPSE_NEAR_YARDS;
}

// AW50, no way left (rule line 2): a closed healer's way, a failed walk out of the reclaim's reach (Addendum 3; was
// beyond GHOST_LOOK_YARDS, which it implies: within the reach the ghost can still rise where it stands), not a player's
// bot and no enemy player's hold that asks for the healer. Nothing the wait depends on changes during the death: the
// grave and its healer are fixed, and a path search from the same place gives the same answer
constexpr bool NoWayLeft(DeadFacts const& facts)
{
    return ClosedRise(facts) && WalkFailed(facts) && !facts.reclaimHere && facts.playerHold != PlayerHold::Healer;
}

// The healer's way (rule line 3): wait without a grave; at the grave's point the healer's revive or a wait for one;
// else (AW33b: also in sight of the grave) the walk to the point, the teleport when the walk cannot start, a wait
// while a player would see the teleport
inline DeadStep HealerWayStep(DeadFacts const& facts, DeadReason why)
{
    if (!facts.graveKnown)
        return {DeadAct::WaitGrave, DeadReason::NoGrave};
    if (facts.atGravePoint)
        return facts.healerInRange ? DeadStep{DeadAct::HealerRevive, why}
                                   : DeadStep{DeadAct::WaitGrave, DeadReason::NoHealer};
    if (!facts.graveWalkFailed)
        return {DeadAct::WalkGrave, why};
    if (!facts.teleportSeen)
        return {DeadAct::TeleportGrave, why};
    return {DeadAct::WaitGrave, DeadReason::Seen};
}

// The bound (rule line 2): a revive here without a grave, at the grave's point the healer's or the grave's, else the
// teleport there, seen or not; `why` wait_ended, or (AW50) no_way where no way is left before the bound
inline DeadStep BoundStep(DeadFacts const& facts, DeadReason why = DeadReason::WaitEnded)
{
    if (!facts.graveKnown)
        return {DeadAct::ReviveHere, why};
    if (facts.atGravePoint)
        return {facts.healerInRange ? DeadAct::HealerRevive : DeadAct::ReviveGrave, why};
    return {DeadAct::TeleportGrave, why};
}

// A Rise of lines 5, 7 and 8, held while the real player who leads the bot lies dead near it
inline DeadStep RiseUnlessLeaderDown(DeadFacts const& facts, DeadReason why)
{
    return facts.leaderDown ? DeadStep{DeadAct::Wait, DeadReason::LeaderDown} : DeadStep{DeadAct::Rise, why};
}

// What a dead bot does next (INTERFACE.md §3.4): the first line that matches
inline DeadStep NextOfDead(DeadFacts const& facts)
{
    // 1. Not the rule's: a battleground, a body, a player's ghost whose corpse is on another map
    if (facts.inBattleground || !facts.released || (facts.ownedByPlayer && !facts.corpseHere))
        return {};
    // 2. The bound. AW50: before it the bound's steps (no_way) where no way is left and from then on for the death; a
    // teleport a real player would see waits until the bound
    if (facts.ghostSeconds >= GHOST_BOUND_SECONDS)
        return BoundStep(facts);
    if (facts.boundTaken || NoWayLeft(facts))
    {
        DeadStep const step = BoundStep(facts, DeadReason::NoWay);
        return step.act == DeadAct::TeleportGrave && facts.teleportSeen ? DeadStep{DeadAct::WaitGrave, DeadReason::Seen}
                                                                        : step;
    }
    // 3. The healer's way, kept once chosen. Closed for this death while the corpse lies here and its grave had no
    // healer (AW30b) or (AW38a) lies in ground deadly for the bot as that revive leaves it. On either closure an enemy
    // player's hold that asks for the healer waits as line 4 does; a walk that cannot start waits at the grave
    // without a healer, on the danger closure alone where the ghost stands (tried again next tick); the corpse's way
    // follows. AW38a: a second death in a row at a corpse in deadly ground takes an open way (a player would). AS.64:
    // the healer taken at the danger wait's end (line 8) is kept for the death, also beyond GHOST_LOOK_YARDS
    bool const healerClosed = facts.graveWithoutHealer && facts.corpseHere;
    bool const dangerClosed = facts.graveGround == Ground::Deadly && facts.corpseHere;
    if (healerClosed || dangerClosed)
    {
        if (dangerClosed && facts.dangerHealer)
            return HealerWayStep(facts, DeadReason::GraveDanger);
        if (facts.playerHold == PlayerHold::Healer)
            return {DeadAct::Wait, DeadReason::Player};
        if (WalkFailed(facts))
            return healerClosed ? DeadStep{DeadAct::WaitGrave, DeadReason::NoHealer}
                                : DeadStep{DeadAct::Wait, DeadReason::NoPath};
    }
    else
    {
        DeadReason healer = DeadReason::None;
        if (!facts.corpseHere)
            healer = DeadReason::CorpseAway;
        else if (facts.deathsInRow >= ROW_HEALER_AT && !facts.ownedByPlayer)
            healer = DeadReason::CorpseRunsExhausted;
        else if (facts.deathsInRow >= ROW_DEADLY_AT && facts.corpseGround == Ground::Deadly && !facts.ownedByPlayer)
            healer = DeadReason::DeadlyGround;
        else if (facts.playerHold == PlayerHold::Healer)
            healer = DeadReason::CorpseCamped;
        else if (WalkFailed(facts))
            healer = DeadReason::NoPath;
        if (facts.healerChosen || healer != DeadReason::None)
            return HealerWayStep(facts, healer);
    }
    // 4. An enemy player at the corpse
    if (facts.playerHold == PlayerHold::Wait)
        return {DeadAct::Wait, DeadReason::Player};
    // 5. The leader at the corpse: the group is its support
    if (facts.leaderAtCorpse)
        return facts.atLeader && facts.reclaimHere ? RiseUnlessLeaderDown(facts, DeadReason::Leader)
                                                   : DeadStep{DeadAct::WalkPoint, DeadReason::Leader};
    // 6. Too far to see what stands at the corpse
    if (facts.corpseYards > GHOST_LOOK_YARDS)
        return {DeadAct::WalkCorpse, DeadReason::None};
    // 7. A clear point: rise at the first place with room to spare on the way. AW50 (after AW50e): at the kept point
    // (atBest) the ghost reads the point's answer, not its own place's, and never walks to the point; the reclaim
    // reaches there (line 3 took a failed walk). A clear point it cannot rise at is none (line 8). Addendum 3: off its
    // point the place with room where the ghost stands comes first, whatever the point is
    bool const afterWait = facts.unclearSeconds >= UNCLEAR_WAIT_SECONDS;
    bool const atPoint = facts.atBest && facts.best.found;
    bool const risesAtPoint = atPoint && facts.reclaimHere && RisesAt(facts.best.answer, afterWait, facts.worth);
    if (!atPoint && facts.reclaimHere && facts.own.clear && facts.own.inView && facts.own.clearance >= COMFORT_YARDS)
        return RiseUnlessLeaderDown(facts, DeadReason::Clear);
    if (facts.best.found && facts.best.clear)
    {
        if (risesAtPoint)
            return RiseUnlessLeaderDown(facts, DeadReason::Clear);
        if (!atPoint)
            return {DeadAct::WalkPoint, DeadReason::Clear};
    }
    // 8. No clear point: look from the corpse, wait at the best, then beside one ordinary creature or the healer. On a
    // closed healer's way (the corpse lies here past line 3; not a player's bot) there is no healer to prefer: the
    // rise where what reaches the point is within the rise's line (AW55: one line for both ways, TakeableAtRise; the
    // reason word still tells the ways apart), else the wait there, looking again. The look from the corpse once a
    // death (AW50): after a look around an unseen candidate counts as not clear. At the point the point's answer
    // (after AW50e): a point within the line is in view (TakeableAtRise), so at it the ghost rises; it walks only to a
    // point it does not stand at. Addendum 3: while this look's search found a point to rise at (winnerRises) the
    // wait's step goes on, as only the kept point's hold keeps the ghost from it, and the hold ends within
    // POINT_HOLD_SECONDS; only then the exits. AS.64: on the danger closure the wait lasts GRAVE_DANGER_WAIT_SECONDS
    // on its clock; then the body where the bot outlives its rise at the best point (SurvivesAtRise) at a first death
    // in a row (ROW_DEADLY_AT: a bot that rose here and died again takes the grave), else the healer, kept (line 3)
    if (facts.best.unseen > 0 && !facts.lookedAround && facts.corpseYards > ARRIVE_YARDS)
        return {DeadAct::WalkCorpse, DeadReason::NoClearPoint};
    DeadStep const waitStep = facts.best.found && !facts.atBest ? DeadStep{DeadAct::WalkPoint, DeadReason::NoClearPoint}
                                                                : DeadStep{DeadAct::Wait, DeadReason::NoClearPoint};
    if (!afterWait)
        return waitStep;
    DeadReason const why = ClosedRise(facts) ? DeadReason::ReachedHolds : DeadReason::ReachedOne;
    if (risesAtPoint)
        return RiseUnlessLeaderDown(facts, why);
    if (facts.best.found && TakeableAtRise(facts.best.answer, facts.worth))
        return {DeadAct::WalkPoint, why};
    if (facts.winnerRises)
        return waitStep;
    if (facts.ownedByPlayer)
        return {DeadAct::Wait, DeadReason::NoClearPoint};
    if (healerClosed)
        return {DeadAct::Wait, DeadReason::NoHealer};
    if (dangerClosed)
    {
        if (facts.unclearSeconds < GRAVE_DANGER_WAIT_SECONDS)
            return {DeadAct::Wait, DeadReason::GraveDanger};
        if (facts.deathsInRow < ROW_DEADLY_AT && facts.best.found && SurvivesAtRise(facts.best.answer, facts.worth))
            return atPoint && facts.reclaimHere ? RiseUnlessLeaderDown(facts, DeadReason::GraveDanger)
                                                : DeadStep{DeadAct::WalkPoint, DeadReason::GraveDanger};
        return HealerWayStep(facts, DeadReason::GraveDanger);
    }
    return HealerWayStep(facts, DeadReason::NoClearPoint);
}

// AW33b: the delay a step of the dead hands the AI: the step's own (world PvP's hold asks up to an hour), never longer
// than the time left to the bound, 1 ms at least (the AI's next update), so the bound's step is asked when it falls due
constexpr std::uint32_t DeadDelayMs(std::uint32_t stepDelayMs, std::uint32_t ghostSeconds)
{
    std::uint32_t const leftMs = ghostSeconds < GHOST_BOUND_SECONDS ? (GHOST_BOUND_SECONDS - ghostSeconds) * 1000 : 0;
    return std::max<std::uint32_t>(1, std::min(stepDelayMs, leftMs));
}

// AW33b: the steps that walk, each with a progress test (walkStalled)
constexpr bool WalkOfDead(DeadAct act)
{
    return act == DeadAct::WalkCorpse || act == DeadAct::WalkPoint || act == DeadAct::WalkGrave;
}

// The walk a progress test watches: to the corpse, a point or the leader (reported as corpseWalkFailed), or to the
// grave (graveWalkFailed)
enum class WalkKind : std::uint8_t
{
    None,
    Corpse,
    Grave
};

// AW33b, the progress test of a walk of the dead (INTERFACE.md §3.4, walkStalled), kept in the return's memo: the
// window's walk, its target and the yards the ghost had left to it when the window began (byWay: along the way
// ordered, else the straight distance)
struct WalkWatch
{
    WalkKind kind = WalkKind::None;
    float x = 0.0f;
    float y = 0.0f;
    float yards = 0.0f;
    std::uint32_t startMs = 0;
    bool byWay = false;
};

// A point of the way a walk was ordered along (the search's path)
struct WayPoint
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

// PB15a: the yards of a way still ahead of a ghost: from its nearest place on the way to the way's end (0 without a way
// of two points). So a ghost that walks its way gains also where the way leads off from the target, and one that walks
// to and fro gains nothing
inline float WayLeft(std::span<WayPoint const> way, float x, float y, float z)
{
    float nearest = -1.0f;
    float left = 0.0f;
    float after = 0.0f;
    for (std::size_t i = way.size(); i > 1; --i)
    {
        WayPoint const& a = way[i - 2];
        WayPoint const& b = way[i - 1];
        float const dx = b.x - a.x;
        float const dy = b.y - a.y;
        float const dz = b.z - a.z;
        float const square = dx * dx + dy * dy + dz * dz;
        float const along = (x - a.x) * dx + (y - a.y) * dy + (z - a.z) * dz;
        float const t = square > 0.0f ? std::clamp(along / square, 0.0f, 1.0f) : 0.0f;
        float const off = std::hypot(x - a.x - t * dx, y - a.y - t * dy, z - a.z - t * dz);
        float const length = std::sqrt(square);
        if (nearest < 0.0f || off < nearest)
        {
            nearest = off;
            left = after + (1.0f - t) * length;
        }
        after += length;
    }
    return left;
}

// The watch after a tick of a walk, `yards` the ghost's yards left to the target now (byWay: WayLeft of the walk under
// way, else the planar distance; the first measure by a way begins a new window, as the two do not compare). A new
// window begins with another kind of walk, a target more than WALK_PROGRESS_YARDS from the window's, the ghost that
// much nearer than at the window's start, or the ghost at the target (within ARRIVE_YARDS: a point closer than the
// progress asks). AW38a: that much nearer the window's own target too (the target's shift added: a point beside the
// corpse that the walk turns to is no progress of a ghost that stands)
inline WalkWatch WatchWalk(WalkWatch watch, WalkKind kind, float x, float y, float yards, std::uint32_t nowMs,
                           bool byWay = false)
{
    float const shift = PlanarDistance(watch.x, watch.y, x, y);
    bool const fresh = watch.kind != kind || shift > WALK_PROGRESS_YARDS || byWay != watch.byWay;
    if (fresh || yards <= ARRIVE_YARDS || yards + shift + WALK_PROGRESS_YARDS <= watch.yards)
        return {kind, x, y, yards, nowMs, byWay};
    return watch;
}

// walkStalled: the window is WALK_PROGRESS_SECONDS old (it began anew at every progress)
constexpr bool WalkStalled(WalkWatch const& watch, std::uint32_t nowMs)
{
    return watch.kind != WalkKind::None && nowMs - watch.startMs >= WALK_PROGRESS_SECONDS * 1000;
}

// A step that does not walk ends the window, except a stalled one: the walk's failure stands while the rule waits
// (a wait while a player would see the teleport, the wait of a closed healer's way)
constexpr WalkWatch WatchPause(WalkWatch const& watch, std::uint32_t nowMs)
{
    return WalkStalled(watch, nowMs) ? watch : WalkWatch{};
}

// AW33b: a body that holds a self-resurrection (a soulstone, Reincarnation) before its release. It rises by itself
// where its place is clear and in view on its own picture, at once in a battleground or as a player's bot; on a place
// that is not it waits SELF_RISE_WAIT_SECONDS from the death for the place to clear, then releases (the ghost's rule
// takes over and the self-resurrection is given up)
constexpr std::uint32_t SELF_RISE_WAIT_SECONDS = 30;

enum class SelfRiseAct : std::uint8_t
{
    Rise,
    Wait,
    Release
};

struct SelfRiseFacts
{
    bool ownedByPlayer = false;     // the bot's master is a real player
    bool inBattleground = false;    // a battleground or an arena
    std::uint32_t bodySeconds = 0;  // since the death edge
    PointAnswer own;                // the body's place on its own picture
};

constexpr SelfRiseAct SelfRiseStep(SelfRiseFacts const& facts)
{
    if (facts.inBattleground || facts.ownedByPlayer)
        return SelfRiseAct::Rise;
    if (facts.own.clear && facts.own.inView)
        return SelfRiseAct::Rise;
    if (facts.bodySeconds < SELF_RISE_WAIT_SECONDS)
        return SelfRiseAct::Wait;
    return SelfRiseAct::Release;
}

// A rise on record: the seconds as a ghost, how many reach the place, the yards from the corpse, the death's number
// in a row
struct RiseRow
{
    std::uint32_t ghostSeconds = 0;
    std::uint32_t reaching = 0;
    std::uint32_t corpseYards = YARDS_NONE;
    std::uint32_t deathsInRow = 1;
};

// Rise amount: ghost s | reaching << 15 | corpse yd << 22 | death in a row << 32 (15, 7, 10, 7 bits)
constexpr std::uint64_t RiseAmount(RiseRow const& row)
{
    return Capped(row.ghostSeconds, ROSE_NONE) | Capped(row.reaching, COUNT_MAX) << 15 |
           Capped(row.corpseYards, YARDS_NONE) << 22 | Capped(row.deathsInRow, COUNT_MAX) << 32;
}

// The Rise row's word: for a rise at the corpse the reason of the rule's Rise (clear, reached_one, leader), for one by
// the spirit healer `healer` or `bound` (a step of the bound); `other` for a rise the rule did not order (a spell, a
// step older than the caller's limit, a rise at the corpse after a healer's step). AW33b: `self` for a body's
// self-resurrection the self-rise rule ordered (SelfRiseStep's Rise, within the caller's limit)
constexpr char const* RiseWord(DeadStep const& last, bool ordered, bool atCorpse, bool selfOrdered = false)
{
    if (selfOrdered)
        return "self";
    if (!ordered)
        return "other";
    if (last.act == DeadAct::Rise)
        return atCorpse ? Word(last.reason) : "other";
    if (atCorpse || (!HealerWay(last.act) && !Revives(last.act)))
        return "other";
    return last.reason == DeadReason::WaitEnded || last.reason == DeadReason::NoWay ? "bound" : "healer";
}

// AW9: the cause a step of the healer's way or of the bound names (the `death` rows and the healer's revive): the
// bound's own word (AW50: also no_way), else the cause the memo kept when the healer's way was chosen, else the step's
// reason
constexpr DeadReason HealerCause(DeadStep const& step, DeadReason healerReason)
{
    if (step.reason == DeadReason::WaitEnded || step.reason == DeadReason::NoWay)
        return step.reason;
    return healerReason != DeadReason::None ? healerReason : step.reason;
}

// AW9, the return's memo (game side Awareness::NextOfDead). The death a return belongs to: the death edge's stamp,
// else the memo's own once it has one, else the corpse's ghost time, else 1. A corpse that comes onto the ghost's map
// does not change it, so the healer once chosen stays chosen (P4)
constexpr std::uint32_t DeathKey(std::uint32_t edge, std::uint32_t memo, std::uint32_t corpse)
{
    return edge ? edge : memo ? memo : corpse ? corpse : 1;
}

// The seconds as a ghost for the bound, before the test's aging: since the corpse's ghost time when the corpse lies on
// the ghost's map, else since the death edge, else since the memo's first ask of this death; never more than since
// the login. Negative inputs (a clock that went back) count as 0
struct GhostClock
{
    bool corpse = false;
    std::int64_t sinceCorpse = 0;
    bool edge = false;
    std::int64_t sinceEdge = 0;
    std::int64_t sinceMemo = 0;
    std::int64_t sinceLogin = 0;
};

constexpr std::int64_t GhostSecondsOf(GhostClock const& clock)
{
    std::int64_t const since = clock.corpse ? clock.sinceCorpse : clock.edge ? clock.sinceEdge : clock.sinceMemo;
    return std::max<std::int64_t>(0, std::min(since, clock.sinceLogin));
}

// The unclear clock, asked with the point the ghost goes to (AW50, Addendum 3: the kept point as KeepPoint fills it,
// the point lines 7 and 8 read): started (at now, never 0) by the first look at which it is not clear; AW50: it does
// not go back, a later clear look leaves it running (AW.15: the ghost waits 30 s). A look with a clear point before
// it, or a search that stopped for its walkable tests before it found anything, leaves 0
constexpr std::uint32_t UnclearStart(std::uint32_t startMs, SafePoint const& best, std::uint32_t nowMs)
{
    if (startMs || (best.found && best.clear) || (!best.found && best.outOfTests))
        return startMs;
    return nowMs ? nowMs : 1;
}

// AW50: the death's ghost has looked around once from this look on: it had every candidate in view, or it was made at
// the corpse (INTERFACE.md §3.4, AW50, line 8). Only the rise and a new death clear it (the memo)
constexpr bool LooksAround(bool looked, SafePoint const& searched, float corpseYards)
{
    return looked || searched.unseen == 0 || corpseYards <= ARRIVE_YARDS;
}

// The ghost stands at the best point: one was found and it is within ARRIVE_YARDS of it
inline bool AtBest(SafePoint const& best, float x, float y)
{
    return best.found && PlanarDistance(x, y, best.x, best.y) <= ARRIVE_YARDS;
}

// Whether the search's winner replaces the kept point: with none kept the first found winner; else only when the point
// was kept POINT_HOLD_SECONDS, the ghost cannot rise at it now and can at the winner (RisesAt; Addendum 3: no room
// term, the search's order already puts room first). "Away from the creatures" is the search's order
inline bool MovesOn(SafePoint const& kept, SafePoint const& searched, std::uint32_t keptSeconds, bool afterWait,
                    double worth)
{
    if (!searched.found)
        return false;
    if (!kept.found)
        return true;
    if (keptSeconds < POINT_HOLD_SECONDS || RisesAt(kept.answer, afterWait, worth))
        return false;
    return RisesAt(searched.answer, afterWait, worth);
}

// The facts' best as the caller fills it: the kept point (`kept`, its answer judged again at this look) or the
// search's winner where MovesOn replaces it (`keptMs` then this look's time), with this look's unseen count and test
// state; clear only while in view. The memo keeps the result for the death (cleared at a new death: no memory of a
// place, AW.1)
inline SafePoint KeepPoint(SafePoint kept, std::uint32_t& keptMs, SafePoint const& searched, std::uint32_t nowMs,
                           bool afterWait, double worth)
{
    std::uint32_t const keptSeconds = kept.found ? (nowMs - keptMs) / 1000 : 0;
    if (MovesOn(kept, searched, keptSeconds, afterWait, worth))
    {
        kept = searched;
        keptMs = nowMs;
    }
    kept.clear = kept.found && kept.answer.clear && kept.answer.inView;
    kept.unseen = searched.unseen;
    kept.tests = searched.tests;
    kept.outOfTests = searched.outOfTests;
    return kept;
}

// A walk under way goes on while the rule names the same step and its point moved at most ARRIVE_YARDS; otherwise a
// new walk starts towards where the step points now (AW8's review, item 1)
constexpr bool WalkGoesOn(bool moving, DeadStep const& before, DeadStep const& now, float pointMovedYards)
{
    return moving && before == now && pointMovedYards <= ARRIVE_YARDS;
}

// AW50a: the walk-start row of a walk of the dead (INTERFACE.md §3.4, AW50 Rows): at the first order after a change of
// step, at the first of the death, or when the target moved more than ARRIVE_YARDS from the last start's
inline bool WalkStartDue(bool stepChanged, bool started, float lastX, float lastY, float x, float y)
{
    return stepChanged || !started || PlanarDistance(lastX, lastY, x, y) > ARRIVE_YARDS;
}

// AW50a: why a walk of the dead was refused, on the row the refusal leads to (its `gate` alternative, the number)
enum class WalkGate : std::uint8_t
{
    None = 0,
    Teleport = 1,    // the bot cannot move this instant: a teleport is pending (the release's)
    CannotMove = 2,  // the bot cannot move this instant otherwise (a control effect, a root, a vehicle)
    NoPath = 3,      // the bot could move and the order was refused: the path search found no path
    Stalled = 4      // the walk watch: less than WALK_PROGRESS_YARDS nearer over its window (WalkStalled)
};

// AW30b, the memo's graveWithoutHealer (game side: the spirit healer action's search, Awareness::NextOfDeadAtGrave). A
// search for the spirit healer counts as the grave's when the ghost made it within GRAVE_SEARCH_YARDS of the grave's
// point (planar); the walk of WaitGrave (no_healer) ends within ARRIVE_YARDS of that point, inside it
constexpr bool GraveSearchCounts(float graveYards) { return graveYards <= GRAVE_SEARCH_YARDS; }

// The fact is set by a ghost at its grave whose search of this tick counted and found no living spirit healer, and
// it stays for this death (the memo is cleared at the rise and at a new death)
constexpr bool GraveWithoutHealer(bool already, bool atGrave, bool searched, bool healerInRange)
{
    return already || (atGrave && searched && !healerInRange);
}

// AW9: deaths in a row (INTERFACE.md §3.5). A death within ROW_SECONDS of the bot's last rise, on the map and within
// ROW_YARDS of the last death's place (AW55) is in a row with the one before it; tuning values
constexpr std::uint32_t ROW_SECONDS = 300;
constexpr float ROW_YARDS = 40.0f;

// A death against the bot's last rise and its last death (AW55: the row is anchored at the death's place, not the
// rise's, which lies about 31 yd from the corpse): whether it rose since the login, the seconds since that rise, the
// last death's map (false where no death since the login has a place), the planar yards from that death's place
struct RowDeath
{
    bool rose = false;
    std::uint32_t sinceRiseSeconds = 0;
    bool sameMap = false;
    float deathYards = 0.0f;
};

// The count after this death: one more inside the three limits, else 1. Nothing else is input: a kill, experience, a
// repair or the spirit healer between two deaths changes nothing
constexpr std::uint32_t RowAfterDeath(std::uint32_t row, RowDeath const& death)
{
    bool const inRow =
        death.rose && death.sinceRiseSeconds < ROW_SECONDS && death.sameMap && death.deathYards <= ROW_YARDS;
    return inRow ? row + 1 : 1;
}

// The count a rise leaves: a rise follows a death, which counts 1 at least (a bot dead at login has no death edge)
constexpr std::uint32_t RowAtRise(std::uint32_t row) { return std::max<std::uint32_t>(row, 1); }

// AW9, AS15 (INTERFACE.md §3.6, §19.5): what the recovery's readers know of a bot: its recovery runs (Recovery: begun
// and not ended, after a survived flight end or a rise), and resurrection sickness
struct RecoverFacts
{
    bool resting = false;  // the recovery runs
    bool sick = false;     // resurrection sickness (a bot that rose since its login)
};

// AW41, AS15 (AS.57): the end of the one recovery, sick or not: rested (needs and errands' full), the net, a fight or
// death (RecoveryStep). A sick bot's hand-over reads it (WorldTravel::SickErrandOpen)
constexpr bool RecoveryOver(RecoverFacts const& facts) { return !facts.resting; }

// Recovering: sick, or the recovery runs. The trigger asks only this (no judgement)
constexpr bool Recovering(RecoverFacts const& facts) { return facts.sick || facts.resting; }

// A bot the recovery holds keeps on foot (the mount policy's on-foot fact): mounted it can neither eat nor drink, and
// the rise's speed change asks for a mount at once (AWL2: every risen bot with a mount rode the recovery's minute out
// unfed). A sick bot is not held (upkeep's rest), so the sickness alone keeps none on foot
constexpr bool KeepsOnFoot(RecoverFacts const& facts) { return !facts.sick && facts.resting; }

// AS15 (AS.30, AS.56 to AS.58; INTERFACE.md §19.5): the one recovery after every flight end the bot survives and after
// a rise. A `reset` begins it at the end. `ground`, `bound` and `turned` leave a fight running: they mark it due, and
// it begins when the core's combat flag falls with the bot alive (death drops the mark, a later end replaces it). A
// rise begins it at once. It ends rested (needs and errands' full, Upkeep::RestFull), at the net counted from its
// begin, when a fight begins, or at death, so it never waits without end. A fight begins when the flag rises after it
// was down; in a reset's gap, before the flag first falls (the core's last reference may still be timed), when a unit
// attacks the bot
// The net: AS.30 started at 120 s; AS15 step 1 (AS15-record.md): an unfed mana user of level 30 needs 123 to 148 s from
// 50 % to full sitting
constexpr std::uint32_t RECOVER_NET_SECONDS = 180;

enum class RecoverFrom : std::uint8_t
{
    None,
    Reset,
    Ground,
    Bound,
    Turned,
    Rise
};

enum class RecoverEnd : std::uint8_t
{
    None,
    Rested,
    Net,
    Fight,
    Died
};

struct Recovery
{
    RecoverFrom from = RecoverFrom::None;
    bool due = false;       // marked at ground, bound or turned: it begins when the combat flag falls
    bool on = false;        // begun and not ended
    bool flagFell = false;  // the combat flag was down since the begin: the reset's gap is over
    bool stretch = false;   // the end opened the careful stretch (AfterFlight): its clock moves to recovery's end
    std::uint32_t beginMs = 0;
};

// The facts of a step: the time and the net (a test may shorten it), the bot dead, the core's combat flag, a unit
// attacking the bot, and NQ31's full (Upkeep::RestFull)
struct RecoverNow
{
    std::uint32_t nowMs = 0;
    std::uint32_t netMs = RECOVER_NET_SECONDS * 1000;
    bool dead = false;
    bool inCombat = false;
    bool attacked = false;
    bool full = false;
};

// What a step did: begun now (a due recovery at the flag's fall), its end and the seconds from its begin to that end,
// what began it and whether its flight opened the careful stretch
struct RecoverStepOut
{
    bool begun = false;
    RecoverEnd end = RecoverEnd::None;
    RecoverFrom from = RecoverFrom::None;
    bool stretch = false;
    std::uint32_t seconds = 0;
};

constexpr char const* RecoverWord(RecoverFrom from)
{
    switch (from)
    {
        case RecoverFrom::Reset:
            return "reset";
        case RecoverFrom::Ground:
            return "ground";
        case RecoverFrom::Bound:
            return "bound";
        case RecoverFrom::Turned:
            return "turned";
        case RecoverFrom::Rise:
            return "rise";
        default:
            return "none";
    }
}

constexpr char const* RecoverWord(RecoverEnd end)
{
    switch (end)
    {
        case RecoverEnd::Rested:
            return "rested";
        case RecoverEnd::Net:
            return "net";
        case RecoverEnd::Fight:
            return "fight";
        case RecoverEnd::Died:
            return "died";
        default:
            return "none";
    }
}

// A flight's end (AS.58): reset begins the recovery now, ground, bound and turned mark it due, a death drops it.
// `opensStretch`: this end opened the careful stretch (AfterFlight)
inline void RecoveryAtEnd(Recovery& recovery, FlightOutcome end, bool opensStretch, std::uint32_t nowMs)
{
    if (end == FlightOutcome::On)
        return;
    recovery = Recovery{};
    switch (end)
    {
        case FlightOutcome::Reset:
            recovery.from = RecoverFrom::Reset;
            recovery.on = true;
            recovery.beginMs = nowMs;
            break;
        case FlightOutcome::Ground:
            recovery.from = RecoverFrom::Ground;
            recovery.due = true;
            break;
        case FlightOutcome::Bound:
            recovery.from = RecoverFrom::Bound;
            recovery.due = true;
            break;
        case FlightOutcome::Turned:
            recovery.from = RecoverFrom::Turned;
            recovery.due = true;
            break;
        default:
            return;
    }
    recovery.stretch = opensStretch;
}

// A rise begins its recovery at once (AS.30)
inline void RecoveryAtRise(Recovery& recovery, std::uint32_t nowMs)
{
    recovery = Recovery{};
    recovery.from = RecoverFrom::Rise;
    recovery.on = true;
    recovery.beginMs = nowMs;
}

// Whether the recovery is due or runs: the bot's update steps it (RecoveryStep)
constexpr bool RecoveryLive(Recovery const& recovery) { return recovery.on || recovery.due; }

// The step at every update while live: a due recovery begins at the flag's fall; a running one ends at death, at a
// fight that begins, rested, or at the net counted from its begin (in that order)
inline RecoverStepOut RecoveryStep(Recovery& recovery, RecoverNow const& now)
{
    RecoverStepOut out;
    if (!RecoveryLive(recovery))
        return out;
    out.from = recovery.from;
    out.stretch = recovery.stretch;
    if (now.dead)
    {
        if (recovery.on)
        {
            out.end = RecoverEnd::Died;
            out.seconds = (now.nowMs - recovery.beginMs) / 1000;
        }
        recovery = Recovery{};
        return out;
    }
    if (recovery.due)
    {
        if (now.inCombat)
            return out;
        recovery.due = false;
        recovery.on = true;
        recovery.beginMs = now.nowMs;
        out.begun = true;
    }
    if (!now.inCombat)
        recovery.flagFell = true;
    std::uint32_t const ran = now.nowMs - recovery.beginMs;
    bool netEnds = ran >= now.netMs;
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::RecoverNoNet)
        netEnds = false;
    if (flightMutant == FlightMutant::RecoverNetFromFlag)
        netEnds = netEnds && recovery.flagFell;
#endif
    if (recovery.flagFell ? now.inCombat : now.attacked)
        out.end = RecoverEnd::Fight;
    else if (now.full)
        out.end = RecoverEnd::Rested;
    else if (netEnds)
        out.end = RecoverEnd::Net;
    if (out.end == RecoverEnd::None)
        return out;
    out.seconds = ran / 1000;
    recovery = Recovery{};
    return out;
}

// AW38b: the leaving (INTERFACE.md §3.6, Phase K). A risen bot leaves at LEAVE_ROW_AT deaths in a row (AW.24's number;
// AW55, AW.36: the third, the careful stretch after the first two) or where it stands in ground it cannot survive
constexpr std::uint32_t LEAVE_ROW_AT = 3;

// The facts of the judgement, asked once per rise on the bot's first tick alive (the core casts the sickness after its
// resurrect hook, so the rise hook cannot read it): the ground where the bot stands judged for it as it is (healthy, or
// sick: DangerRules::SICK), the row (§3.5) and the bot
struct LeaveFacts
{
    Ground ground = Ground::Quiet;
    std::uint32_t deathsInRow = 1;
    bool sick = false;
    bool ownedByPlayer = false;
    bool inBattleground = false;
};

// Stay, or Leave and why (the `leave` row's reason)
enum class LeaveCause : std::uint8_t
{
    Stay,
    Ground,
    Row
};

// V1: Leave exactly for a bot that is no player's and in no battleground, in deadly ground or at its LEAVE_ROW_AT-th
// death in a row; a sick bot too (its leaving moves it nowhere: LeaveEffectsOf)
constexpr LeaveCause LeaveAtRise(LeaveFacts const& facts)
{
    if (facts.inBattleground || facts.ownedByPlayer)
        return LeaveCause::Stay;
    if (facts.ground == Ground::Deadly)
        return LeaveCause::Ground;
    return facts.deathsInRow >= LEAVE_ROW_AT ? LeaveCause::Row : LeaveCause::Stay;
}

constexpr char const* LeaveWord(LeaveCause cause)
{
    switch (cause)
    {
        case LeaveCause::Ground:
            return "ground";
        case LeaveCause::Row:
            return "row";
        default:
            return "stay";
    }
}

// What a Leave does at once, in this order (V7: the goal is given up first): the held trip's goal to the record of
// failed attempts (DangerRules::RECORD_WORD, by the record's own call), the `leave` row, then the end of the status
// with the outcome danger (the trip's abort abort:danger). A sick bot's status is upkeep's sickness rule's (the outcome
// sick, one owner), so its leaving records and writes the row only (V5: it is never moved); and where that sick end
// records the goal itself (TravelLegs::SickEndFailure, at the trip's third death) the leaving does not, so the record
// sees the goal once (its expiry doubles per repeat)
enum class LeaveEffect : std::uint8_t
{
    Record,
    Row,
    End
};

struct LeaveEffects
{
    std::array<LeaveEffect, 3> order{};
    std::uint8_t count = 0;
};

constexpr LeaveEffects LeaveEffectsOf(LeaveCause cause, bool sick, bool tripHeld, bool sickEndRecords)
{
    LeaveEffects effects;
    if (cause == LeaveCause::Stay)
        return effects;
    if (tripHeld && !(sick && sickEndRecords))
        effects.order[effects.count++] = LeaveEffect::Record;
    effects.order[effects.count++] = LeaveEffect::Row;
    if (!sick)
        effects.order[effects.count++] = LeaveEffect::End;
    return effects;
}

// The leaving's steps, for a bot that is not sick (V5: a sick one has none). Tuning values: the distance from the rise
// that is away (the nights' "near its rise" reads 150 yd), the reach of the walk's place, the hearthstone's tries, the
// wait at a clear point and the bound of the whole leaving, from the rise
constexpr float LEAVE_AWAY_YARDS = 150.0f;
constexpr float LEAVE_SEARCH_YARDS = 1000.0f;
constexpr std::uint32_t LEAVE_HEARTH_TRIES = 2;
constexpr std::uint32_t LEAVE_WAIT_SECONDS = 300;
constexpr std::uint32_t LEAVE_BOUND_SECONDS = 600;

// The held trip is the leaving's walk out (spared by the way's judgement, its goal word `leave`): a walk was begun and
// the trip goes to the walk's place. Any other trip while a leaving lasts (one the planner starts while `recover` holds
// the step after a failed walk) is the bot's own, judged and named as every trip is
constexpr float LEAVE_TRIP_YARDS = 1.0f;
inline bool IsLeaveWalk(bool walkBegun, std::uint32_t placeMap, float placeX, float placeY, std::uint32_t tripMap,
                        float tripX, float tripY)
{
    return walkBegun && placeMap == tripMap && PlanarDistance(placeX, placeY, tripX, tripY) <= LEAVE_TRIP_YARDS;
}

// AS33 (AS32 fault 4): the trip a death drops (the store's droppedWalk; 0: none): the held trip while it is the
// leaving's walk (`leaveWalks`, IsLeaveWalk), and the same trip after the leaving's `done` (`leaveTripAfterDone`: the
// walk goes on to its place, ASL1, and stays the leave's). Any other trip is the bot's own
inline std::uint32_t TripDeathDrops(std::uint32_t heldTrip, bool leaveWalks, std::uint32_t leaveTripAfterDone)
{
    return heldTrip && (leaveWalks || heldTrip == leaveTripAfterDone) ? heldTrip : 0;
}

// AW55 (AW46's cause A): the walk's place is reached within the follower's reached distance at a route's end
// (GoTo::ARRIVED_YARDS; ReviveFromCorpseAction.cpp asserts the two agree)
constexpr float LEAVE_ARRIVED_YARDS = 10.0f;

// The facts of one step, asked each tick of the leaving: the ground where the bot stands (judged for it healthy), the
// rise's age and distance, the hearthstone (hearthReady: the stone, no cooldown, no fight, its bind point's ground
// not deadly for the bot) and its begun casts, whether a try now would meet the global cooldown or another cast
// (castBlocked, AW55: the core would refuse it), the recovery (Recovering), the walk's place, whether the walk ended
// without letting go and whether it ended at its place (walkArrived, within LEAVE_ARRIVED_YARDS), the wait's seconds;
// a player who takes the bot or a battleground ends the leaving
struct LeaveStepFacts
{
    Ground ground = Ground::Quiet;
    std::uint32_t sinceRiseSeconds = 0;
    float riseYards = 0.0f;  // planar, from where the bot rose
    bool otherMap = false;
    bool hearthReady = false;
    bool castBlocked = false;
    std::uint32_t hearthCasts = 0;
    bool recovering = false;
    bool cannotHold = false;  // AS15 (AS.30): the layer, while the bot recovers, reports blocked or no progress
    bool placeKnown = false;
    bool walkFailed = false;
    bool walkArrived = false;
    std::uint32_t waitSeconds = 0;
    bool taken = false;  // a player's bot now, or in a battleground
};

// Hold (AW55, AW46's cause B): the stone is due but a try now would only be refused; the tick is held and no try is
// counted, until the cooldown or the cast ends
enum class LeaveAct : std::uint8_t
{
    Done,
    Hearth,
    Yield,
    Walk,
    Wait,
    Hold
};

// Why a leaving lets go (the `done` row's reason): quiet and away in ground it survives, the bound and the wait's end
// (it says so), taken by a player or a battleground (LeaveAtRise's Stay, met during the leaving)
enum class LeaveEnd : std::uint8_t
{
    None,
    Quiet,
    Away,
    Bound,
    WaitEnded,
    Taken
};

struct LeaveAnswer
{
    LeaveAct act = LeaveAct::Done;
    LeaveEnd end = LeaveEnd::None;
};

constexpr char const* LeaveEndWord(LeaveEnd end)
{
    switch (end)
    {
        case LeaveEnd::Quiet:
            return "quiet";
        case LeaveEnd::Away:
            return "away";
        case LeaveEnd::Bound:
            return "bound";
        case LeaveEnd::WaitEnded:
            return "wait_ended";
        case LeaveEnd::Taken:
            return "taken";
        default:
            return "none";
    }
}

constexpr char const* LeaveActWord(LeaveAct act)
{
    switch (act)
    {
        case LeaveAct::Hearth:
            return "hearth";
        case LeaveAct::Yield:
            return "yield";
        case LeaveAct::Walk:
            return "walk";
        case LeaveAct::Wait:
            return "wait";
        case LeaveAct::Hold:
            return "hold";
        default:
            return "done";
    }
}

// The first line that matches (INTERFACE.md §3.6): let go where the ground is quiet, or away from the rise (or at the
// walk's place, AW55) in ground the bot survives; the bound; the hearthstone out of deadly ground, held while a try
// would only be refused; the recovery first (recover moves the bot to a clear point); the walk to the known place (a
// trip with the goal word leave; while it is held the caller yields to it, its end comes back here); else the bounded
// wait at a clear point
constexpr LeaveAnswer LeaveStep(LeaveStepFacts const& facts)
{
    if (facts.taken)
        return {LeaveAct::Done, LeaveEnd::Taken};
    if (facts.ground == Ground::Quiet)
        return {LeaveAct::Done, LeaveEnd::Quiet};
    if (facts.ground != Ground::Deadly &&
        (facts.otherMap || facts.riseYards >= LEAVE_AWAY_YARDS || (facts.walkFailed && facts.walkArrived)))
        return {LeaveAct::Done, LeaveEnd::Away};
    if (facts.sinceRiseSeconds >= LEAVE_BOUND_SECONDS)
        return {LeaveAct::Done, LeaveEnd::Bound};
    if (facts.ground == Ground::Deadly && facts.hearthReady && facts.hearthCasts < LEAVE_HEARTH_TRIES)
        return {facts.castBlocked ? LeaveAct::Hold : LeaveAct::Hearth, LeaveEnd::None};
    // AS15 (AS.30): the leave begins once the layer reports it cannot hold the keep-outs where the bot recovers
    if (facts.recovering && !facts.cannotHold)
        return {LeaveAct::Yield, LeaveEnd::None};
    if (facts.placeKnown && !facts.walkFailed)
        return {LeaveAct::Walk, LeaveEnd::None};
    if (facts.waitSeconds >= LEAVE_WAIT_SECONDS)
        return {LeaveAct::Done, LeaveEnd::WaitEnded};
    return {LeaveAct::Wait, LeaveEnd::None};
}

// AW53 (INTERFACE.md §3.9 part 5): the careful stretch after a death, where and when a next death would count in the
// row: risen since the login, within ROW_SECONDS of that rise, on the death's map and within ROW_YARDS of the death's
// place. No number of its own; it ends by time or by yards. AW55 wires it to `target`'s careful mode. AS13: a flight
// the bot survives starts it too (FlightStretch: the flight's end and its take's place)
struct CareFacts
{
    bool rose = false;
    std::uint32_t sinceRiseSeconds = 0;
    bool sameMap = false;
    float deathYards = 0.0f;  // planar, from the last death's place
};

constexpr bool InCareStretch(CareFacts const& facts)
{
    return facts.rose && facts.sinceRiseSeconds < ROW_SECONDS && facts.sameMap && facts.deathYards <= ROW_YARDS;
}

// AS13 (AS.29, AS.37, INTERFACE.md §19.4): danger, one event with a cause, raised by awareness: `fled_twice` once per
// careful stretch (AfterFlight), `no_target` and `wait_out` at every such failure of an order, one event per order
// (RaiseForOrder). The id of the `Retreat danger` row is the cause's value. AS18c adds the walk's cause: way_blocked at
// every walk that finds no way round a creature (Steering::TakeBlocked; once per order through RaiseForOrder)
enum class DangerCause : std::uint8_t
{
    None,
    NoTarget,    // the careful bot finds no target at the place that it would take
    WaitOut,     // the wait for the place to clear runs out
    FledTwice,   // the bot flees a second time within the careful stretch of the first
    WayBlocked,  // the walk finds no way round a creature it cannot take that stays put, or its wait runs out
    Count
};

constexpr char const* Word(DangerCause cause)
{
    switch (cause)
    {
        case DangerCause::None:
            return "none";
        case DangerCause::NoTarget:
            return "no_target";
        case DangerCause::WaitOut:
            return "wait_out";
        case DangerCause::FledTwice:
            return "fled_twice";
        case DangerCause::WayBlocked:
            return "way_blocked";
        default:
            return "?";
    }
}

// AS13: when and where a stretch is asked (getMSTime stamps: they wrap, compared as differences)
struct StretchAt
{
    std::uint32_t nowMs = 0;
    std::uint32_t mapId = 0;
    float x = 0.0f;
    float y = 0.0f;
};

// AS13 (AS.29): the careful stretch a flight opened, and the one danger raised in it. `open`: the newest start is a
// flight's end the bot survived (a rise closes it: its own stretch is the rise's). The clock counts from the flight's
// end (`startMs`; AS15's recovery end moves it), the place is the flight's take. The danger is kept with its time and
// the bot's place at the end of the flight that raised it. AS33 (AS32 fault 3): `dangerSpent`, an order ended on it
// (SpendOrderDanger): it ends no other order
struct FlightStretch
{
    bool open = false;
    std::uint32_t startMs = 0;
    std::uint32_t mapId = 0;
    float x = 0.0f;
    float y = 0.0f;
    DangerCause danger = DangerCause::None;
    std::uint32_t dangerMs = 0;
    std::uint32_t dangerMapId = 0;
    float dangerX = 0.0f;
    float dangerY = 0.0f;
    bool dangerSpent = false;
};

// The rise's stretch rule (InCareStretch) at `at`, from `startMs` and the place (mapId, x, y)
inline bool InStretchOf(std::uint32_t startMs, std::uint32_t mapId, float x, float y, StretchAt const& at)
{
    CareFacts facts;
    facts.rose = true;
    facts.sinceRiseSeconds = (at.nowMs - startMs) / 1000;
    facts.sameMap = mapId == at.mapId;
    facts.deathYards = PlanarDistance(x, y, at.x, at.y);
    return InCareStretch(facts);
}

inline bool InFlightStretch(FlightStretch const& stretch, StretchAt const& at)
{
    return stretch.open && InStretchOf(stretch.startMs, stretch.mapId, stretch.x, stretch.y, at);
}

// AS13 (AS.38, ASL1): after a survived flight, wherever the bot stands: its stretch open, on its map, within
// ROW_SECONDS of the flight's end. The quest executor's look again asks this, not the stretch's place: a flight ends
// as far as ROW_YARDS and more from its take, and a pass-over on the way back fell outside the place's rule
inline bool AfterSurvivedFlight(FlightStretch const& stretch, StretchAt const& at)
{
    return stretch.open && stretch.mapId == at.mapId && (at.nowMs - stretch.startMs) / 1000 < ROW_SECONDS;
}

// AS13 (AS.29, AS.37): the danger a failed try raises, by its cause. `fled_twice`: in a flight's stretch and none
// raised in it yet; never outside one (a first flight), never twice in one. `no_target` and `wait_out` are an order's
// failures: raised at every one, in a stretch or not (once per order is RaiseForOrder's)
inline DangerCause RaisesDanger(bool inStretch, DangerCause raised, DangerCause tried)
{
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::DangerFirstFlight)
        return raised == DangerCause::None ? tried : DangerCause::None;
    if (flightMutant == FlightMutant::DangerEveryFlight)
        return tried;
    if (flightMutant == FlightMutant::DangerStretchOnly)
        return inStretch && raised == DangerCause::None ? tried : DangerCause::None;
#endif
    if (tried == DangerCause::NoTarget || tried == DangerCause::WaitOut || tried == DangerCause::WayBlocked)
        return tried;
    return inStretch && raised == DangerCause::None ? tried : DangerCause::None;
}

// A flight seen at its end: its take and its end (time, map, place), how it ended, and whether the layer found no
// ground at its last step (AS11b-2: a flight that cannot step leaves no place to be careful at)
struct FlightSeen
{
    StretchAt take;
    StretchAt end;
    FlightOutcome outcome = FlightOutcome::Reset;
    bool noGround = false;
    bool passing = false;  // a run past (awareness-supervised INTERFACE.md §4)
};

// AS13 (AS.29): a flight's end. A take outside the stretch begins a new one's count (its danger forgotten); a take
// inside raises `fled_twice` once (RaisesDanger), kept at the bot's place at the end. Every end the bot survives
// (reset, ground, bound) where the layer found ground opens the stretch at the take's place from now; a death opens
// none. A turned flight (AS29b, AS.46) is no failed flight: it opens none, and the danger its take raised stays as
// built. A run past that shook its creature off did what the bot meant to do (AV.43): it changes nothing. Returns the
// danger raised now, else none
inline DangerCause AfterFlight(FlightStretch& stretch, FlightSeen const& flight)
{
    bool shaken = flight.passing && flight.outcome == FlightOutcome::Reset;
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::PassOpensStretch)
        shaken = false;
#endif
    if (shaken)
        return DangerCause::None;
    bool const inStretch = InFlightStretch(stretch, flight.take);
    if (!inStretch)
        stretch.danger = DangerCause::None;
    DangerCause const raised = RaisesDanger(inStretch, stretch.danger, DangerCause::FledTwice);
    if (raised != DangerCause::None)
    {
        stretch.danger = raised;
        stretch.dangerSpent = false;
        stretch.dangerMs = flight.end.nowMs;
        stretch.dangerMapId = flight.end.mapId;
        stretch.dangerX = flight.end.x;
        stretch.dangerY = flight.end.y;
    }
    bool const survived = flight.outcome == FlightOutcome::Reset || flight.outcome == FlightOutcome::Ground ||
                          flight.outcome == FlightOutcome::Bound;
    if (survived && !flight.noGround)
    {
        stretch.open = true;
        stretch.startMs = flight.end.nowMs;
        stretch.mapId = flight.take.mapId;
        stretch.x = flight.take.x;
        stretch.y = flight.take.y;
    }
    return raised;
}

// AS13: a rise is the stretch's newest start: the flight's stretch and its danger end
inline void StretchAtRise(FlightStretch& stretch) { stretch = FlightStretch{}; }

// AS15 (AS.29, INTERFACE.md §19.4): the stretch a flight opened counts from that flight's recovery's end, whatever
// ended it; a recovery whose flight opened none (turned, no ground, a rise) moves nothing
inline void StretchAtRecoveryEnd(FlightStretch& stretch, RecoverStepOut const& out, std::uint32_t nowMs)
{
    if (out.end != RecoverEnd::None && out.stretch && stretch.open)
        stretch.startMs = nowMs;
}

// AS13 (AS.29): the danger a caller reads at `at`: the cause raised, until the bot is ROW_YARDS from where it stood at
// the raise or ROW_SECONDS have passed (InCareStretch's rule); any reader, any order, nothing cleared by the read
inline DangerCause DangerAt(FlightStretch const& stretch, StretchAt const& at)
{
    if (stretch.danger == DangerCause::None ||
        !InStretchOf(stretch.dangerMs, stretch.dangerMapId, stretch.dangerX, stretch.dangerY, at))
        return DangerCause::None;
    return stretch.danger;
}

// AS13 (AS.29, ASL1): whether the danger read (DangerAt) ends a running order, asked at every step of the order out
// of combat (its walk, wait and engage alike). Only a danger raised while the order ran ends it (`sinceDangerMs` not
// above `sinceOrderMs`, both getMSTime differences to now); one raised before it, kept at its place, does not end a
// later order there (QU.20, no loop); in combat the fight goes first
inline bool DangerEndsOrder(DangerCause danger, std::uint32_t sinceDangerMs, std::uint32_t sinceOrderMs, bool inCombat)
{
    return !inCombat && danger != DangerCause::None && sinceDangerMs <= sinceOrderMs;
}

// AS33 (AS32 fault 3): the stretch's danger an order may end on: DangerAt's, unless an order already ended on it (one
// event ends at most one order; an order begun in the millisecond of the raise is no longer taken for the order it
// ended)
inline DangerCause OrderDangerAt(FlightStretch const& stretch, StretchAt const& at)
{
    return stretch.dangerSpent ? DangerCause::None : DangerAt(stretch, at);
}

// AW53 (§3.9 part 4): the pick. A caller passes at most PICK_CANDIDATES candidates, its first by its own order; it
// waits at a clear point for up to TARGET_WAIT_SECONDS when none is takeable. Tuning values: the few a player looks
// over, a wanderer's turn about its home, farther than the clear point's search around where the wait began
// (RISE_YARDS), so the wait's own walk never clears the clock
constexpr std::size_t PICK_CANDIDATES = 8;
constexpr std::int64_t TARGET_WAIT_SECONDS = 30;
constexpr float WAIT_AWAY_YARDS = 40.0f;
constexpr float WAIT_ARRIVED_YARDS = 2.0f;  // within this of the wait's point the bot stands and waits
static_assert(RISE_YARDS < WAIT_AWAY_YARDS, "a walk to the wait's clear point must never clear the wait's clock");

// A candidate: a slot of the picture, the caller's class for it (0 best), the units the engine's call at the pull
// would bring (Awareness::JoinersOf) and those its place does not see (AT1b, AsTaken's `endBlind`)
struct PickCandidate
{
    std::int16_t slot = -1;
    std::uint8_t tier = 0;
    UnitList joins;
    std::uint32_t endBlind = 0;
};

enum class PickAct : std::uint8_t
{
    Take,     // the candidate `index`
    Wait,     // at the clear point x y z
    Crowded,  // none takeable otherwise: the caller ends its status or takes another objective
    Count
};

constexpr char const* Word(PickAct act)
{
    switch (act)
    {
        case PickAct::Take:
            return "take";
        case PickAct::Wait:
            return "wait";
        case PickAct::Crowded:
            return "crowded";
        default:
            return "?";
    }
}

// The wait's clock (the store's): set at the first `wait` with the bot's place then; cleared at a take, a fight's open,
// a death, a map change, a quest look that leaves nothing while the bot waits (ClockAfter) and when the bot stands
// more than WAIT_AWAY_YARDS from that place (ClockAt) and when it ran out and another owner asks (AU2, ClockForOwner:
// a ran-out clock is not inherited); the owner's own `crowded` keeps it
struct WaitClock
{
    bool set = false;
    std::int64_t since = 0;  // seconds
    float x = 0.0f;          // where the wait began
    float y = 0.0f;
};

enum class ClockEvent : std::uint8_t
{
    Take,
    FightOpen,
    Death,
    MapChange,
    NoneLeft,  // AW54d: the quest executor's look left nothing (HoldAnswer)
    RanOut,    // AU2: the clock ran out and another owner asks (ClockForOwner)
    Count
};

constexpr WaitClock ClockAfter(WaitClock const&, ClockEvent) { return WaitClock{}; }

inline WaitClock ClockAt(WaitClock const& clock, float x, float y)
{
    return clock.set && PlanarDistance(clock.x, clock.y, x, y) > WAIT_AWAY_YARDS ? WaitClock{} : clock;
}

// Whether the wait's clock is under its bound at `now`
constexpr bool WaitOpen(WaitClock const& clock, std::int64_t now)
{
    return !clock.set || now - clock.since < TARGET_WAIT_SECONDS;
}

// AU2: the clock `owner` asks on, the store's clock when `lastOwner` kept it last. A clock that ran out (not WaitOpen)
// is its last owner's alone: another owner begins a clock of its own (ClockEvent::RanOut), so an order is not ended in
// the tick it began. A running clock is inherited (AW.42 (b)); the last owner's own ran-out clock stays
constexpr WaitClock ClockForOwner(WaitClock const& clock, std::uint32_t owner, std::uint32_t lastOwner,
                                  std::int64_t now)
{
    return clock.set && !WaitOpen(clock, now) && owner != lastOwner ? ClockAfter(clock, ClockEvent::RanOut) : clock;
}

struct PickAnswer
{
    PickAct act = PickAct::Crowded;
    std::int16_t index = -1;  // the candidate taken
    float x = 0.0f;           // the wait's point
    float y = 0.0f;
    float z = 0.0f;
    WaitClock clock;  // the clock after this pick, for the store
    std::uint8_t judged = 0;
    std::array<TargetAnswer, PICK_CANDIDATES> answers{};  // each candidate's, for the caller's rows
};

// AW54d: what a caller none of whose candidates is takeable does (the pick's tail, the quest executor's hold): `wait`
// at x y z, else `crowded`; the clock after the answer, for the store
struct WaitStep
{
    bool wait = false;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    WaitClock clock;
};

// `wait` when the clock (after ClockAt) is under its bound and `clearPoint(x, y)` finds a clear point within RISE_YARDS
// of where the wait began (the bot's place at the first wait); the clock is set at the first wait. Else `crowded`, the
// clock as it was
template <typename ClearPoint>
WaitStep WaitAnswer(WaitClock const& clock, std::int64_t now, float selfX, float selfY, ClearPoint&& clearPoint)
{
    WaitStep step;
    step.clock = ClockAt(clock, selfX, selfY);
    if (!WaitOpen(step.clock, now))
        return step;
    float const centreX = step.clock.set ? step.clock.x : selfX;
    float const centreY = step.clock.set ? step.clock.y : selfY;
    SafePoint const point = clearPoint(centreX, centreY);
    if (!point.found || !point.clear || PlanarDistance(centreX, centreY, point.x, point.y) > RISE_YARDS)
        return step;
    step.wait = true;
    step.x = point.x;
    step.y = point.y;
    step.z = point.z;
    if (!step.clock.set)
        step.clock = WaitClock{true, now, centreX, centreY};
    return step;
}

// AW54d (AW.42 (b)): an arrived quest order whose latest look left a creature and holds none waits as the grind does
enum class HoldAct : std::uint8_t
{
    None,     // the latest look left nothing: the order goes on (to its aim, or sits out at its point)
    Wait,     // at the clear point x y z, looking on
    Crowded,  // the wait ran out or has no clear point: the order ends `danger`
    Count
};

constexpr char const* Word(HoldAct act)
{
    switch (act)
    {
        case HoldAct::None:
            return "none";
        case HoldAct::Wait:
            return "wait";
        case HoldAct::Crowded:
            return "crowded";
        default:
            return "?";
    }
}

struct HoldStep
{
    HoldAct act = HoldAct::None;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    WaitClock clock;  // the clock after this answer, for the store
};

// Whether the order's latest look left a creature: the order arrived (arrivedAt), and a leave (lastLeft, stamped by
// NoteJudged with the ms clock) came no earlier than the look began (lastScan); 0 is never. Wraps of the clock read as
// differences. On the way (not arrived) never: passing left creatures is the way's question
constexpr bool LeftInLatestLook(std::uint32_t arrivedAt, std::uint32_t lastLeft, std::uint32_t lastScan)
{
    return arrivedAt != 0 && lastLeft != 0 && lastScan != 0 && static_cast<std::int32_t>(lastLeft - lastScan) >= 0;
}

// The hold: `left` (LeftInLatestLook) false is None, and ends a running wait (waiting: the store's last answer was a
// wait), else the clock as it is; `left` true is WaitAnswer's `wait` or `crowded`
template <typename ClearPoint>
HoldStep HoldAnswer(bool left, bool waiting, WaitClock const& clock, std::int64_t now, float selfX, float selfY,
                    ClearPoint&& clearPoint)
{
    HoldStep hold;
    if (!left)
    {
        hold.clock = waiting ? ClockAfter(clock, ClockEvent::NoneLeft) : clock;
        return hold;
    }
    WaitStep const step = WaitAnswer(clock, now, selfX, selfY, clearPoint);
    hold.act = step.wait ? HoldAct::Wait : HoldAct::Crowded;
    hold.x = step.x;
    hold.y = step.y;
    hold.z = step.z;
    hold.clock = step.clock;
    return hold;
}

// AW54d review: who answered the store's wait last, its owner (the store's waitOwner): the grind's pick, or an order's
// hold named by the order's start stamp (HoldOwner; never GRIND_WAIT). One clock serves both (AW.42 (b)): an order
// that begins within WAIT_AWAY_YARDS of a running wait goes on with its clock; a clock that ran out stays its last
// owner's (AU2, ClockForOwner)
constexpr std::uint32_t GRIND_WAIT = 0;

constexpr std::uint32_t HoldOwner(std::uint32_t orderStart) { return orderStart != GRIND_WAIT ? orderStart : 1; }

// AS13 (AS.37): an order's danger, one event per order keyed by its start stamp (HoldOwner). The store keeps the last
// order's event; GRIND_WAIT: none yet. AS33 (AS32 fault 3): `spent`, the order ended `danger` on it (SpendOrderDanger):
// a later ask under the same stamp is another order's (two orders begun in one millisecond)
struct OrderDanger
{
    std::uint32_t owner = GRIND_WAIT;
    DangerCause cause = DangerCause::None;
    bool spent = false;
};

struct OrderRaise
{
    DangerCause cause = DangerCause::None;  // the order's event: the caller ends its order `danger` on it
    bool due = false;                       // raised now: its `Retreat danger` row is due
};

// An order's failure `tried` (wait_out or no_target), asked in a careful stretch or not (`inStretch`), with the
// `fled_twice` raised while the order ran, if any (`fledInOrder`). The order's first ask is its event: the flight's
// danger when one was raised in it (already rowed: not due), else the cause RaisesDanger gives (due). Every later ask
// of the same order answers that event again, not due: one event and one row per order
inline OrderRaise RaiseForOrder(OrderDanger& kept, std::uint32_t orderStart, DangerCause tried, bool inStretch,
                                DangerCause fledInOrder)
{
    std::uint32_t const owner = HoldOwner(orderStart);
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::DangerTwicePerOrder)
        kept.owner = GRIND_WAIT;
#endif
    if (kept.owner == owner && !kept.spent)
        return {kept.cause, false};
    if (fledInOrder != DangerCause::None)
    {
        kept = {owner, fledInOrder};
        return {fledInOrder, false};
    }
    DangerCause const raised = RaisesDanger(inStretch, DangerCause::None, tried);
    if (raised == DangerCause::None)
        return {};
    kept = {owner, raised};
    return {raised, true};
}

// AS33 (AS32 fault 3): one danger event ends at most one order. An order that ends `danger` spends the order's event
// and the stretch's danger: the next order needs its own raise and row (RaiseForOrder), and does not end on the
// stretch's danger the earlier order ended on (OrderDangerAt)
inline void SpendOrderDanger(OrderDanger& kept, FlightStretch& stretch)
{
    kept.spent = true;
    stretch.dangerSpent = stretch.danger != DangerCause::None;
}

// The rows a wait's answers have written: `wait` and `crowded`, and the caller that answered last
struct WaitRows
{
    bool waitRowed = false;
    bool crowdedRowed = false;
    std::uint32_t owner = GRIND_WAIT;
};

struct RowStep
{
    WaitRows rows;
    bool due = false;  // this answer's row is due
};

// A wait's answer by `caller` (Awareness' KeepWait): each kind's row once per clock and caller. A new clock (set,
// cleared or begun again) or another caller than the last makes both due again, so a caller answering on a clock it
// did not start writes its row (an order's hold on the grind's clock, or on an earlier order's); the caller then owns
// the wait
constexpr RowStep RowAfter(WaitRows const& rows, bool newClock, std::uint32_t caller, bool wait, bool crowded)
{
    RowStep step{rows, false};
    if (newClock || rows.owner != caller)
    {
        step.rows.waitRowed = false;
        step.rows.crowdedRowed = false;
    }
    step.rows.owner = caller;
    if (wait)
    {
        step.due = !step.rows.waitRowed;
        step.rows.waitRowed = true;
    }
    else if (crowded)
    {
        step.due = !step.rows.crowdedRowed;
        step.rows.crowdedRowed = true;
    }
    return step;
}

// AS9: the `end` row of an order's wait clock: the clock `old` goes from set to cleared or to a new one (`next`), the
// order that owns it wrote its wait row (`rowed`); once per clock, since the clock is then gone
constexpr bool EndRowDue(WaitClock const& old, WaitClock const& next, std::uint32_t owner, bool rowed)
{
    return old.set && rowed && owner != GRIND_WAIT && (!next.set || next.since != old.since);
}

// Whether the grind walks to the store's wait point: only to a wait its own pick answered. A hold's point is read by
// the hold alone (HoldOff, WaitAside), so a wait left open when its order ends another way (time, danger, replaced)
// pulls no later trip or lone quest back; its clock runs on for whoever answers next
constexpr bool GrindWalks(bool waiting, std::uint32_t owner) { return waiting && owner == GRIND_WAIT; }

// The pick (§3.9 part 4): each of the first PICK_CANDIDATES candidates judged by `target` (careful as the caller sets
// it). `take`: of the best class (lowest tier) that holds a takeable candidate, the one whose fight is smallest, ties
// in the caller's order; the clock clears. Else `wait` when the clock (after ClockAt) is under its bound and
// `clearPoint(x, y)` (Awareness: FindSafePoint around where the wait began, the bot's place at the first wait) finds a
// clear point within RISE_YARDS of it; the clock is set at the first wait. Else `crowded`, the clock as it was
template <typename ClearPoint>
PickAnswer PickTarget(Picture const& picture, PickCandidate const* candidates, std::size_t count, bool careful,
                      WaitClock const& clock, std::int64_t now, ClearPoint&& clearPoint)
{
    PickAnswer answer;
    answer.clock = ClockAt(clock, picture.self.x, picture.self.y);
    count = std::min(count, PICK_CANDIDATES);
    for (std::size_t i = 0; i < count; ++i)
    {
        TargetAnswer const& judged = answer.answers[i] =
            JudgeTarget(picture, THE_BOT, candidates[i].slot, candidates[i].joins, careful, candidates[i].endBlind);
        ++answer.judged;
        if (!judged.take)
            continue;
        if (answer.index < 0)
        {
            answer.index = static_cast<std::int16_t>(i);
            continue;
        }
        PickCandidate const& best = candidates[answer.index];
        TargetAnswer const& bestAnswer = answer.answers[answer.index];
        if (candidates[i].tier < best.tier || (candidates[i].tier == best.tier && judged.weight < bestAnswer.weight))
            answer.index = static_cast<std::int16_t>(i);
    }
    if (answer.index >= 0)
    {
        answer.act = PickAct::Take;
        answer.clock = ClockAfter(answer.clock, ClockEvent::Take);
        return answer;
    }
    // The wait's tail (WaitAnswer; ClockAt again changes nothing)
    WaitStep const step = WaitAnswer(answer.clock, now, picture.self.x, picture.self.y, clearPoint);
    answer.act = step.wait ? PickAct::Wait : PickAct::Crowded;
    answer.x = step.x;
    answer.y = step.y;
    answer.z = step.z;
    answer.clock = step.clock;
    return answer;
}
}  // namespace AwarenessRules

#endif
