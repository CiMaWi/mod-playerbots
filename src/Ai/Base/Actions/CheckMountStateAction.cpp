/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "CheckMountStateAction.h"

#include "AreaDefines.h"
#include "Awareness.h"
#include "BankMailState.h"
#include "BattleGroundTactics.h"
#include "BattlefieldMgr.h"
#include "BattlegroundEY.h"
#include "BattlegroundWS.h"
#include "BotMotion.h"
#include "BotTravel.h"
#include "DBCStores.h"
#include "Event.h"
#include "FoodActions.h"
#include "GridTerrainData.h"
#include "LastMovementValue.h"
#include "Map.h"
#include "MountRules.h"
#include "NewRpgAction.h"
#include "NewRpgDoFish.h"
#include "NewRpgHelpers.h"
#include "NewRpgOutdoorPvP.h"
#include "NewRpgStatusEnd.h"
#include "PartyMemberToHeal.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotSpellRepository.h"
#include "Playerbots.h"
#include "PlayerbotsDatabase.h"
#include "ReachRule.h"
#include "RpgNavMeshSnap.h"
#include "ServerFacade.h"
#include "SideTypes.h"
#include "Spell.h"
#include "SpellAuraEffects.h"
#include "Steering.h"
#include "TestConstraints.h"
#include "TestProbe.h"
#include "ThreadCheck.h"
#include "TravelLegRules.h"

static constexpr uint32 SPELL_COLD_WEATHER_FLYING = 54197;
static constexpr float PARACHUTE_LAND_THRESHOLD = 15.0f;
static constexpr uint32 SPELL_GHOST_WOLF = 2645;

// TravelLegs::InTheAir; WU11c: a flight aura applied in the air sets CAN_FLY only, so Meldel flew without the flying
// flag
bool CheckMountStateAction::FlyerInTheAir(Player* bot)
{
    if (!bot->HasIncreaseMountedFlightSpeedAura() && !bot->HasFlyAura())
        return false;
    return TravelLegs::InTheAir(bot->GetPositionZ(),
                                bot->GetMapHeight(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()));
}

// Preferred mounts per bot: loaded at startup by LoadPreferredMounts(), a deleted bot's entry erased by ForgetBot(),
// both on the world thread while no map updates
std::unordered_map<uint32, PreferredMountCache> CheckMountStateAction::mountCache;

// A druid below the mount level that knows Travel Form rides it as a mount (pathing PB19b). In a battleground
// RunForm decides
static bool RidesTravelForm(Player const* bot)
{
    return !bot->InBattleground() && bot->getClass() == CLASS_DRUID &&
           bot->GetLevel() < sPlayerbotAIConfig.UseGroundMountAtMinLevel && bot->HasSpell(SPELL_TRAVEL_FORM);
}

MountData CollectMountData(Player const* bot)
{
    MountData data;
    uint32 const ridingSkill = bot->GetPureSkillValue(SKILL_RIDING);
    for (auto& entry : bot->GetSpellMap())
    {
        uint32 spellId = entry.first;
        SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
        if (!spellInfo || spellInfo->Effects[0].ApplyAuraName != SPELL_AURA_MOUNTED)
            continue;

        if (entry.second->State == PLAYERSPELL_REMOVED || !entry.second->Active || spellInfo->IsPassive())
            continue;

        // The core casts a known mount without checking Riding.
        if (PlayerbotSpellRepository::Instance().GetRequiredRidingSkill(spellInfo) > ridingSkill)
            continue;

        int32 effect1 = spellInfo->Effects[1].BasePoints;
        int32 effect2 = spellInfo->Effects[2].BasePoints;

        int32 speed = std::max(effect1, effect2);

        // Update max speed if appropriate.
        if (speed > data.maxSpeed)
            data.maxSpeed = speed;  // In BG, clamp max speed to 99 later; here we just store the maximum found.

        // Determine index: flight if either effect has flight aura or specific mount ID.
        uint32 index = (spellInfo->Effects[1].ApplyAuraName == SPELL_AURA_MOD_INCREASE_MOUNTED_FLIGHT_SPEED ||
                        spellInfo->Effects[2].ApplyAuraName == SPELL_AURA_MOD_INCREASE_MOUNTED_FLIGHT_SPEED ||
                        // Winged Steed of the Ebon Blade
                        // This mount is meant to autoscale from a 150% flyer
                        // up to a 280% as you train your flying skill up.
                        // This incorrectly gets categorised as a ground mount, force this to flyer only.
                        // TODO: Add other scaling mounts here if they have the same issue, or adjust above
                        // checks so that they are all correctly detected.
                        spellInfo->Id == 54729) ? 1 : 0;
        data.allSpells[index][speed].push_back(spellId);
    }
    return data;
}

// KC31: the pick the heal rows read, its facts of this step
static bool PatientWaitsFor(Player* bot, PlayerbotAI* botAI)
{
    if (!bot->GetGroup() || !PlayerbotAI::IsHeal(bot))
        return false;
    PartyMemberToHeal* const heal =
        dynamic_cast<PartyMemberToHeal*>(botAI->GetAiObjectContext()->GetValue<Unit*>("party member to heal"));
    if (!heal)
        return false;
    heal->Get();
    HealRules::Patient const& patient = heal->Facts();
    return MountRules::PatientWaits(true, patient.found, patient.urgency,
                                    static_cast<float>(sPlayerbotAIConfig.MediumHealth), patient.distance,
                                    botAI->GetRange("heal"));
}

bool CheckMountStateAction::RidesForm(Player const* bot)
{
    ShapeshiftForm const form = bot->GetShapeshiftForm();
    return form == FORM_FLIGHT || form == FORM_FLIGHT_EPIC || (form == FORM_TRAVEL && RidesTravelForm(bot));
}

bool CheckMountStateAction::RidesWith(Player const* bot, PlayerbotAI* botAI, Player const* master)
{
    MountRules::LeadFacts facts;
    facts.other = master && master != bot;
    facts.inReach = facts.other && ReachRule::InReach(bot, master);
    BotTravel const& travel = botAI->GetTravel();
    facts.followTrip = travel.Trip() && travel.TripHolder() == RpgStatus::FOLLOW_HOLDER;
    return MountRules::RidesWith(facts);
}

