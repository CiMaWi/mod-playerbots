/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the area rule (src/Bot/Engine/AreaRules.h, combat-foundation CF14a, CF.126): the spell's shapes
// from its effects (circle, persistent area, cone and its angles, chain and its jumps, the default); the count round
// the row's own centre, in its radius, less the exclusions, a chain capped at its targets; I-FP10 (no area spell breaks
// a control while the fight has a free enemy), also over random packs against a brute-force geometry; the cast gate
// (KD.7: an attack wakes no idle creature, an escape may) and the row it reads from an event's source; a chain's later
// jumps; the ground place and its ties. Exit code 1 on a failed check.
#include <cmath>
#include <cstdint>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "AreaRules.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
    {
        ++passed;
        return;
    }
    ++failed;
    std::cout << "FAIL: " << what << "\n";
}

bool Near(float a, float b) { return std::fabs(a - b) < 1e-4f; }

using namespace AreaRules;

EffectView Effect(Category category, float radius, std::uint32_t chain = 0, bool persistent = false)
{
    EffectView e;
    e.present = true;
    e.category = category;
    e.radius = radius;
    e.chainTargets = chain;
    e.persistentArea = persistent;
    return e;
}

SpellView Spell(EffectView a, EffectView b = {}, EffectView c = {})
{
    SpellView s;
    s.effects = {a, b, c};
    return s;
}

struct Unit
{
    Point pos;
    float size = 0.0f;
    bool enemy = true;      // in the fight's attackers
    bool excluded = false;  // a strategy's area exclusion
    bool controlled = false;
    float boundary = 0.0f;  // the boundary radius: a cone's near reach
    Creature creature{};    // one that is no enemy of the fight
};

Tally CountIn(Area const& area, std::vector<Unit> const& units)
{
    Tally tally;
    for (Unit const& u : units)
    {
        bool const in = Contains(area, u.pos, u.size, u.boundary);
        if (u.enemy)
            AddEnemy(tally, in, u.excluded, u.controlled);
        else if (in && Idle(u.creature))
            tally.idle = true;
    }
    return tally;
}

Area Circle(Point centre, float radius)
{
    Area area;
    area.shape.kind = ShapeKind::Circle;
    area.shape.radius = radius;
    area.centre = centre;
    return area;
}

