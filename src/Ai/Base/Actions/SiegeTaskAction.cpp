/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "SiegeTaskAction.h"

#include "BotMotion.h"
#include "Player.h"
#include "Playerbots.h"
#include "PositionValue.h"
#include "SpellMgr.h"
#include "Vehicle.h"

void SiegeTaskAction::GetOff()
{
    if (bot->IsMounted())
        bot->RemoveAurasByType(SPELL_AURA_MOUNTED);

    if (bot->IsInDisallowedMountForm())
        bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);
}

bool SiegeTaskAction::IsEmpty(Creature const* engine) const
{
    return engine && engine->IsAlive() && engine->IsFriendlyTo(bot) && engine->GetVehicleKit() &&
           !engine->GetVehicleKit()->IsVehicleInUse() && !engine->HasUnitFlag(UNIT_FLAG_NOT_SELECTABLE);
}

bool SiegeTaskAction::Board(Creature* engine)
{
    if (!bot->IsWithinDistInMap(engine, INTERACTION_DISTANCE))
        return MoveTo(engine, INTERACTION_DISTANCE / 2);

    GetOff();
    // What an earlier engine shot at would turn this one away from its target
    context->GetValue<PositionMap&>("position")->Get()["bg siege"].Reset();
    engine->HandleSpellClick(bot);
    return bot->GetVehicle() != nullptr;
}

bool SiegeTaskAction::Shoot(GameObject const& building, uint32 shot, std::optional<float> lob)
{
    context->GetValue<PositionMap&>("position")
        ->Get()["bg siege"]
        .Set(building.GetPositionX(), building.GetPositionY(), building.GetPositionZ(), building.GetMapId());
    if (!botAI->CanCastVehicleSpell(shot, nullptr))
        return false;

    SpellInfo const* const info = sSpellMgr->GetSpellInfo(shot);
    if (!lob || !(info->Targets & TARGET_FLAG_DEST_LOCATION))
        return botAI->CastVehicleSpell(shot, nullptr);

    constexpr float speed = 30.0f;
    constexpr float spread = 2.0f;
    Unit& engine = *bot->GetVehicleBase();
    engine.SetFacingTo(engine.GetAngle(&building));
    SpellCastTargets targets;
    targets.SetSrc(engine);
    targets.SetDst(building.GetPositionX() + frand(-spread, spread), building.GetPositionY() + frand(-spread, spread),
                   building.GetPositionZ(), 0.0f, building.GetMapId());
    targets.SetSpeed(speed);
    targets.SetElevation(*lob);
    return (new Spell(&engine, info, TRIGGERED_NONE))->prepare(&targets) == SPELL_CAST_OK;
}

bool SiegeTaskAction::Use(GameObject const& object)
{
    GetOff();
    WorldPacket packet(CMSG_GAMEOBJ_USE);
    packet << object.GetGUID();
    bot->GetSession()->HandleGameObjectUseOpcode(packet);
    return true;
}

// A relic hangs high above the floor, so its own box says who reaches it
bool SiegeTaskAction::Click(GameObject* object, uint32 opens)
{
    if (!object || !object->isSpawned() || object->HasGameObjectFlag(GO_FLAG_NOT_SELECTABLE) ||
        !object->IsWithinDistInMap(bot))
        return false;

    GetOff();
    BotMotion::ForceStop(botAI, *bot);
    Spell* const spell = new Spell(bot, sSpellMgr->GetSpellInfo(opens), TRIGGERED_NONE);
    spell->m_targets.SetGOTarget(object);
    if (spell->prepare(&spell->m_targets) != SPELL_CAST_OK)
        return false;

    botAI->WaitForSpellCast(spell);
    return true;
}
