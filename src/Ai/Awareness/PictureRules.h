/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PICTURERULES_H
#define _PLAYERBOT_PICTURERULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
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
    bool pvpFlagged = false;     // a player of the other faction with its PvP flag up (WorldPvp::ShowsEnemyFlag, WP66)
    std::int16_t levelDiff = 0;  // its level minus the bot's
    Rank rank = Rank::Normal;
    bool casts = false;
    std::uint32_t creatureType = 0;  // the engine's creature type
    float healthPct = 100.0f;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float homeX = 0.0f;  // a creature's spawn: where it will be (its leash: Awareness::LeashPoint)
    float homeY = 0.0f;
    float homeZ = 0.0f;
    // A creature's aggro reach against this bot, 0 when it would not attack. World PvP WP66: the reach of an enemy
    // player the bot keeps away from (WorldPvp::MarkThreats), 0 for every other player; read it through HasReach
    float reachYards = 0.0f;
    Busy busy = Busy::Idle;
    std::uint64_t fightsGuid = 0;               // whom it fights (FightLinkRules.h), 0 for nobody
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
    // wanderer's pace in yd/s, 0 when unknown. The defaults take every height and sight and the whole wander disc.
    // WP66: a player with a reach has a band too (InPlayersBand)
    float bandYards = NO_BAND_YARDS;
    bool endSees = true;
    float wanderSpeed = 0.0f;
    // Groups-guilds WS16c (WS.43): a member of the bot's group, its learned worth in hundredths as the fill reads it
    // (Awareness::WorthHundredths); 0 for every other unit and for a member whose worth is not known (MemberWorth)
    std::uint32_t worthHundredths = 0;
    // AX23: a creature's health above the usual for its kind (HealthRaise), 1 for every other unit
    float healthRaise = 1.0f;
    // AZ10: a creature whose faction is neither hostile nor friendly to the bot, whatever `side` says of one that
    // fights; and how near the bot's fight with a friend of it brings it in (Awareness::SightJoinReach), 0 for one that
    // never comes and for every other unit. No reach for the walk: it notices nobody who fights no friend of it
    bool neutral = false;
    float sightJoinYards = 0.0f;
    // AZ11 (AZ.4): one of the other side's people, whom the bot begins no fight with (EnemyFolk)
    bool enemyFolk = false;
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
    bool deepWater = false;  // AZ14: it is in water it cannot wade (DeepWater)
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

// A player has a reach only while the bot keeps away from it (WorldPvp::MarkThreats)
constexpr bool HasReach(Seen const& unit) { return unit.reachYards > 0.0f; }

// The points are planar, and a creature counts at any height. A player reaches only within its band of the height asked
// about: one on a cliff or in the air far above is no danger
inline bool InPlayersBand(Seen const& unit, float z)
{
    return unit.type != UnitType::Player || std::fabs(unit.z - z) <= unit.bandYards;
}

// Its reach covers this point with this margin; a unit without reach (HasReach) covers nothing
inline bool Covers(Seen const& unit, float x, float y, float margin)
{
    return HasReach(unit) && DistanceToDisc(unit, x, y) <= unit.reachYards + margin;
}

// The two discs come within this radius of each other
inline bool Within(Seen const& a, Seen const& b, float radius)
{
    float gap = PlanarDistance(a.x, a.y, b.x, b.y) - a.estimateRadius - b.estimateRadius;
    return std::max(0.0f, gap) <= radius;
}

// AX4: how near an enemy creature stands to count as the company of an attacked one
constexpr float COMPANY_YARDS = 20.0f;

// The living enemy creatures of the picture within `yards` of the unit in this slot, that unit not counted; 0 for a
// slot that names none
inline std::uint32_t EnemiesNear(Picture const& picture, std::int16_t slot, float yards)
{
    if (slot < 0 || static_cast<std::size_t>(slot) >= picture.count)
        return 0;
    Seen const& unit = picture.units[slot];
    std::uint32_t company = 0;
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        Seen const& other = picture.units[i];
        bool const enemy = other.side == Side::Enemy && other.type == UnitType::Creature && other.busy != Busy::Dead;
        company += enemy && i != static_cast<std::size_t>(slot) && Within(other, unit, yards);
    }
    return company;
}

#ifdef AWARENESS_FLIGHT_MUTANTS
// The selftest's wrong rules of a neutral target's helpers (AZ10); none of it exists outside the test's build
enum class NeutralMutant : std::uint8_t
{
    None,
    TargetIgnored,  // the target's side not asked: a neutral neighbour helps a hostile target too
    EveryNeutral,   // every neutral neighbour counts, a friend of the target or not
    JoinerCalls     // one that joined brings the neutrals near itself, though only the fight's place does
};
inline NeutralMutant neutralMutant = NeutralMutant::None;
#endif

#ifdef AWARENESS_FLIGHT_MUTANTS
// The selftest's wrong rules of the other side's people (AZ11); none of it exists outside the test's build
enum class TownMutant : std::uint8_t
{
    None,
    AnySide,     // whose people it is and whether it is hostile not asked: the bot's own guards shut a way
    QuestNamed,  // a quest's creature is left too
    Defence      // one that already fights the bot is left too
};
inline TownMutant townMutant = TownMutant::None;
#endif