bool CheckMountStateAction::Execute(Event event)
{
    // Forced flight dismount:
    // Bots get stale flight movement flags after a forced dismount (e.g: Dalaran) because the post landing dismount cleanup
    // needs MSG_MOVE_FALL_LAND (a client opcode) and client movement packets. The stale flags cause the bot to be stuck with
    // the parachute, or even keep the bot hovering indefinitely and block MMAP routing.
    // Note: Without MSG_MOVE_FALL_LAND, HandleFall doesn't trigger, meaning bots don't get fall damage in forced dismounts anyway,
    // so the parachute usage here is more of an immersion feature.
    if (bot->HasFeatherFallAura())
    {
        float floorZ = bot->GetMapHeight(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
        if (floorZ != INVALID_HEIGHT && floorZ != VMAP_INVALID_HEIGHT_VALUE &&
            bot->GetPositionZ() - floorZ <= PARACHUTE_LAND_THRESHOLD)
            bot->RemoveAurasByType(SPELL_AURA_FEATHER_FALL);
    }
    if (!botAI->HasPendingDismount())
        ClearStaleFlightFlags(bot);
    if (RunFormEnds())
    {
        botAI->RemoveShapeshift();
        return true;
    }
    // In the air by the real height over the floor (the higher of ground and water), not the flag: a bot on its flyer
    // on the ground may keep the flag, one in the air may lack it (TravelLegs::FightStepOf)
    bool const flyer = bot->HasIncreaseMountedFlightSpeedAura() || bot->HasFlyAura();
    float floorZ = TravelLegs::FLY_NO_GROUND;
    if (flyer)
    {
        auto const [groundZ, waterZ] = FloorBelow(bot);
        floorZ = std::max(groundZ, waterZ);
    }
    float const botZ = bot->GetPositionZ();

    auto const tryMount = [&]
    {
        auto const path = event.GetSource() == "timer" ? BotTravel::MountPath::Timer : BotTravel::MountPath::None;
        MountRules::Verdict const verdict = AskMountPolicy(bot, botAI, MountRules::Kind::Ground);
        if (!verdict.allowed)
        {
            AskOnWay();
            botAI->GetTravel().TraceTravelMount(path, verdict.why);
            return false;
        }

        if (RidesTravelForm(bot))
        {
            if (botInShapeshiftForm == FORM_TRAVEL || bot->IsInWater())
                return false;
            botAI->RemoveShapeshift();  // another form first, as Mount does
            if (!botAI->CanCastSpell(SPELL_TRAVEL_FORM, bot, true) || !botAI->CastSpell(SPELL_TRAVEL_FORM, bot))
            {
                botAI->GetTravel().TraceTravelMount(path, "travel_form");
                return false;
            }
            botAI->GetTravel().TraceTravelMount(path, nullptr);
            return true;
        }

        bool const wasMounted = bot->IsMounted();
        bool const mounted = Mount();
        if (mounted && !wasMounted)
            botAI->GetTravel().TraceTravelMount(path, nullptr);
        return mounted;
    };

    // Determine if there are no attackers
    bool noAttackers = !AI_VALUE2(bool, "combat", "self target") || !AI_VALUE(uint8, "attacker count");
    bool enemy = AI_VALUE(Unit*, "enemy player target");
    bool dps = AI_VALUE(Unit*, "dps target");
    bool const fighting = !noAttackers && bot->IsInCombat();
    bool shouldDismount = false;
    bool shouldMount = false;

    // AX3 (AX.6): what keeps a bot on foot also takes it off, ahead of the target's and the master's rules
    bool const ridesForm = RidesForm(bot);
    if (bot->IsMounted() || ridesForm)
    {
        MountRules::Facts feet;
        feet.patient = PatientWaitsFor(bot, botAI);
        feet.meal = RestToFullAction::MealKeepsFeet(botAI, bot);
        if (MountRules::LeavesSaddle(feet, true, FlyerInTheAir(bot)))
        {
            if (ridesForm)
                botAI->RemoveShapeshift();
            if (bot->IsMounted())
                Dismount(bot, MountRules::How::Plain);
            return true;
        }
    }

    Unit* currentTarget = AI_VALUE(Unit*, "current target");
    if (currentTarget)
    {
        float dismountDistance = CalculateDismountDistance();
        float mountDistance = CalculateMountDistance();
        float combatReach = bot->GetCombatReach() + currentTarget->GetCombatReach();
        float distanceToTarget = bot->GetExactDist(currentTarget);

        // Not in the air: the bot would fall (WU11b: Nennaro, attacked 36 yd up on a fly leg's climb, came down 13 s
        // after the takeoff); a fighting flyer flies down first (below)
        shouldDismount = TravelLegs::FightStepOf(flyer, botZ, floorZ, fighting,
                                                 distanceToTarget <= dismountDistance + combatReach) ==
                         TravelLegs::FightStep::Dismount;
        shouldMount = (distanceToTarget > mountDistance + combatReach);
    }
    else
    {
        shouldMount = true;
    }

    // If should dismount, or the real master is no longer in travel form, yet bot still is, remove the shapeshifts. A
    // travel form ridden as a mount stays while the master rides
    bool const realMaster = master && master != bot;
    if (shouldDismount ||
        (realMaster && masterInShapeshiftForm != FORM_TRAVEL && botInShapeshiftForm == FORM_TRAVEL &&
         !bot->InBattleground() && !(RidesTravelForm(bot) && master->IsMounted())) ||
        (masterInShapeshiftForm != FORM_FLIGHT && botInShapeshiftForm == FORM_FLIGHT && realMaster &&
         !master->IsMounted()) ||
        (masterInShapeshiftForm != FORM_FLIGHT_EPIC && botInShapeshiftForm == FORM_FLIGHT_EPIC && realMaster &&
         !master->IsMounted()))
        botAI->RemoveShapeshift();

    if (shouldDismount && bot->IsMounted())
    {
        Dismount(bot, MountRules::How::Plain);
        return true;
    }

    bool inBattleground = bot->InBattleground();
    bool const noRealMaster = (!master || master == bot);

    // If there is a master and bot not in BG, follow master's mount state regardless of group leader
    if (!noRealMaster && !inBattleground)
    {
        if (ShouldFollowMasterMountState(master, noAttackers, shouldMount))
            return tryMount();

        else if (ShouldDismountForMaster(master) && bot->IsMounted())
        {
            Dismount(bot, MountRules::How::Plain);
            return true;
        }

        return false;
    }

    // No real master beside it (random bot, SelfBot, a far trip after the master) OR bot in BG. A flight form stays in
    // the air: a druid that flew beside its master would fall as it left the form for a mount. On the ground it leaves
    // it: out of combat a flight form casts nothing (CanCastSpell)
    if ((noRealMaster || inBattleground) && !bot->IsMounted() && !(ridesForm && FlyerInTheAir(bot)) && noAttackers &&
        shouldMount && !bot->IsInCombat())
        return tryMount();

    if (shouldDismount && bot->IsMounted() && (enemy || dps || fighting))
    {
        Dismount(bot, MountRules::How::Plain);
        return true;
    }

    // A fighting flyer in the air cannot fight there: straight down to the floor (no path in the air), where the
    // dismount above takes it off (TravelLegs::FightStepOf; WUL11: Mongi hovered 277 s in a fight 12 yd up). The flight
    // down ends at the floor or with the fight; a running one is not restarted
    if (TravelLegs::FightStepOf(flyer, botZ, floorZ, fighting, false) == TravelLegs::FightStep::FlyDown)
    {
        MotionMaster* const motion = bot->GetMotionMaster();
        if (bot->isMoving() && motion->GetCurrentMovementGeneratorType() == POINT_MOTION_TYPE)
            return false;
        float const x = bot->GetPositionX();
        float const y = bot->GetPositionY();
        Unit* const attacker = bot->GetVictim() ? bot->GetVictim() : currentTarget;
        LOG_INFO("playerbots",
                 "[Route] {} flies down {:.0f} yd to fight in area {} at ({:.0f}, {:.0f}, {:.0f}): target {}",
                 bot->GetName(), botZ - floorZ, bot->GetAreaId(), x, y, botZ, attacker ? attacker->GetName() : "none");
        if (!BotMotion::Stop(botAI, *bot, BotMotion::Clearing::Orders))
            return false;
        OrderAirLine(bot, x, y, floorZ);
        BotMotionRules::Order order;
        order.owner = BotMotionRules::Owner::Action;
        order.place = {x, y, floorZ};
        BotMotion::NoteLaunch(botAI, *bot, order, getName());
        return true;
    }

    return false;
}

// Whether the bot standing at this height of its place is outdoors (as WorldObject::IsOutdoors reads its own height)
static bool OutdoorsAt(Player* bot, float z)
{
    PositionFullTerrainStatus status;
    bot->GetMap()->GetFullTerrainStatusForPosition(bot->GetPhaseMask(), bot->GetPositionX(), bot->GetPositionY(), z,
                                                   bot->GetCollisionHeight(), status);
    return status.outdoors;
}

void CheckMountStateAction::AskOnWay() const
{
    if (!bot->IsMounted() && (bot->GetLevel() >= sPlayerbotAIConfig.UseGroundMountAtMinLevel || RidesTravelForm(bot)) &&
        botAI->HasStrategy("mount", BOT_STATE_NON_COMBAT) && TestConstraints::MountsOnItsOwn(botAI->testConstraints))
        botAI->LookOnWay(BotEvents::Due::Ride);
}

bool CheckMountStateAction::isUseful()
{
    // Not useful when:
    if (botAI->IsInVehicle() || bot->isDead() || bot->HasUnitState(UNIT_STATE_IN_FLIGHT) || bot->InArena())
        return false;
    if (!bot->IsOutdoors())
        return false;  // coming out wakes the bot (PlayerbotAI::TakeEvents)

    // A mount's cast takes the place of the bot's running cast or channel (a hearthstone, a craft): no mount until it
    // ends (needs-and-errands-3 NR3c: a sick bot's stone ended interrupted:other in the update it began, when this
    // action ran after its dismount)
    if (bot->IsNonMeleeSpellCast(false, false, true))
    {
        if (TestProbe::On(botAI->testConstraints))
            if (Spell const* const spell = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL))
                LOG_INFO("playerbots", "[Probe] {} mount held: casting {}", bot->GetName(), spell->GetSpellInfo()->Id);
        return false;
    }

    // AX3b: a master the bot does not ride with is none to this action; nothing of it is read (its map's thread may be
    // changing it). A SelfBot's master is the bot itself
    master = GetMaster();
    if (master != bot && !RidesWith(bot, botAI, master))
        master = nullptr;

    // The bot's form counts beside a master's or where it is its mount: any other (one it runs from a fight in) is not
    // this action's to end
    botInShapeshiftForm = master || RidesTravelForm(bot) ? bot->GetShapeshiftForm() : FORM_NONE;
    masterInShapeshiftForm = master && master != bot ? master->GetShapeshiftForm() : FORM_NONE;

    // Not useful when in combat and not currently mounted / travel formed
    if ((bot->IsInCombat() || botAI->GetState() == BOT_STATE_COMBAT) &&
        !bot->IsMounted() && botInShapeshiftForm != FORM_TRAVEL && botInShapeshiftForm != FORM_FLIGHT && botInShapeshiftForm != FORM_FLIGHT_EPIC)
        return false;

    // A bot slightly below its floor reads outdoors inside a building too (the tunnels of WSG and AV), so the floor
    // itself is asked. Below it alone is no reason: the navmesh a bot walks on lies some cm under the ground in many
    // open places (LI27h). Under water: no mount
    float const posZ = bot->GetPositionZ();
    float floorZ = posZ;
    float const level = bot->GetMapWaterOrGroundLevel(bot->GetPositionX(), bot->GetPositionY(), posZ, &floorZ);
    if (!bot->IsMounted() && !bot->HasWaterWalkAura() && posZ < level && (floorZ < level || !OutdoorsAt(bot, floorZ)))
    {
        AskOnWay();
        return false;
    }

    // Not useful when bot does not have mount strat and is not currently mounted
    if (!GET_PLAYERBOT_AI(bot)->HasStrategy("mount", BOT_STATE_NON_COMBAT) && !bot->IsMounted())
        return false;

    // Not useful when level lower than minimum required
    if (bot->GetLevel() < sPlayerbotAIConfig.UseGroundMountAtMinLevel && !RidesTravelForm(bot) && !RunForm() &&
        !RunFormEnds())
        return false;

    // Allow mounting while transformed only if the form allows it
    if (bot->HasAuraType(SPELL_AURA_TRANSFORM) && bot->IsInDisallowedMountForm())
        return false;

    // Mount attempts stop movement, including active jumps.
    if (bot->GetMotionMaster()->GetCurrentMovementGeneratorType() == EFFECT_MOTION_TYPE && bot->movespline &&
        !bot->movespline->Finalized())
        return false;

    // BG Logic
    if (bot->InBattleground())
    {
        // Do not use when carrying BG Flags
        if (bot->HasAura(BG_WS_SPELL_WARSONG_FLAG) || bot->HasAura(BG_WS_SPELL_SILVERWING_FLAG) || bot->HasAura(BG_EY_NETHERSTORM_FLAG_SPELL))
            return RunForm() != 0;

        // Only mount if BG starts in less than 30 sec
        if (Battleground* bg = bot->GetBattleground())
            if (bg->GetStatus() == STATUS_WAIT_JOIN && bg->GetStartDelayTime() > BG_START_DELAY_30S)
                return false;
    }

    return true;
}

