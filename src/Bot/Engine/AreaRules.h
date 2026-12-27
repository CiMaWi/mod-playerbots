/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_AREARULES_H
#define _PLAYERBOT_AREARULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

#include "SpecTable.h"

// Area spells at their own centre (combat-foundation CF14a, CF.126, I-FP10), free of core objects so
// tests/area-rules-selftest.cpp proves them offline: the spell's shape (a circle, a cone, a chain or the 8 yd default)
// read from its effects, placed at the row's centre; the fight's enemies counted in it; the two vetoes (a control
// damage breaks while the fight has a free enemy; for the cast gate, an idle creature); a chain's jumps; the ground
// place.
namespace AreaRules
{
// A spell that shows no shape (a single-target spell in an area row, an area behind a dummy or a spell triggered more
// than two levels down): the count round its centre as before CF14a
constexpr float DEFAULT_RADIUS = 8.0f;
// The core's chain jumps (Spell::SearchChainTargets) and cone angles (Spell::SelectImplicitConeTargets)
constexpr float JUMP_RANGED = 7.5f;
constexpr float JUMP_MELEE_MAGIC = 10.0f;
constexpr float JUMP_CHAIN_HEAL = 12.5f;
constexpr float CONE_DEFAULT_DEG = 60.0f;
// A cone holds every unit within the larger of this and the unit's boundary radius of the caster, whatever the angle
// (the core's MIN_MELEE_REACH in Unit::IsWithinBoundaryRadius, CF.172 (1))
constexpr float CONE_NEAR_MIN = 2.0f;
constexpr float PI = 3.14159265358979323846f;

enum class ShapeKind : std::uint8_t
{
    Default,
    Circle,
    Cone,
    Chain
};

struct Shape
{
    ShapeKind kind = ShapeKind::Default;
    float radius = DEFAULT_RADIUS;   // the circle's, the cone's reach, the chain's jump
    float arc = 0.0f;                // a cone's whole angle, radians
    std::uint32_t chainTargets = 0;  // a chain's most targets, its first one included (0: no cap)
    bool bounces = false;            // a chain that goes on from unit to unit (WalkChain)
};

// The spell's data as the shape reads it (the wiring fills it from SpellInfo, once per spell id)
enum class Category : std::uint8_t
{
    Other,
    Area,  // an implicit target of the core's area category
    Cone   // ... of its cone category
};

enum class DamageClass : std::uint8_t
{
    Magic,  // none and magic
    Melee,
    Ranged
};

struct EffectView
{
    bool present = false;
    Category category = Category::Other;
    bool persistentArea = false;       // SPELL_EFFECT_PERSISTENT_AREA_AURA: a circle round its place
    float radius = 0.0f;               // CalcRadius for the bot, 0 without a radius
    float coneDeg = CONE_DEFAULT_DEG;  // a cone effect's angle by its target type
    std::uint32_t chainTargets = 0;
    bool chainHeal = false;  // TARGET_UNIT_TARGET_CHAINHEAL_ALLY
};

struct SpellView
{
    std::array<EffectView, 3> effects{};
    DamageClass damageClass = DamageClass::Magic;
    float jumpDistance = 0.0f;     // spell_jump_distance's override, 0 for none
    float coneOverrideDeg = 0.0f;  // a spell_cone row, 0 for none
    bool chainFromCaster = false;  // SPELL_ATTR2_CHAIN_FROM_CASTER: every jump starts at the caster
    bool bouncyChain = false;      // SPELL_ATTR4_BOUNCY_CHAIN_MISSILES: the chain bounces far
};

constexpr float Radians(float degrees) { return degrees * PI / 180.0f; }

inline float JumpRadius(DamageClass damageClass, bool chainHeal, float jumpDistance)
{
    if (jumpDistance > 0.0f)
        return jumpDistance;
    if (damageClass == DamageClass::Ranged)
        return JUMP_RANGED;
    if (damageClass == DamageClass::Magic && chainHeal)
        return JUMP_CHAIN_HEAL;
    return JUMP_MELEE_MAGIC;
}

// The spell's shape (CF.126 2): a cone, its largest reach and the core's angle; else an area or a persistent area, a
// circle of its largest radius; else a chain, its jump radius and its most targets; else the default. A cone goes
// first: an area that is also a cone is the cone's, the smaller count (errs toward a single target). A melee or
// ranged chain from the caster (Swipe (Cat), Cleave) is the core's half circle: Spell::SearchChainTargets keeps a
// chain that does not bounce far to the caster's front half, and from the caster every jump is within its radius
inline Shape ShapeOf(SpellView const& spell)
{
    float coneRadius = 0.0f;
    float coneDeg = CONE_DEFAULT_DEG;
    float circleRadius = 0.0f;
    std::uint32_t chain = 0;
    bool chainHeal = false;
    for (EffectView const& e : spell.effects)
    {
        if (!e.present)
            continue;
        if (e.category == Category::Cone)
        {
            if (e.radius > coneRadius)
            {
                coneRadius = e.radius;
                coneDeg = e.coneDeg;
            }
        }
        else if ((e.category == Category::Area || e.persistentArea) && e.radius > circleRadius)
            circleRadius = e.radius;
        if (e.chainTargets > chain)
        {
            chain = e.chainTargets;
            chainHeal = e.chainHeal;
        }
    }

    Shape shape;
    if (coneRadius > 0.0f)
    {
        shape.kind = ShapeKind::Cone;
        shape.radius = coneRadius;
        shape.arc = Radians(spell.coneOverrideDeg > 0.0f ? spell.coneOverrideDeg : coneDeg);
    }
    else if (circleRadius > 0.0f)
    {
        shape.kind = ShapeKind::Circle;
        shape.radius = circleRadius;
    }
    else if (chain > 1)
    {
        bool const bouncesFar = spell.bouncyChain || spell.damageClass == DamageClass::Magic;
        shape.kind = spell.chainFromCaster && !bouncesFar ? ShapeKind::Cone : ShapeKind::Chain;
        shape.radius = JumpRadius(spell.damageClass, chainHeal, spell.jumpDistance);
        shape.arc = shape.kind == ShapeKind::Cone ? PI : 0.0f;
        shape.chainTargets = chain;
        shape.bounces = shape.kind == ShapeKind::Chain && bouncesFar;
    }
    return shape;
}

struct Point
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

// The row's centre places (CF.126 1); null where the bot has none (no target, no ground place, no fire totem, no pet)
struct Centres
{
    Point const* self = nullptr;
    Point const* target = nullptr;
    Point const* ground = nullptr;
    Point const* totem = nullptr;
    Point const* pet = nullptr;
};

// The shape at its place: a cone's apex is the bot, turned toward its target (the press faces it)
struct Area
{
    Shape shape;
    Point centre;
    float facing = 0.0f;
};

inline Point const* CentreOf(spec::Centre centre, Centres const& at)
{
    switch (centre)
    {
        case spec::Centre::Self:
            return at.self;
        case spec::Centre::Target:
            return at.target;
        case spec::Centre::Ground:
            return at.ground;
        case spec::Centre::Totem:
            return at.totem;
        case spec::Centre::Pet:
            return at.pet;
    }
    return nullptr;
}

// false when the row's centre is missing (or a cone's bot)
inline bool Place(Shape const& shape, spec::Centre centre, Centres const& at, float facing, Area& area)
{
    Point const* const place = shape.kind == ShapeKind::Cone ? at.self : CentreOf(centre, at);
    if (!place)
        return false;
    area.shape = shape;
    area.centre = *place;
    area.facing = facing;
    return true;
}

// The reference kinds of a spell's implicit targets, as the core's SpellImplicitTargetInfo::GetReferenceType names them
enum class Reference : std::uint8_t
{
    None,
    Caster,
    Target,
    Last,
    Src,
    Dest
};

// A spell's own centre (CF.169 (1)), from the reference of its area effect's target: the caster's (the bot), the unit
// target's, or the given point (Ground). An area at the source or the destination takes what the effect's other target
// refers to there (a caster's, a target's or the given point); without one the source is the bot, the destination the
// point. A cone's apex is the bot whatever its reference (Place)
inline spec::Centre SpellCentre(Reference area, Reference place)
{
    Reference const at = (area == Reference::Src || area == Reference::Dest) && place != Reference::None ? place : area;
    switch (at)
    {
        case Reference::Target:
        case Reference::Last:
            return spec::Centre::Target;
        case Reference::Dest:
            return spec::Centre::Ground;
        default:
            return spec::Centre::Self;
    }
}

// A unit is in the shape as the core's area check measures it: within the radius and the unit's body of the centre;
// a cone also within half its angle either side of the bot's facing, unless the unit's centre is within its near reach
// (the larger of its boundary radius and CONE_NEAR_MIN) of the bot
inline bool Contains(Area const& area, Point const& p, float size, float boundary)
{
    float const dx = p.x - area.centre.x;
    float const dy = p.y - area.centre.y;
    float const dz = p.z - area.centre.z;
    float const reach = area.shape.radius + size;
    float const distSq = dx * dx + dy * dy + dz * dz;
    if (distSq > reach * reach)
        return false;
    if (area.shape.kind != ShapeKind::Cone || (dx == 0.0f && dy == 0.0f))
        return true;
    float const nearReach = std::max(boundary, CONE_NEAR_MIN);
    if (distSq < nearReach * nearReach)
        return true;
    float off = std::atan2(dy, dx) - area.facing;
    while (off > PI)
        off -= 2.0f * PI;
    while (off < -PI)
        off += 2.0f * PI;
    return std::fabs(off) <= area.shape.arc / 2.0f;
}

// How far from its first target the core looks for a chain's units (Spell::SearchChainTargets); the radius for any
// other shape
inline float SearchRadius(Shape const& shape)
{
    return shape.bounces && shape.chainTargets > 2 ? shape.radius * static_cast<float>(shape.chainTargets - 1)
                                                   : shape.radius;
}

// A unit a chain may jump to
struct Link
{
    Point pos;
    float size = 0.0f;
    bool hit = false;  // WalkChain: the chain reaches it
};

inline float DistanceSq(Point const& a, Point const& b)
{
    float const dx = a.x - b.x;
    float const dy = a.y - b.y;
    float const dz = a.z - b.z;
    return dx * dx + dy * dy + dz * dz;
}

// The units a bouncing chain hits after its first target, as Spell::SearchChainTargets picks them: from the last one
// hit to the nearest other unit within one jump (both bodies counted) and in sight, until its targets are used up.
// `links` leaves the first target out; sees(from, to) asks the sight between two of them, from null for the first
// target
template <typename Sees>
void WalkChain(Shape const& shape, Link const& first, std::span<Link> links, Sees&& sees)
{
    Link const* from = &first;
    for (std::uint32_t jump = 1; jump < shape.chainTargets; ++jump)
    {
        Link* next = nullptr;
        float nextSq = 0.0f;
        for (Link& link : links)
        {
            float const reach = shape.radius + from->size + link.size;
            float const distSq = DistanceSq(from->pos, link.pos);
            if (link.hit || distSq > reach * reach || (next && distSq >= nextSq) ||
                !sees(from == &first ? nullptr : from, &link))
                continue;
            next = &link;
            nextSq = distSq;
        }
        if (!next)
            return;
        next->hit = true;
        from = next;
    }
}

// One pass over the units of an area (CF.126 3, 5)
struct Tally
{
    std::uint32_t hits = 0;   // the fight's enemies in the shape, less the strategies' area exclusions
    bool controlled = false;  // one in the shape is under a control damage breaks
    bool idle = false;        // an idle creature is in the shape (the cast gate's pass alone reads it)
};

inline void AddEnemy(Tally& tally, bool inArea, bool excluded, bool controlled)
{
    if (!inArea)
        return;
    if (!excluded)
        ++tally.hits;
    if (controlled)
        tally.controlled = true;
}

// A creature an attack spell would wake (KD.7): whatever its level, not what already fights, so a tank still gathers
struct Creature
{
    bool alive = true;
    bool critter = false;
    bool inCombat = false;
    bool ownTarget = false;  // what the cast or the bot is aimed at
};

inline bool Idle(Creature const& creature)
{
    return creature.alive && !creature.critter && !creature.inCombat && !creature.ownTarget;
}

// KD.7: a row that gets the bot away, holds an enemy or saves the bot may wake an idle creature; an attack row, and a
// cast from no table row, never does. It goes by the row, not the spell: Blast Wave has rows of both sorts
inline bool MayWake(spec::Row const* row)
{
    if (!row)
        return false;
    switch (row->kind)
    {
        case spec::Kind::Defensive:
        case spec::Kind::Control:
            return true;
        case spec::Kind::MoveTool:
            return row->purpose == spec::Purpose::Escape || row->purpose == spec::Purpose::Free;
        default:
            return false;
    }
}

// What an escape pressed outside the tables counts as (ESCAPE_PRESS_SOURCE)
inline constexpr spec::Row ESCAPE_PRESS_ROW = spec::MoveTool("escape press", spec::Purpose::Escape);

// Whether an area row's action asks the present target nothing (class combat KE3c): the spell is a circle round the
// bot, so the enemies the row counted are the ones it reaches. A spell that leaves an aura and has no cooldown of its
// own keeps every gate: the present target's aura is what stops its repeat
inline bool RowAsksNoTarget(bool selfCentre, ShapeKind kind, bool leavesAura, bool ownCooldown)
{
    return selfCentre && kind == ShapeKind::Circle && (!leavesAura || ownCooldown);
}

// How long a row's count holds for its action
inline constexpr std::uint32_t COUNTED_MS = 2000;

// A chain hits at most its targets; a row whose count is above them never fires (CF.126 3)
inline bool CanReach(Shape const& shape, std::uint32_t count)
{
    return !shape.chainTargets || count <= shape.chainTargets;
}

inline std::uint32_t Counted(Shape const& shape, std::uint32_t hits)
{
    return shape.chainTargets && hits > shape.chainTargets ? shape.chainTargets : hits;
}

inline bool Enough(Shape const& shape, Tally const& tally, std::uint32_t count)
{
    return CanReach(shape, count) && Counted(shape, tally.hits) >= count;
}

// I-FP10, the control veto: a control damage breaks in the shape while the fight has a free enemy
// (AttackersValue::FreeEnemy, CF.88's bit); with every enemy under a control the area may break one
inline bool BreaksControl(Tally const& tally, bool freeEnemy) { return tally.controlled && freeEnemy; }

// The row's rule: enough in the shape, no control broken (I-FP10); the idle creatures are the cast gate's
inline bool Live(Shape const& shape, Tally const& tally, std::uint32_t count, bool freeEnemy)
{
    return Enough(shape, tally, count) && !BreaksControl(tally, freeEnemy);
}

// The cast gate's rule: rowOf() gives the table row the cast comes from (null for none), asked only for an idle
// creature
template <typename RowOf>
bool GateRefuses(Tally const& tally, bool freeEnemy, RowOf&& rowOf)
{
    return BreaksControl(tally, freeEnemy) || (tally.idle && !MayWake(rowOf()));
}

// The ground place (CF.126 4): the attacker within the spell's range with the most attackers within the radius round
// it; ties the bot's target, then the nearest to the bot. NO_PLACE when none is within range
constexpr std::size_t NO_PLACE = static_cast<std::size_t>(-1);

struct Candidate
{
    Point pos;
    float size = 0.0f;
    bool inRange = false;
    bool botTarget = false;
    float botDistance = 0.0f;
};

inline std::size_t BestGround(std::span<Candidate const> candidates, float radius)
{
    std::size_t best = NO_PLACE;
    std::uint32_t bestCount = 0;
    for (std::size_t i = 0; i < candidates.size(); ++i)
    {
        Candidate const& c = candidates[i];
        if (!c.inRange)
            continue;
        Area area;
        area.shape.kind = ShapeKind::Circle;
        area.shape.radius = radius;
        area.centre = c.pos;
        std::uint32_t count = 0;
        for (Candidate const& other : candidates)
        {
            if (Contains(area, other.pos, other.size, 0.0f))
                ++count;
        }
        if (best != NO_PLACE)
        {
            Candidate const& b = candidates[best];
            if (count < bestCount)
                continue;
            if (count == bestCount)
            {
                if (c.botTarget != b.botTarget)
                {
                    if (!c.botTarget)
                        continue;
                }
                else if (c.botDistance >= b.botDistance)
                    continue;
            }
        }
        best = i;
        bestCount = count;
    }
    return best;
}
}  // namespace AreaRules

#endif
