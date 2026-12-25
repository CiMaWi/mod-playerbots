/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_AOEVALUES_H
#define PLAYERBOTS_AOEVALUES_H

#include <array>
#include <cstdint>

#include "AiObjectContext.h"
#include "AreaRules.h"
#include "GameObject.h"
#include "Object.h"
#include "Value.h"

class PlayerbotAI;
class SpellInfo;
class Unit;

// The area rule's shape of a spell (CF14a, CF.126 2): its effects as AreaRules::ShapeOf reads them, the radii for the
// caster (its talents); a spell without an area of its own takes the area of a spell it triggers (CF.172 (2))
AreaRules::Shape AreaShapeOf(Unit* caster, SpellInfo const* spellInfo);

class Player;
class PlayerbotAI;

// A unit's place as the area rules read it
AreaRules::Point AreaPointOf(WorldObject const* object);

// A cast's area at the spell's own centre (CF.169 (1), AreaRules::SpellCentre): the shape of its effects (damageOnly:
// those that damage an enemy) placed where its area effect's target refers; a cone from the bot toward the target or
// the point. A spell that lays a trap: a circle round the bot of the trap's reach or its spell's radius, the larger
// (damageOnly: only when the trap's spell damages). false for a spell with no such area
bool CastAreaOf(Player* bot, SpellInfo const* spellInfo, Unit* target, AreaRules::Point const* point, bool damageOnly,
                AreaRules::Area& area);

// The unit a ground spell aimed at `target` lands on (CF14a, CF.126 4): for the bot's own target the attacker with the
// most attackers round it ("area ground"); a unit another caller names stays the place
Unit* GroundPlaceOf(PlayerbotAI* botAI, SpellInfo const* spellInfo, Unit* target);

// What a cast's area would hit (CF.300): the area CastAreaOf places (a ground spell at a unit: at the place the cast
// lands on, GroundPlaceOf), searched as the core's Spell searches its shape (its enemy check, a chain from unit to
// unit). The pointers live for the call only
struct HeldInArea
{
    AreaRules::Area area;
    bool placed = false;           // an area was placed: the spell has one of the asked sort
    std::array<Unit*, 4> units{};  // alive, under a control damage breaks (CombatTarget::BreakableControl)
    std::uint8_t count = 0;
    bool idle = false;  // it holds an idle creature (AreaRules::Idle)
};
// The one search of the cast gate and the press's trace; the count of held units in the damaging area, at most `cap`
// (at most four). askIdle: also whether an area of any effect on enemies holds an idle creature (KD.7)
std::uint8_t HeldInCastArea(PlayerbotAI* botAI, SpellInfo const* spellInfo, Unit* target, AreaRules::Point const* point,
                            std::uint8_t cap, bool askIdle, HeldInArea& found);
// The spell aims a cone from its caster: the press faces its target (CF.126 2)
bool AreaIsCone(SpellInfo const* spellInfo);

// The ground place of an area spell (CF14a, CF.126 4), qualified by the spell id: the attacker within the spell's range
// with the most attackers within its radius round it (AreaRules::BestGround), at most once a second. The area rule
// and the press (PlayerbotAI::CastSpell's destination) read the same place
class AreaGroundValue : public CalculatedValue<ObjectGuid>, public Qualified
{
public:
    AreaGroundValue(PlayerbotAI* botAI) : CalculatedValue<ObjectGuid>(botAI, "area ground", 1 * IN_MILLISECONDS) {}

    ObjectGuid Calculate() override;
};

// When an area row last counted enough enemies for a spell whose action then asks its present target nothing
// (AreaRules::RowAsksNoTarget), qualified by the spell id; 0 never
class AreaCountedValue : public ManualSetValue<uint32>, public Qualified
{
public:
    AreaCountedValue(PlayerbotAI* botAI) : ManualSetValue<uint32>(botAI, 0, "area counted") {}
};

class AoePositionValue : public CalculatedValue<WorldLocation>
{
public:
    AoePositionValue(PlayerbotAI* botAI) : CalculatedValue<WorldLocation>(botAI, "aoe position") {}

    WorldLocation Calculate() override;
};

class AoeCountValue : public CalculatedValue<uint8>
{
public:
    AoeCountValue(PlayerbotAI* botAI) : CalculatedValue<uint8>(botAI, "aoe count") {}

    uint8 Calculate() override;
};

class HasAreaDebuffValue : public BoolCalculatedValue, public Qualified
{
public:
    HasAreaDebuffValue(PlayerbotAI* botAI) : BoolCalculatedValue(botAI, "has area debuff value") {}

    Unit* GetTarget()
    {
        AiObjectContext* ctx = AiObject::context;

        return ctx->GetValue<Unit*>(qualifier)->Get();
    }
    virtual bool Calculate();
};

class AreaDebuffValue : public CalculatedValue<Aura*>
{
public:
    AreaDebuffValue(PlayerbotAI* botAI) : CalculatedValue<Aura*>(botAI, "area debuff", 1) {}

    Aura* Calculate() override;
};

#endif
