/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <cmath>
#include <string_view>

#include "CheckMountStateAction.h"
#include "GameObject.h"
#include "Log.h"
#include "MountRules.h"
#include "NewRpgAction.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "SharedDefines.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Steering.h"
#include "TravelLegRules.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"
#include "WorldPacket.h"
#include "WorldSession.h"

// The portal, hearth and class teleport legs of NewRpgTravelAction (split from NewRpgRoute.cpp by concern, pathing
// PA129)
namespace
{
constexpr uint32 HEARTHSTONE_SPELL = 8690;

// The trigger of this entrance the bot stands in, 0 for none: the leg's own, else another one with the same arrival. An
// entrance may have two (PvE development WPE34: Molten Core's window hangs a yard above the floor, out of a walking
// bot's reach; the one below it, for who falls in, holds the ground before the window)
uint32 TriggerStoodIn(Player const* bot, uint32 triggerId, AreaTriggerTeleport const* teleport)
{
    constexpr float SAME_ARRIVAL_YARDS = 1.0f;
    constexpr float NEAR_YARDS = 5.0f;  // from the leg's own trigger: farther off, only that one is looked at
    AreaTrigger const* own = sObjectMgr->GetAreaTrigger(triggerId);
    if (bot->IsInAreaTriggerRadius(own))
        return triggerId;
    if (bot->GetExactDist(own->x, own->y, own->z) > NEAR_YARDS)
        return 0;
    for (auto const& [id, other] : sObjectMgr->GetAllAreaTriggerTeleports())
        if (id != triggerId && other.target_mapId == teleport->target_mapId &&
            std::hypot(other.target_X - teleport->target_X, other.target_Y - teleport->target_Y,
                       other.target_Z - teleport->target_Z) <= SAME_ARRIVAL_YARDS &&
            bot->IsInAreaTriggerRadius(sObjectMgr->GetAreaTrigger(id)))
            return id;
    return 0;
}
}  // namespace

bool NewRpgTravelAction::UsePortal(HeldTrip& data)
{
    uint32 const triggerId = data.trip.legs[data.trip.legIdx].object;
    AreaTrigger const* trigger = sObjectMgr->GetAreaTrigger(triggerId);
    AreaTriggerTeleport const* teleport = sObjectMgr->GetAreaTriggerTeleport(triggerId);
    if (!trigger || !teleport || trigger->map != bot->GetMapId())
        return LegFailed(data, TravelLegs::FailReason::Portal);
    uint32 const stoodIn = TriggerStoodIn(bot, triggerId, teleport);
    if (!stoodIn)
        return MoveFarTo(WorldPosition(trigger->map, trigger->x, trigger->y, trigger->z));

    // What a player's client sends on entering the trigger: the core's own handler checks it and teleports
    WorldPacket packet(CMSG_AREATRIGGER);
    packet << stoodIn;
    packet.rpos(0);
    bot->GetSession()->HandleAreaTriggerOpcode(packet);
    TravelLegs::UsePortalNote(data.trip, data.walkOrderAt);
    return true;
}

// A static portal leg (WT55d): the portal object a player clicks, which stands at the leg's node. Looked up only on
// the ticks the bot stands there (StepLeg's UseObject, until the use is sent); used as a player's client does, and
// the core's own handler checks the use and casts the portal's teleport. An object not usable mounted casts its
// spell untriggered (GameObject::Use), which the core refuses a mounted player (Spell::CheckCast, NOT_MOUNTED, unless
// the spell allows it: spell 45367 of object 187428 does not, PA167): off the mount first, as a client does
bool NewRpgTravelAction::UseStaticPortal(HeldTrip& data)
{
    constexpr float PORTAL_OBJECT_YARDS = 20.0f;  // the object's spawn this far from its node at most
    uint32 const entry = data.trip.legs[data.trip.legIdx].object;
    GameObject* portal = bot->FindNearestGameObject(entry, PORTAL_OBJECT_YARDS);
    if (!portal || !portal->isSpawned())
    {
        // Graph data, not leg code (WT.41): the node names an object the world has not spawned there
        LOG_INFO("playerbots",
                 "[Route] {} static portal: no object {} within {:.0f} yd at map {} ({:.0f}, {:.0f}, {:.0f})",
                 bot->GetName(), entry, PORTAL_OBJECT_YARDS, bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(),
                 bot->GetPositionZ());
        return LegFailed(data, TravelLegs::FailReason::Portal);
    }
    if (!portal->IsWithinDistInMap(bot, portal->GetInteractionDistance()))
        return MoveFarTo(
            WorldPosition(portal->GetMapId(), portal->GetPositionX(), portal->GetPositionY(), portal->GetPositionZ()));

    bool const usableMounted = portal->GetGOInfo()->IsUsableMounted();
    LOG_DEBUG("playerbots", "[Route] {} uses static portal {}: mounted {}, usable mounted {}", bot->GetName(), entry,
              bot->IsMounted() ? 1 : 0, usableMounted ? 1 : 0);
    if (bot->IsMounted() && !usableMounted)
        CheckMountStateAction::Dismount(bot, MountRules::How::Portal);
    if (bot->isMoving() && !Steering::Refuses(botAI))
        bot->StopMoving();
    if (!Steering::Refuses(botAI, Steering::Raw::Turn))
        bot->SetFacingToObject(portal);
    WorldPacket use(CMSG_GAMEOBJ_USE, 8);
    use << portal->GetGUID();
    bot->GetSession()->HandleGameObjectUseOpcode(use);
    TravelLegs::UsePortalNote(data.trip, data.walkOrderAt);
    return true;
}