void Shapes()
{
    Shape s = ShapeOf(Spell(Effect(Category::Area, 10.0f)));
    Check(s.kind == ShapeKind::Circle && Near(s.radius, 10.0f), "an area effect is a circle of its radius");
    s = ShapeOf(Spell(Effect(Category::Other, 8.0f, 0, true)));
    Check(s.kind == ShapeKind::Circle && Near(s.radius, 8.0f), "a persistent area is a circle");
    s = ShapeOf(Spell(Effect(Category::Area, 8.0f), Effect(Category::Area, 12.0f)));
    Check(s.kind == ShapeKind::Circle && Near(s.radius, 12.0f), "the largest radius of the area effects");
    s = ShapeOf(Spell(Effect(Category::Other, 30.0f)));
    Check(s.kind == ShapeKind::Default && Near(s.radius, DEFAULT_RADIUS), "a radius outside an area: the default");
    s = ShapeOf(Spell(Effect(Category::Other, 0.0f)));
    Check(s.kind == ShapeKind::Default && Near(s.radius, 8.0f), "no shape: 8 yd");
    s = ShapeOf(SpellView{});
    Check(s.kind == ShapeKind::Default, "no effect: the default");

    s = ShapeOf(Spell(Effect(Category::Cone, 10.0f)));
    Check(s.kind == ShapeKind::Cone && Near(s.radius, 10.0f) && Near(s.arc, Radians(60.0f)), "a cone: 60 degrees");
    EffectView wide = Effect(Category::Cone, 8.0f);
    wide.coneDeg = 104.0f;
    s = ShapeOf(Spell(wide));
    Check(s.kind == ShapeKind::Cone && Near(s.arc, Radians(104.0f)), "a cone by its target type");
    SpellView over = Spell(wide);
    over.coneOverrideDeg = 45.0f;
    s = ShapeOf(over);
    Check(Near(s.arc, Radians(45.0f)), "a spell_cone row overrides the angle");
    s = ShapeOf(Spell(Effect(Category::Area, 20.0f), Effect(Category::Cone, 10.0f)));
    Check(s.kind == ShapeKind::Cone && Near(s.radius, 10.0f), "a cone goes before an area");

    SpellView chain = Spell(Effect(Category::Other, 0.0f, 3));
    chain.damageClass = DamageClass::Ranged;
    s = ShapeOf(chain);
    Check(s.kind == ShapeKind::Chain && s.chainTargets == 3 && Near(s.radius, 7.5f), "a ranged chain: 7.5 yd");
    chain.damageClass = DamageClass::Melee;
    Check(Near(ShapeOf(chain).radius, 10.0f), "a melee chain: 10 yd");
    chain.damageClass = DamageClass::Magic;
    Check(Near(ShapeOf(chain).radius, 10.0f), "a magic chain: 10 yd");
    chain.effects[0].chainHeal = true;
    Check(Near(ShapeOf(chain).radius, 12.5f), "a chain heal: 12.5 yd");
    chain.jumpDistance = 15.0f;
    Check(Near(ShapeOf(chain).radius, 15.0f), "a jump distance overrides");
    s = ShapeOf(Spell(Effect(Category::Other, 0.0f, 1)));
    Check(s.kind == ShapeKind::Default, "one chain target is no chain");
    s = ShapeOf(Spell(Effect(Category::Area, 10.0f, 4)));
    Check(s.kind == ShapeKind::Circle, "an area with a target cap stays a circle");

    // CF.246: the chain's edge (Maul with its glyph's second target): 2 targets a chain in the front half, 1 none
    SpellView maul = Spell(Effect(Category::Other, 0.0f, 2));
    maul.damageClass = DamageClass::Melee;
    maul.chainFromCaster = true;
    s = ShapeOf(maul);
    Check(s.kind == ShapeKind::Cone && Near(s.arc, PI) && Near(s.radius, 10.0f) && s.chainTargets == 2,
          "a melee chain of 2: the caster's front half");
    maul.effects[0].chainTargets = 1;
    Check(ShapeOf(maul).kind == ShapeKind::Default, "a melee chain of 1 is none");

    // a melee chain from the caster (Swipe (Cat) 62078: chain 1000, Cleave: chain 2) is the core's front half
    SpellView swipe = Spell(Effect(Category::Other, 0.0f, 1000));
    swipe.damageClass = DamageClass::Melee;
    swipe.chainFromCaster = true;
    s = ShapeOf(swipe);
    Check(s.kind == ShapeKind::Cone && Near(s.radius, 10.0f) && Near(s.arc, PI) && s.chainTargets == 1000,
          "a melee chain from the caster: a half circle of its jump");
    swipe.damageClass = DamageClass::Ranged;
    Check(ShapeOf(swipe).kind == ShapeKind::Cone && Near(ShapeOf(swipe).radius, 7.5f), "a ranged one the same");
    swipe.bouncyChain = true;
    Check(ShapeOf(swipe).kind == ShapeKind::Chain, "a chain bouncing far from the caster stays a chain");
    swipe.bouncyChain = false;
    swipe.damageClass = DamageClass::Magic;
    Check(ShapeOf(swipe).kind == ShapeKind::Chain, "a magic chain from the caster stays a chain");
    swipe.damageClass = DamageClass::Melee;
    swipe.chainFromCaster = false;
    Check(ShapeOf(swipe).kind == ShapeKind::Chain, "a melee chain from its target stays a chain");
}

void CentreChecks()
{
    Point const self{0, 0, 0}, target{20, 0, 0}, ground{30, 5, 0}, totem{3, 3, 0}, pet{-4, 0, 0};
    AreaRules::Centres at{&self, &target, &ground, &totem, &pet};
    Shape circle = ShapeOf(Spell(Effect(Category::Area, 10.0f)));
    Area area;
    struct Case
    {
        spec::Centre centre;
        Point const* expect;
        char const* name;
    };
    for (Case const& c : {Case{spec::Centre::Self, &self, "self"}, Case{spec::Centre::Target, &target, "target"},
                          Case{spec::Centre::Ground, &ground, "ground"}, Case{spec::Centre::Totem, &totem, "totem"},
                          Case{spec::Centre::Pet, &pet, "pet"}})
    {
        bool const ok = Place(circle, c.centre, at, 0.0f, area);
        Check(ok && Near(area.centre.x, c.expect->x) && Near(area.centre.y, c.expect->y),
              std::string("the centre is the row's: ") + c.name);
    }
    AreaRules::Centres none{&self, nullptr, nullptr, nullptr, nullptr};
    Check(!Place(circle, spec::Centre::Target, none, 0.0f, area), "no target: no area");
    Check(!Place(circle, spec::Centre::Totem, none, 0.0f, area), "no fire totem: no area");
    Check(!Place(circle, spec::Centre::Pet, none, 0.0f, area), "no pet: no area");
    Shape cone = ShapeOf(Spell(Effect(Category::Cone, 10.0f)));
    Check(Place(cone, spec::Centre::Target, at, 0.5f, area) && Near(area.centre.x, 0.0f) && Near(area.facing, 0.5f),
          "a cone's apex is the bot, turned as given");
}