uint32 CheckMountStateAction::RunForm() const
{
    constexpr float longWay = 80.0f;  // the cast's time is won back after 50 yards
    constexpr float clear = 40.0f;
    bool const carries = bot->HasAura(BG_WS_SPELL_WARSONG_FLAG) || bot->HasAura(BG_WS_SPELL_SILVERWING_FLAG);
    bool const rides = bot->GetLevel() >= sPlayerbotAIConfig.UseGroundMountAtMinLevel;
    if (!bot->InBattleground() || bot->GetShapeshiftForm() != FORM_NONE || (rides && !carries))
        return 0;

    // A druid that carries has its own rule (CarrierToolAction)
    uint32 const spell = bot->getClass() == CLASS_SHAMAN              ? SPELL_GHOST_WOLF
                         : bot->getClass() == CLASS_DRUID && !carries ? SPELL_TRAVEL_FORM
                                                                      : 0;
    if (!spell || !bot->HasSpell(spell) || bot->GetPowerPct(POWER_MANA) < sPlayerbotAIConfig.MediumMana)
        return 0;

    std::optional<BgSide::Task> const task = AI_VALUE(std::optional<BgSide::Task>, "side task");
    if (!task || bot->GetExactDist2d(task->At.X, task->At.Y) < longWay)
        return 0;

    GuidVector const enemies = AI_VALUE(GuidVector, "nearest enemy players");
    bool const met = std::any_of(enemies.begin(), enemies.end(),
                                 [&](ObjectGuid const& guid)
                                 {
                                     Player const* const enemy = ObjectAccessor::GetPlayer(*bot, guid);
                                     return enemy && enemy->IsAlive() && bot->IsWithinDist(enemy, clear);
                                 });
    return met ? 0 : spell;
}

