/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_AOEVALUES_H
#define PLAYERBOTS_AOEVALUES_H

#include "AiObjectContext.h"
#include "AreaRules.h"
#include "GameObject.h"
#include "Object.h"
#include "Value.h"

class PlayerbotAI;
class SpellInfo;
class Unit;

// The area rule's shape of a spell (CF14a, CF.126 2): its effects as AreaRules::ShapeOf reads them, the radii for the
// caster (its talents); no triggered spell is followed
AreaRules::Shape AreaShapeOf(Unit* caster, SpellInfo const* spellInfo);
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

// The creatures near the bot for the area rows' bystander veto (CF14a, CF.130): the creatures of `possible targets`
// (one grid search), at most once a second per bot, shared by every area row; read only by a row whose count and
// control veto already pass
class AreaBystandersValue : public ObjectGuidListCalculatedValue
{
public:
    AreaBystandersValue(PlayerbotAI* botAI)
        : ObjectGuidListCalculatedValue(botAI, "area bystanders", 1 * IN_MILLISECONDS)
    {
    }

    GuidVector Calculate() override;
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
    HasAreaDebuffValue(PlayerbotAI* botAI) : BoolCalculatedValue(botAI) {}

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