void Counts()
{
    // radius 8/10/15 round a centre, with the units' bodies
    std::vector<Unit> ring = {{{7, 0, 0}}, {{9, 0, 0}}, {{0, 12, 0}}, {{-14, 0, 0}}, {{0, -9.2f, 0}, 1.5f}};
    Check(CountIn(Circle({0, 0, 0}, 8.0f), ring).hits == 2, "radius 8: 7 yd and 9.2 yd with a 1.5 yd body");
    Check(CountIn(Circle({0, 0, 0}, 10.0f), ring).hits == 3, "radius 10");
    Check(CountIn(Circle({0, 0, 0}, 15.0f), ring).hits == 5, "radius 15");
    std::vector<Unit> high = {{{3, 0, 12}}};
    Check(CountIn(Circle({0, 0, 0}, 10.0f), high).hits == 0, "the distance is 3d");

    // an off-centre pack: four at (30,0) within 3 yd; the target at its edge (25,0)
    std::vector<Unit> pack = {{{25, 0, 0}}, {{30, 0, 0}}, {{32, 2, 0}}, {{31, -3, 0}}, {{34, 0, 0}}};
    Check(CountIn(Circle({31, 0, 0}, 4.0f), pack).hits == 4, "an off-centre pack counts at its own centre");
    Check(CountIn(Circle({25, 0, 0}, 4.0f), pack).hits < 3, "but not at its edge's target");

    pack[1].excluded = true;
    Check(CountIn(Circle({31, 0, 0}, 4.0f), pack).hits == 3, "an excluded enemy does not count");
    pack[1].excluded = false;
    pack[2].enemy = false;
    Tally t = CountIn(Circle({31, 0, 0}, 4.0f), pack);
    Check(t.hits == 3 && t.idle, "a bystander does not count, it marks the shape");

    // a cone of 60 degrees facing +x
    Area cone;
    cone.shape = ShapeOf(Spell(Effect(Category::Cone, 10.0f)));
    cone.facing = 0.0f;
    std::vector<Unit> fan = {{{8, 0, 0}}, {{6, 3, 0}}, {{6, 4, 0}}, {{-5, 0, 0}}, {{0, 8, 0}}, {{12, 0, 0}}};
    Check(CountIn(cone, fan).hits == 2, "a 60 degree cone: ahead and 26 degrees off; not 34, behind, aside or beyond");
    cone.shape.arc = Radians(104.0f);
    Check(CountIn(cone, fan).hits == 3, "a 104 degree cone takes 34 degrees off");
    cone.facing = PI;
    Check(CountIn(cone, fan).hits == 1, "turned around it takes the one behind");
    cone.facing = 2.0f * PI;
    cone.shape.arc = Radians(60.0f);
    Check(CountIn(cone, fan).hits == 2, "a facing past a full turn wraps");
    cone.facing = -PI + 0.1f;
    Check(CountIn(cone, fan).hits == 1, "a facing across the seam takes the one behind");

    // a chain caps its count
    Shape chain = ShapeOf(Spell(Effect(Category::Other, 0.0f, 3)));
    Tally five;
    five.hits = 5;
    Check(Counted(chain, five.hits) == 3 && Enough(chain, five, 3), "a chain counts at most its targets");
    Check(!Enough(chain, five, 4) && !CanReach(chain, 4), "a row above its chain's targets never fires");
    Shape circle = ShapeOf(Spell(Effect(Category::Area, 10.0f)));
    Check(Counted(circle, 5) == 5 && Enough(circle, five, 4), "a circle has no cap");

    // a melee chain from the caster: the bot's front half within 10 yd, capped at its targets
    SpellView cleave = Spell(Effect(Category::Other, 0.0f, 2));
    cleave.damageClass = DamageClass::Melee;
    cleave.chainFromCaster = true;
    Point const self{0, 0, 0}, target{3, 0, 0};
    AreaRules::Centres at{&self, &target, nullptr, nullptr, nullptr};
    Area half;
    Check(Place(ShapeOf(cleave), spec::Centre::Target, at, 0.0f, half) && Near(half.centre.x, 0.0f),
          "a chain from the caster starts at the bot");
    std::vector<Unit> round = {{{3, 0, 0}}, {{1, 8, 0}}, {{-4, 0, 0}}, {{-0.5f, -6, 0}}, {{11.5f, 0, 0}}};
    Tally const halfTally = CountIn(half, round);
    Check(halfTally.hits == 2, "the front half: ahead and 83 degrees off; not behind, 95 degrees off or beyond 10 yd");
    Check(Counted(half.shape, 3) == 2 && !CanReach(half.shape, 3), "the half circle keeps its chain's cap");
    half.shape = ShapeOf(Spell(Effect(Category::Cone, 10.0f)));
    Check(Counted(half.shape, 5) == 5 && CanReach(half.shape, 5), "a cone of the data has no cap");
}