bool CheckMountStateAction::InRunForm(Player const* bot)
{
    ShapeshiftForm const form = bot->GetShapeshiftForm();
    return bot->InBattleground() &&
           (form == FORM_GHOSTWOLF ||
            (form == FORM_TRAVEL && bot->GetLevel() < sPlayerbotAIConfig.UseGroundMountAtMinLevel));
}

bool CheckMountStateAction::RunFormEnds() const
{
    constexpr float there = 25.0f;
    if (!InRunForm(bot) || bot->HasAura(BG_WS_SPELL_WARSONG_FLAG) || bot->HasAura(BG_WS_SPELL_SILVERWING_FLAG))
        return false;

    std::optional<BgSide::Task> const task = AI_VALUE(std::optional<BgSide::Task>, "side task");
    return !task || bot->GetExactDist2d(task->At.X, task->At.Y) < there ||
           bot->GetPowerPct(POWER_MANA) < sPlayerbotAIConfig.LowMana;
}

bool CheckMountStateAction::Mount()
{
    if (!MountRules::RetryDue(failedAt, getMSTime()))
    {
        botAI->Waits(failedAt, MountRules::RETRY_MS, BotEvents::Due::Mount);
        return false;
    }
    failedAt = 0;
    if (uint32 const form = RunForm())
    {
        if (bot->GetSpellHistory()->HasGlobalCooldown(sSpellMgr->AssertSpellInfo(form)))
            return false;
        bool const begun = CastMount(form);
        if (!begun)
            failedAt = std::max<uint32>(getMSTime(), 1);
        return begun;
    }

    MountRules::TryFacts facts;
    facts.stands = bot->IsStandState();

    // Remove current Shapeshift if need be
    if (botInShapeshiftForm != FORM_TRAVEL &&
        botInShapeshiftForm != FORM_FLIGHT &&
        botInShapeshiftForm != FORM_FLIGHT_EPIC)
    {
        botAI->RemoveShapeshift();
        botAI->RemoveAura("tree of life");
    }

    if (TryPreferredMount(master))
        return true;

    // Get bot mount data
    MountData mountData = CollectMountData(bot);
    int32 masterMountType = GetMountType(master);
    int32 masterSpeed = CalculateMasterMountSpeed(master);

    // Try shapeshift
    if (TryForms(master, masterMountType, masterSpeed))
        return true;

    // Try random mount
    auto spellsIt = mountData.allSpells.find(masterMountType);
    if (spellsIt != mountData.allSpells.end())
    {
        auto& spells = spellsIt->second;
        if (TryRandomMountFiltered(spells, masterSpeed))
            return true;
    }

    std::vector<Item*> items = AI_VALUE2(std::vector<Item*>, "inventory items", "mount");
    if (!items.empty())
    {
        uint32 const spellId = items.front()->GetTemplate()->Spells[0].SpellId;
        StopForCast();
        if (UseItemAuto(items.front()))
        {
            HoldForCast(spellId);
            return true;
        }
    }

    // Travel form's global cooldown is the mounts' own (the same category)
    SpellInfo const* const form = sSpellMgr->GetSpellInfo(SPELL_TRAVEL_FORM);
    uint32 const coolingMs = form ? bot->GetSpellHistory()->GetRemainingGlobalCooldown(form) : 0;
    facts.cooling = coolingMs != 0;
    if (facts.cooling)
        botAI->LookAt(BotEvents::Due::Mount, coolingMs);
    facts.rides = bot->isMoving();
    if (MountRules::Failed(facts))
    {
        failedAt = std::max<uint32>(getMSTime(), 1);
        if (!mountData.allSpells.empty() || !items.empty())
            botAI->LookAt(BotEvents::Due::Mount, MountRules::RETRY_MS);
    }
    return false;
}

void CheckMountStateAction::StopForCast() const
{
    // A follow would set the bot off again under the cast
    bool const follows = bot->GetMotionMaster()->GetCurrentMovementGeneratorType() == FOLLOW_MOTION_TYPE;
    if (follows || bot->isMoving())
        BotMotion::Stop(botAI, *bot, follows ? BotMotion::Clearing::All : BotMotion::Clearing::Spline);
}

void CheckMountStateAction::HoldForCast(uint32 spellId) const
{
    SpellInfo const* const spellInfo = sSpellMgr->GetSpellInfo(spellId);
    uint32 const holdMs = MountRules::HoldMs(spellInfo ? spellInfo->CalcCastTime(bot) : 0);
    if (!holdMs)
        return;
    // A stronger hold keeps its priority and lasts at least as long as the cast (BotMotionRules::SetHold)
    AI_VALUE(LastMovement&, "last movement").Wait(WorldPosition(bot), holdMs, MovementPriority::MOVEMENT_NORMAL);
}

bool CheckMountStateAction::CastMount(uint32 spellId) const
{
    StopForCast();
    if (!botAI->CastSpell(spellId, bot))
        return false;
    HoldForCast(spellId);
    return true;
}

