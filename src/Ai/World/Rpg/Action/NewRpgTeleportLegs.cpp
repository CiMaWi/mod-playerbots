/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <cmath>
#include <list>
#include <string_view>

#include "BotMotion.h"
#include "CheckMountStateAction.h"
#include "GameObject.h"
#include "Group.h"
#include "GroupPurposeMgr.h"
#include "GroupPurposeRules.h"
#include "Log.h"
#include "Map.h"
#include "MapMgr.h"
#include "MountRules.h"
#include "NaturalTurn.h"
#include "NewRpgAction.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "RouteService.h"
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

// The gate the bot's own class teleport opened, beside it (the core puts it within the spell's 3 yd); the core keeps no
// list of it for its owner, and another death knight's may stand by
GameObject* OwnGate(Player* bot, uint32 entry)
{
    constexpr float GATE_YARDS = 15.0f;
    std::list<GameObject*> gates;
    bot->GetGameObjectListWithEntryInGrid(gates, entry, GATE_YARDS);
    for (GameObject* gate : gates)
        if (gate->GetOwnerGUID() == bot->GetGUID() && gate->isSpawned())
            return gate;
    return nullptr;
}

// A rune still fills: a teleport paid in runes (Death Gate) waits for them, at most 10 s out of a fight
bool RunesFill(Player const* bot, SpellInfo const* info)
{
    if (!info || info->PowerType != POWER_RUNE || bot->getClass() != CLASS_DEATH_KNIGHT)
        return false;
    for (uint8 rune = 0; rune < MAX_RUNES; ++rune)
        if (bot->GetRuneCooldown(rune))
            return true;
    return false;
}
}  // namespace

void NewRpgTravelAction::ClickObject(GameObject* object)
{
    bool const usableMounted = object->GetGOInfo()->IsUsableMounted();
    LOG_DEBUG("playerbots", "[Route] {} clicks object {}: mounted {}, usable mounted {}", bot->GetName(),
              object->GetEntry(), bot->IsMounted() ? 1 : 0, usableMounted ? 1 : 0);
    if (bot->IsMounted() && !usableMounted)
        CheckMountStateAction::Dismount(bot, MountRules::How::Portal);
    if (bot->isMoving())
        BotMotion::Stop(botAI, *bot);
    if (!Steering::Refuses(botAI, Steering::Raw::Turn))
        botAI->Face(TurnGoal::At(object), TurnSnapSite::UseObject);
    WorldPacket use(CMSG_GAMEOBJ_USE, 8);
    use << object->GetGUID();
    bot->GetSession()->HandleGameObjectUseOpcode(use);
}

// Dungeons-4 WJ16b: the passing refusals the rules name are the core's
static_assert(GroupPurposeRules::DOOR_MAX_PLAYERS == Map::CANNOT_ENTER_MAX_PLAYERS &&
              GroupPurposeRules::DOOR_ZONE_IN_COMBAT == Map::CANNOT_ENTER_ZONE_IN_COMBAT &&
              GroupPurposeRules::DOOR_WORDS.size() == Map::CANNOT_ENTER_UNSPECIFIED_REASON + 1);

bool NewRpgTravelAction::UsePortal(HeldTrip& data)
{
    uint32 const triggerId = data.trip.legs[data.trip.legIdx].object;
    AreaTrigger const* trigger = sObjectMgr->GetAreaTrigger(triggerId);
    AreaTriggerTeleport const* to = sObjectMgr->GetAreaTriggerTeleport(triggerId);
    if (!trigger || !to || trigger->map != bot->GetMapId())
        return LegFailed(data, TravelLegs::FailReason::Portal);
    uint32 const stoodIn = TriggerStoodIn(bot, triggerId, to);
    if (!stoodIn)
        return MoveFarTo(WorldPosition(trigger->map, trigger->x, trigger->y, trigger->z));

    // What a player's client sends on entering the trigger: the core's own handler checks it and teleports
    WorldPacket packet(CMSG_AREATRIGGER);
    packet << stoodIn;
    packet.rpos(0);
    bot->GetSession()->HandleAreaTriggerOpcode(packet);
    // Dungeons-4 WJ16b: a bot still here after a trigger to another map asks the core why, once
    if (bot->IsInWorld() && bot->GetMapId() == trigger->map && !bot->IsBeingTeleportedFar() &&
        to->target_mapId != trigger->map)
        if (Map::EnterState const state = sMapMgr->PlayerCannotEnter(to->target_mapId, bot, false))
            return DoorRefused(data, to->target_mapId, state);
    TravelLegs::UsePortalNote(data.trip, [&] { WalkWatch::Drop(data.walkWatch); });
    return true;
}