// CF.169 (1): the spell's own centre from its area target's reference (and the target setting its source or
// destination), placed by Place; the gate's decision from the scan's held and free bits
struct CentreCase
{
    Reference area;
    Reference place;
    spec::Centre want;
    char const* what;
};

constexpr CentreCase CENTRE_CASES[] = {
    {Reference::Src, Reference::Caster, spec::Centre::Self, "a source area at the caster: self"},
    {Reference::Src, Reference::None, spec::Centre::Self, "a source area alone: self"},
    {Reference::Caster, Reference::None, spec::Centre::Self, "an area of the caster: self"},
    {Reference::Target, Reference::None, spec::Centre::Target, "a target chain: the target"},
    {Reference::Last, Reference::None, spec::Centre::Target, "a chain's last: the target"},
    {Reference::Dest, Reference::Dest, spec::Centre::Ground, "a dest area at the point: ground"},
    {Reference::Dest, Reference::None, spec::Centre::Ground, "a dest area alone: the point"},
    {Reference::Dest, Reference::Target, spec::Centre::Target, "a dest area at the target"},
    {Reference::Dest, Reference::Caster, spec::Centre::Self, "a dest area at the caster: self"},
};

// The centre cases a rule (SpellCentre, or a mutant of it) gets wrong
template <class Centre>
int CentreFails(Centre centre, bool report)
{
    int fails = 0;
    for (CentreCase const& c : CENTRE_CASES)
        if (centre(c.area, c.place) != c.want)
        {
            ++fails;
            if (report)
                Check(false, c.what);
        }
    return fails;
}

void SpellCentres()
{
    Check(CentreFails(SpellCentre, true) == 0, "the spell's centre by its reference (9 cases)");

    Point const self{0, 0, 0}, target{20, 0, 0}, ground{30, 5, 0};
    AreaRules::Centres at{&self, &target, &ground, nullptr, nullptr};
    Area area;
    Shape circle = ShapeOf(Spell(Effect(Category::Area, 10.0f)));
    Check(Place(circle, SpellCentre(Reference::Src, Reference::Caster), at, 0.0f, area) && Near(area.centre.x, 0.0f),
          "a caster circle round the bot");
    Check(Contains(area, {8, 0, 0}, 0.5f, 0.0f) && !Contains(area, {20, 0, 0}, 0.5f, 0.0f),
          "the caster circle holds its 10 yd");
    Shape cone = ShapeOf(Spell(Effect(Category::Cone, 10.0f)));
    Check(Place(cone, SpellCentre(Reference::Caster, Reference::None), at, 0.0f, area) && Near(area.centre.x, 0.0f) &&
              Contains(area, {8, 1, 0}, 0.5f, 0.0f) && !Contains(area, {-8, 0, 0}, 0.5f, 0.0f),
          "a cone from the bot toward the target: the front, not the back");
    EffectView chainEffect = Effect(Category::Other, 0.0f);
    chainEffect.chainTargets = 3;
    Shape chain = ShapeOf(Spell(chainEffect));
    Check(Place(chain, SpellCentre(Reference::Target, Reference::None), at, 0.0f, area) && Near(area.centre.x, 20.0f) &&
              Contains(area, {28, 0, 0}, 0.5f, 0.0f) && !Contains(area, {0, 0, 0}, 0.5f, 0.0f),
          "a target chain round the target");
    Check(Place(circle, SpellCentre(Reference::Dest, Reference::Dest), at, 0.0f, area) && Near(area.centre.x, 30.0f) &&
              Near(area.centre.y, 5.0f),
          "a dest circle at the point");

    // CF.302 (1): the gate's verdict, the control veto over what its search found and the free bit
    Tally held;
    AddEnemy(held, true, false, true);
    Tally loose;
    AddEnemy(loose, true, false, false);
    Check(BreaksControl(held, true) && !BreaksControl(held, false) && !BreaksControl(loose, true),
          "the gate's verdict: a held unit found while a free enemy lives; none with every enemy held or nothing held");

    // CF14c4's mutant: a dest area without a place at the bot
    Check(CentreFails(
              [](Reference area, Reference place)
              {
                  return area == Reference::Dest && place == Reference::None ? spec::Centre::Self
                                                                             : SpellCentre(area, place);
              },
              false) > 0,
          "mutant refused: SpellCentre with a dest area alone at the bot");
}