MountRules::Verdict CheckMountStateAction::AskMountPolicy(Player* bot, PlayerbotAI* botAI, MountRules::Kind wanted)
{
    MountRules::Facts facts;
    facts.lootInteraction = botAI->GetTravel().HasLootInteraction();
    facts.lootWindow = bool(bot->GetLootGUID());
    // The bot's own kill enters its loot list at the kill (Playerbots.cpp, OnPlayerCreatureKillCredit), so the
    // corpse is known before the next mount request carries the bot out of loot reach
    facts.lootNear = botAI->HasStrategy("loot", BOT_STATE_NON_COMBAT) &&
                     botAI->GetAiObjectContext()->GetValue<bool>("has available loot")->Get();
    facts.noMount = !TestConstraints::MountsOnItsOwn(botAI->testConstraints);
    facts.carrying = NewRpgOutdoorPvpAction::Carries(bot);
    facts.patient = PatientWaitsFor(bot, botAI);
    facts.meal = RestToFullAction::MealKeepsFeet(botAI, bot);  // AX3, the heal first of CN24h with it
    // A transport leg (waiting at the dock, boarding, aboard), a tame, a craft visit (a recipe is not cast mounted;
    // professions WR8), a fishing trip near its stand (WR16b), an objective's radius (WOP13b) or the recovery (AW9,
    // AS15: after a rise or a flight's end; a mounted bot can neither eat nor drink) keeps the bot on foot, as does a
    // quest step (questing-coverage WQC9, WQC17: a giver that follows it, the wait at its order's place) and a dive
    // that begins near by (water-movement WM8b)
    AwarenessRules::RecoverFacts recover;
    facts.onFoot = TravelKeepsOnFoot(botAI) ||
                   BankMail::VisitRunsOf(botAI->bankMail.visit, BankMail::VisitKind::Craft) ||
                   NewRpgDoFishAction::KeepsOnFoot(botAI, bot) || NewRpgOutdoorPvpAction::KeepsOnFoot(botAI) ||
                   (Awareness::RecoverFactsOf(botAI, recover) && AwarenessRules::KeepsOnFoot(recover)) ||
                   NewRpgHelpers::QuestKeepsOnFoot(botAI) || BotMotion::NearDive(*botAI, *bot);
    return MountRules::Policy(facts, wanted);
}

void CheckMountStateAction::LeaveTravelForm(Player* bot)
{
    if (bot->GetShapeshiftForm() == FORM_TRAVEL)
        bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);
}

void CheckMountStateAction::Dismount(Player* bot, MountRules::How how)
{
    LeaveTravelForm(bot);

    // A flyer dismounted more than AIRBORNE_YARDS above the terrain (WU11b fix 11: Hudohrgand lost its mount about
    // 45 yd from its takeoff over Honor Hold, not in combat, right after this action ran; the logs could not show
    // why): the probe that judged it on the ground, its target and fight, for the log only. The terrain counts with
    // the water over it (fix 12: a bot swimming at the sea's surface is not above the seabed)
    if (bot->HasIncreaseMountedFlightSpeedAura() || bot->HasFlyAura())
    {
        float const x = bot->GetPositionX();
        float const y = bot->GetPositionY();
        float const z = bot->GetPositionZ();
        auto const [groundZ, waterZ] = FloorBelow(bot);
        float const terrainZ = std::max(groundZ, waterZ);
        if (terrainZ > TravelLegs::FLY_NO_GROUND && z - terrainZ > TravelLegs::AIRBORNE_YARDS)
        {
            Unit* const target = bot->GetVictim();
            LOG_INFO("playerbots",
                     "[Route] {} dismounts {:.0f} yd above the terrain or water in area {} at ({:.0f}, {:.0f}, "
                     "{:.0f}): floor {:.0f}, flying {}, combat {}, target {} at {:.0f} yd",
                     bot->GetName(), z - terrainZ, bot->GetAreaId(), x, y, z, bot->GetMapHeight(x, y, z),
                     bot->IsFlying(), bot->IsInCombat(), target ? target->GetName() : "none",
                     target ? bot->GetExactDist(target) : 0.0f);
        }
    }
    if (bot->isMoving())
        BotMotion::Stop(GET_PLAYERBOT_AI(bot), *bot);
    if (!bot->IsMounted() || bot->IsInFlight())
        return;

    if (PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot))
        botAI->GetTravel().TraceTravelInteraction("dismount", MountRules::HowWord(how));
    WorldPacket emptyPacket;
    bot->GetSession()->HandleCancelMountAuraOpcode(emptyPacket);
}

void CheckMountStateAction::ClearStaleFlightFlags(Player* bot)
{
    if (bot->HasIncreaseMountedFlightSpeedAura() || bot->HasFlyAura())
        return;

    if (bot->HasUnitMovementFlag(MOVEMENTFLAG_FLYING | MOVEMENTFLAG_DISABLE_GRAVITY))
    {
        bot->RemoveUnitMovementFlag(MOVEMENTFLAG_FLYING | MOVEMENTFLAG_DISABLE_GRAVITY | MOVEMENTFLAG_CAN_FLY);
        if (!bot->IsRooted())
            bot->SendMovementFlagUpdate();
    }
}

std::pair<float, float> CheckMountStateAction::FloorBelow(Player* bot)
{
    float const x = bot->GetPositionX();
    float const y = bot->GetPositionY();
    float const groundZ = bot->GetMapHeight(x, y, bot->GetPositionZ(), true, MAX_FALL_DISTANCE);
    // The water over the ground (the sea's surface, not its floor); none where the ground is dry or not found
    LiquidData const water =
        groundZ > TravelLegs::FLY_NO_GROUND
            ? bot->GetMap()->GetLiquidData(bot->GetPhaseMask(), x, y, groundZ, bot->GetCollisionHeight(), {})
            : LiquidData();
    return {groundZ, water.Status != LIQUID_MAP_NO_WATER ? water.Level : TravelLegs::FLY_NO_GROUND};
}

void CheckMountStateAction::LandAndDismount(Player* bot)
{
    if (!bot || !bot->IsInWorld())
        return;
    if (bot->isMoving())
        BotMotion::Stop(GET_PLAYERBOT_AI(bot), *bot);
    if (bot->IsMounted())
        bot->RemoveAurasByType(SPELL_AURA_MOUNTED);
    // The fall before the flags go (pathing PA34, G225): CompleteDismount's guard needs the flags, so clearing them
    // first left the bot where it hovered, its next read landed it again for LANDING_MS
    if (bot->IsAlive() && !bot->IsInFlight() && !bot->GetVehicle() && !bot->GetTransport() &&
        !bot->HasUnitMovementFlag(MOVEMENTFLAG_ONTRANSPORT) && !bot->HasIncreaseMountedFlightSpeedAura() &&
        !bot->HasFlyAura())
        FallToFloor(bot, "land");
    ClearStaleFlightFlags(bot);
}