// AZ11 (AZ.4): whether a creature is one of the other side's people: hostile to the bot, and its faction belongs to the
// other side (`groups`, the faction template's own mask, against that side's bit `otherSide`). A guard flag does not
// tell them (most town guards have none), and wild creatures belong to neither side. None where the two sides meet to
// fight (`battle`: an instance, a battlefield at war), none a quest asks for (`asked`, called only for one that passed
// the rest)
template <typename Asked>
constexpr bool EnemyFolk(bool hostile, std::uint32_t groups, std::uint32_t otherSide, bool battle, Asked&& asked)
{
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (townMutant == TownMutant::AnySide)
        return groups > 1 && !battle && !asked();
    if (townMutant == TownMutant::QuestNamed)
        return hostile && (groups & otherSide) != 0 && !battle;
#endif
    return hostile && (groups & otherSide) != 0 && !battle && !asked();
}

// AZ11: whether the bot leaves the unit in this slot whatever its strength: one of the other side's people that fights
// neither the bot nor its group (a member, a pet of theirs). One that does is a fight already begun, judged as any
inline bool LeftAsTown(Picture const& picture, std::int16_t slot)
{
    if (slot < 0 || static_cast<std::size_t>(slot) >= picture.count || !picture.units[slot].enemyFolk)
        return false;
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (townMutant == TownMutant::Defence)
        return true;
#endif
    Seen const& unit = picture.units[slot];
    std::int16_t const fought = unit.fightsIndex;
    bool const ours = fought == THE_BOT || (fought >= 0 && static_cast<std::size_t>(fought) < picture.count &&
                                            picture.units[fought].kind == Kind::Group);
    return !(Fights(unit) && ours);
}

// How near the target a neighbour helps it: one hostile to the bot answers its call within `radius`. AZ10 (AZ.3): one
// neutral to the bot comes to a neutral target from its own reach (Seen::sightJoinYards), within its height band; to a
// hostile target none is counted. Whether it is the target's friend is the engine's (JoinsBySight)
inline float AssistYards(Seen const& neighbour, Seen const& target, float radius)
{
    if (neighbour.side == Side::Enemy)
        return radius;
    bool neutrals = neighbour.neutral && target.neutral;
#ifdef AWARENESS_FLIGHT_MUTANTS
    neutrals = neutrals || (neighbour.neutral && neutralMutant == NeutralMutant::TargetIgnored);
#endif
    return neutrals && std::fabs(neighbour.z - target.z) <= neighbour.bandYards ? neighbour.sightJoinYards : 0.0f;
}

// Who would join a target, the place part (PLAN §3.1 Joining): when a creature enters a fight, the engine calls
// every creature within its assist radius that would assist it (CallAssistance, CanAssistTo), measured as the engine
// measures: the straight distance between centres in three dimensions, without the units' sizes (AW12). The discs of
// an estimate still widen it: the planar part is the gap between the two discs. Here: a creature near enough by its
// side (AssistYards), free (not a pet), not dead, evading or engaged already. Faction, civilians, flags and the line of
// sight from the target are the engine's (Awareness::JoinersIn)
inline bool WouldAssistByPlace(Seen const& neighbour, Seen const& target, float radius)
{
    bool const free = neighbour.busy == Busy::Idle || neighbour.busy == Busy::OnPath;
    float const yards = AssistYards(neighbour, target, radius);
    if (yards <= 0.0f || neighbour.guid == target.guid || neighbour.type != UnitType::Creature || !free)
        return false;
    float const gap =
        PlanarDistance(neighbour.x, neighbour.y, target.x, target.y) - neighbour.estimateRadius - target.estimateRadius;
    return std::hypot(std::max(0.0f, gap), neighbour.z - target.z) <= yards;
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
    Cap,  // the full array left an enemy or a neutral out: the picture does not hold every unit near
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
// side Enemy or Neither that is neither the bot nor a critter, in the picture's order, players among them (VW3). A
// picture that left an enemy or a neutral out lists nothing and asks the grid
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
    {
        Seen const& unit = picture.units[i];
        if (unit.side == Side::Ally || unit.guid == picture.self.guid || unit.creatureType == CRITTER_TYPE)
            continue;
        list.slots[list.count++] = static_cast<std::uint8_t>(i);
    }
    return list;
}

// The full array left nobody out: every unit the bot sees within PICTURE_YARDS is in it
inline bool HoldsEveryone(Picture const& picture)
{
    return std::all_of(picture.leftOut.begin(), picture.leftOut.end(), [](std::uint16_t count) { return count == 0; });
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

// Whose choice the bot's own attack was: the grind's, the quest work's, another caller's or the walk's (AY.4)
enum class Caller : std::uint8_t
{
    Grind,
    Quest,
    Other,
    Walk,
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
        case Caller::Walk:
            return "chosen_walk";
        default:
            return "chosen_other";
    }
}

// The caller of an attack by the attack action's name; the walk runs the quest work's action for its own attack
constexpr Caller CallerOf(std::string_view action, bool walkAttack)
{
    if (walkAttack)
        return Caller::Walk;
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
                 unit.busy != Busy::Evading && InPlayersBand(unit, picture.self.z) &&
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

// Known danger's judgement of a place for a bot (INTERFACE.md §4.2; DangerRules::JudgeGround), ordered: a larger value
// is more dangerous. Here so the rule of the dead reads it game-free; DangerRules::Ground names this type
enum class Ground : std::uint8_t
{
    Quiet,
    Passable,
    Deadly
};
}  // namespace AwarenessRules

#endif