// CF.172 (1): a cone holds a unit within its near reach whatever the angle (the core's IsWithinBoundaryRadius:
// centre to centre, under the larger of the unit's boundary radius and 2 yd)
int ConeNearFails(bool (*contains)(Area const&, Point const&, float, float), bool report)
{
    Area cone = Circle({0, 0, 0}, 10.0f);
    cone.shape.kind = ShapeKind::Cone;
    cone.shape.arc = Radians(60.0f);
    struct Case
    {
        Point pos;
        float boundary;
        bool in;
        char const* what;
    };
    Case const cases[] = {
        {{-1.9f, 0, 0}, 0.5f, true, "behind the bot inside 2 yd"},
        {{-2.1f, 0, 0}, 0.5f, false, "behind the bot outside 2 yd"},
        {{0, 1.9f, 0}, 0.0f, true, "beside the bot inside 2 yd, no boundary radius"},
        {{-2.0f, 0, 0}, 0.5f, false, "on the ring itself (the core's strict test)"},
        {{-4.0f, 0, 0}, 5.0f, true, "a large unit behind the bot inside its boundary radius"},
        {{-6.0f, 0, 0}, 5.0f, false, "a large unit behind the bot outside its boundary radius"},
        {{8.0f, 1, 0}, 0.5f, true, "in front within the angle"},
        {{0, 8.0f, 0}, 5.0f, false, "beside the bot outside both"},
    };
    int fails = 0;
    for (Case const& c : cases)
    {
        if (contains(cone, c.pos, 0.5f, c.boundary) == c.in)
            continue;
        ++fails;
        if (report)
            Check(false, std::string("cone near ring: ") + c.what);
    }
    Area circle = Circle({0, 0, 0}, 10.0f);
    if (contains(circle, {-11.0f, 0, 0}, 0.5f, 5.0f))
    {
        ++fails;
        if (report)
            Check(false, "cone near ring: a circle keeps its reach");
    }
    return fails;
}

void ConeNear()
{
    Check(ConeNearFails(Contains, true) == 0, "a cone's near ring (9 cases)");
    // mutants: the angle alone (CF14c4's reading); the near reach without the unit's boundary radius
    Check(ConeNearFails(
              [](Area const& area, Point const& p, float size, float)
              {
                  float const dx = p.x - area.centre.x, dy = p.y - area.centre.y;
                  float off = std::atan2(dy, dx) - area.facing;
                  return std::sqrt(dx * dx + dy * dy) <= area.shape.radius + size &&
                         (area.shape.kind != ShapeKind::Cone || std::fabs(off) <= area.shape.arc / 2.0f);
              },
              false) > 0,
          "mutant refused: a cone by its angle alone");
    Check(ConeNearFails([](Area const& area, Point const& p, float size, float)
                        { return Contains(area, p, size, 0.0f); }, false) > 0,
          "mutant refused: the near reach without the unit's boundary radius");
}

spec::Row const* NoRow() { return nullptr; }