void CheckMountStateAction::CompleteDismount(Player* bot)
{
    if (!bot->IsAlive() || bot->IsMounted() || bot->IsInFlight() || bot->GetVehicle() || bot->GetTransport() ||
        bot->HasUnitMovementFlag(MOVEMENTFLAG_ONTRANSPORT) || bot->HasIncreaseMountedFlightSpeedAura() ||
        bot->HasFlyAura() || !bot->HasUnitMovementFlag(MOVEMENTFLAG_FLYING | MOVEMENTFLAG_DISABLE_GRAVITY))
        return;

    FallToFloor(bot, "dismount");
    // A completed dismount leaves no flight flags: the core clears only CAN_FLY, and IsFlying() blocks every cast.
    ClearStaleFlightFlags(bot);
}

void CheckMountStateAction::OrderAirLine(Player* bot, float x, float y, float z)
{
    // The core's point generator asks the mesh for a move that wants no path (its _generatePath) unless the bot
    // carries the flying flag, and a bot's search has no way to or from a point off the floor: without this state
    // nothing is ordered for a flyer whose aura came in the air, and it hangs where it is
    bool const asked = !bot->HasUnitState(UNIT_STATE_IGNORE_PATHFINDING);
    if (asked)
        bot->AddUnitState(UNIT_STATE_IGNORE_PATHFINDING);
    bot->GetMotionMaster()->MovePoint(0, x, y, z, FORCED_MOVEMENT_NONE, 0.0f, 0.0f, false, false);
    if (asked)
        bot->ClearUnitState(UNIT_STATE_IGNORE_PATHFINDING);
}

void CheckMountStateAction::FallToFloor(Player* bot, char const* caller)
{
    // An arc falls already, MoveFall leaves it alone, and its landing pays for the fall: paid here too, it costs twice
    if (bot->GetMotionMaster()->IsArcInFlight())
        return;

    float const x = bot->GetPositionX();
    float const y = bot->GetPositionY();
    float const startZ = bot->GetPositionZ();

    float const readZ = bot->GetMapHeight(x, y, startZ, true, MAX_FALL_DISTANCE);
    bool meshRead = false;
    Ground::MeshRead mesh;
    float const groundZ = Ground::FallFloor(startZ, readZ,
                                            [bot, &meshRead, &mesh]
                                            {
                                                meshRead = true;
                                                mesh = MeshUnder(bot);
                                                return mesh;
                                            });
    // PA72b trace (G338): a fall the reading would make longer than a hover, made or not (the reading against the mesh)
    if (meshRead && startZ - readZ > TravelLegs::AIRBORNE_YARDS)
        LOG_INFO("playerbots",
                 "[Route] {} fall_to_floor {} {} in area {} at ({:.0f}, {:.0f}, {:.1f}): floor read {:.1f}, mesh {} "
                 "{:.1f}",
                 bot->GetName(), caller, groundZ < startZ ? "fell" : "stood", bot->GetAreaId(), x, y, startZ, readZ,
                 mesh.kind == Ground::MeshRead::Kind::Found  ? "found"
                 : mesh.kind == Ground::MeshRead::Kind::None ? "none"
                                                             : "unknown",
                 mesh.z);
    if (groundZ < startZ)
    {
        bot->GetMotionMaster()->MoveFall();
        MovementInfo fallInfo = bot->m_movementInfo;
        // Need to set the start of the fall, otherwise the fall may start from too high of a Z and kill the bot.
        bot->SetFallInformation(0, startZ);
        fallInfo.pos.Relocate(x, y, groundZ);
        bot->HandleFall(fallInfo);
        // Re-anchor at the ground: Player::IsFalling() compares standing Z to this, so startZ reads as a fall.
        bot->SetFallInformation(0, groundZ);
        bot->RemoveUnitMovementFlag(MOVEMENTFLAG_FALLING | MOVEMENTFLAG_FALLING_FAR);
    }
}

Ground::MeshRead CheckMountStateAction::MeshUnder(Player* bot)
{
    Ground::MeshRead mesh;
    float x = bot->GetPositionX();
    float y = bot->GetPositionY();
    float z = bot->GetPositionZ();
    switch (NavMeshSnap::Nearest(bot->GetMap(), x, y, z, WorldTravel::OFF_MESH_ACROSS_YARDS,
                                 WorldTravel::OFF_MESH_VERTICAL_YARDS))
    {
        case NavMeshSnap::Result::Found:
            mesh.kind = Ground::MeshRead::Kind::Found;
            mesh.z = z;
            break;
        case NavMeshSnap::Result::None:
            mesh.kind = Ground::MeshRead::Kind::None;
            break;
        default:
            break;
    }
    return mesh;
}

bool CheckMountStateAction::TryForms(Player* master, int32 masterMountType, int32 masterSpeed) const
{
    if (!master)
        return false;

    // If both master and bot are in matching forms or master is mounted with corresponding speed, nothing to do
    else if
        ((masterInShapeshiftForm == FORM_TRAVEL && botInShapeshiftForm == FORM_TRAVEL) ||
        ((masterInShapeshiftForm == FORM_FLIGHT || (masterMountType == 1 && masterSpeed == 149)) && botInShapeshiftForm == FORM_FLIGHT) ||
        ((masterInShapeshiftForm == FORM_FLIGHT_EPIC || (masterMountType == 1 && masterSpeed >= 279)) && botInShapeshiftForm == FORM_FLIGHT_EPIC))
        return true;

    // Check if master is in Travel Form and bot can do the same
    if (botAI->CanCastSpell(SPELL_TRAVEL_FORM, bot, true) &&
        masterInShapeshiftForm == FORM_TRAVEL && botInShapeshiftForm != FORM_TRAVEL)
    {
        return botAI->CastSpell(SPELL_TRAVEL_FORM, bot);
    }

    // Check if master is in Flight Form or has a flying mount and bot can flight form
    if (botAI->CanCastSpell(SPELL_FLIGHT_FORM, bot, true) &&
        ((masterInShapeshiftForm == FORM_FLIGHT && botInShapeshiftForm != FORM_FLIGHT) ||
        (masterMountType == 1 && masterSpeed == 149)))
    {
        if (!botAI->CastSpell(SPELL_FLIGHT_FORM, bot))
            return false;

        // Compensate speedbuff
        bot->SetSpeed(MOVE_RUN, 2.5, true);
        return true;
    }

    // Check if master is in Swift Flight Form or has an epic flying mount and bot can swift flight form
    if (botAI->CanCastSpell(SPELL_SWIFT_FLIGHT_FORM, bot, true) &&
        ((masterInShapeshiftForm == FORM_FLIGHT_EPIC && botInShapeshiftForm != FORM_FLIGHT_EPIC) ||
        (masterMountType == 1 && masterSpeed >= 279)))
    {
        if (!botAI->CastSpell(SPELL_SWIFT_FLIGHT_FORM, bot))
            return false;

        // Compensate speedbuff
        bot->SetSpeed(MOVE_RUN, 3.8, true);
        return true;
    }

    return false;
}