bool NewRpgTravelAction::UseHearth(HeldTrip& data)
{
    // The cast takes 10 s and a cooling stone is waited for (the route's seconds hold both; the leg's timeout bounds
    // them). The teleport is the stone's own spell: no bot teleport, no sight check
    if (bot->IsNonMeleeSpellCast(false) || bot->GetSpellHistory()->HasCooldown(HEARTHSTONE_SPELL))
        return true;
    char const* refusal = nullptr;
    float castResult = 0.0f;
    if (!CastHearth(refusal, castResult))
    {
        // The world log's row names why (WorldTravel::HearthRefusalWord; cast_failed: the value is the core's result)
        LOG_DEBUG("playerbots", "[Route] {} hearth refused: {} (cast result {:.0f})", bot->GetName(),
                  refusal ? refusal : "?", castResult);
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Trip, "hearth_refused", refusal ? refusal : "?",
                           castResult, {}, data.tripId);
        return LegFailed(data, TravelLegs::FailReason::Hearth);
    }
    return true;
}

bool NewRpgTravelAction::CastTeleport(HeldTrip& data)
{
    // The class teleport leg (PA117g): the leg's object is the spell. Its cast and a cooldown left are in the route's
    // seconds (the leg's timeout bounds them); the spell's own teleport carries the bot: no bot teleport, no sight
    // check
    uint32 const spell = data.trip.legs[data.trip.legIdx].object;
    SpellInfo const* info = sSpellMgr->GetSpellInfo(spell);
    // A cast under way, the spell's cooldown (the route priced it) and the global cooldown of a cast just before are
    // waited for
    if (bot->IsNonMeleeSpellCast(false) || bot->GetSpellHistory()->HasCooldown(spell) ||
        (info && bot->GetSpellHistory()->HasGlobalCooldown(info)))
        return true;
    // On the ground and out of combat, as a player's client does before a cast: off the mount, out of any form
    // (bear, cat, travel, flight), standing still (a cast on the move is the core's refusal, cast_failed). In the air
    // nothing is left: a dismount there would be a fall
    bool const flying = bot->IsFlying() || bot->IsInFlight();
    if (!flying && !bot->IsInCombat() && bot->IsAlive())
    {
        if (bot->IsMounted())
            CheckMountStateAction::Dismount(bot, MountRules::How::Hearth);
        if (bot->HasAuraType(SPELL_AURA_MOD_SHAPESHIFT))
            bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);
        if (bot->isMoving() && !Steering::Refuses(botAI))
            bot->StopMoving();
    }
    TravelLegs::TeleportState state;
    state.alive = bot->IsAlive();
    state.known = info && bot->HasSpell(spell);
    state.inCombat = bot->IsInCombat();
    state.flying = flying;
    state.mounted = bot->IsMounted();
    state.form = bot->HasAuraType(SPELL_AURA_MOD_SHAPESHIFT);
    if (info && info->PowerType < MAX_POWERS)
        state.mana = bot->GetPower(Powers(info->PowerType)) >=
                     static_cast<uint32>(std::max(0, info->CalcPowerCost(bot, info->GetSchoolMask())));
    char const* refusal = TravelLegs::TeleportRefusalWord(state);
    if (std::string_view(refusal) == "cast_failed" && botAI->CastSpell(spell, bot))
        return true;
    // Only for a refusal nothing above explains: the core's own check names it (as CastHearth asks it)
    float castResult = 0.0f;
    if (std::string_view(refusal) == "cast_failed" && info)
    {
        Spell* check = new Spell(bot, info, TRIGGERED_NONE);
        check->m_targets.SetUnitTarget(bot);
        castResult = static_cast<float>(check->CheckCast(true));
        delete check;
    }
    LOG_DEBUG("playerbots", "[Route] {} teleport {} refused: {} (cast result {:.0f})", bot->GetName(), spell, refusal,
              castResult);
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Trip, "teleport_refused", refusal, castResult, {},
                       data.tripId);
    return LegFailed(data, TravelLegs::FailReason::Teleport);
}