void Gate()
{
    // a Whirlwind's circle round the bot, its target in reach and one creature 6 yd behind it
    Area const area = Circle({0, 0, 0}, 8.0f);
    auto refuses = [&](Point place, Creature creature, spec::Row const* row, bool freeEnemy = true)
    {
        std::vector<Unit> units = {{{3, 0, 0}}, {place, 0.0f, false, false, false, 0.0f, creature}};
        return GateRefuses(CountIn(area, units), freeEnemy, [row]() { return row; });
    };
    Point const near{-6, 0, 0};
    spec::Row const spender = spec::Spender("whirlwind");
    Check(refuses(near, {}, &spender), "KD.7: an attack beside an idle creature is refused");
    Check(refuses(near, {}, &spender, false), "also with no free enemy");
    Check(refuses(near, {}, nullptr), "a cast from no table row is an attack");
    Check(!refuses({-12, 0, 0}, {}, &spender), "an idle creature outside the area refuses nothing");
    Creature fighting;
    fighting.inCombat = true;
    Check(!refuses(near, fighting, &spender), "a creature in combat is no idle one, whoever it fights");
    Creature critter;
    critter.critter = true;
    Check(!refuses(near, critter, &spender), "a critter refuses nothing");
    Creature dead;
    dead.alive = false;
    Check(!refuses(near, dead, &spender), "nor a dead creature");
    Creature own;
    own.ownTarget = true;
    Check(!refuses(near, own, &spender), "nor the cast's own target: a pull");

    spec::Row const nova = spec::MoveTool("frost nova", spec::Purpose::Escape);
    spec::Row const freed = spec::MoveTool("frost nova", spec::Purpose::Free);
    spec::Row const closing = spec::MoveTool("shockwave", spec::Purpose::Close);
    spec::Row const defence = spec::Defensive("psychic scream", spec::HealthTier::Low);
    spec::Row const control = spec::Control("psychic scream", spec::ControlUse::Relieve);
    spec::Row const upkeep = spec::Renewal("thunder clap", spec::Subject::Target);
    spec::Row const wave = spec::Aoe("blast wave", spec::Centre::Self, 2);
    spec::Row const waveAway = spec::MoveTool("blast wave", spec::Purpose::Escape);
    Check(!refuses(near, {}, &nova) && !refuses(near, {}, &freed), "KD.7: an escape row may wake it");
    Check(!refuses(near, {}, &defence) && !refuses(near, {}, &control), "so may a defence and a control row");
    Check(refuses(near, {}, &closing), "a tool that closes in is an attack");
    Check(refuses(near, {}, &upkeep) && refuses(near, {}, &wave), "an upkeep and an area row are attacks");
    Check(!refuses(near, {}, &waveAway), "by the row, not the spell");

    Tally held;
    held.controlled = true;
    Check(GateRefuses(held, true, [&]() { return &nova; }), "an escape breaks no control beside a free enemy");
    Check(!GateRefuses(held, false, NoRow), "every enemy held: the cast may break one");

    std::string_view strategy;
    std::size_t index = 0;
    Check(spec::ParseRowSource("frost pve#12 frost nova", strategy, index) && strategy == "frost pve" && index == 12,
          "a row's source gives its strategy and index");
    Check(spec::ParseRowSource("fury#3", strategy, index) && strategy == "fury" && index == 3, "before it is resolved");
    Check(!spec::ParseRowSource("enemy out of melee", strategy, index) && !spec::ParseRowSource("", strategy, index) &&
              !spec::ParseRowSource("#3 x", strategy, index) && !spec::ParseRowSource("fury# x", strategy, index),
          "another source is no row's");
}

void Chains()
{
    SpellView bolt = Spell(Effect(Category::Other, 0.0f, 3));
    Shape const chain = ShapeOf(bolt);
    Check(chain.kind == ShapeKind::Chain && chain.bounces && Near(SearchRadius(chain), 20.0f),
          "Chain Lightning looks two jumps round its target");
    SpellView shot = bolt;
    shot.damageClass = DamageClass::Ranged;
    Check(!ShapeOf(shot).bounces && Near(SearchRadius(ShapeOf(shot)), JUMP_RANGED), "Multi-Shot looks one jump");
    Check(Near(SearchRadius(Circle({0, 0, 0}, 8.0f).shape), 8.0f), "a circle looks its radius");

    auto sees = [](Link const*, Link const*) { return true; };
    // three in a line behind the target, 9 yd apart: the chain of three reaches the second, not the third
    std::vector<Link> line = {{{27, 0, 0}}, {{9, 0, 0}}, {{18, 0, 0}}};
    WalkChain(chain, {}, line, sees);
    Check(line[1].hit && line[2].hit && !line[0].hit, "three in a line: the chain goes on from unit to unit");
    // the nearest goes first: one aside takes a jump from the line
    std::vector<Link> aside = {{{9, 0, 0}}, {{18, 0, 0}}, {{0, 5, 0}}};
    WalkChain(chain, {}, aside, sees);
    Check(aside[2].hit && !aside[1].hit, "the nearest unit is the next one");
    std::vector<Link> gap = {{{11, 0, 0}}, {{18, 0, 0}}};
    WalkChain(chain, {}, gap, sees);
    Check(!gap[0].hit && !gap[1].hit, "out of one jump the chain ends");
    gap[0].size = 1.5f;
    WalkChain(chain, {}, gap, sees);
    Check(gap[0].hit && gap[1].hit, "a body counts to the jump");
    std::vector<Link> wall = {{{5, 0, 0}}, {{-6, 0, 0}}};
    WalkChain(chain, {}, wall, [&](Link const* from, Link const* to) { return from || to != &wall[0]; });
    Check(!wall[0].hit && wall[1].hit, "no jump to a unit out of sight");
}