void CheckMountStateAction::LoadPreferredMounts()
{
    mountCache.clear();

    PlayerbotsDatabasePreparedStatement* stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_SEL_PREFERRED_MOUNTS);
    PreparedQueryResult result = PlayerbotsDatabase.Query(stmt);
    if (!result)
        return;

    uint32 totalResults = 0;
    do
    {
        Field* fields = result->Fetch();
        uint32 guid = fields[0].Get<uint32>();
        uint32 spellId = fields[1].Get<uint32>();
        uint8 mountType = fields[2].Get<uint8>();

        if (mountType == 0)
            mountCache[guid].groundMounts.push_back(spellId);
        else if (mountType == 1)
            mountCache[guid].flightMounts.push_back(spellId);

        totalResults++;
    } while (result->NextRow());

    LOG_INFO("playerbots", "Preferred mounts initialized | Total records: {}", totalResults);
}

void CheckMountStateAction::ForgetBot(uint32 guid)
{
    PLAYERBOT_CHECK_WORLD_THREAD("CheckMountStateAction::ForgetBot");
    mountCache.erase(guid);
}

bool CheckMountStateAction::TryPreferredMount(Player* master) const
{
    uint32 botGUID = bot->GetGUID().GetRawValue();

    // mountCache changes only on the world thread (startup load, a deleted bot's forget), never during map updates
    auto itr = mountCache.find(botGUID);
    if (itr == mountCache.end())
        return false;

    uint32 const mountType = GetMountType(master);
    std::vector<uint32> const& mounts = mountType ? itr->second.flightMounts : itr->second.groundMounts;
    if (mounts.empty())
        return false;

    // Allowed even when the bot does not know the mount: the cast decides, and a refused one asks the next
    return MountRules::CastInTurn(mounts.size(), urand(0, mounts.size() - 1),
                                  [this, &mounts](std::size_t at) { return CastMount(mounts[at]); }) < mounts.size();
}

bool CheckMountStateAction::TryRandomMountFiltered(std::map<int32, std::vector<uint32>> const& spells, int32 masterSpeed) const
{
    for (auto it = spells.rbegin(); it != spells.rend(); ++it)
    {
        int32 currentSpeed = it->first;

        if ((masterSpeed > 59 && currentSpeed < 99) || (masterSpeed > 149 && currentSpeed < 279))
            continue;

        auto const& ids = it->second;
        if (ids.empty())
            continue;

        StopForCast();
        auto const cast = [this, &ids](std::size_t at)
        { return botAI->CanCastSpell(ids[at], bot) && CastMount(ids[at]); };
        if (MountRules::CastInTurn(ids.size(), urand(0, ids.size() - 1), cast) < ids.size())
            return true;
    }
    return false;
}

float CheckMountStateAction::CalculateDismountDistance() const
{
    // Warrior bots should dismount far enough to charge (because it's important for generating some initial rage),
    // a real player would be riding toward enemy mashing the charge key but the bots won't cast charge while mounted.
    bool isMelee = PlayerbotAI::IsMelee(bot);
    float dismountDistance = isMelee ? sPlayerbotAIConfig.MeleeDistance + 2.0f : sPlayerbotAIConfig.SpellDistance + 2.0f;
    return bot->getClass() == CLASS_WARRIOR ? std::max(18.0f, dismountDistance) : dismountDistance;
}

float CheckMountStateAction::CalculateMountDistance() const
{
    // Mount distance should be >= 21 regardless of class, because when travelling a distance < 21 it takes longer
    // to cast mount-spell than the time saved from the speed increase. At a distance of 21 both approaches take 3
    // seconds:
    // 21 / 7  =  21 / 14 + 1.5  =  3   (7 = dismounted speed  14 = epic-mount speed  1.5 = mount-spell cast time)
    bool isMelee = PlayerbotAI::IsMelee(bot);
    float baseDistance = isMelee ? sPlayerbotAIConfig.MeleeDistance + 10.0f : sPlayerbotAIConfig.SpellDistance + 10.0f;
    return std::max(21.0f, baseDistance);
}

bool CheckMountStateAction::ShouldFollowMasterMountState(Player* master, bool noAttackers, bool shouldMount) const
{
    bool isMasterMounted = master->IsMounted() || (masterInShapeshiftForm == FORM_FLIGHT ||
                                                    masterInShapeshiftForm == FORM_FLIGHT_EPIC ||
                                                    masterInShapeshiftForm == FORM_TRAVEL);
    bool isBotMountedOrForm = bot->IsMounted() || botInShapeshiftForm == FORM_FLIGHT ||
                              botInShapeshiftForm == FORM_FLIGHT_EPIC || botInShapeshiftForm == FORM_TRAVEL;
    return isMasterMounted && !isBotMountedOrForm && noAttackers &&
        shouldMount && !bot->IsInCombat() && botAI->GetState() != BOT_STATE_COMBAT;
}

bool CheckMountStateAction::ShouldDismountForMaster(Player* master) const
{
    bool isMasterMounted = master->IsMounted() || (masterInShapeshiftForm == FORM_FLIGHT ||
                                                   masterInShapeshiftForm == FORM_FLIGHT_EPIC ||
                                                   masterInShapeshiftForm == FORM_TRAVEL);
    return !isMasterMounted && bot->IsMounted();
}

bool CheckMountStateAction::RidingAllowsFlying(Player const* bot, uint32 virtualMapId)
{
    if (bot->GetPureSkillValue(SKILL_RIDING) < 225)
        return false;
    return virtualMapId != MAP_NORTHREND || bot->HasSpell(SPELL_COLD_WEATHER_FLYING);
}

int32 CheckMountStateAction::FlyingMountSpeed(Player const* bot)
{
    MountData const data = CollectMountData(bot);
    auto const flying = data.allSpells.find(1);
    if (flying == data.allSpells.end() || flying->second.empty())
        return 0;
    // The scaling Winged Steed's own points are not its flight speed: at least the slow flyer's
    return std::max(flying->second.rbegin()->first, 149);
}