// Dungeons-4 WJ16b: one row names the refusal. A passing one is asked again; a lasting one fails the leg at once,
// and a set-out party's member tells its purpose
bool NewRpgTravelAction::DoorRefused(HeldTrip& data, uint32 targetMap, uint8 state)
{
    bool const passing = GroupPurposeRules::DoorPassing(state);
    if (!passing || !data.trip.doorAskMs)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Trip, "portal_refused",
                           GroupPurposeRules::DoorWord(state).data(), static_cast<float>(targetMap), {}, data.tripId);
    if (passing)
    {
        TravelLegs::DoorWaits(data.trip, getMSTime());
        WalkWatch::Drop(data.walkWatch);
        return true;
    }

    std::optional<GroupPurposeMgr::ViewEntry> const purpose = GroupPurposeMgr::Instance().PurposeOf(bot);
    Group const* group = bot->GetGroup();
    if (group && purpose && purpose->kind == GroupPurposeRules::Kind::Dungeon &&
        purpose->step == GroupPurposeRules::SET_OUT_STEP)
        GroupPurposeMgr::Instance().QueueDoorRefused(group->GetGUID().GetCounter(), bot->GetGUID().GetCounter());
    return LegFailed(data, TravelLegs::FailReason::PortalRefused);
}

// A static portal leg (WT55d): the portal object a player clicks, which stands at the leg's node. Looked up only on
// the ticks the bot stands there (StepLeg's UseObject, until the use is sent); used as a player's client does, and
// the core's own handler checks the use and casts the portal's teleport. An object not usable mounted casts its
// spell untriggered (GameObject::Use), which the core refuses a mounted player (Spell::CheckCast, NOT_MOUNTED, unless
// the spell allows it: spell 45367 of object 187428 does not, PA167): off the mount first, as a client does
bool NewRpgTravelAction::UseStaticPortal(HeldTrip& data)
{
    constexpr float PORTAL_OBJECT_YARDS = 20.0f;  // the object's spawn this far from its node at most
    constexpr float PAD_YARDS = 1.5f;             // a pad carries within 3 yd of its middle
    uint32 const entry = data.trip.legs[data.trip.legIdx].object;
    GameObject* portal = bot->FindNearestGameObject(entry, PORTAL_OBJECT_YARDS);
    if (!portal || !portal->isSpawned())
    {
        // A pad carried the bot between two ticks of its walk onto it
        TravelRoute::Leg const& leg = data.trip.legs[data.trip.legIdx];
        if (TravelLegs::AtPortalExit(leg,
                                     {bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()}))
        {
            TravelLegs::UsePortalNote(data.trip, [&] { WalkWatch::Drop(data.walkWatch); });
            return true;
        }
        // Graph data, not leg code (WT.41): the node names an object the world has not spawned there
        LOG_INFO("playerbots",
                 "[Route] {} static portal: no object {} within {:.0f} yd at map {} ({:.0f}, {:.0f}, {:.0f})",
                 bot->GetName(), entry, PORTAL_OBJECT_YARDS, bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(),
                 bot->GetPositionZ());
        return LegFailed(data, TravelLegs::FailReason::Portal);
    }
    // A pad (Ebon Hold's two, KD4a) casts nothing when clicked: it carries whoever stands on it, so the bot walks onto
    // it
    bool const pad = portal->GetGoType() == GAMEOBJECT_TYPE_BUTTON;
    if (pad ? bot->GetExactDist2d(portal) > PAD_YARDS
            : !portal->IsWithinDistInMap(bot, portal->GetInteractionDistance()))
        return MoveFarTo(
            WorldPosition(portal->GetMapId(), portal->GetPositionX(), portal->GetPositionY(), portal->GetPositionZ()));

    if (!pad)
        ClickObject(portal);
    TravelLegs::UsePortalNote(data.trip, [&] { WalkWatch::Drop(data.walkWatch); });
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
    // seconds (the leg's timeout bounds them); the spell's own teleport carries the bot, or the gate it opened (KD4a):
    // no bot teleport, no sight check
    uint32 const spell = data.trip.legs[data.trip.legIdx].object;
    SpellInfo const* info = sSpellMgr->GetSpellInfo(spell);
    // A cast under way, the spell's cooldown (the route priced it), the global cooldown of a cast just before and runes
    // still filling are waited for
    bool const casting = bot->IsNonMeleeSpellCast(false);
    uint32 const gateEntry = casting ? 0 : TravelRoute::TeleportGate(spell);
    GameObject* gate = gateEntry ? OwnGate(bot, gateEntry) : nullptr;
    bool const ready = !bot->GetSpellHistory()->HasCooldown(spell) &&
                       !(info && bot->GetSpellHistory()->HasGlobalCooldown(info)) &&
                       (bot->IsInCombat() || !RunesFill(bot, info));
    switch (TravelLegs::NextTeleportStep(casting, gate != nullptr, ready))
    {
        case TravelLegs::TeleportStep::Wait:
            return true;
        case TravelLegs::TeleportStep::UseGate:
            if (!gate->IsWithinDistInMap(bot, gate->GetInteractionDistance()))
                return MoveFarTo(
                    WorldPosition(gate->GetMapId(), gate->GetPositionX(), gate->GetPositionY(), gate->GetPositionZ()));
            ClickObject(gate);
            return true;
        case TravelLegs::TeleportStep::Cast:
            break;
    }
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
        if (bot->isMoving())
            BotMotion::Stop(botAI, *bot);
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
    state.reagent = TravelRoute::HasReagents(bot, spell);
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