void Vetoes()
{
    Area area = Circle({30, 0, 0}, 8.0f);
    Shape const& shape = area.shape;
    std::vector<Unit> pack = {{{28, 0, 0}}, {{30, 0, 0}}, {{32, 0, 0}}, {{30, 3, 0}}};
    Check(Live(shape, CountIn(area, pack), 3, true), "a pack of four is live");
    Check(!Live(shape, CountIn(area, pack), 5, true), "four is short of five");

    pack[3].controlled = true;
    Tally t = CountIn(area, pack);
    Check(t.controlled && !Live(shape, t, 3, true), "I-FP10: a control in the shape while a free enemy lives");
    Check(Live(shape, t, 3, false), "every enemy under a control: the area may break one");
    pack[3].pos = {50, 0, 0};
    Check(Live(shape, CountIn(area, pack), 3, true), "a control outside the shape vetoes nothing");
    pack[3].pos = {30, 3, 0};
    pack[3].excluded = true;
    Check(!Live(shape, CountIn(area, pack), 3, true), "an excluded unit under a control still vetoes");
    pack[3] = Unit{{30, 3, 0}};

    std::vector<Unit> withIdle = pack;
    withIdle.push_back(Unit{{35, 0, 0}, 0.0f, false});
    Check(Live(shape, CountIn(area, withIdle), 3, true), "an idle creature is the cast gate's, not the row's");
    Check(!Live(shape,
                CountIn(area,
                        {Unit{{35, 0, 0}, 0.0f, false}, Unit{{36, 0, 0}, 0.0f, false}, Unit{{34, 0, 0}, 0.0f, false}}),
                3, true),
          "bystanders are no count");

    // I-FP10 over random packs, against a brute-force geometry: a live area never holds a control (with a free
    // enemy), and an attack the gate passes no bystander either; it counts exactly the free enemies within radius +
    // body
    std::uint32_t seed = 12345;
    auto next = [&seed]()
    {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<float>((seed >> 8) & 0xFFFF) / 65535.0f;
    };
    int lives = 0;
    int vetoed = 0;
    for (int round = 0; round < 4000; ++round)
    {
        Area a = Circle({next() * 20.0f, next() * 20.0f, 0.0f}, 5.0f + next() * 10.0f);
        if (round % 3 == 0)
        {
            a.shape.kind = ShapeKind::Cone;
            a.shape.arc = Radians(60.0f + next() * 44.0f);
            a.facing = next() * 2.0f * PI - PI;
        }
        std::vector<Unit> units;
        int const n = 1 + static_cast<int>(next() * 8.0f);
        for (int i = 0; i < n; ++i)
        {
            Unit u{{next() * 40.0f - 10.0f, next() * 40.0f - 10.0f, next() * 4.0f}, next() * 1.5f};
            u.boundary = next() * 3.0f;
            u.enemy = next() > 0.15f;
            u.excluded = next() > 0.9f;
            u.controlled = u.enemy && next() > 0.85f;
            units.push_back(u);
        }
        bool const freeEnemy = next() > 0.3f;
        std::uint32_t const need = 1 + static_cast<std::uint32_t>(next() * 3.0f);
        Tally const counted = CountIn(a, units);
        bool const live = Live(a.shape, counted, need, freeEnemy) && !GateRefuses(counted, freeEnemy, NoRow);

        std::uint32_t hits = 0;
        bool bad = false;
        for (Unit const& u : units)
        {
            float const dx = u.pos.x - a.centre.x, dy = u.pos.y - a.centre.y, dz = u.pos.z - a.centre.z;
            float const dist = std::sqrt(dx * dx + dy * dy + dz * dz);
            bool in = dist <= a.shape.radius + u.size;
            if (in && a.shape.kind == ShapeKind::Cone && dist >= std::max(u.boundary, 2.0f))
            {
                float const cosOff = (dx * std::cos(a.facing) + dy * std::sin(a.facing)) / std::sqrt(dx * dx + dy * dy);
                in = cosOff >= std::cos(a.shape.arc / 2.0f) - 1e-5f;
            }
            if (!in)
                continue;
            if (!u.enemy || (u.controlled && freeEnemy))
                bad = true;
            if (u.enemy && !u.excluded)
                ++hits;
        }
        bool const expect = !bad && hits >= need;
        if (live != expect)
        {
            Check(false, "random pack " + std::to_string(round) + " disagrees with the brute force");
            break;
        }
        lives += live ? 1 : 0;
        vetoed += bad && hits >= need ? 1 : 0;
    }
    Check(lives > 100 && vetoed > 100, "the random packs cover live and vetoed areas");
}