static bool BotCanUseFlyingMount(Player const* bot)
{
    AreaTableEntry const* area = sAreaTableStore.LookupEntry(bot->GetAreaId());
    if (!area || !area->IsFlyable())
        return false;
    if (area->flags & AREA_FLAG_NO_FLY_ZONE)
        return false;

    // During Wintergrasp's war nobody flies there, so a ground mount has to do
    Battlefield const* const battlefield = sBattlefieldMgr->GetBattlefieldToZoneId(bot->GetZoneId());
    if (battlefield && !battlefield->CanFlyIn())
        return false;

    uint32 const virtualMapId = GetVirtualMapForMapAndZone(bot->GetMapId(), bot->GetZoneId());
    return CheckMountStateAction::RidingAllowsFlying(bot, virtualMapId);
}

char const* CheckMountStateAction::NoTakeoffHere(Player const* bot)
{
    if (Battlefield const* battlefield = sBattlefieldMgr->GetBattlefieldToZoneId(bot->GetZoneId()))
        if (!battlefield->CanFlyIn())
            return "battle";
    if (bot->InBattleground() || !BotCanUseFlyingMount(bot))
        return "no_fly_area";
    if (!bot->IsOutdoors())
        return "indoors";
    if (bot->IsInWater())
        return "water";
    return nullptr;
}

char const* CheckMountStateAction::CastFlyingMount(Player* bot, PlayerbotAI* botAI)
{
    // A cast the check allowed that still did not start (rare, WU11b: Hellengi's three silent refusals): why, for
    // the log only. A shapeshift form the mount cannot be cast in (WU11b fix 9: the druids Pilge and Barilas, prepare
    // result 68, SPELL_FAILED_NOT_SHAPESHIFT) is left first, as a player cancels it; never in the air (by the height:
    // a stale flag on the ground kept Seyo's form)
    auto const cast = [bot, botAI](uint32 spellId) -> char const*
    {
        ShapeshiftForm const form = bot->GetShapeshiftForm();
        if (form != FORM_NONE && !FlyerInTheAir(bot))
            if (SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId))
                if (info->CheckShapeshift(form) != SPELL_CAST_OK)
                    bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);
        if (botAI->CastSpell(spellId, bot))
            return "";
        LOG_INFO("playerbots",
                 "[Route] {} flying mount {} not cast: prepare result {}, stand state {}, moving {}, flying {}",
                 bot->GetName(), spellId, botAI->LastPrepareResult(), bot->getStandState(), bot->isMoving(),
                 bot->IsFlying());
        return "refused";
    };
    auto const preferred = mountCache.find(bot->GetGUID().GetRawValue());
    if (preferred != mountCache.end())
        for (uint32 const spellId : preferred->second.flightMounts)
            if (botAI->CanCastSpell(spellId, bot))
                return cast(spellId);

    MountData const data = CollectMountData(bot);
    auto const flying = data.allSpells.find(1);
    if (flying == data.allSpells.end() || flying->second.empty())
        return "no_mount";
    for (auto speed = flying->second.rbegin(); speed != flying->second.rend(); ++speed)
        for (uint32 const spellId : speed->second)
            if (botAI->CanCastSpell(spellId, bot))
                return cast(spellId);
    // Why, for the log only (rare: a fly leg's counted try): the core's cast check of the fastest one
    uint32 const fastest = flying->second.rbegin()->second.front();
    SpellCastResult result = SPELL_FAILED_UNKNOWN;
    if (SpellInfo const* info = sSpellMgr->GetSpellInfo(fastest))
    {
        Spell spell(bot, info, TRIGGERED_NONE);
        spell.m_targets.SetUnitTarget(bot);
        result = spell.CheckCast(true);
    }
    LOG_INFO("playerbots", "[Route] {} flying mount {} refused: cast result {}, moving {}, lost control {}",
             bot->GetName(), fastest, static_cast<uint32>(result), bot->isMoving(),
             bot->HasUnitState(UNIT_STATE_LOST_CONTROL));
    return "refused";
}

int32 CheckMountStateAction::CalculateMasterMountSpeed(Player* master) const
{
    // Check riding skill and level requirements
    int32 ridingSkill = bot->GetPureSkillValue(SKILL_RIDING);
    int32 botLevel = bot->GetLevel();

    if (ridingSkill <= 75 && botLevel < static_cast<int32>(sPlayerbotAIConfig.UseFastGroundMountAtMinLevel))
        return 59;

    // check if bot has master and if master is self
    bool const noRealMaster = (!master || master == bot);

    if (!noRealMaster && !bot->InBattleground())
    {
        auto auraEffects = master->GetAuraEffectsByType(SPELL_AURA_MOUNTED);
        if (!auraEffects.empty())
        {
            SpellInfo const* masterSpell = auraEffects.front()->GetSpellInfo();
            int32 effect1 = masterSpell->Effects[1].BasePoints;
            int32 effect2 = masterSpell->Effects[2].BasePoints;
            return std::max(effect1, effect2);
        }
        else if (masterInShapeshiftForm == FORM_FLIGHT_EPIC)
            return 279;
        else if (masterInShapeshiftForm == FORM_FLIGHT)
            return 149;
        return 59;  // walk pace
    }

    // No real master OR battleground: pick speed by skill tier.
    if (!bot->InBattleground() && BotCanUseFlyingMount(bot))
        return (ridingSkill >= 300) ? 279 : 149;

    int32 maxGround = (ridingSkill >= 150) ? 99 : 59;
    if (bot->InBattleground() && maxGround > 99)
        maxGround = 99;
    return maxGround;
}

uint32 CheckMountStateAction::GetMountType(Player* master) const
{
    bool const noRealMaster = (!master || master == bot);

    if (noRealMaster)
        return (!bot->InBattleground() && BotCanUseFlyingMount(bot)) ? 1 : 0;

    auto auraEffects = master->GetAuraEffectsByType(SPELL_AURA_MOUNTED);
    if (!auraEffects.empty())
    {
        SpellInfo const* masterSpell = auraEffects.front()->GetSpellInfo();
        return (masterSpell->Effects[1].ApplyAuraName == SPELL_AURA_MOD_INCREASE_MOUNTED_FLIGHT_SPEED ||
                masterSpell->Effects[2].ApplyAuraName == SPELL_AURA_MOD_INCREASE_MOUNTED_FLIGHT_SPEED) ? 1 : 0;
    }
    else if (masterInShapeshiftForm == FORM_FLIGHT || masterInShapeshiftForm == FORM_FLIGHT_EPIC)
        return 1;

    return 0;
}