void Ground()
{
    // a group of three round (20,0), a pair round (0,10), a lone one at (5,0) which is the bot's target
    std::vector<Candidate> c = {{{20, 0, 0}, 0.0f, true, false, 20.0f},  {{22, 1, 0}, 0.0f, true, false, 22.0f},
                                {{19, -2, 0}, 0.0f, true, false, 19.1f}, {{0, 10, 0}, 0.0f, true, false, 10.0f},
                                {{1, 12, 0}, 0.0f, true, false, 12.0f},  {{5, 0, 0}, 0.0f, true, true, 5.0f}};
    std::size_t best = BestGround(c, 5.0f);
    Check(best <= 2, "the densest group's attacker is the place");
    Check(best == 2, "ties: the nearest of the group's three to the bot (each holds all three)");
    c[2].pos = {25, -2, 0};
    c[2].botDistance = 25.1f;
    Check(BestGround(c, 5.0f) == 1, "the one holding all three, not the edges");
    c[0].inRange = c[1].inRange = c[2].inRange = false;
    Check(BestGround(c, 5.0f) == 3, "out of the spell's range no place; then the pair, its nearer one");
    c[4].botTarget = true;
    Check(BestGround(c, 5.0f) == 4, "a tie goes to the bot's target before the nearest");
    for (Candidate& x : c)
        x.inRange = false;
    Check(BestGround(c, 5.0f) == NO_PLACE, "none in range: no place");
    Check(BestGround(std::vector<Candidate>{}, 5.0f) == NO_PLACE, "no attacker: no place");
    std::vector<Candidate> bodies = {{{0, 0, 0}, 0.0f, true, false, 1.0f}, {{6, 0, 0}, 1.5f, true, false, 2.0f}};
    Check(BestGround(bodies, 5.0f) == 0, "a body within reach counts; the nearer of two equals");
}
}  // namespace

// KE3c: which area rows free their action from the present target, by the spell's facts
void CountedRows()
{
    auto const asks = [](bool selfCentre, ShapeKind kind, bool leavesAura, bool ownCooldown)
    { return !RowAsksNoTarget(selfCentre, kind, leavesAura, ownCooldown); };
    Check(!asks(true, ShapeKind::Circle, true, true), "a taunt or thunder clap round the bot asks no target");
    Check(!asks(true, ShapeKind::Circle, false, false), "swipe: no aura to repeat, no target asked");
    Check(!asks(true, ShapeKind::Circle, false, true), "a strike round the bot with a cooldown");
    Check(asks(true, ShapeKind::Circle, true, false), "a debuff shout without a cooldown keeps the target's aura");
    Check(asks(true, ShapeKind::Cone, false, true), "a cone is aimed at the target");
    Check(asks(true, ShapeKind::Default, false, true), "no area in the spell's data");
    Check(asks(false, ShapeKind::Circle, false, true), "an area at another place");
}

void OutsidePresses()
{
    Check(AreaRules::MayWake(&AreaRules::ESCAPE_PRESS_ROW),
          "an escape pressed outside the tables may wake an idle one");
}

int main()
{
    OutsidePresses();
    Shapes();
    CentreChecks();
    SpellCentres();
    ConeNear();
    Counts();
    Vetoes();
    Gate();
    Chains();
    Ground();
    CountedRows();
    std::cout << "area-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
