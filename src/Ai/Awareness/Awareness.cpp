/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Awareness.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "AiObjectContext.h"
#include "BotEvents.h"
#include "BotKind.h"
#include "BotSkill.h"
#include "BotTravel.h"
#include "BotWatch.h"
#include "CastPayNow.h"
#include "CellImpl.h"
#include "Chat.h"
#include "ChatHelper.h"
#include "CombatManager.h"
#include "CombatRecord.h"
#include "CombatTally.h"
#include "Corpse.h"
#include "Creature.h"
#include "CreatureGroups.h"
#include "DBCStores.h"
#include "DangerFold.h"
#include "DatabaseEnv.h"
#include "DungeonCatalog.h"
#include "EventLog.h"
#include "EventLogFormat.h"
#include "EventWanted.h"
#include "FightLinkRules.h"
#include "GameGraveyard.h"
#include "GameTime.h"
#include "GearLevelRules.h"
#include "GenericSpellActions.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Group.h"
#include "HeldTrip.h"
#include "HiddenMemory.h"
#include "ItemUsable.h"
#include "LastSpellCastValue.h"
#include "Log.h"
#include "Map.h"
#include "MotionMaster.h"
#include "MoveSpline.h"
#include "NewRpgStatusEnd.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "PathGenerator.h"
#include "PerfMonitor.h"
#include "Pet.h"
#include "PlannerIndexViews.h"
#include "PlannerIndexes.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "PvpCover.h"
#include "PvpFlag.h"
#include "PvpFlagRules.h"
#include "PvpThreat.h"
#include "PvpThreatRules.h"
#include "ReachRule.h"
#include "RouteService.h"
#include "RpgMemos.h"
#include "SidePlan.h"
#include "SkillPathBridge.h"
#include "SmartScriptMgr.h"
#include "SpecTableStrategy.h"
#include "SpellAuraEffects.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StartingHistoryRules.h"
#include "Steering.h"
#include "StringConvert.h"
#include "StringFormat.h"
#include "TestConstraints.h"
#include "Timer.h"
#include "Tokenize.h"
#include "TravelGraph.h"
#include "TravelLegRules.h"
#include "TravelMgr.h"
#include "TravelPlaces.h"
#include "Upkeep.h"
#include "UpkeepRules.h"
#include "Util.h"
#include "WaypointMgr.h"
#include "WaypointMovementGenerator.h"
#include "World.h"
#include "WorldLog.h"
#include "WorldSession.h"

namespace Awareness
{
using AwarenessRules::Busy;
using AwarenessRules::Kind;
using AwarenessRules::Motion;
using AwarenessRules::Picture;
using AwarenessRules::Rank;
using AwarenessRules::Role;
using AwarenessRules::Seen;
using AwarenessRules::Side;
using AwarenessRules::UnitType;

// AS28 (S1): per SmartAI creature kind the engine keeps at a spell's range, the longest max range of the harmful spells
// its script casts on an enemy. Written once by LoadCasting before any map runs, read only afterwards
namespace
{
std::unordered_map<std::uint32_t, float> castingReach;

// Tuning value: the strike reach of a creature with mana whose C++ script cannot be read (AS28a: creature bolts of 30
// yd)
constexpr float CASTING_REACH_YARDS = 30.0f;

bool ScriptCast(SmartScriptHolder const& event, std::uint32_t& spellId, std::uint32_t& flags)
{
    if (event.GetActionType() == SMART_ACTION_CAST)
    {
        spellId = event.action.cast.spell;
        flags = event.action.cast.castFlags;
        return true;
    }
    if (event.GetActionType() == SMART_ACTION_CUSTOM_CAST)
    {
        spellId = event.action.castCustom.spell;
        flags = event.action.castCustom.flags;
        return true;
    }
    return false;
}

// The engine's range mode (SmartAI::InitializeAI, SetMainSpell): the first harmful main spell decides, else the first
// harmful combat-move spell; its max range when longer than melee, else 0
float ScriptMainRange(SmartAIEventList const& events)
{
    for (std::uint32_t const wanted :
         {static_cast<std::uint32_t>(SMARTCAST_MAIN_SPELL), static_cast<std::uint32_t>(SMARTCAST_COMBAT_MOVE)})
        for (SmartScriptHolder const& event : events)
        {
            std::uint32_t spellId = 0;
            std::uint32_t flags = 0;
            if (!ScriptCast(event, spellId, flags) || !(flags & wanted))
                continue;
            SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
            if (info && info->IsPositive())
                continue;
            float const range = info ? info->GetMaxRange(false) : 0.0f;
            if (range > NOMINAL_MELEE_RANGE)
                return range;
            break;
        }
    return 0.0f;
}

// A script's strike reach: 0 for one the engine does not keep at range, else the longest max range of its harmful
// spells cast on an enemy (its victim, a hostile pick or the event's invoker), at least its main spell's
float ScriptReach(SmartAIEventList const& events)
{
    float reach = ScriptMainRange(events);
    if (!(reach > 0.0f))
        return 0.0f;
    for (SmartScriptHolder const& event : events)
    {
        std::uint32_t spellId = 0;
        std::uint32_t flags = 0;
        std::uint32_t const target = event.GetTargetType();
        if (!ScriptCast(event, spellId, flags) || target < SMART_TARGET_VICTIM || target > SMART_TARGET_ACTION_INVOKER)
            continue;
        SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
        if (info && !info->IsPositive())
            reach = std::max(reach, info->GetMaxRange(false));
    }
    return reach;
}
}  // namespace

void LoadCasting()
{
    std::uint32_t const started = getMSTime();
    castingReach.clear();
    for (auto const& [entry, info] : *sObjectMgr->GetCreatureTemplates())
    {
        if (info.AIName != "SmartAI")
            continue;
        float const reach =
            ScriptReach(sSmartScriptMgr->GetScript(static_cast<std::int32_t>(entry), SMART_SCRIPT_TYPE_CREATURE));
        if (reach > 0.0f)
            castingReach.emplace(entry, reach);
    }
    LOG_INFO("server.loading", ">> Awareness: {} creature kinds keep a spell's range by their scripts, in {} ms",
             castingReach.size(), GetMSTimeDiffToNow(started));
}

Casting CastingOf(Creature const* creature)
{
    Casting casting;
    if (!creature)
        return casting;
    float const distance = std::max(0.0f, creature->m_CombatDistance);
    if (creature->GetAIName() == "SmartAI")
    {
        auto const known = castingReach.find(creature->GetEntry());
        casting.reachYards = std::max(known != castingReach.end() ? known->second : 0.0f, distance);
    }
    else if (creature->GetScriptId() && !(distance > 0.0f))
        casting.reachYards = creature->GetMaxPower(POWER_MANA) > 0 ? CASTING_REACH_YARDS : 0.0f;
    else
        casting.reachYards = distance;
    casting.casts = casting.reachYards > 0.0f;
    return casting;
}

namespace
{
// AT5a: the engine's signs that a unit cannot act (AwarenessRules::EnemyState). Rooted counts only for a creature that
// fights in melee and stands out of the bot's reach; a creature's flight picture (MotionOf) does not tell fleeing
std::uint16_t StatesOf(Player* bot, Unit* unit)
{
    using AwarenessRules::EnemyState;
    using AwarenessRules::StateBit;
    std::uint16_t states = 0;
    if (unit->HasUnitState(UNIT_STATE_FLEEING))
        states |= StateBit(EnemyState::Fleeing);
    switch (unit->GetMotionMaster()->GetCurrentMovementGeneratorType())
    {
        case FLEEING_MOTION_TYPE:
            states |= StateBit(EnemyState::FearMotion);
            break;
        case TIMED_FLEEING_MOTION_TYPE:
            states |= StateBit(EnemyState::TimedFlight);
            break;
        case ASSISTANCE_MOTION_TYPE:
        case ASSISTANCE_DISTRACT_MOTION_TYPE:
            states |= StateBit(EnemyState::SeeksHelp);
            break;
        default:
            break;
    }
    if (unit->HasUnitState(UNIT_STATE_STUNNED) || unit->HasAuraType(SPELL_AURA_MOD_STUN))
        states |= StateBit(EnemyState::Stunned);
    if (unit->HasUnitState(UNIT_STATE_CONFUSED) || unit->HasAuraType(SPELL_AURA_MOD_CONFUSE))
        states |= StateBit(EnemyState::Confused);
    if (unit->HasAuraType(SPELL_AURA_MOD_FEAR))
        states |= StateBit(EnemyState::Feared);
    Creature const* creature = unit->ToCreature();
    if (creature && !unit->IsControlledByPlayer() &&
        (unit->HasUnitState(UNIT_STATE_ROOT) || unit->HasAuraType(SPELL_AURA_MOD_ROOT)) &&
        !unit->IsWithinMeleeRange(bot) && !CastingOf(creature).casts)
        states |= StateBit(EnemyState::RootedAway);
    return states;
}

// Tuning value: the sight range, the range `possible targets` uses; planar, so a count of spawns compares
constexpr float SIGHT_YARDS = 100.0f;
// Tuning value: how far an observed aggro distance may lie from the reach the picture named (PLAN AW4); a
// check's within= sets another bound
constexpr float REACH_BOUND_YARDS = 2.0f;

// Totals since the server started; relaxed, they only count
std::atomic<std::uint64_t> reads{0};
std::atomic<std::uint64_t> fills{0};
std::atomic<std::uint64_t> fillsFull{0};
std::atomic<std::uint64_t> fillsAttackerLeftOut{0};
std::atomic<std::uint64_t> fillMicros{0};
// The tickperf window's start; read and written only by the world-thread console
std::uint64_t meterReads = 0;
std::uint64_t meterFills = 0;
std::uint64_t meterMicros = 0;

std::size_t SideIndex(Side side) { return static_cast<std::size_t>(side); }

Rank RankOfTemplateRank(std::uint32_t rank)
{
    switch (rank)
    {
        case CREATURE_ELITE_ELITE:
            return Rank::Elite;
        case CREATURE_ELITE_RAREELITE:
        case CREATURE_ELITE_RARE:
            return Rank::Rare;
        case CREATURE_ELITE_WORLDBOSS:
            return Rank::Boss;
        default:
            return Rank::Normal;
    }
}

Rank RankOf(Creature const* creature)
{
    return creature->IsDungeonBoss() ? Rank::Boss : RankOfTemplateRank(creature->GetCreatureTemplate()->rank);
}

// Tuning value: the classes whose players fight with spells
bool CastsByClass(std::uint8_t playerClass)
{
    return playerClass == CLASS_MAGE || playerClass == CLASS_PRIEST || playerClass == CLASS_WARLOCK;
}

Role RoleOf(Player* bot)
{
    if (PlayerbotAI::IsTank(bot))
        return Role::Tank;
    if (PlayerbotAI::IsHeal(bot))
        return Role::Healer;
    return PlayerbotAI::IsRanged(bot) ? Role::Ranged : Role::Melee;
}

// A creature's kind of movement is its current generator (a pause keeps it); `generator` is unused for the others
Motion MotionOf(Unit const* unit, bool byGenerator, MovementGeneratorType generator)
{
    if (!byGenerator)
        return unit->isMoving() ? Motion::Other : Motion::Standing;
    switch (generator)
    {
        case IDLE_MOTION_TYPE:
            return Motion::Standing;
        case RANDOM_MOTION_TYPE:
        case ANIMAL_RANDOM_MOTION_TYPE:
            return Motion::Wandering;
        case WAYPOINT_MOTION_TYPE:
        case ESCORT_MOTION_TYPE:
        case FORMATION_MOTION_TYPE:
            return Motion::Path;
        case HOME_MOTION_TYPE:
            return Motion::Home;
        case CHASE_MOTION_TYPE:
            return Motion::Chasing;
        default:
            return Motion::Other;
    }
}

// AW50 (INTERFACE.md §3.2): a creature on a waypoint path counts along its route ahead. The engine's route (the
// path of its waypoint generator, read as known danger reads it, AW.17): the node it walks to now and the ones after
// it in order, up to PATH_AHEAD_SECONDS at the spline's speed, or its walk speed while it waits at a node. No route for
// a path the waypoint store does not hold or whose last reached node names another path (a script's own path)
void RouteAhead(Creature* creature, Movement::MoveSpline const* spline, AwarenessRules::Seen& seen)
{
    auto* generator = dynamic_cast<WaypointMovementGenerator<Creature>*>(creature->GetMotionMaster()->top());
    WaypointPath const* path = generator ? sWaypointMgr->GetPath(creature->GetWaypointPath()) : nullptr;
    if (!path || path->Nodes.empty() || generator->GetCurrentNode() >= path->Nodes.size())
        return;
    std::uint32_t const reachedPath = creature->GetCurrentWaypointInfo().second;
    if (reachedPath && reachedPath != path->Id)
        return;
    bool const moving = spline && spline->Initialized() && !spline->Finalized();
    float const speed = moving ? spline->Velocity() : creature->GetSpeed(MOVE_WALK);
    // One node more than the points kept: the node walked to may be the creature's place
    constexpr std::size_t NODES = AwarenessRules::PATH_AHEAD_POINTS + 1;
    float xs[NODES];
    float ys[NODES];
    std::size_t const count = std::min(NODES, path->Nodes.size());
    for (std::size_t i = 0; i < count; ++i)
    {
        WaypointNode const& node = path->Nodes[(generator->GetCurrentNode() + i) % path->Nodes.size()];
        xs[i] = node.X;
        ys[i] = node.Y;
    }
    AwarenessRules::SetRouteAhead(seen, xs, ys, count, AwarenessRules::PATH_AHEAD_SECONDS * speed);
}

// The unit is the bot, a member of its group or a unit one of them owns: the bot knows whom it is in PvP combat with
bool OfBotsSide(Player* bot, Unit const* unit)
{
    Player const* const owner = unit->GetCharmerOrOwnerPlayerOrPlayerItself();
    Group const* const group = bot->GetGroup();
    return owner && (owner == bot || (group && group->IsMember(owner->GetGUID())));
}

// A player or a player's unit within the bot's reach that lives and that the unit may attack
bool IsFoeOf(Player* bot, Unit* unit, Unit* other)
{
    return other && ReachRule::InReach(bot, other) && other->IsControlledByPlayer() && other->IsAlive() &&
           unit->IsValidAttackTarget(other);
}

// The foe a player's harmful cast (or its wand or automatic shots) is aimed at, nullptr for none. The spell's own
// target, not the selection: the two differ when the caster selects somebody else during the cast
Unit* CastsAt(Player* bot, Unit* unit)
{
    if (!unit->IsPlayer())
        return nullptr;
    for (CurrentSpellTypes const type : {CURRENT_GENERIC_SPELL, CURRENT_CHANNELED_SPELL, CURRENT_AUTOREPEAT_SPELL})
    {
        Spell const* const spell = unit->GetCurrentSpell(type);
        if (!spell || spell->IsTriggered() || !spell->GetSpellInfo() || spell->GetSpellInfo()->IsPositive())
            continue;
        ObjectGuid const guid = spell->m_targets.GetUnitTargetGUID();
        Unit* const target = guid ? ObjectAccessor::GetUnit(*unit, guid) : nullptr;
        if (IsFoeOf(bot, unit, target))
            return target;
    }
    return nullptr;
}

// Whether the bot can know that the two are in PvP combat: one of them is of its side. A fight with the bot's pet is
// one with the bot, and the other way round
bool KnownReference(Player* bot, Unit* unit, Unit* other)
{
    if (!OfBotsSide(bot, unit) && !OfBotsSide(bot, other))
        return false;
    if (unit->IsInCombatWith(other))
        return true;
    return other->GetCharmerOrOwnerPlayerOrPlayerItself() == bot &&
           (unit->IsInCombatWith(bot) || (bot->GetPet() && unit->IsInCombatWith(bot->GetPet())));
}

// Whom the unit fights (FightLinkRules::FightsWhom), 0 for nobody
std::uint64_t FightsGuidOf(Player* bot, Unit* unit)
{
    Unit const* const victim = unit->GetVictim();
    FightLinkRules::LinkFacts facts;
    facts.victim = victim ? victim->GetGUID().GetRawValue() : 0;
    facts.player = unit->IsPlayer();
    if (!facts.player)
        return FightLinkRules::FightsWhom(facts);
    facts.inCombat = unit->IsInCombat();
    if (Unit const* const target = CastsAt(bot, unit))
        facts.castsAt = target->GetGUID().GetRawValue();
    ObjectGuid const selected = unit->GetTarget();
    if (!facts.castsAt && facts.inCombat && selected && selected.GetRawValue() != facts.victim)
    {
        Unit* const other = ObjectAccessor::GetUnit(*unit, selected);
        facts.selected = selected.GetRawValue();
        facts.selectedIsFoe = IsFoeOf(bot, unit, other);
        facts.reference = facts.selectedIsFoe && KnownReference(bot, unit, other);
    }
    return FightLinkRules::FightsWhom(facts);
}

// The one grid visit: creatures, pets and players in one pass, both sides
struct Worker
{
    Player* bot;
    Group* group;
    Store& store;
    std::vector<std::uint32_t>* dead = nullptr;  // a test's check: the entries of the dead units

    void Visit(PlayerMapType& m)
    {
        for (PlayerMapType::iterator itr = m.begin(); itr != m.end(); ++itr)
            Offer(itr->GetSource());
    }

    void Visit(CreatureMapType& m)
    {
        for (CreatureMapType::iterator itr = m.begin(); itr != m.end(); ++itr)
            Offer(itr->GetSource());
    }

    template <class NOT_INTERESTED>
    void Visit(GridRefMgr<NOT_INTERESTED>&)
    {
    }

    bool InGroup(ObjectGuid guid) const { return guid == bot->GetGUID() || (group && group->IsMember(guid)); }

    void Offer(Unit* unit)
    {
        if (unit == bot || !unit->IsInWorld() || !unit->InSamePhase(bot) || unit->GetExactDist2d(bot) > SIGHT_YARDS)
            return;
        Creature* creature = unit->ToCreature();
        // What cannot fight: a trigger, an unattackable unit, a critter nobody fights
        if ((creature && creature->IsTrigger()) || unit->HasUnitFlag(UNIT_FLAG_NON_ATTACKABLE) ||
            unit->HasUnitFlag(UNIT_FLAG_NON_ATTACKABLE_2) || (unit->IsCritter() && !unit->IsInCombat()))
            return;
        if (!unit->IsAlive())
        {
            if (dead)
                dead->push_back(unit->GetEntry());
            ++store.deadSkipped;
            return;
        }
        // A dead bot (a ghost or a body not yet released) is asked with the engine's distance check, the call the
        // engine makes for what a client is shown (core PlayerUpdates.cpp): a ghost sees the living only near its
        // corpse, and without that check it is refused every living creature (core Object.cpp, the corpse rule)
        if (!(bot->IsAlive() ? bot->CanSeeOrDetect(unit) : bot->CanSeeOrDetect(unit, false, true)))
            return;
        // A full picture drops its farthest: such a unit is counted by its side and not described
        if (store.picture.count >= AwarenessRules::PICTURE_SIZE)
        {
            Seen probe;
            probe.guid = unit->GetGUID().GetRawValue();
            probe.side = SideOf(unit, unit->IsHostileTo(bot));
            probe.x = unit->GetPositionX();
            probe.y = unit->GetPositionY();
            if (AwarenessRules::LeavesOut(store.picture, probe))
            {
                AwarenessRules::Admit(store.picture, probe);
                return;
            }
        }
        AwarenessRules::Admit(store.picture, Describe(unit, creature));
    }

    Side SideOf(Unit* unit, bool hostile) const
    {
        if (hostile)
            return Side::Enemy;
        if (unit->IsFriendlyTo(bot))
            return Side::Ally;
        // A neutral unit is an enemy while it fights the bot's side
        Unit* victim = unit->GetVictim();
        bool const fightsOurs = unit->IsInCombat() && victim && (victim == bot || victim->IsFriendlyTo(bot));
        return fightsOurs ? Side::Enemy : Side::Neither;
    }

    Seen Describe(Unit* unit, Creature* creature) const
    {
        Seen seen;
        seen.guid = unit->GetGUID().GetRawValue();
        seen.entry = unit->GetEntry();
        Player* player = unit->ToPlayer();
        bool const pet = !player && unit->IsControlledByPlayer();
        ObjectGuid const owner = pet ? unit->GetCharmerOrOwnerGUID() : ObjectGuid::Empty;
        if (player)
        {
            seen.type = UnitType::Player;
            seen.playerClass = player->getClass();
            seen.pvpFlagged = WorldPvp::ShowsEnemyFlag(bot, player);
        }
        else if (pet)
        {
            seen.type = UnitType::Pet;
            seen.ownerGuid = owner.GetRawValue();
        }

        Unit* victim = unit->GetVictim();
        bool const hostile = unit->IsHostileTo(bot);
        seen.side = SideOf(unit, hostile);
        if (seen.side == Side::Ally)
        {
            if (player)
            {
                seen.kind = InGroup(unit->GetGUID()) ? Kind::Group : Kind::Player;
                // Groups-guilds WS16c (WS.43): a member counts at its own learned worth; on screen it is on this map,
                // so its store is this thread's. A real player has no store: the login prior (MemberWorth)
                if (seen.kind == Kind::Group)
                    seen.worthHundredths = WorthHundredths(GET_PLAYERBOT_AI(player));
            }
            else if (pet)
                seen.kind = InGroup(owner) ? Kind::Group : Kind::Player;
            else
                seen.kind = creature && creature->IsGuard() ? Kind::Guard : Kind::Creature;
        }
        else if (hostile)
            seen.canAttackNow = player && player->GetTeamId() != bot->GetTeamId() && bot->IsValidAttackTarget(unit) &&
                                unit->IsValidAttackTarget(bot);

        seen.levelDiff = static_cast<std::int16_t>(int(unit->GetLevel()) - int(bot->GetLevel()));
        seen.rank = creature && !pet ? RankOf(creature) : Rank::Normal;
        seen.guard = creature && !pet && creature->IsGuard();
        // AS28 (S1): a creature by the engine's range mode, learned once per kind; a player by class, a pet by its mana
        seen.casts = player             ? CastsByClass(seen.playerClass)
                     : creature && !pet ? CastingOf(creature).casts
                                        : unit->GetMaxPower(POWER_MANA) > 0;
        seen.creatureType = unit->GetCreatureType();
        seen.healthPct = unit->GetHealthPct();
        seen.x = unit->GetPositionX();
        seen.y = unit->GetPositionY();
        seen.z = unit->GetPositionZ();
        // A pet follows its owner: its home is where it stands
        Position const& home = creature && !pet ? creature->GetHomePosition() : static_cast<Position const&>(*unit);
        seen.homeX = home.GetPositionX();
        seen.homeY = home.GetPositionY();
        seen.homeZ = home.GetPositionZ();
        // The engine's proximity aggro (Creature::CanStartAttack): the template's detection range, not the fixed 20
        // of GetAttackDistance. A civilian and a creature immune to players start no attack on the bot (its first
        // refusals); an evading creature has the reach it will have at home, `busy` says it evades (AW7)
        if (creature && !pet && seen.side == Side::Enemy && creature->HasReactState(REACT_AGGRESSIVE) &&
            !creature->IsCivilian() && !creature->IsImmuneToPC())
            seen.reachYards = creature->GetAggroRange(bot) + creature->m_CombatDistance;
        // AT1b (AT.5): the engine's height band (Creature::CanStartAttack: 3 yd and the combat distance between the
        // two bodies' edges, WorldObject::GetDistanceZ), none for a flyer
        if (creature && !pet && !creature->CanFly())
            seen.bandYards =
                CREATURE_Z_ATTACK_RANGE + creature->m_CombatDistance + creature->GetObjectSize() + bot->GetObjectSize();
        // AW54 (§3.9 part 3): a creature that roams about its home (random movement) within its wander distance, at
        // its walking pace (AT1b; RandomMovementGenerator walks)
        if (creature && !pet && creature->GetDefaultMovementType() == RANDOM_MOTION_TYPE)
        {
            seen.wanderYards = creature->GetWanderDistance();
            seen.wanderSpeed = creature->GetSpeed(MOVE_WALK);
        }

        MovementGeneratorType const generator =
            creature ? creature->GetMotionMaster()->GetCurrentMovementGeneratorType() : NULL_MOTION_TYPE;
        seen.motion = MotionOf(unit, creature && !pet, generator);
        if (creature && creature->IsInEvadeMode())
            seen.busy = Busy::Evading;
        else if (unit->IsInCombat() || CastsAt(bot, unit))
            seen.busy = Busy::Fighting;
        else if (creature && generator == WAYPOINT_MOTION_TYPE)
        {
            seen.busy = Busy::OnPath;
            // Its velocity: toward the spline's next point at the spline's speed; 0 and 0 while it waits at a node
            Movement::MoveSpline const* spline = creature->movespline;
            if (spline && spline->Initialized() && !spline->Finalized())
            {
                G3D::Vector3 const next = spline->CurrentDestination();
                float const dx = next.x - seen.x;
                float const dy = next.y - seen.y;
                float const yards = std::hypot(dx, dy);
                if (yards > 0.1f)
                {
                    seen.moveX = dx / yards * spline->Velocity();
                    seen.moveY = dy / yards * spline->Velocity();
                }
            }
            RouteAhead(creature, spline, seen);
        }
        seen.fightsGuid = FightsGuidOf(bot, unit);
        seen.taggedByOther = creature && creature->hasLootRecipient() && !creature->isTappedBy(bot);
        return seen;
    }
};

// AS.59: the side's pet, the bot's living pet that stays (a hunter's pet, a warlock's demon, a lasting ghoul or water
// elemental); a timed summon, a guardian, a totem or a charmed unit is not. O(1)
Pet* SidePet(Player* bot)
{
    Pet* pet = bot->GetPet();
    return pet && pet->IsAlive() && !pet->isTemporarySummoned() ? pet : nullptr;
}

// Its maximum health over the side's (the bot's plus its own); 0 with no pet
float PetShareOf(Player* bot, Pet const* pet)
{
    if (!pet)
        return 0.0f;
    double const own = static_cast<double>(bot->GetMaxHealth());
    double const its = static_cast<double>(pet->GetMaxHealth());
    return own + its > 0.0 ? static_cast<float>(its / (own + its)) : 0.0f;
}

// The open fight's pet's health in percent; 0 when it died or went, or the fight opened with none
float FightPetPct(Player* bot, Store const& store)
{
    if (!store.fightPetGuid)
        return 0.0f;
    Pet* pet = bot->GetPet();
    return pet && pet->IsAlive() && pet->GetGUID().GetRawValue() == store.fightPetGuid ? pet->GetHealthPct() : 0.0f;
}

// The side's pet as Self and FightInput read it: the open fight's pet while a fight is open, else the living pet now
void FillSide(Player* bot, Store const* store, float& petShare, float& petPct)
{
    if (store && store->fightOpen)
    {
        petShare = store->fightPetShare;
        petPct = FightPetPct(bot, *store);
        return;
    }
    Pet const* pet = SidePet(bot);
    petShare = PetShareOf(bot, pet);
    petPct = pet ? pet->GetHealthPct() : 0.0f;
}

GearLevelRules::Worn WornBy(Player* bot)
{
    GearLevelRules::Worn worn;
    worn.titanGrip = bot->HasAura(49152);  // SPELL_TITAN_GRIP
    for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
    {
        Item const* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
        if (!item)
            continue;
        GearLevelRules::Slot& out = worn.slots[slot];
        out.present = true;
        out.itemLevel = item->GetTemplate()->ItemLevel;
        out.broken = item->IsBroken();
        out.twoHand = item->GetTemplate()->InventoryType == INVTYPE_2HWEAPON;
    }
    return worn;
}

double GearFactorOf(Player* bot, GearLevelRules::Worn const& worn)
{
    if (!GearLevelRules::AnyBroken(worn))
        return 1.0;
    Role const role = RoleOf(bot);
    return GearLevelRules::GearFactor(
        worn, GearLevelRules::WeaponSlotOf(role == Role::Tank || role == Role::Melee, bot->getClass()));
}

// AU23b (AU.25): the worth the bot fights with (Self::worth): the learned one, its start before the store exists, times
// its gear's factor
double GearedWorth(Store const* store, double gear)
{
    return (store ? AwarenessRules::WorthOf(store->worth) : AwarenessRules::WORTH_START) * gear;
}

double WorthNow(PlayerbotAI* botAI)
{
    Player* const bot = botAI ? botAI->GetBot() : nullptr;
    return bot ? GearedWorth(botAI->awareness.get(), GearFactorOf(bot, WornBy(bot))) : AwarenessRules::WORTH_START;
}

void FillSelf(PlayerbotAI* botAI, Player* bot, AwarenessRules::Self& self)
{
    self.guid = bot->GetGUID().GetRawValue();
    self.x = bot->GetPositionX();
    self.y = bot->GetPositionY();
    self.z = bot->GetPositionZ();
    self.level = bot->GetLevel();
    self.playerClass = bot->getClass();
    self.role = RoleOf(bot);
    self.healthPct = bot->GetHealthPct();
    self.powerPct = bot->GetPowerPct(bot->getPowerType());
    // A player (botAI null, the scene's AT3b) keeps the item level and worth defaults
    GearLevelRules::Worn const worn = botAI ? WornBy(bot) : GearLevelRules::Worn{};
    self.avgItemLevel = static_cast<float>(GearLevelRules::AverageItemLevel(worn));
    self.speed = bot->GetSpeed(MOVE_RUN);  // AT1b: a bot runs to its target, mounted or not
    self.fightsGuid = FightsGuidOf(bot, bot);
    Store const* const own = botAI ? botAI->awareness.get() : nullptr;
    self.worth = GearedWorth(own, GearFactorOf(bot, worn));
    FillSide(bot, own, self.petShare, self.petPct);
}

// The picture itself, what Fill and the scene's Snapshot share: the self, the one grid visit, the links and the line
// of sight of the kept units
void Build(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t nowMs, std::vector<std::uint32_t>* dead)
{
    Picture& picture = store.picture;
    picture = Picture{};
    store.deadSkipped = 0;
    FillSelf(botAI, bot, picture.self);
    Worker worker{bot, bot->GetGroup(), store, dead};
    Cell::VisitObjects(bot, worker, SIGHT_YARDS);
    AwarenessRules::LinkUp(picture);
    // Line of sight only for the kept units: a crowded town pays at most PICTURE_SIZE tests
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        Unit* unit = ObjectAccessor::GetUnit(*bot, ObjectGuid(picture.units[i].guid));
        picture.units[i].inSight = unit && bot->IsWithinLOSInMap(unit);
        if (botAI && unit && picture.units[i].type == UnitType::Player)
            HiddenMemory::Meet(botAI, unit);
    }
    picture.builtMs = nowMs;
    store.built = true;
}

void Fill(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t nowMs,
          std::vector<std::uint32_t>* dead = nullptr)
{
    PerfMonitorOperation* pmo =
        PerfMonitor::IsEnabled() ? sPerfMonitor.start(PERF_MON_VALUE, "surroundings", nullptr) : nullptr;
    auto const started = std::chrono::steady_clock::now();

    Build(botAI, bot, store, nowMs, dead);
    WorldPvp::MarkThreats(botAI, bot, store.picture, nowMs);
    Picture const& picture = store.picture;

    bool full = false;
    for (std::uint16_t const left : picture.leftOut)
        full = full || left > 0;
    if (full)
    {
        fillsFull.fetch_add(1, std::memory_order_relaxed);
        // Whether a unit that fights the bot was left out: only asked when the array was full
        bool attackerOut = false;
        if (bot->IsInCombat())
            for (Unit* attacker : bot->getAttackers())
                attackerOut = attackerOut || AwarenessRules::SlotOf(picture, attacker->GetGUID().GetRawValue()) ==
                                                 AwarenessRules::NOT_IN_PICTURE;
        if (attackerOut)
            fillsAttackerLeftOut.fetch_add(1, std::memory_order_relaxed);
    }

    store.fillUs = static_cast<std::uint32_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count());
    fills.fetch_add(1, std::memory_order_relaxed);
    fillMicros.fetch_add(store.fillUs, std::memory_order_relaxed);
    if (pmo)
        pmo->finish();
}

std::string NameOf(Player* bot, Seen const& unit)
{
    Unit* found = ObjectAccessor::GetUnit(*bot, ObjectGuid(unit.guid));
    return found ? found->GetName() : Acore::StringFormat("#{}", unit.entry);
}

std::string Whom(Seen const& unit)
{
    if (!unit.fightsGuid)
        return "nobody";
    if (unit.fightsIndex == AwarenessRules::THE_BOT)
        return "bot";
    if (unit.fightsIndex == AwarenessRules::NOT_IN_PICTURE)
        return "outside";
    return Acore::StringFormat("#{}", unit.fightsIndex);
}

std::string TotalsText()
{
    return Acore::StringFormat("fills {} full {} attacker-left-out {}", fills.load(std::memory_order_relaxed),
                               fillsFull.load(std::memory_order_relaxed),
                               fillsAttackerLeftOut.load(std::memory_order_relaxed));
}

// The whole listing of `aw look`: the header, one line per unit, the done line
std::vector<std::string> Listing(Player* bot, Store const& store)
{
    Picture const& picture = store.picture;
    AwarenessRules::Self const& self = picture.self;
    std::string const name = bot->GetName();
    std::vector<std::string> lines;
    lines.reserve(picture.count + 2);
    lines.push_back(Acore::StringFormat(
        "AW look {}: lvl {} {} ilvl {:.0f} hp {:.0f}% pw {:.0f}% at {:.1f} {:.1f} {:.1f} | units {} left out e{} a{} "
        "n{} dead skipped {} | built {} ago | fill {} us | totals {}",
        name, self.level, ChatHelper::FormatClass(self.playerClass), self.avgItemLevel, self.healthPct, self.powerPct,
        self.x, self.y, self.z, picture.count, picture.leftOut[SideIndex(Side::Enemy)],
        picture.leftOut[SideIndex(Side::Ally)], picture.leftOut[SideIndex(Side::Neither)], store.deadSkipped,
        getMSTimeDiff(picture.builtMs, getMSTime()), store.fillUs, TotalsText()));
    std::array<std::uint32_t, static_cast<std::size_t>(Side::Count)> sides{};
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        Seen const& unit = picture.units[i];
        ++sides[SideIndex(unit.side)];
        // AW50a: a creature on a path, as the engine moves it now: its motion, spline and waypoint node (paused at
        // a node or turning; the listing only, not the picture)
        std::string motion;
        if (unit.busy == AwarenessRules::Busy::OnPath)
            if (Creature const* creature = ObjectAccessor::GetCreature(*bot, ObjectGuid(unit.guid)))
            {
                Movement::MoveSpline const& spline = *creature->movespline;
                motion = Acore::StringFormat(
                    " | motion {} node {} spline {}",
                    int(creature->GetMotionMaster()->GetCurrentMovementGeneratorType()),
                    creature->GetCurrentWaypointID(),
                    spline.Finalized()
                        ? std::string("done")
                        : Acore::StringFormat("to {:.1f} {:.1f} left {} ms", spline.FinalDestination().x,
                                              spline.FinalDestination().y, spline.Duration() - spline.timePassed()));
            }
        lines.push_back(Acore::StringFormat(
            "AW unit {} {} | {} {} | {} | d{:+} {} | hp {:.0f}% | {:.1f} yd | reach {:.1f} | band {} | {} -> {} | "
            "{}{}{}{}",
            i, NameOf(bot, unit), AwarenessRules::Word(unit.side), AwarenessRules::Word(unit.kind),
            AwarenessRules::Word(unit.type), int(unit.levelDiff), AwarenessRules::Word(unit.rank), unit.healthPct,
            AwarenessRules::DistanceToDisc(unit, self.x, self.y), unit.reachYards,
            unit.bandYards >= AwarenessRules::NO_BAND_YARDS ? std::string("any")
                                                            : Acore::StringFormat("{:.1f}", unit.bandYards),
            AwarenessRules::Word(unit.busy), Whom(unit), unit.inSight ? "sight" : "no sight",
            unit.moveX != 0.0f || unit.moveY != 0.0f
                ? Acore::StringFormat(" | move {:.2f} {:.2f} at {:.1f} {:.1f}", unit.moveX, unit.moveY, unit.x, unit.y)
                : std::string(),
            unit.aheadCount ? Acore::StringFormat(" | ahead {} to {:.1f} {:.1f}", unit.aheadCount,
                                                  unit.aheadX[unit.aheadCount - 1], unit.aheadY[unit.aheadCount - 1])
                            : std::string(),
            motion));
    }
    lines.push_back(Acore::StringFormat("AW look done: {} units {} enemies {} allies {} neither {}", name,
                                        picture.count, sides[SideIndex(Side::Enemy)], sides[SideIndex(Side::Ally)],
                                        sides[SideIndex(Side::Neither)]));
    return lines;
}

// The bot's store after a Look, or null with the error sent when the bot is not in the world
Store* LookedUp(ChatHandler* handler, PlayerbotAI* botAI)
{
    Player* bot = botAI->GetBot();
    if (!bot || !bot->IsInWorld())
    {
        handler->SendErrorMessage("AW: the bot is not in the world");
        return nullptr;
    }
    Look(botAI);
    return botAI->awareness.get();
}

std::string_view Trimmed(std::string_view text)
{
    while (!text.empty() && text.front() == ' ')
        text.remove_prefix(1);
    while (!text.empty() && text.back() == ' ')
        text.remove_suffix(1);
    return text;
}

float AssistRadius() { return sWorld->getFloatConfig(CONFIG_CREATURE_FAMILY_ASSISTANCE_RADIUS); }

// AU5c: the clauses of Creature::CanAssistTo (its faction branch), line for line in its order, read for a hidden bot
AwarenessRules::AssistClauses ClausesOf(Creature const* callee, Creature const* caller, Unit const* enemy)
{
    AwarenessRules::AssistClauses clauses;
    clauses.aggressive = callee->HasReactState(REACT_AGGRESSIVE);
    clauses.alive = callee->IsAlive();
    clauses.evading = callee->IsInEvadeMode();
    clauses.enemyEvading = enemy->IsCreature() && enemy->ToCreature()->IsInEvadeMode();
    clauses.civilian = callee->IsCivilian();
    clauses.unselectable =
        callee->HasUnitFlag(UNIT_FLAG_NON_ATTACKABLE | UNIT_FLAG_NOT_SELECTABLE) || callee->IsImmuneToNPC();
    clauses.engaged = callee->IsEngaged();
    clauses.owned = !callee->GetCharmerOrOwnerGUID().IsEmpty();
    clauses.ignoresCalls =
        callee->GetCreatureTemplate()->HasFlagsExtra(CREATURE_FLAG_EXTRA_IGNORE_ALL_ASSISTANCE_CALLS);
    clauses.answersFaction = callee->GetFaction() == caller->GetFaction() && callee->RespondsToCallForHelp();
    clauses.hostile = callee->IsHostileTo(enemy);
    clauses.sees = callee->CanSeeOrDetect(enemy);
    clauses.seesUnhidden = callee->CanSeeOrDetect(enemy, true);
    return clauses;
}

// The engine's part of one call (Creature::CallAssistance, AnyAssistCreatureInRangeCheck) without its sight: whether
// `callee` would assist `caller` against the bot
// AU5c (AU.15): asked as if the bot were seen. The engine answers first; only a refusal of a `hidden` bot (stealth or
// invisibility, which its attack breaks before the call) is asked again by the clauses with the sight clause unhidden.
// A core change to CanAssistTo can make that second answer drift only for a hidden bot, never for a seen one
bool AnswersUnsighted(Creature const* caller, Creature const* callee, Player const* bot, bool hidden)
{
    return callee->CanAssistTo(caller, bot) ||
           (hidden && AwarenessRules::AnswersAsSeen(ClausesOf(callee, caller, bot), true));
}

// AU5b: the one engine test of the call, asked per pair by the chain: that, and whether the one that calls sees it
// (`sight`: the caller, or the bot when the target calls from the bot's place)
bool AnswersCall(Creature const* caller, Creature const* callee, WorldObject const* sight, Player const* bot,
                 bool hidden)
{
    return AnswersUnsighted(caller, callee, bot, hidden) && sight->IsWithinLOSInMap(callee);
}

bool Hidden(Player const* bot) { return bot->HasStealthAura() || bot->HasInvisibilityAura(); }

// The engine's questions on the place test's answers (AwarenessRules::CallChain): the target's call at its place, and
// with `reach` Chain (AU5b, AU.15, the take) every creature the calls reach from there and from the bot's place when
// it opens from range, each looked up once. Slots of `picture`, which must be the bot's current picture
AwarenessRules::UnitList JoinersIn(Player* bot, Picture const& picture, std::int16_t slot,
                                   AwarenessRules::CallReach reach = AwarenessRules::CallReach::OneHop)
{
    AwarenessRules::UnitList joiners;
    if (slot < 0 || slot >= picture.count)
        return joiners;
    Seen const& centre = picture.units[slot];
    Creature* target = ObjectAccessor::GetCreature(*bot, ObjectGuid(centre.guid));
    // The engine calls no help for a pet or a charmed creature
    if (!target || target->IsPet() || target->IsCharmed())
        return joiners;
    std::array<Creature*, AwarenessRules::PICTURE_SIZE> creatures{};
    creatures[static_cast<std::size_t>(slot)] = target;
    std::uint32_t found = AwarenessRules::UnitBit(static_cast<std::size_t>(slot));
    auto creatureAt = [&](std::int16_t ref)
    {
        std::size_t const at = static_cast<std::size_t>(ref);
        if (!(found & AwarenessRules::UnitBit(at)))
        {
            found |= AwarenessRules::UnitBit(at);
            creatures[at] = ObjectAccessor::GetCreature(*bot, ObjectGuid(picture.units[at].guid));
        }
        return creatures[at];
    };
    bool const hidden = Hidden(bot);
    auto asks = [&](std::int16_t callerRef, std::int16_t calleeRef, bool atBot)
    {
        Creature const* caller = creatureAt(callerRef);
        Creature const* callee = creatureAt(calleeRef);
        return caller && callee &&
               AnswersCall(caller, callee, atBot ? static_cast<WorldObject const*>(bot) : caller, bot, hidden);
    };
    bool const fromBot = reach == AwarenessRules::CallReach::Chain && AwarenessRules::OpensFromRange(picture.self.role);
    joiners = AwarenessRules::CallChain(picture, slot, AssistRadius(), reach, fromBot, asks);
    // AT6a (AT.9): the target's formation, whatever its members' side and place (AwarenessRules::JoinFormation). Its
    // rule is the target's own row's, as the engine reads it at the engage; read through the group, never the
    // formation manager's map (its operator[] inserts)
    CreatureGroup const* formation = target->GetFormation();
    if (!formation)
        return joiners;
    CreatureGroup::CreatureGroupMemberType const& members = formation->GetMembers();
    auto const own = members.find(target);
    if (own == members.end())
        return joiners;
    AwarenessRules::UnitList inPicture;
    for (auto const& entry : members)
    {
        Creature* member = entry.first;
        if (!member || member == target || inPicture.size >= AwarenessRules::PICTURE_SIZE)
            continue;
        std::int16_t const ref = AwarenessRules::SlotOf(picture, member->GetGUID().GetRawValue());
        if (ref >= 0 && member->IsValidAttackTarget(bot))
            inPicture.refs[inPicture.size++] = ref;
    }
    AwarenessRules::JoinFormation(picture, slot, joiners, inPicture, own->second.groupAI,
                                  formation->GetLeader() == target);
    return joiners;
}

// AT1b (AT.5): of the units whose join on the bot's approach to `slot` hangs on the approach's end seeing them
// (AwarenessRules::EndRaysWanted), those the engine says do not see the target's place: AsTaken's `endBlind`. A
// creature the bot cannot find keeps the picture's word. Slots of `picture`, the bot's current picture
std::uint32_t EndBlindIn(Player* bot, Picture const& picture, std::int16_t slot, AwarenessRules::UnitList const& joins)
{
    std::uint32_t const wanted = AwarenessRules::EndRaysWanted(picture, slot, joins);
    if (!wanted)
        return 0;
    Seen const& aim = picture.units[slot];
    std::uint32_t blind = 0;
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        if (!(wanted & AwarenessRules::UnitBit(i)))
            continue;
        Creature* creature = ObjectAccessor::GetCreature(*bot, ObjectGuid(picture.units[i].guid));
        // IsWithinLOS raises the point by the asker's height: the line ends at the bot's eyes at the target's place
        if (creature &&
            !creature->IsWithinLOS(aim.x, aim.y, aim.z + bot->GetCollisionHeight() - creature->GetCollisionHeight()))
            blind |= AwarenessRules::UnitBit(i);
    }
    return blind;
}

// AS9: one `end` row for an order's wait clock that ends (cleared, or replaced by a new clock), by the order's owner
void WaitEndRow(Store const& store, Player* bot, AwarenessRules::WaitClock const& next)
{
    if (!bot || !AwarenessRules::EndRowDue(store.waitClock, next, store.waitOwner, store.waitRowed))
        return;
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Target, "end", "order",
                       static_cast<float>(static_cast<std::int64_t>(GetEpochTime().count()) - store.waitClock.since));
}

// A clock event of the pick's wait (AwarenessRules::ClockAfter): the wait ends, and its rows may come again
void EndWait(Store& store, Player* bot, AwarenessRules::ClockEvent event)
{
    WaitEndRow(store, bot, AwarenessRules::ClockAfter(store.waitClock, event));
    store.waitClock = AwarenessRules::ClockAfter(store.waitClock, event);
    store.waiting = false;
    store.waitRowed = false;
    store.crowdedRowed = false;
    store.holdLook = 0;
}

// The store after a wait's answer by `caller` (the pick's GRIND_WAIT, the hold's HoldOwner): a new clock (set,
// cleared, or begun again) or another caller makes the rows due again (AwarenessRules::RowAfter). True when this
// answer's `wait` or `crowded` row is due (the first of its kind on this clock by this caller)
bool KeepWait(Store& store, Player* bot, std::uint32_t caller, AwarenessRules::WaitClock const& clock, bool wait,
              bool crowded, float x, float y, float z)
{
    WaitEndRow(store, bot, clock);
    bool const newClock = store.waitClock.set != clock.set || store.waitClock.since != clock.since;
    AwarenessRules::RowStep const rows =
        AwarenessRules::RowAfter(AwarenessRules::WaitRows{store.waitRowed, store.crowdedRowed, store.waitOwner},
                                 newClock, caller, wait, crowded);
    store.waitRowed = rows.rows.waitRowed;
    store.crowdedRowed = rows.rows.crowdedRowed;
    store.waitOwner = rows.rows.owner;
    store.waitClock = clock;
    store.waitMapId = bot->GetMapId();
    store.waitInstanceId = bot->GetInstanceId();
    store.waiting = wait;
    if (wait)
    {
        store.waitX = x;
        store.waitY = y;
        store.waitZ = z;
    }
    return rows.due;
}

// The creature a test names: `<entry>` (the nearest of that entry), `guid:<counter>`, or a name (`_` for a space,
// the nearest of that name). Its slot, or NOT_IN_PICTURE
std::int16_t NamedCreature(Player* bot, Picture const& picture, std::string_view text)
{
    Optional<std::uint32_t> const entry = Acore::StringTo<std::uint32_t>(text);
    Optional<std::uint32_t> const counter =
        text.substr(0, 5) == "guid:" ? Acore::StringTo<std::uint32_t>(text.substr(5)) : Optional<std::uint32_t>();
    std::string name(text);
    std::replace(name.begin(), name.end(), '_', ' ');
    std::int16_t best = AwarenessRules::NOT_IN_PICTURE;
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        Seen const& unit = picture.units[i];
        if (unit.type != UnitType::Creature)
            continue;
        bool matches = false;
        if (entry)
            matches = unit.entry == *entry;
        else if (counter)
            matches = ObjectGuid(unit.guid).GetCounter() == *counter;
        else
            matches = StringEqualI(NameOf(bot, unit), name);
        if (matches && (best < 0 || AwarenessRules::Nearer(unit, picture.units[best], picture.self.x, picture.self.y)))
            best = static_cast<std::int16_t>(i);
    }
    return best;
}

// The unit `aw judge ... sides|target` names: a name first (`_` for a space; a player, a pet or a creature, the
// nearest of that name), else NamedCreature's `<entry>` or `guid:<counter>`, which name creatures only (a player's
// counter can equal a creature's). Its slot, or NOT_IN_PICTURE
std::int16_t PickUnit(Player* bot, Picture const& picture, std::string_view text)
{
    std::string name(text);
    std::replace(name.begin(), name.end(), '_', ' ');
    std::int16_t best = AwarenessRules::NOT_IN_PICTURE;
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        Seen const& unit = picture.units[i];
        if (StringEqualI(NameOf(bot, unit), name) &&
            (best < 0 || AwarenessRules::Nearer(unit, picture.units[best], picture.self.x, picture.self.y)))
            best = static_cast<std::int16_t>(i);
    }
    return best >= 0 ? best : NamedCreature(bot, picture, text);
}

// A strength in thousandths as the rules' figure (2.500 for a player at its level and full health)
double Figure(std::uint32_t thousandths) { return static_cast<double>(thousandths) / 1000.0; }

// The slots of a list as ` #a,#b`, empty for none
std::string SlotsText(AwarenessRules::UnitList const& list)
{
    std::string text;
    for (std::uint8_t i = 0; i < list.size; ++i)
        text += Acore::StringFormat("{}#{}", i ? "," : " ", list.refs[i]);
    return text;
}

// The names in a list, sorted, comma separated, a space as `_`; `none` for empty
// `leavesOut`: which units to pass over
template <typename LeavesOut>
std::string NamesText(Player* bot, Picture const& picture, AwarenessRules::UnitList const& list,
                      LeavesOut const& leavesOut)
{
    std::vector<std::string> names;
    for (std::uint8_t i = 0; i < list.size; ++i)
    {
        std::int16_t const ref = list.refs[i];
        bool const inPicture = ref >= 0 && ref < picture.count;
        if (!inPicture || !leavesOut(picture.units[ref]))
            names.push_back(inPicture ? NameOf(bot, picture.units[ref]) : bot->GetName());
    }
    std::sort(names.begin(), names.end());
    std::string text;
    for (std::string const& name : names)
        text += (text.empty() ? "" : ",") + name;
    std::replace(text.begin(), text.end(), ' ', '_');
    return text.empty() ? "none" : text;
}

std::string NamesText(Player* bot, Picture const& picture, AwarenessRules::UnitList const& list)
{
    return NamesText(bot, picture, list, [](Seen const&) { return false; });
}

// The names to hold against what a test asks for in `lists` under `word` (`helpers=` or `enemies=`): without the pets
// and summons the test does not name, when it names their owner on that side or asks about him (`judged`)
std::string AskedNamesText(Player* bot, Picture const& picture, AwarenessRules::UnitList const& list,
                           std::uint64_t judged, std::string_view word, std::vector<std::string> const& lists)
{
    std::vector<std::string_view> asked;
    for (std::string const& text : lists)
        if (text.starts_with(word))
            asked = Acore::Tokenize(std::string_view(text).substr(word.size()), ',', false);
    auto const named = [&asked](std::string const& name)
    { return std::find(asked.begin(), asked.end(), name) != asked.end(); };
    auto const leavesOut = [&](Seen const& seen)
    {
        Unit* const unit = ObjectAccessor::GetUnit(*bot, ObjectGuid(seen.guid));
        Player* const owner = unit && !unit->IsPlayer() ? unit->GetCharmerOrOwnerPlayerOrPlayerItself() : nullptr;
        std::string name = unit ? unit->GetName() : "";
        std::replace(name.begin(), name.end(), ' ', '_');
        return owner && !named(name) && (owner->GetGUID().GetRawValue() == judged || named(owner->GetName()));
    };
    return std::string(word) + NamesText(bot, picture, list, leavesOut);
}

// Who would join the named target, as `aw look` and `aw check` print it
struct Join
{
    std::int16_t target = AwarenessRules::NOT_IN_PICTURE;
    AwarenessRules::UnitList joiners;
    std::string names;  // `<name> #<slot> <yd from the target>`, comma separated
    std::string line;   // `AW join <target> #<slot> entry <e> guid <counter> radius <yd> -> <n>: <names>`
};

Join JoinOf(Player* bot, Picture const& picture, std::string_view text)
{
    Join join;
    join.target = NamedCreature(bot, picture, text);
    if (join.target < 0)
    {
        join.line = Acore::StringFormat("AW join {}: not a creature in the picture", text);
        return join;
    }
    Seen const& target = picture.units[join.target];
    join.joiners = JoinersIn(bot, picture, join.target, AwarenessRules::CallReach::Chain);
    for (std::uint8_t i = 0; i < join.joiners.size; ++i)
    {
        Seen const& unit = picture.units[join.joiners.refs[i]];
        join.names += Acore::StringFormat("{}{} #{} {:.1f} yd", i ? ", " : "", NameOf(bot, unit), join.joiners.refs[i],
                                          AwarenessRules::PlanarDistance(unit.x, unit.y, target.x, target.y));
    }
    join.line = Acore::StringFormat("AW join {} #{} entry {} guid {} radius {:.1f} -> {}: {}", NameOf(bot, target),
                                    join.target, target.entry, ObjectGuid(target.guid).GetCounter(), AssistRadius(),
                                    join.joiners.size, join.names.empty() ? "nobody" : join.names);
    return join;
}

constexpr char const* CHECK_USAGE =
    "Usage: .playerbots aw check <bot> [enemies|allies|neither|group|guards|enemyplayers|sight|nosight=|>=<n>] "
    "[entries=<e1,e2..> spawns=|>=<n>] [target=<entry|guid:<counter>|name> [joins=|>=<n>]] [reach=<target>] "
    "[reached=<tenths of yd> [within=<yd>]] [busy=<entry>:<idle|path|evading|dead|fighting>] "
    "[fights=<entry>:<bot|player name>]";

// What a check asks for
struct CheckWants
{
    struct Count
    {
        std::string_view name;
        bool atLeast = false;
        std::uint32_t value = 0;
    };
    // busy=<entry>:<state> and fights=<entry>:<whom>
    struct Of
    {
        std::uint32_t entry = 0;
        std::string_view word;
    };
    std::vector<Count> counts;
    std::vector<std::uint32_t> entries;
    std::string_view target;
    std::string_view reach;
    Optional<std::uint32_t> reachedTenths;
    Optional<float> within;
    std::vector<Of> busy;
    std::vector<Of> fights;

    bool Has(std::string_view name) const
    {
        return std::any_of(counts.begin(), counts.end(), [name](Count const& c) { return c.name == name; });
    }
};

bool IsCountWord(std::string_view name)
{
    for (std::string_view const word :
         {"enemies", "allies", "neither", "group", "guards", "spawns", "joins", "sight", "nosight", "enemyplayers"})
        if (name == word)
            return true;
    return false;
}

bool IsBusyWord(std::string_view word)
{
    for (std::uint8_t busy = 0; busy < static_cast<std::uint8_t>(Busy::Count); ++busy)
        if (word == AwarenessRules::Word(static_cast<Busy>(busy)))
            return true;
    return false;
}

// One `<entry>:<word>` value
bool ParseOf(std::string_view value, CheckWants::Of& of)
{
    std::size_t const colon = value.find(':');
    if (colon == std::string_view::npos || colon + 1 >= value.size())
        return false;
    Optional<std::uint32_t> const entry = Acore::StringTo<std::uint32_t>(value.substr(0, colon));
    of.entry = entry.value_or(0);
    of.word = value.substr(colon + 1);
    return entry.has_value();
}

// The check's words; false for a malformed check, a fixture fault found before any look
bool ParseCheck(std::string_view rest, CheckWants& wants)
{
    std::string_view text = Trimmed(rest);
    if (text.empty())
        return false;
    while (!text.empty())
    {
        std::size_t const cut = text.find(' ');
        std::string_view const token = text.substr(0, cut);
        text = cut == std::string_view::npos ? std::string_view() : Trimmed(text.substr(cut));
        std::size_t const eq = token.find('=');
        if (eq == std::string_view::npos || eq == 0 || eq + 1 >= token.size())
            return false;
        bool const atLeast = token[eq - 1] == '>';
        std::string_view const name = token.substr(0, atLeast ? eq - 1 : eq);
        std::string_view const value = token.substr(eq + 1);
        if (IsCountWord(name))
        {
            Optional<std::uint32_t> const number = Acore::StringTo<std::uint32_t>(value);
            if (!number)
                return false;
            wants.counts.push_back({name, atLeast, *number});
            continue;
        }
        if (atLeast)
            return false;
        if (name == "entries")
        {
            for (std::string_view list = value; !list.empty();)
            {
                std::size_t const comma = list.find(',');
                Optional<std::uint32_t> const entry = Acore::StringTo<std::uint32_t>(list.substr(0, comma));
                if (!entry)
                    return false;
                wants.entries.push_back(*entry);
                list = comma == std::string_view::npos ? std::string_view() : list.substr(comma + 1);
            }
        }
        else if (name == "target")
            wants.target = value;
        else if (name == "reach")
            wants.reach = value;
        else if (name == "reached")
        {
            wants.reachedTenths = Acore::StringTo<std::uint32_t>(value);
            if (!wants.reachedTenths)
                return false;
        }
        else if (name == "within")
        {
            wants.within = Acore::StringTo<float>(value);
            if (!wants.within || *wants.within < 0.0f)
                return false;
        }
        else if (name == "busy" || name == "fights")
        {
            CheckWants::Of of;
            if (!ParseOf(value, of) || (name == "busy" && !IsBusyWord(of.word)))
                return false;
            (name == "busy" ? wants.busy : wants.fights).push_back(of);
        }
        else
            return false;
    }
    // entries= and spawns= come together, joins= needs its target, within= belongs to reached=
    bool const paired = wants.entries.empty() != wants.Has("spawns");
    return paired && (!wants.Has("joins") || !wants.target.empty()) && (!wants.within || wants.reachedTenths);
}
// The picture, rebuilt first when older than its age: FRESH_IN_FIGHT_MS in a fight, for a dead bot (a body or a
// ghost) and for every `strict` read (the point judgement and the search, AW7), FRESH_OUTSIDE_MS otherwise
Picture const& Read(PlayerbotAI* botAI, bool strict)
{
    std::unique_ptr<Store>& own = botAI->awareness;
    if (!own)
        own = std::make_unique<Store>();
    Store& store = *own;
    reads.fetch_add(1, std::memory_order_relaxed);
    Player* bot = botAI->GetBot();
    if (!bot || !bot->IsInWorld())
        return store.picture;
    std::uint32_t const nowMs = getMSTime();
    bool const inFight = strict || bot->IsInCombat() || !bot->IsAlive();
    if (!store.built || !AwarenessRules::IsFresh(getMSTimeDiff(store.picture.builtMs, nowMs), inFight))
        Fill(botAI, bot, store, nowMs);
    return store.picture;
}

// The search's walkable test of one candidate from the centre; `ground` gets the map's height there
bool WalkableFrom(Player* bot, Position const& centre, AwarenessRules::Spot const& spot, float& ground)
{
    Map* map = bot->GetMap();
    float const centreZ = centre.GetPositionZ();
    ground = map->GetHeight(bot->GetPhaseMask(), spot.x, spot.y, centreZ + AwarenessRules::WALK_Z_YARDS, true,
                            2.0f * AwarenessRules::WALK_Z_YARDS);
    if (ground <= INVALID_HEIGHT || std::fabs(ground - centreZ) > AwarenessRules::WALK_Z_YARDS)
        return false;
    // AS9: refuse water a bot would swim in (or lava and slime), not the shallows it wades
    LiquidData const liquid =
        map->GetLiquidData(bot->GetPhaseMask(), spot.x, spot.y, ground, bot->GetCollisionHeight(), {});
    if ((liquid.Status & MAP_LIQUID_STATUS_SWIMMING) &&
        ((liquid.Flags & (MAP_LIQUID_TYPE_MAGMA | MAP_LIQUID_TYPE_SLIME)) ||
         !AwarenessRules::WadeOk(liquid.Level, ground)))
        return false;
    float const straight = AwarenessRules::PlanarDistance(centre.GetPositionX(), centre.GetPositionY(), spot.x, spot.y);
    if (straight < 1.0f)
        return true;
    PathGenerator path(bot);
    path.CalculatePath(centre.GetPositionX(), centre.GetPositionY(), centreZ, spot.x, spot.y, ground, false);
    // A complete path on the mesh: no shortcut, no partial or cut path, no end off the mesh
    PathType const type = path.GetPathType();
    if (!(type & PATHFIND_NORMAL) || (type & (PATHFIND_SHORTCUT | PATHFIND_INCOMPLETE | PATHFIND_NOPATH |
                                              PATHFIND_NOT_USING_PATH | PATHFIND_SHORT | PATHFIND_FARFROMPOLY)))
        return false;
    Movement::PointsArray const& points = path.GetPath();
    float length = 0.0f;
    for (std::size_t i = 1; i < points.size(); ++i)
        length += AwarenessRules::PlanarDistance(points[i - 1].x, points[i - 1].y, points[i].x, points[i].y);
    return length <= AwarenessRules::WALK_DETOUR * straight + AwarenessRules::WALK_DETOUR_YARDS;
}

// The words after expect=, comma separated, each one of `known`
bool ParseExpect(std::string_view text, std::vector<std::string_view>& words,
                 std::vector<std::string_view> const& known)
{
    while (!text.empty())
    {
        std::size_t const comma = text.find(',');
        std::string_view const word = text.substr(0, comma);
        if (std::find(known.begin(), known.end(), word) == known.end())
            return false;
        words.push_back(word);
        text = comma == std::string_view::npos ? std::string_view() : text.substr(comma + 1);
    }
    return !words.empty();
}

// The words of a command, split on spaces
std::vector<std::string_view> Words(std::string_view text)
{
    std::vector<std::string_view> words;
    text = Trimmed(text);
    while (!text.empty())
    {
        std::size_t const space = text.find(' ');
        words.push_back(text.substr(0, space));
        text = space == std::string_view::npos ? std::string_view() : Trimmed(text.substr(space));
    }
    return words;
}

// AW55: `takeable` is the rise's one line at the bot's worth (AwarenessRules::TakeableAtRise)
std::string AnswerText(Player* bot, AwarenessRules::PointAnswer const& answer, double worth)
{
    std::string name = "none";
    if (answer.nearest)
    {
        Unit* nearest = ObjectAccessor::GetUnit(*bot, ObjectGuid(answer.nearest));
        name = Acore::StringFormat("{} guid {}", nearest ? nearest->GetName() : std::string("?"),
                                   ObjectGuid(answer.nearest).GetCounter());
    }
    return Acore::StringFormat(
        "{} reaching {} nearest {} clearance {:.1f} top d{:+} {} {} {} weight {:.3f} support {:.3f}",
        answer.clear ? "clear" : "reached", answer.reaching, name, answer.clearance, int(answer.topLevelDiff),
        AwarenessRules::Word(answer.topRank), answer.inView ? "inview" : "outview",
        AwarenessRules::TakeableAtRise(answer, worth) ? "takeable" : "untakeable", Figure(answer.weight),
        Figure(answer.support));
}

// The reply of `aw judge` and `aw safe`: the line, and with expect= the test's verdict line
void Reply(ChatHandler* handler, Player* bot, std::string const& line, std::vector<std::string_view> const& expect,
           std::vector<std::string_view> const& got)
{
    LOG_INFO("playerbots", "{}", line);
    if (expect.empty())
    {
        handler->SendSysMessage(line);
        return;
    }
    std::string missed;
    for (std::string_view const word : expect)
        if (std::find(got.begin(), got.end(), word) == got.end())
            missed += Acore::StringFormat("{}{}", missed.empty() ? "" : ",", word);
    std::string const reply =
        missed.empty() ? Acore::StringFormat("FIXTURE check {}: ok, {}", bot->GetName(), line)
                       : Acore::StringFormat("FIXTURE check {}: gap, want {}; {}", bot->GetName(), missed, line);
    LOG_INFO("playerbots", "{}", reply);
    handler->SendSysMessage(reply);
}

constexpr char const* JUDGE_USAGE =
    "Usage: .playerbots aw judge <bot> point <x> <y> <z> | from <self|entry|guid:<counter>|name> "
    "<here|home|ahead <yd>|behind <yd>|toward <yd>|away <yd>> "
    "[expect=<clear|reached|inview|outview|takeable|untakeable|supported|unsupported,..>] | "
    "sides <self|name|entry|guid:<counter>> [helpers=<none|name,..>] [enemies=<none|name,..>] "
    "[expect=<holds|outweighed>] | "
    "target <name|entry|guid:<counter>> [expect=<take|leave|none|strong|many|unknown|joins0,..>] | "
    "fight [expect=<stay|leave|none|judged|player|helped|instance|fled,..>]";
constexpr char const* SAFE_USAGE =
    "Usage: .playerbots aw safe <bot> <radius 0..46.5> [expect=<found|none|clear|reached,..>]";
// The search's largest radius: the centre and 6 rings fill CANDIDATES_MAX
constexpr float SAFE_RADIUS_MAX = 6.0f * AwarenessRules::RING_STEP_YARDS;
}  // namespace

std::uint64_t FightsWhom(Player* bot, Unit* unit) { return FightsGuidOf(bot, unit); }

Picture const* OpenWorldPicture(PlayerbotAI* botAI)
{
    Player* const fighter = botAI->GetBot();
    if (fighter && fighter->IsInWorld() && !fighter->GetMap()->Instanceable() &&
        fighter->GetCombatManager().HasPvPCombat())
        return &Read(botAI, false);

    Store const* const store = botAI->awareness.get();
    Player const* const bot = botAI->GetBot();
    if (!store || !store->built || !bot || !bot->IsInWorld() || bot->GetMap()->Instanceable() ||
        !AwarenessRules::IsFresh(getMSTimeDiff(store->picture.builtMs, getMSTime()),
                                 bot->IsInCombat() || !bot->IsAlive()))
        return nullptr;
    return &store->picture;
}

Picture const& Look(PlayerbotAI* botAI) { return Read(botAI, false); }

bool OnPath(Creature const* creature)
{
    return MotionOf(creature, true, creature->GetMotionMaster()->GetCurrentMovementGeneratorType()) == Motion::Path;
}

bool Answers(Player const* bot, Creature const* caller, Creature const* callee)
{
    return caller && callee && !caller->IsPet() && !caller->IsCharmed() &&
           AnswersUnsighted(caller, callee, bot, Hidden(bot));
}

void Snapshot(PlayerbotAI* botAI, Player* subject, Store& into)
{
    if (!subject || !subject->IsInWorld())
    {
        into.picture = Picture{};
        into.built = false;
        return;
    }
    Build(botAI, subject, into, getMSTime(), nullptr);
}

AwarenessRules::PointAnswer JudgePoint(PlayerbotAI* botAI, Position const& position)
{
    PerfMonitorOperation* pmo =
        PerfMonitor::IsEnabled() ? sPerfMonitor.start(PERF_MON_VALUE, "awareness point", nullptr) : nullptr;
    Picture const& picture = Read(botAI, true);
    Player* bot = botAI->GetBot();
    AwarenessRules::PointAnswer answer;
    if (bot && bot->IsInWorld())
        answer = AwarenessRules::JudgePoint(picture, position.GetPositionX(), position.GetPositionY());
    if (pmo)
        pmo->finish();
    return answer;
}

AwarenessRules::SidesAnswer JudgeSides(PlayerbotAI* botAI, std::uint64_t unitGuid)
{
    PerfMonitorOperation* pmo =
        PerfMonitor::IsEnabled() ? sPerfMonitor.start(PERF_MON_VALUE, "awareness sides", nullptr) : nullptr;
    Picture const& picture = Read(botAI, true);
    Player* bot = botAI->GetBot();
    AwarenessRules::SidesAnswer answer;
    std::int16_t const slot = unitGuid ? AwarenessRules::SlotOf(picture, unitGuid) : AwarenessRules::THE_BOT;
    // A unit not in the picture is in no fight the picture knows: it holds with theirs 0, the answer's default
    if (bot && bot->IsInWorld() && slot != AwarenessRules::NOT_IN_PICTURE)
        answer = AwarenessRules::JudgeSides(picture, slot);
    if (pmo)
        pmo->finish();
    return answer;
}

AwarenessRules::TargetAnswer JudgeTarget(PlayerbotAI* botAI, std::uint64_t targetGuid)
{
    PerfMonitorOperation* pmo =
        PerfMonitor::IsEnabled() ? sPerfMonitor.start(PERF_MON_VALUE, "awareness target", nullptr) : nullptr;
    Picture const& picture = Read(botAI, true);
    Player* bot = botAI->GetBot();
    AwarenessRules::TargetAnswer answer;
    if (bot && bot->IsInWorld())
    {
        // The joiners on this same picture: JoinersOf would Look again, and a rebuild between would renumber the slots
        std::int16_t const slot = AwarenessRules::SlotOf(picture, targetGuid);
        AwarenessRules::UnitList const joins = JoinersIn(bot, picture, slot, AwarenessRules::CallReach::Chain);
        answer = AwarenessRules::JudgeTarget(picture, AwarenessRules::THE_BOT, slot, joins, CareStretch(botAI),
                                             EndBlindIn(bot, picture, slot, joins));
    }
    if (pmo)
        pmo->finish();
    return answer;
}

namespace
{
// The take's target and its joiners kept for the fight that opens on it (OnFightOpen marks them in its rows): the
// pick's and the walk's attack's, each overwriting the last
void KeepNamed(Store& store, Picture const& picture, std::uint64_t target, AwarenessRules::UnitList const& joins)
{
    store.namedTarget = target;
    store.namedCount = 0;
    for (std::uint8_t i = 0; i < joins.size && store.namedCount < NAMED_KEPT; ++i)
    {
        std::int16_t const ref = joins.refs[i];
        if (ref >= 0 && ref < picture.count)
            store.namedJoiners[store.namedCount++] = picture.units[ref].guid;
    }
}
}  // namespace

TargetPick PickTarget(PlayerbotAI* botAI, TargetOffer const* offers, std::size_t count, bool waits)
{
    PerfMonitorOperation* pmo =
        PerfMonitor::IsEnabled() ? sPerfMonitor.start(PERF_MON_VALUE, "awareness target", nullptr) : nullptr;
    Picture const& picture = Read(botAI, true);
    Player* bot = botAI->GetBot();
    TargetPick pick;
    if (!bot || !bot->IsInWorld())
    {
        if (pmo)
            pmo->finish();
        return pick;
    }
    Store& store = *botAI->awareness;
    if (waits && store.waitClock.set &&
        (store.waitMapId != bot->GetMapId() || store.waitInstanceId != bot->GetInstanceId()))
        EndWait(store, bot, AwarenessRules::ClockEvent::MapChange);

    // The joiners on this same picture (as JudgeTarget)
    std::array<AwarenessRules::PickCandidate, AwarenessRules::PICK_CANDIDATES> candidates{};
    count = std::min(count, candidates.size());
    for (std::size_t i = 0; i < count; ++i)
    {
        std::int16_t const slot = AwarenessRules::SlotOf(picture, offers[i].guid);
        AwarenessRules::UnitList const joins = JoinersIn(bot, picture, slot, AwarenessRules::CallReach::Chain);
        candidates[i] =
            AwarenessRules::PickCandidate{slot, offers[i].tier, joins, EndBlindIn(bot, picture, slot, joins)};
    }
    // FindSafePoint reads the picture again: the rules ask it after every judgement, and no slot is read after it
    float const z = bot->GetPositionZ();
    auto const clearPoint = [botAI, waits, z](float x, float y) {
        return waits ? FindSafePoint(botAI, Position(x, y, z), AwarenessRules::RISE_YARDS)
                     : AwarenessRules::SafePoint{};
    };
    AwarenessRules::WaitClock const before = waits ? store.waitClock : AwarenessRules::WaitClock{};
    // AW55: careful in the stretch after a death (CareStretch), for every caller
    pick.careful = CareStretch(botAI);
    pick.answer = AwarenessRules::PickTarget(picture, candidates.data(), count, pick.careful, before,
                                             static_cast<std::int64_t>(GetEpochTime().count()), clearPoint);

    for (std::size_t i = 0; i < pick.answer.judged; ++i)
    {
        AwarenessRules::TargetAnswer const& judged = pick.answer.answers[i];
        if (judged.take || judged.reason == AwarenessRules::TargetReason::Unknown)
            continue;
        if (pick.smallestReason == AwarenessRules::TargetReason::Unknown || judged.weight < pick.smallest)
        {
            pick.smallest = judged.weight;
            pick.smallestReason = judged.reason;
        }
    }
    if (pick.answer.act == AwarenessRules::PickAct::Take)
        KeepNamed(store, picture, offers[pick.answer.index].guid, pick.answer.answers[pick.answer.index].joins);
    if (waits)
        pick.rowDue = KeepWait(
            store, bot, AwarenessRules::GRIND_WAIT, pick.answer.clock, pick.answer.act == AwarenessRules::PickAct::Wait,
            pick.answer.act == AwarenessRules::PickAct::Crowded, pick.answer.x, pick.answer.y, pick.answer.z);
    else if (pick.answer.act == AwarenessRules::PickAct::Take && store.waitClock.set)
        EndWait(store, bot, AwarenessRules::ClockEvent::Take);  // AW54d: the quest executor's take ends its hold's wait
    if (pmo)
        pmo->finish();
    return pick;
}

bool WaitPoint(PlayerbotAI* botAI, Position& point)
{
    Store const* store = botAI ? botAI->awareness.get() : nullptr;
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    if (!store || !bot || !AwarenessRules::GrindWalks(store->waiting, store->waitOwner) ||
        store->waitMapId != bot->GetMapId() || store->waitInstanceId != bot->GetInstanceId() ||
        !AwarenessRules::WaitOpen(store->waitClock, static_cast<std::int64_t>(GetEpochTime().count())))
        return false;
    point.Relocate(store->waitX, store->waitY, store->waitZ);
    return true;
}

AwarenessRules::HoldAct HoldOff(PlayerbotAI* botAI, bool left, std::uint32_t look, std::uint32_t order, Position& point)
{
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot || !bot->IsInWorld() || !botAI->awareness)
        return AwarenessRules::HoldAct::None;
    Store& store = *botAI->awareness;
    // Nothing left and no wait: the rule changes nothing (every executor tick without a leave stops here)
    if (!left && !store.waiting)
        return AwarenessRules::HoldAct::None;
    std::int64_t const now = static_cast<std::int64_t>(GetEpochTime().count());
    bool const sameMap = store.waitMapId == bot->GetMapId() && store.waitInstanceId == bot->GetInstanceId();
    std::uint32_t const owner = AwarenessRules::HoldOwner(order);
    // The look already answered, its wait open: the same point, the walk there goes on (the next look asks again)
    if (left && store.waiting && store.waitOwner == owner && store.holdLook == look && sameMap &&
        AwarenessRules::WaitOpen(store.waitClock, now))
    {
        point.Relocate(store.waitX, store.waitY, store.waitZ);
        return AwarenessRules::HoldAct::Wait;
    }
    PerfMonitorOperation* pmo =
        PerfMonitor::IsEnabled() ? sPerfMonitor.start(PERF_MON_VALUE, "awareness hold", nullptr) : nullptr;
    if (store.waitClock.set && !sameMap)
        EndWait(store, bot, AwarenessRules::ClockEvent::MapChange);
    // AU2: a clock that ran out is its last owner's: another order's first look begins a clock of its own
    if (store.waitClock.set && !AwarenessRules::ClockForOwner(store.waitClock, owner, store.waitOwner, now).set)
        EndWait(store, bot, AwarenessRules::ClockEvent::RanOut);
    float const z = bot->GetPositionZ();
    auto const clearPoint = [botAI, z](float x, float y)
    { return FindSafePoint(botAI, Position(x, y, z), AwarenessRules::RISE_YARDS); };
    AwarenessRules::HoldStep const hold = AwarenessRules::HoldAnswer(
        left, store.waiting, store.waitClock, now, bot->GetPositionX(), bot->GetPositionY(), clearPoint);
    bool const due = KeepWait(store, bot, owner, hold.clock, hold.act == AwarenessRules::HoldAct::Wait,
                              hold.act == AwarenessRules::HoldAct::Crowded, hold.x, hold.y, hold.z);
    store.holdLook = look;
    if (hold.act == AwarenessRules::HoldAct::Wait)
        point.Relocate(hold.x, hold.y, hold.z);
    // AS13 (AS.37): the wait ran out: the order's `wait_out` danger, on which the caller ends it
    if (hold.act == AwarenessRules::HoldAct::Crowded)
        RaiseOrderDanger(botAI, AwarenessRules::DangerCause::WaitOut, order);
    if (due)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Target, AwarenessRules::Word(hold.act), "order",
                           hold.clock.set ? static_cast<float>(now - hold.clock.since) : 0.0f, {},
                           WorthHundredths(botAI));
    if (pmo)
        pmo->finish();
    return hold.act;
}

std::uint32_t WorthHundredths(PlayerbotAI* botAI) { return static_cast<std::uint32_t>(WorthNow(botAI) * 100.0 + 0.5); }

float FightSeconds(PlayerbotAI* botAI)
{
    // AT61b: a test's bot under `firstfight` is priced as one that has won no fight yet
    if (!botAI || !botAI->awareness || TestConstraints::FirstFight(botAI->testConstraints))
        return AwarenessRules::FIGHT_SECONDS_FIRST;
    return AwarenessRules::FightSecondsOf(botAI->awareness->fightTime);
}

Rank RankOf(CreatureTemplate const* creatureTemplate)
{
    return creatureTemplate->HasFlagsExtra(CREATURE_FLAG_EXTRA_DUNGEON_BOSS)
               ? Rank::Boss
               : RankOfTemplateRank(creatureTemplate->rank);
}

bool CareStretch(PlayerbotAI* botAI)
{
    Store const* const store = botAI ? botAI->awareness.get() : nullptr;
    Player* const bot = botAI ? botAI->GetBot() : nullptr;
    if (!store || !bot || !bot->IsInWorld())
        return false;
    // One stretch, the newest start wins: a survived flight's end and its take's place (AS13), else the rise and the
    // death's place
    if (store->stretch.open)
        return AwarenessRules::InFlightStretch(
            store->stretch,
            AwarenessRules::StretchAt{getMSTime(), bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY()});
    AwarenessRules::CareFacts facts;
    facts.rose = store->rose;
    facts.sinceRiseSeconds = facts.rose ? getMSTimeDiff(store->roseMs, getMSTime()) / 1000 : 0;
    facts.sameMap = store->deathPlaced && store->deathMap == bot->GetMapId();
    facts.deathYards =
        AwarenessRules::PlanarDistance(store->deathX, store->deathY, bot->GetPositionX(), bot->GetPositionY());
    return AwarenessRules::InCareStretch(facts);
}

AfterFlight ReadAfterFlight(PlayerbotAI* botAI)
{
    AfterFlight read;
    Store const* const store = botAI ? botAI->awareness.get() : nullptr;
    Player* const bot = botAI ? botAI->GetBot() : nullptr;
    if (!store || !bot || !bot->IsInWorld())
        return read;
    read.careful = CareStretch(botAI);
    AwarenessRules::StretchAt const at{getMSTime(), bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY()};
    read.flight = AwarenessRules::AfterSurvivedFlight(store->stretch, at);
    read.danger = AwarenessRules::OrderDangerAt(store->stretch, at);
    read.dangerMs = read.danger != AwarenessRules::DangerCause::None ? store->stretch.dangerMs : 0;
    return read;
}

AwarenessRules::DangerCause RaiseOrderDanger(PlayerbotAI* botAI, AwarenessRules::DangerCause cause, std::uint32_t order)
{
    Player* const bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot || !botAI->awareness)
        return cause;
    Store& store = *botAI->awareness;
    std::uint32_t const now = getMSTime();
    std::uint32_t const ran = getMSTimeDiff(order, now);
    // The flight's danger raised while this order ran (its stamp no older than the order's start) is the order's
    // event, unless an earlier order ended on it (AS33)
    AwarenessRules::DangerCause const fled = !store.stretch.dangerSpent &&
                                                     store.stretch.danger != AwarenessRules::DangerCause::None &&
                                                     getMSTimeDiff(store.stretch.dangerMs, now) <= ran
                                                 ? store.stretch.danger
                                                 : AwarenessRules::DangerCause::None;
    AwarenessRules::OrderRaise const raise =
        AwarenessRules::RaiseForOrder(store.orderDanger, order, cause, CareStretch(botAI), fled);
    if (raise.due)
        EventLog::Emit(bot, EventLog::EventType::Retreat, "danger", static_cast<uint32>(raise.cause),
                       static_cast<int64>(ran / 1000));
    return raise.cause;
}

void SpendOrderDanger(PlayerbotAI* botAI)
{
    if (botAI && botAI->awareness)
        AwarenessRules::SpendOrderDanger(botAI->awareness->orderDanger, botAI->awareness->stretch);
}

void RaiseWalkDanger(PlayerbotAI* botAI)
{
    if (Player* const bot = botAI ? botAI->GetBot() : nullptr)
        EventLog::Emit(bot, EventLog::EventType::Retreat, "danger",
                       static_cast<uint32>(AwarenessRules::DangerCause::WayBlocked), 0);
}

AwarenessRules::SafePoint FindSafePoint(PlayerbotAI* botAI, Position const& centre, float radius)
{
    PerfMonitorOperation* pmo =
        PerfMonitor::IsEnabled() ? sPerfMonitor.start(PERF_MON_VALUE, "awareness safe", nullptr) : nullptr;
    Picture const& picture = Read(botAI, true);
    Player* bot = botAI->GetBot();
    AwarenessRules::SafePoint safe;
    if (!bot || !bot->IsInWorld())
    {
        if (pmo)
            pmo->finish();
        return safe;
    }
    std::array<AwarenessRules::Spot, AwarenessRules::CANDIDATES_MAX> spots{};
    std::size_t const count =
        AwarenessRules::RingSpots(centre.GetPositionX(), centre.GetPositionY(), radius, spots.data(), spots.size());

    // The kept tests while the centre stays: the same map and instance, place and radius
    std::unique_ptr<WalkCache>& cache = botAI->awareness->walks;
    if (!cache)
        cache = std::make_unique<WalkCache>();
    if (cache->mapId != bot->GetMapId() || cache->instanceId != bot->GetInstanceId() ||
        cache->x != centre.GetPositionX() || cache->y != centre.GetPositionY() || cache->z != centre.GetPositionZ() ||
        cache->radius != radius)
    {
        *cache = WalkCache{};
        cache->mapId = bot->GetMapId();
        cache->instanceId = bot->GetInstanceId();
        cache->x = centre.GetPositionX();
        cache->y = centre.GetPositionY();
        cache->z = centre.GetPositionZ();
        cache->radius = radius;
    }
    WalkCache& kept = *cache;
    auto walkable = [bot, &centre, &spots, &kept](std::size_t index, bool mayTest)
    {
        if (kept.walk[index] != AwarenessRules::Walk::Unknown)
            return AwarenessRules::WalkAnswer{kept.walk[index], false, kept.ground[index]};
        if (!mayTest)
            return AwarenessRules::WalkAnswer{};
        float ground = centre.GetPositionZ();
        bool const ok = WalkableFrom(bot, centre, spots[index], ground);
        kept.walk[index] = ok ? AwarenessRules::Walk::Yes : AwarenessRules::Walk::No;
        kept.ground[index] = ground;
        return AwarenessRules::WalkAnswer{kept.walk[index], true, ground};
    };
    safe =
        AwarenessRules::FindSafePoint(picture, bot->GetPositionX(), bot->GetPositionY(), spots.data(), count, walkable);
    if (pmo)
        pmo->finish();
    return safe;
}

// A test's point taken from a unit's place at the command (AW7b: a walking creature moves on between two console
// lines): `here`, a creature's `home`, or yards `ahead` or `behind` (the unit's facing; `ahead` along a path creature's
// route), `toward` or `away` (from the bot); the unit is `self` or a creature of the picture (NamedCreature's words).
// The point's z is the ground there
static Optional<Position> PointFrom(PlayerbotAI* botAI, Player* bot, std::vector<std::string_view> const& words,
                                    std::string& said)
{
    Unit* unit = bot;
    if (words[1] != "self")
    {
        Picture const& picture = Read(botAI, true);
        std::int16_t const slot = NamedCreature(bot, picture, words[1]);
        unit = slot < 0 ? nullptr : ObjectAccessor::GetUnit(*bot, ObjectGuid(picture.units[slot].guid));
        if (!unit)
            return {};
    }
    std::string_view const how = words[2];
    Optional<float> const yards = words.size() == 4 ? Acore::StringTo<float>(words[3]) : Optional<float>();
    float x = unit->GetPositionX();
    float y = unit->GetPositionY();
    float z = unit->GetPositionZ();
    if (how == "home" && words.size() == 3)
    {
        Creature const* creature = unit->ToCreature();
        if (!creature)
            return {};
        float o = 0.0f;
        creature->GetHomePosition(x, y, z, o);
    }
    else if (how == "here" && words.size() == 3)
    {
    }
    else if (yards && *yards >= 0.0f && *yards <= 200.0f &&
             (how == "ahead" || how == "behind" || how == "toward" || how == "away"))
    {
        float angle = unit->GetOrientation();
        if (how == "behind")
            angle += static_cast<float>(M_PI);
        else if (how == "toward")
            angle = unit->GetAbsoluteAngle(bot->GetPositionX(), bot->GetPositionY());
        else if (how == "away")
            angle = unit->GetAbsoluteAngle(bot->GetPositionX(), bot->GetPositionY()) + static_cast<float>(M_PI);
        // AW50: `ahead` of a creature on its waypoint path follows its route ahead (RouteAhead) and past the route's
        // end along its last leg: its facing leaves the path where the path turns (a patrol that walks back)
        AwarenessRules::Seen route;
        route.x = x;
        route.y = y;
        Creature* creature = unit->ToCreature();
        if (how == "ahead" && creature &&
            creature->GetMotionMaster()->GetCurrentMovementGeneratorType() == WAYPOINT_MOTION_TYPE)
            RouteAhead(creature, creature->movespline, route);
        float left = *yards;
        float fromX = x;
        float fromY = y;
        for (std::size_t i = 0; i < route.aheadCount && left > 0.0f; ++i)
        {
            float const step = AwarenessRules::PlanarDistance(fromX, fromY, route.aheadX[i], route.aheadY[i]);
            float const part = step > 0.0f ? std::min(1.0f, left / step) : 1.0f;
            angle = std::atan2(route.aheadY[i] - fromY, route.aheadX[i] - fromX);
            x = fromX + part * (route.aheadX[i] - fromX);
            y = fromY + part * (route.aheadY[i] - fromY);
            left -= step;
            fromX = route.aheadX[i];
            fromY = route.aheadY[i];
        }
        if (left > 0.0f)
        {
            x += left * std::cos(angle);
            y += left * std::sin(angle);
        }
        if (route.aheadCount)
            said = Acore::StringFormat(" along its route, {:.1f} yd straight",
                                       AwarenessRules::PlanarDistance(route.x, route.y, x, y));
        float const ground = bot->GetMap()->GetHeight(bot->GetPhaseMask(), x, y, z + AwarenessRules::WALK_Z_YARDS, true,
                                                      2.0f * AwarenessRules::WALK_Z_YARDS);
        if (ground > INVALID_HEIGHT)
            z = ground;
    }
    else
        return {};
    said = Acore::StringFormat("from {} guid {} {}{}{} ({}), ", unit->GetName(), unit->GetGUID().GetCounter(), how,
                               yards ? Acore::StringFormat(" {:.1f}", *yards) : std::string(), said,
                               unit->isMoving() ? "moving" : "still");
    return Position(x, y, z);
}

// `helpers=` or `enemies=` with its names sorted as NamesText lists them
std::string SortedNames(std::string_view word)
{
    std::size_t const start = word.find('=') + 1;
    std::vector<std::string> names;
    for (std::string_view const name : Acore::Tokenize(word.substr(start), ',', false))
        names.emplace_back(name);
    std::sort(names.begin(), names.end());
    std::string text(word.substr(0, start));
    for (std::size_t i = 0; i < names.size(); ++i)
        text += (i ? "," : "") + names[i];
    return text;
}

// `aw judge <bot> sides|target <unit>`: the call's answer about the unit PickUnit names (`self` the bot), as a line.
// `lists`: the exact members the test wants, as SortedNames gives them; an unnamed pet of a named member is none
static bool JudgeUnitCommand(ChatHandler* handler, PlayerbotAI* botAI, Player* bot, std::string_view word, bool sides,
                             std::vector<std::string_view> expect, std::vector<std::string> const& lists)
{
    std::uint64_t guid = bot->GetGUID().GetRawValue();
    std::string name = bot->GetName();
    if (word != "self")
    {
        Picture const& picture = Read(botAI, true);
        std::int16_t const slot = PickUnit(bot, picture, word);
        if (slot < 0)
        {
            handler->SendErrorMessage(
                Acore::StringFormat("AW judge {}: error, no unit {} in the picture", bot->GetName(), std::string(word)),
                false);
            return false;
        }
        guid = picture.units[slot].guid;
        name = NameOf(bot, picture.units[slot]);
    }
    std::string text;
    std::vector<std::string_view> got;
    std::string helpers;
    std::string enemies;
    if (sides)
    {
        AwarenessRules::SidesAnswer const answer = JudgeSides(botAI, guid);
        text = Acore::StringFormat("{} ours {:.3f} theirs {:.3f} helpers {}{} enemies {}{}",
                                   answer.holds ? "holds" : "outweighed", Figure(answer.ours), Figure(answer.theirs),
                                   answer.helpers.size, SlotsText(answer.helpers), answer.enemies.size,
                                   SlotsText(answer.enemies));
        Picture const& judged = botAI->awareness->picture;
        text += Acore::StringFormat(" | helpers={} enemies={}", NamesText(bot, judged, answer.helpers),
                                    NamesText(bot, judged, answer.enemies));
        helpers = AskedNamesText(bot, judged, answer.helpers, guid, "helpers=", lists);
        enemies = AskedNamesText(bot, judged, answer.enemies, guid, "enemies=", lists);
        got = {answer.holds ? "holds" : "outweighed", helpers, enemies};
        expect.insert(expect.end(), lists.begin(), lists.end());
    }
    else
    {
        AwarenessRules::TargetAnswer const answer = JudgeTarget(botAI, guid);
        bool const careful = CareStretch(botAI);
        text = Acore::StringFormat(
            "{} reason {} ours {:.3f} weight {:.3f} joins {}{} worth {:.2f} {}", AwarenessRules::Word(answer),
            AwarenessRules::Word(answer.reason), Figure(answer.ours), Figure(answer.weight), answer.joins.size,
            SlotsText(answer.joins), WorthHundredths(botAI) / 100.0f, careful ? "careful" : "plain");
        got = {AwarenessRules::Word(answer), AwarenessRules::Word(answer.reason), careful ? "careful" : "plain"};
        if (!answer.joins.size)
            got.push_back("joins0");
    }
    Store const& store = *botAI->awareness;
    for (std::string const& line : Listing(bot, store))
        LOG_INFO("playerbots", "{}", line);
    std::string const line = Acore::StringFormat("AW judge {}: {} {} guid {}: {} | built {} ms ago", bot->GetName(),
                                                 sides ? "sides" : "target", name, ObjectGuid(guid).GetCounter(), text,
                                                 getMSTimeDiff(store.picture.builtMs, getMSTime()));
    Reply(handler, bot, line, expect, got);
    return true;
}

// `aw judge <bot> fight`: the open fight's stored judgement, read as AW17 will read it (no new judgement)
static void JudgeFightCommand(ChatHandler* handler, PlayerbotAI* botAI, Player* bot,
                              std::vector<std::string_view> const& expect)
{
    AwarenessRules::FightAnswer const* answer = FightJudgement(botAI);
    std::string line;
    std::vector<std::string_view> got;
    if (!answer)
    {
        line = Acore::StringFormat("AW judge {}: fight none", bot->GetName());
        got = {"none"};
    }
    else
    {
        Store const& store = *botAI->awareness;
        line = Acore::StringFormat(
            "AW judge {}: fight {} why {} scope {} stay_end {:.3f} leave_end {:.3f} theirs {:.3f} ours {:.3f} cost "
            "{:.3f} timer {} units {} judged_at {:.1f} worth {:.2f} | judged {} ms into the fight",
            bot->GetName(), AwarenessRules::Word(answer->verdict), AwarenessRules::Word(answer->why),
            AwarenessRules::Word(answer->scope), answer->stayEnd, answer->leaveEnd, Figure(answer->theirs),
            Figure(answer->ours), answer->cost, answer->timerSeconds, answer->chaserCount, store.fightJudgedPct,
            WorthHundredths(botAI) / 100.0f, getMSTimeDiff(store.fightStartMs, getMSTime()));
        // AT5a: whether the stored answer waits for a kill, and each judged enemy's states now (entry, acting, the
        // engine's signs, its movement generator, its health; `still` marks one judged as not acting)
        line += Acore::StringFormat(" | finishing {} target {} | enemies", answer->finishing ? 1 : 0,
                                    bot->GetVictim() ? bot->GetVictim()->GetEntry() : 0);
        for (std::uint8_t i = 0; i < answer->chaserCount; ++i)
        {
            Unit* unit = ObjectAccessor::GetUnit(*bot, ObjectGuid(answer->chasers[i]));
            if (!unit)
                continue;
            std::uint16_t const states = StatesOf(bot, unit);
            std::string words;
            for (std::uint8_t s = 0; s < static_cast<std::uint8_t>(AwarenessRules::EnemyState::Count); ++s)
                if (states & (1u << s))
                    words += (words.empty() ? "" : "+") +
                             std::string(AwarenessRules::Word(static_cast<AwarenessRules::EnemyState>(s)));
            line += Acore::StringFormat(" {}:{}{}:{}:motion{}:{:.0f}%", unit->GetEntry(),
                                        AwarenessRules::Word(AwarenessRules::ActingOf(states)),
                                        (answer->still >> i) & 1u ? "(still)" : "", words.empty() ? "-" : words,
                                        static_cast<int>(unit->GetMotionMaster()->GetCurrentMovementGeneratorType()),
                                        unit->GetHealthPct());
        }
        got = {AwarenessRules::Word(answer->verdict), AwarenessRules::Word(answer->scope)};
    }
    Reply(handler, bot, line, expect, got);
}
bool HandleJudgeCommand(ChatHandler* handler, PlayerbotAI* botAI, std::string_view rest)
{
    std::vector<std::string_view> words = Words(rest);
    bool const bySides = !words.empty() && words[0] == "sides";
    bool const byTarget = !words.empty() && words[0] == "target";
    bool const byFight = !words.empty() && words[0] == "fight";
    std::vector<std::string_view> expect;
    bool expectOk = true;
    if (!words.empty() && words.back().substr(0, 7) == "expect=")
    {
        std::vector<std::string_view> const known =
            bySides    ? std::vector<std::string_view>{"holds", "outweighed"}
            : byTarget ? std::vector<std::string_view>{"take", "leave", "none", "strong", "many", "unknown", "joins0"}
            : byFight  ? std::vector<std::string_view>{"stay",   "leave",  "none",     "judged",
                                                       "player", "helped", "instance", "fled"}
                       : std::vector<std::string_view>{"clear",    "reached",    "inview",    "outview",
                                                       "takeable", "untakeable", "supported", "unsupported"};
        expectOk = ParseExpect(words.back().substr(7), expect, known);
        words.pop_back();
    }
    if (byFight)
    {
        if (!expectOk || words.size() != 1)
        {
            handler->SendErrorMessage(JUDGE_USAGE);
            return false;
        }
        Player* bot = botAI->GetBot();
        if (!bot || !bot->IsInWorld())
        {
            handler->SendErrorMessage("AW: the bot is not in the world");
            return false;
        }
        JudgeFightCommand(handler, botAI, bot, expect);
        return true;
    }
    if (bySides || byTarget)
    {
        std::vector<std::string> lists;
        while (bySides && words.size() > 2 &&
               (words.back().starts_with("helpers=") || words.back().starts_with("enemies=")))
        {
            lists.push_back(SortedNames(words.back()));
            words.pop_back();
        }
        if (!expectOk || words.size() != 2)
        {
            handler->SendErrorMessage(JUDGE_USAGE);
            return false;
        }
        Player* bot = botAI->GetBot();
        if (!bot || !bot->IsInWorld())
        {
            handler->SendErrorMessage("AW: the bot is not in the world");
            return false;
        }
        return JudgeUnitCommand(handler, botAI, bot, words[1], bySides, expect, lists);
    }
    bool const byPoint = words.size() == 4 && words[0] == "point";
    bool const byUnit = (words.size() == 3 || words.size() == 4) && words[0] == "from";
    Optional<float> const x = byPoint ? Acore::StringTo<float>(words[1]) : Optional<float>();
    Optional<float> const y = byPoint ? Acore::StringTo<float>(words[2]) : Optional<float>();
    Optional<float> const z = byPoint ? Acore::StringTo<float>(words[3]) : Optional<float>();
    if (!expectOk || (!byUnit && (!byPoint || !x || !y || !z)))
    {
        handler->SendErrorMessage(JUDGE_USAGE);
        return false;
    }
    Player* bot = botAI->GetBot();
    if (!bot || !bot->IsInWorld())
    {
        handler->SendErrorMessage("AW: the bot is not in the world");
        return false;
    }
    std::string said;
    Optional<Position> const taken = byUnit ? PointFrom(botAI, bot, words, said) : Optional<Position>();
    if (byUnit && !taken)
    {
        handler->SendErrorMessage(
            Acore::StringFormat(
                "AW judge {}: error, no point {} (the unit is not in the picture, or the word does not fit it)",
                bot->GetName(), std::string(rest)),
            false);
        return false;
    }
    Position const point = byUnit ? *taken : Position(*x, *y, *z);
    AwarenessRules::PointAnswer const answer = JudgePoint(botAI, point);
    Store const& store = *botAI->awareness;
    for (std::string const& line : Listing(bot, store))
        LOG_INFO("playerbots", "{}", line);
    std::string const line = Acore::StringFormat(
        "AW judge {}: {}point {:.1f} {:.1f} {:.1f}, {:.1f} yd from the bot: {} | built {} ms ago", bot->GetName(), said,
        point.GetPositionX(), point.GetPositionY(), point.GetPositionZ(),
        AwarenessRules::PlanarDistance(bot->GetPositionX(), bot->GetPositionY(), point.GetPositionX(),
                                       point.GetPositionY()),
        AnswerText(bot, answer, WorthNow(botAI)), getMSTimeDiff(store.picture.builtMs, getMSTime()));
    std::vector<std::string_view> got = {
        answer.clear ? "clear" : "reached", answer.inView ? "inview" : "outview",
        AwarenessRules::TakeableAtRise(answer, WorthNow(botAI)) ? "takeable" : "untakeable"};
    // supported: the allies standing by outweigh the units reaching the point; unsupported: none stands by
    if (answer.support > answer.weight)
        got.push_back("supported");
    if (!answer.support)
        got.push_back("unsupported");
    Reply(handler, bot, line, expect, got);
    return true;
}

bool HandleSafeCommand(ChatHandler* handler, PlayerbotAI* botAI, std::string_view rest)
{
    std::vector<std::string_view> const words = Words(rest);
    std::vector<std::string_view> expect;
    bool const sized = words.size() == 1 || words.size() == 2;
    Optional<float> const radius = sized ? Acore::StringTo<float>(words[0]) : Optional<float>();
    bool const expectOk =
        words.size() != 2 || (words[1].substr(0, 7) == "expect=" &&
                              ParseExpect(words[1].substr(7), expect, {"found", "none", "clear", "reached"}));
    if (!sized || !radius || *radius < 0.0f || *radius > SAFE_RADIUS_MAX || !expectOk)
    {
        handler->SendErrorMessage(SAFE_USAGE);
        return false;
    }
    Player* bot = botAI->GetBot();
    if (!bot || !bot->IsInWorld())
    {
        handler->SendErrorMessage("AW: the bot is not in the world");
        return false;
    }
    Position const centre(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
    auto const started = std::chrono::steady_clock::now();
    AwarenessRules::SafePoint const safe = FindSafePoint(botAI, centre, *radius);
    auto const micros =
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count();
    Store const& store = *botAI->awareness;
    for (std::string const& line : Listing(bot, store))
        LOG_INFO("playerbots", "{}", line);
    std::string place = safe.outOfTests ? "none found (out of tests, the next call goes on)" : "none found";
    if (safe.found)
        place = Acore::StringFormat(
            "found #{} at {:.1f} {:.1f} {:.1f}, {:.1f} yd from the centre: {}", safe.index, safe.x, safe.y, safe.z,
            AwarenessRules::PlanarDistance(centre.GetPositionX(), centre.GetPositionY(), safe.x, safe.y),
            AnswerText(bot, safe.answer, WorthNow(botAI)));
    std::string const line =
        Acore::StringFormat("AW safe {}: radius {:.1f} centre {:.1f} {:.1f} {:.1f}: {} | unseen {} tests {} | {} us",
                            bot->GetName(), *radius, centre.GetPositionX(), centre.GetPositionY(),
                            centre.GetPositionZ(), place, safe.unseen, safe.tests, micros);
    std::vector<std::string_view> const got = {safe.found ? "found" : "none",
                                               safe.found && safe.clear ? "clear" : "reached"};
    Reply(handler, bot, line, expect, got);
    return true;
}

AwarenessRules::UnitList JoinersOf(PlayerbotAI* botAI, std::uint64_t targetGuid)
{
    Picture const& picture = Look(botAI);
    Player* bot = botAI->GetBot();
    if (!bot || !bot->IsInWorld())
        return AwarenessRules::UnitList{};
    return JoinersIn(bot, picture, AwarenessRules::SlotOf(picture, targetGuid));
}

bool HandleLookCommand(ChatHandler* handler, PlayerbotAI* botAI, std::string_view rest)
{
    std::string_view const text = Trimmed(rest);
    std::string_view const target = text.substr(0, 7) == "target=" ? text.substr(7) : std::string_view();
    if (!text.empty() && (target.empty() || target.find(' ') != std::string_view::npos))
    {
        handler->SendErrorMessage("Usage: .playerbots aw look <bot> [target=<entry|guid:<counter>|name>]");
        return false;
    }
    Store const* store = LookedUp(handler, botAI);
    if (!store)
        return false;
    Player* bot = botAI->GetBot();
    for (std::string const& line : Listing(bot, *store))
        handler->SendSysMessage(line);
    if (!target.empty())
        handler->SendSysMessage(JoinOf(bot, store->picture, target).line);
    return true;
}

namespace
{
// A test's `aw check reach=<entry>` by bot guid: the reach the picture named for that creature and its entry, read by a
// later `reached=`. Commands run on the world thread
std::unordered_map<std::uint64_t, std::pair<float, std::uint32_t>> testReaches;
}  // namespace

bool HandleCheckCommand(ChatHandler* handler, PlayerbotAI* botAI, std::string_view rest)
{
    // Parse first: a malformed check is a fixture fault, before any look
    CheckWants wants;
    if (!ParseCheck(rest, wants))
    {
        handler->SendErrorMessage(CHECK_USAGE);
        return false;
    }

    Store* store = LookedUp(handler, botAI);
    if (!store)
        return false;
    Player* bot = botAI->GetBot();
    // A check that counts spawns fills anew and collects the dead units' entries
    std::vector<std::uint32_t> dead;
    if (!wants.entries.empty())
        Fill(botAI, bot, *store, getMSTime(), &dead);
    for (std::string const& line : Listing(bot, *store))
        LOG_INFO("playerbots", "{}", line);

    Picture const& picture = store->picture;
    std::string matched;
    std::string gaps;
    auto const add = [&matched, &gaps](bool ok, std::string const& part)
    {
        std::string& into = ok ? matched : gaps;
        into += into.empty() ? part : "; " + part;
    };

    Join join;
    if (!wants.target.empty())
    {
        join = JoinOf(bot, picture, wants.target);
        LOG_INFO("playerbots", "{}", join.line);
        if (join.target < 0)
            add(false, Acore::StringFormat("target {} not a creature in the picture", wants.target));
        else if (!wants.Has("joins"))
            add(true, Acore::StringFormat("target {} joins {}", wants.target, join.joiners.size));
    }

    std::uint32_t enemies = 0;
    std::uint32_t allies = 0;
    std::uint32_t neither = 0;
    std::uint32_t group = 0;
    std::uint32_t guards = 0;
    std::uint32_t enemyPlayers = 0;
    std::uint32_t sight = 0;
    std::uint32_t entrySeen = 0;
    std::uint32_t entryDead = 0;
    auto const listed = [&wants](std::uint32_t entry)
    { return std::find(wants.entries.begin(), wants.entries.end(), entry) != wants.entries.end(); };
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        Seen const& unit = picture.units[i];
        enemies += unit.side == Side::Enemy;
        allies += unit.side == Side::Ally;
        neither += unit.side == Side::Neither;
        group += unit.kind == Kind::Group;
        guards += unit.kind == Kind::Guard;
        enemyPlayers += unit.side == Side::Enemy && unit.type == UnitType::Player;
        sight += unit.inSight;
        entrySeen += unit.type == UnitType::Creature && listed(unit.entry);
    }
    for (std::uint32_t const entry : dead)
        entryDead += listed(entry);

    for (CheckWants::Count const& want : wants.counts)
    {
        std::uint32_t got = 0;
        if (want.name == "enemies")
            got = enemies;
        else if (want.name == "allies")
            got = allies;
        else if (want.name == "neither")
            got = neither;
        else if (want.name == "group")
            got = group;
        else if (want.name == "guards")
            got = guards;
        else if (want.name == "enemyplayers")
            got = enemyPlayers;
        else if (want.name == "sight")
            got = sight;
        else if (want.name == "nosight")
            got = picture.count - sight;
        else if (want.name == "joins")
            got = join.joiners.size;
        else
            got = entrySeen + entryDead;
        bool const ok =
            (want.atLeast ? got >= want.value : got == want.value) && (want.name != "joins" || join.target >= 0);
        std::string part =
            Acore::StringFormat("{} want {}{} got {}", want.name, want.atLeast ? ">=" : "", want.value, got);
        if (want.name == "spawns")
            part += Acore::StringFormat(" (seen {} dead {})", entrySeen, entryDead);
        else if (want.name == "joins" && !join.names.empty())
            part += Acore::StringFormat(" ({})", join.names);
        add(ok, part);
    }

    if (!wants.reach.empty())
    {
        std::int16_t const slot = NamedCreature(bot, picture, wants.reach);
        if (slot < 0)
            add(false, Acore::StringFormat("reach {} not a creature in the picture", wants.reach));
        else
        {
            Seen const& unit = picture.units[slot];
            testReaches[bot->GetGUID().GetRawValue()] = {unit.reachYards, unit.entry};
            add(true,
                Acore::StringFormat("reach {} #{} entry {} guid {} named {:.1f} yd at {:.1f} yd", NameOf(bot, unit),
                                    slot, unit.entry, ObjectGuid(unit.guid).GetCounter(), unit.reachYards,
                                    AwarenessRules::DistanceToDisc(unit, picture.self.x, picture.self.y)));
        }
    }
    if (wants.reachedTenths)
    {
        float const observed = static_cast<float>(*wants.reachedTenths) / 10.0f;
        float const bound = wants.within.value_or(REACH_BOUND_YARDS);
        auto const named = testReaches.find(bot->GetGUID().GetRawValue());
        if (named == testReaches.end() || named->second.first < 0.0f)
            add(false, Acore::StringFormat("reached {:.1f} yd: no reach named (reach= first)", observed));
        else
        {
            float const diff = observed - named->second.first;
            add(std::fabs(diff) <= bound,
                Acore::StringFormat("reached {:.1f} named {:.1f} (entry {}) diff {:+.1f} within {:.1f}", observed,
                                    named->second.first, named->second.second, diff, bound));
        }
    }

    for (CheckWants::Of const& want : wants.busy)
    {
        std::uint32_t of = 0;
        std::uint32_t got = 0;
        std::string states;
        for (std::size_t i = 0; i < picture.count; ++i)
        {
            Seen const& unit = picture.units[i];
            if (unit.type != UnitType::Creature || unit.entry != want.entry)
                continue;
            ++of;
            got += want.word == AwarenessRules::Word(unit.busy);
            states += Acore::StringFormat("{}{}", states.empty() ? "" : ",", AwarenessRules::Word(unit.busy));
        }
        add(got >= 1, Acore::StringFormat("busy {}:{} got {} of {} ({})", want.entry, want.word, got, of,
                                          states.empty() ? "none" : states));
    }

    for (CheckWants::Of const& want : wants.fights)
    {
        // The link must name the bot, or a unit of the picture that is this player
        bool const toBot = want.word == "bot";
        Player* const whom = toBot ? nullptr : ObjectAccessor::FindPlayerByName(std::string(want.word));
        std::uint64_t const whomGuid = whom ? whom->GetGUID().GetRawValue() : 0;
        std::uint32_t of = 0;
        std::uint32_t got = 0;
        std::string links;
        for (std::size_t i = 0; i < picture.count; ++i)
        {
            Seen const& unit = picture.units[i];
            if (unit.type != UnitType::Creature || unit.entry != want.entry)
                continue;
            ++of;
            bool const link =
                AwarenessRules::Fights(unit) &&
                (toBot ? unit.fightsIndex == AwarenessRules::THE_BOT
                       : unit.fightsIndex >= 0 && whomGuid && picture.units[unit.fightsIndex].guid == whomGuid);
            got += link;
            links += Acore::StringFormat("{}{}", links.empty() ? "" : ",", Whom(unit));
        }
        add(got >= 1,
            Acore::StringFormat("fights {}:{} got {} of {} (links {}{})", want.entry, want.word, got, of,
                                links.empty() ? "none" : links, toBot || whom ? "" : "; no such player online"));
    }

    std::string const tail = Acore::StringFormat(
        "units {} left out e{} a{} n{} dead {}", picture.count, picture.leftOut[SideIndex(Side::Enemy)],
        picture.leftOut[SideIndex(Side::Ally)], picture.leftOut[SideIndex(Side::Neither)], store->deadSkipped);
    std::string const reply = gaps.empty()
                                  ? Acore::StringFormat("FIXTURE check {}: ok, {}; {}", bot->GetName(), matched, tail)
                                  : Acore::StringFormat("FIXTURE check {}: gap, {}; matched {}; {}", bot->GetName(),
                                                        gaps, matched.empty() ? "none" : matched, tail);
    LOG_INFO("playerbots", "{}", reply);
    handler->SendSysMessage(reply);
    return true;
}

bool HandleStatsCommand(ChatHandler* handler)
{
    handler->PSendSysMessage("AW stats: reads {} {} fill_us {}", reads.load(std::memory_order_relaxed), TotalsText(),
                             fillMicros.load(std::memory_order_relaxed));
    return true;
}

namespace
{
// The table's side of a team, SIDE_COUNT for none
std::uint8_t SideIndex(TeamId side)
{
    return side == TEAM_ALLIANCE ? 0 : side == TEAM_HORDE ? 1 : DangerRules::SIDE_COUNT;
}

char const* GroundWord(DangerRules::Ground ground)
{
    switch (ground)
    {
        case DangerRules::Ground::Quiet:
            return "quiet";
        case DangerRules::Ground::Passable:
            return "passable";
        case DangerRules::Ground::Deadly:
            return "deadly";
    }
    return "?";
}

std::string FactsText(DangerRules::CellFacts const& facts)
{
    std::string text;
    static constexpr std::array<char const*, DangerRules::RANK_COUNT> RANKS{"normal", "elite", "rare", "boss"};
    for (std::size_t r = 0; r < DangerRules::RANK_COUNT; ++r)
        if (facts.count[r])
            text += Acore::StringFormat("{}{} {} x{}", text.empty() ? "" : ", ", RANKS[r],
                                        static_cast<unsigned>(facts.level[r]), static_cast<unsigned>(facts.count[r]));
    if (facts.guards)
        text += text.empty() ? "guards" : ", guards";
    return text.empty() ? "none" : text;
}

constexpr char const* DANGER_USAGE =
    "Usage: .playerbots aw danger [<player>] | <bot> check [expect=<same|near|apart|close|away|path|full|dead,..>] | "
    "<map> <x> <y> <z> <alliance|horde> <level 1..255>";
// `aw danger` times GroundAt over this many calls: the PerfMonitor row's count is known and the reply gives the mean
constexpr int DANGER_TIMED_CALLS = 1000;
}  // namespace

DangerRules::CellFacts GroundFactsAt(std::uint32_t mapId, float x, float y, float z, TeamId side)
{
    return DangerRules::ReadPlace(DangerRules::Published(), mapId, x, y, z, SideIndex(side)).read.facts;
}

DangerRules::Ground GroundAt(std::uint32_t mapId, float x, float y, float z, std::uint8_t level, TeamId side,
                             DangerRules::Condition condition)
{
    PerfMonitorOperation* pmo =
        PerfMonitor::IsEnabled() ? sPerfMonitor.start(PERF_MON_VALUE, "awareness ground", nullptr) : nullptr;
    DangerRules::Ground const ground = DangerRules::JudgeGround(GroundFactsAt(mapId, x, y, z, side), level, condition);
    if (pmo)
        pmo->finish();
    return ground;
}

bool HandleDangerCommand(ChatHandler* handler, std::string_view rest)
{
    std::vector<std::string_view> words = Words(rest);
    std::vector<std::string_view> expect;
    if (!words.empty() && words.back().substr(0, 7) == "expect=")
    {
        if (!ParseExpect(words.back().substr(7), expect,
                         {"same", "near", "apart", "close", "away", "path", "full", "dead"}))
        {
            handler->SendErrorMessage(DANGER_USAGE);
            return false;
        }
        words.pop_back();
    }
    bool const check = words.size() == 2 && words[1] == "check";
    if (!expect.empty() && !check)
    {
        handler->SendErrorMessage(DANGER_USAGE);
        return false;
    }
    if (check)
        words.pop_back();
    PlayerbotAI* botAI = nullptr;
    std::uint32_t mapId = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    std::uint32_t level = 0;
    TeamId side = TEAM_NEUTRAL;
    DangerRules::Condition now = DangerRules::SICK;
    std::string who = "place";
    bool const place = words.size() == 6;
    if (place)
    {
        Optional<std::uint32_t> const map = Acore::StringTo<std::uint32_t>(words[0]);
        Optional<float> const px = Acore::StringTo<float>(words[1]);
        Optional<float> const py = Acore::StringTo<float>(words[2]);
        Optional<float> const pz = Acore::StringTo<float>(words[3]);
        Optional<std::uint32_t> const lvl = Acore::StringTo<std::uint32_t>(words[5]);
        side = words[4] == "alliance" || words[4] == "0" ? TEAM_ALLIANCE
               : words[4] == "horde" || words[4] == "1"  ? TEAM_HORDE
                                                         : TEAM_NEUTRAL;
        if (!map || !px || !py || !pz || !lvl || *lvl < 1 || *lvl > 255 || side == TEAM_NEUTRAL)
        {
            handler->SendErrorMessage(DANGER_USAGE);
            return false;
        }
        mapId = *map;
        x = *px;
        y = *py;
        z = *pz;
        level = *lvl;
    }
    else if (words.size() <= 1)
    {
        WorldSession* session = handler->GetSession();
        if (!words.empty() && session && session->GetSecurity() < SEC_GAMEMASTER)
        {
            handler->SendErrorMessage("AW danger: naming a player is for game masters (it shows where that player is)");
            return false;
        }
        Player* player = words.empty() ? handler->getSelectedPlayerOrSelf()
                                       : ObjectAccessor::FindPlayerByName(std::string(words[0]));
        botAI = player && check ? GET_PLAYERBOT_AI(player) : nullptr;
        if (!player || !player->IsInWorld() || (check && !botAI))
        {
            handler->SendErrorMessage(DANGER_USAGE);
            return false;
        }
        mapId = player->GetMapId();
        x = player->GetPositionX();
        y = player->GetPositionY();
        z = player->GetPositionZ();
        level = player->GetLevel();
        side = player->GetTeamId();
        now.healthPct = static_cast<std::uint8_t>(std::clamp(std::lround(player->GetHealthPct()), 0L, 100L));
        now.sick = player->HasAura(Upkeep::SPELL_RESURRECTION_SICKNESS);
        who = player->GetName();
    }
    else
    {
        handler->SendErrorMessage(DANGER_USAGE);
        return false;
    }

    std::uint8_t const botLevel = static_cast<std::uint8_t>(level);
    DangerRules::Known const* known = DangerRules::Published();
    DangerRules::PlaceReading const reading = DangerRules::ReadPlace(known, mapId, x, y, z, SideIndex(side));
    std::string layers;
    for (std::uint8_t i = 0; i < reading.layerCount; ++i)
    {
        DangerRules::Layer const& layer = reading.layers[i];
        bool const read = i >= reading.read.firstRead && i < reading.read.firstRead + reading.read.readCount;
        layers += Acore::StringFormat("{}{} {}..{}{}", layers.empty() ? "" : ", ", i, layer.zLo, layer.zHi,
                                      read ? " read" : "");
    }
    auto const started = std::chrono::steady_clock::now();
    for (int call = 0; call < DANGER_TIMED_CALLS; ++call)
        GroundAt(mapId, x, y, z, botLevel, side);
    double const nanos = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - started).count() /
                         DANGER_TIMED_CALLS;
    DangerRules::CellFacts const& facts = reading.read.facts;
    std::string const asIs =
        place ? Acore::StringFormat("sick {}", GroundWord(DangerRules::JudgeGround(facts, botLevel, now)))
              : Acore::StringFormat("now {} (health {} %, sick {})",
                                    GroundWord(DangerRules::JudgeGround(facts, botLevel, now)),
                                    static_cast<unsigned>(now.healthPct), now.sick ? 1 : 0);
    std::string const cell = reading.cell ? Acore::StringFormat("cell {} {}", reading.cx, reading.cy) : "no cell";
    std::string const line = Acore::StringFormat(
        "AW danger {}: map {} {} z {:.1f} {} level {} | build {} | layers {} of {}{}{} | facts {} | deadlyBelow {} "
        "passableBelow {} | healthy {}, {} | ground {:.0f} ns per call over {} calls",
        who, mapId, cell, z,
        side == TEAM_ALLIANCE ? "alliance"
        : side == TEAM_HORDE  ? "horde"
                              : "neutral",
        level, known ? known->build : "none", static_cast<unsigned>(reading.read.readCount),
        static_cast<unsigned>(reading.layerCount), layers.empty() ? "" : ": ", layers, FactsText(facts),
        static_cast<unsigned>(DangerRules::DeadlyBelow(facts)),
        static_cast<unsigned>(DangerRules::PassableBelow(facts)),
        GroundWord(DangerRules::JudgeGround(facts, botLevel, DangerRules::HEALTHY)), asIs, nanos, DANGER_TIMED_CALLS);
    if (!check)
    {
        LOG_INFO("playerbots", "{}", line);
        handler->SendSysMessage(line);
        return true;
    }

    // The check: the same place judged by the picture's facts, both for the bot healthy (scenario aw-danger)
    Picture const& picture = Read(botAI, true);
    Player* bot = botAI->GetBot();
    // A patrol's way: the engine's waypoint path of a creature walking one, read by guid (no grid visit)
    std::array<bool, AwarenessRules::PICTURE_SIZE> pathReaches{};
    std::vector<float> points;
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        Seen const& unit = picture.units[i];
        if (unit.type != UnitType::Creature || unit.side != Side::Enemy)
            continue;
        Creature* creature = ObjectAccessor::GetCreature(*bot, ObjectGuid(unit.guid));
        if (!creature || creature->GetMotionMaster()->GetCurrentMovementGeneratorType() != WAYPOINT_MOTION_TYPE)
            continue;
        WaypointPath const* path = sWaypointMgr->GetPath(creature->GetWaypointPath());
        if (!path)
            continue;
        points.clear();
        for (WaypointNode const& node : path->Nodes)
            points.insert(points.end(), {node.X, node.Y, node.Z});
        pathReaches[i] = DangerRules::PathReaches(points, reading.cx, reading.cy, z);
    }
    DangerRules::PictureFacts const seen = DangerRules::FactsOfPicture(picture, reading.cx, reading.cy, z, pathReaches);
    DangerRules::Ground const byFacts = DangerRules::JudgeGround(facts, botLevel, DangerRules::HEALTHY);
    DangerRules::Ground const byPicture = DangerRules::JudgeGround(seen.facts, botLevel, DangerRules::HEALTHY);
    DangerRules::Agreement const agreement = DangerRules::Agree(byFacts, byPicture);
    std::string units;
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        Seen const& unit = picture.units[i];
        int const how = DangerRules::PictureCounts(unit, reading.cx, reading.cy, z, pathReaches[i]);
        if (!how)
            continue;
        units += Acore::StringFormat(
            "{}#{} lvl {} {} home {:.0f} yd dz {:+.0f}{}{}", units.empty() ? "" : ", ", unit.entry,
            std::clamp(int(picture.self.level) + int(unit.levelDiff), 1, 255), AwarenessRules::Word(unit.rank),
            DangerRules::SquareDistance(reading.cx, reading.cy, unit.homeX, unit.homeY), unit.homeZ - z,
            how == 2   ? " place"
            : how == 3 ? " path"
                       : "",
            unit.guard ? " guard" : "");
    }
    LOG_INFO("playerbots", "AW danger units {}: {}", who, units.empty() ? "none" : units);
    std::uint16_t const enemiesLeftOut = picture.leftOut[SideIndex(Side::Enemy)];
    std::uint32_t const dead = botAI->awareness ? botAI->awareness->deadSkipped : 0;
    static constexpr std::array<std::string_view, 3> AGREEMENTS{"same", "near", "apart"};
    std::vector<std::string_view> got{AGREEMENTS[static_cast<std::size_t>(agreement)]};
    if (agreement != DangerRules::Agreement::Apart)
        got.push_back("close");
    if (seen.byPlace)
        got.push_back("away");
    if (seen.byPath)
        got.push_back("path");
    if (enemiesLeftOut)
        got.push_back("full");
    if (dead)
        got.push_back("dead");
    std::string const checkLine = Acore::StringFormat(
        "AW danger check {}: facts {} picture {}: {} | picture facts {} by home {} by place {} by path {} | units {} "
        "left out e{} dead {} || {}",
        who, GroundWord(byFacts), GroundWord(byPicture), AGREEMENTS[static_cast<std::size_t>(agreement)],
        FactsText(seen.facts), static_cast<unsigned>(seen.byHome), static_cast<unsigned>(seen.byPlace),
        static_cast<unsigned>(seen.byPath), picture.count, enemiesLeftOut, dead, line);
    Reply(handler, bot, checkLine, expect, got);
    return true;
}

std::string MeterLine(bool reset)
{
    std::uint64_t const nowReads = reads.load(std::memory_order_relaxed);
    std::uint64_t const nowFills = fills.load(std::memory_order_relaxed);
    std::uint64_t const nowMicros = fillMicros.load(std::memory_order_relaxed);
    std::string line = Acore::StringFormat("AW meter: reads {} rebuilds {} fill_us {}", nowReads - meterReads,
                                           nowFills - meterFills, nowMicros - meterMicros);
    if (reset)
    {
        meterReads = nowReads;
        meterFills = nowFills;
        meterMicros = nowMicros;
    }
    return line;
}
// AW5, the record: the world log rows FightScene, FightEnemy and DeathScene, read off the picture
namespace
{
// Tuning value: how far an entering unit may have moved beyond an engine radius (the assist and flee calls) between
// the call and the engine tick that sees it
constexpr float ENTRY_MARGIN_YARDS = 2.0f;
// The units of the enter edge besides the first that get their row with the scene (the edge names one, rarely more)
constexpr std::size_t OPEN_ROWS = 8;

Store& OwnStore(PlayerbotAI* botAI)
{
    std::unique_ptr<Store>& own = botAI->awareness;
    if (!own)
        own = std::make_unique<Store>();
    return *own;
}

// One unit described as the fill describes it, without a grid visit
Seen DescribeOne(Player* bot, Store& store, Unit* unit)
{
    Worker const worker{bot, bot->GetGroup(), store};
    return worker.Describe(unit, unit->ToCreature());
}

bool InFight(Store const& store, std::uint64_t guid)
{
    for (std::uint8_t i = 0; i < store.fightEnemyCount; ++i)
        if (store.fightEnemies[i] == guid)
            return true;
    return false;
}

// Among the joiners `target` named for this fight's target at the pick (AW54)
bool NamedAtPull(Store const& store, std::uint64_t guid)
{
    if (!store.fightNamed)
        return false;
    for (std::uint8_t i = 0; i < store.namedCount; ++i)
        if (store.namedJoiners[i] == guid)
            return true;
    return false;
}

std::uint32_t RoseSeconds(Store const& store, std::uint32_t nowMs)
{
    if (!store.rose)
        return AwarenessRules::ROSE_NONE;
    return std::min<std::uint32_t>(getMSTimeDiff(store.roseMs, nowMs) / 1000, AwarenessRules::ROSE_NONE);
}

std::uint32_t Rounded(float value) { return static_cast<std::uint32_t>(std::max(0.0f, value) + 0.5f); }

// A creature fleeing for help (the engine's assistance movement)
bool SeekingHelp(Unit* unit)
{
    MovementGeneratorType const type = unit->GetMotionMaster()->GetCurrentMovementGeneratorType();
    return type == ASSISTANCE_MOTION_TYPE || type == ASSISTANCE_DISTRACT_MOTION_TYPE;
}

// Why a unit is in the fight (AwarenessRules::WhyInFight): from the last picture before it entered (the stored one,
// not rebuilt) and the fight's earlier enemies. The engine picks a call's helpers where the caller stood when it
// called and runs them in after a delay (CONFIG_CREATURE_FAMILY_ASSISTANCE_DELAY), while the caller chases the bot: an
// assist counts the two units' places in that picture as well as where they stand now (AW5 run 2: two of three joiners
// 6 yd from the pulled unit read "other" on the live places alone); a flee call, made at the helper, the live ones
AwarenessRules::Reason ReasonOf(Player* bot, Store const& store, Seen const& now, bool chosen, bool struckFirst)
{
    Picture const& last = store.picture;
    bool const tells = AwarenessRules::PictureTellsEntry(store.built, getMSTimeDiff(last.builtMs, getMSTime()));
    std::int16_t const slot = tells ? AwarenessRules::SlotOf(last, now.guid) : AwarenessRules::NOT_IN_PICTURE;
    Seen const* was = slot >= 0 ? &last.units[slot] : nullptr;
    AwarenessRules::EntryFacts facts;
    facts.inLastPicture = was != nullptr || !tells;
    facts.lastBusy = was ? was->busy : Busy::Idle;
    facts.chosen = chosen;
    facts.struckFirst = struckFirst;
    // An evading creature's reach is the one it has at home (AW7): it would not attack now. A player attacks by its own
    // choice, never because the bot came within its reach (WP66)
    Seen const& used = was ? *was : now;
    facts.reached = used.type == UnitType::Creature && used.busy != Busy::Evading &&
                    AwarenessRules::Covers(used, bot->GetPositionX(), bot->GetPositionY(), REACH_BOUND_YARDS);
    bool const free = !was || was->busy == Busy::Idle || was->busy == Busy::OnPath;
    if (now.type != UnitType::Creature || !free)
        return AwarenessRules::WhyInFight(facts);

    float const assist = AssistRadius();
    float const flee = sWorld->getFloatConfig(CONFIG_CREATURE_FAMILY_FLEE_ASSISTANCE_RADIUS);
    for (std::uint8_t i = 0; i < store.fightEnemyCount; ++i)
    {
        Unit* other = ObjectAccessor::GetUnit(*bot, ObjectGuid(store.fightEnemies[i]));
        if (!other || !other->IsAlive() || !other->IsCreature())
            continue;
        float const yards = AwarenessRules::PlanarDistance(now.x, now.y, other->GetPositionX(), other->GetPositionY());
        std::int16_t const otherSlot =
            tells ? AwarenessRules::SlotOf(last, store.fightEnemies[i]) : AwarenessRules::NOT_IN_PICTURE;
        float pictured = yards;
        if (was && otherSlot >= 0)
        {
            Seen const& caller = last.units[otherSlot];
            pictured = AwarenessRules::PlanarDistance(was->x, was->y, caller.x, caller.y);
        }
        facts.assisted = facts.assisted || (assist > 0.0f && std::min(yards, pictured) <= assist + ENTRY_MARGIN_YARDS);
        facts.called = facts.called || (flee > 0.0f && SeekingHelp(other) && yards <= flee + ENTRY_MARGIN_YARDS);
    }
    return AwarenessRules::WhyInFight(facts);
}

struct EnemyLine
{
    std::uint32_t entry = 0;
    char const* word = "?";
    std::uint64_t amount = 0;
};

// A unit that enters the fight: its row, and it joins the fight's enemies (false when they are full)
bool Enter(Player* bot, Store& store, Unit* unit, bool chosen, bool struckFirst, std::uint32_t nowMs, EnemyLine& line)
{
    if (store.fightEnemyCount >= FIGHT_ENEMIES_KEPT)
        return false;
    Seen const now = DescribeOne(bot, store, unit);
    AwarenessRules::Reason const reason = ReasonOf(bot, store, now, chosen, struckFirst);
    // The picture before it joined (not rebuilt): its kind before the chase the fight began
    std::int16_t const slot =
        store.built ? AwarenessRules::SlotOf(store.picture, now.guid) : AwarenessRules::NOT_IN_PICTURE;
    Seen const* pictured = slot >= 0 ? &store.picture.units[slot] : nullptr;
    // AW54, AT4a: F, the enemies' price as each entered; a player or a pet among them leaves the fight unlearned
    store.fightPriced[store.fightEnemyCount] = AwarenessRules::PricedOf(now);
    store.fightEnemies[store.fightEnemyCount++] = now.guid;
    store.fightCreaturesOnly = store.fightCreaturesOnly && now.type == UnitType::Creature;
    AwarenessRules::EnemyRow row;
    row.tenths = getMSTimeDiff(store.fightStartMs, nowMs) / 100;
    row.levelDiff = now.levelDiff;
    row.rank = now.rank;
    row.casts = now.casts;
    row.creatureType = now.creatureType;
    row.healthPct = Rounded(now.healthPct);
    row.type = now.type;
    row.motion = AwarenessRules::MotionAtJoin(now.motion, pictured, getMSTimeDiff(store.picture.builtMs, nowMs));
    row.named = NamedAtPull(store, now.guid);
    row.botPct = Rounded(bot->GetHealthPct());
    line = EnemyLine{now.entry, AwarenessRules::Word(reason), AwarenessRules::EnemyAmount(row)};
    return true;
}

void Write(Player* bot, EnemyLine const& line)
{
    EventLog::Emit(bot, EventLog::EventType::FightEnemy, line.word, line.entry, static_cast<int64>(line.amount));
}

std::uint32_t CombatRefs(Player* bot)
{
    CombatManager const& combat = bot->GetCombatManager();
    return static_cast<std::uint32_t>(combat.GetPvECombatRefs().size() + combat.GetPvPCombatRefs().size());
}

// The fight judgement's input (§3.10 part 1): the units on the bot's combat references now, alive and not evading
// (never the stored guids: those may be dead), at most FIGHT_UNITS_MAX. AU51b (§3.9): the units beside it, from the
// picture as it stands (no rebuild): another player striking one of them (a pet strikes for its owner) or a group
// member that StandsBy the bot, each at its learned worth (Seen::worthHundredths) and health, their guids in
// memberGuids; helped is a striker the picture does not weigh now (a creature, a guard, a unit outside the picture),
// which the store's `fightBeside` keeps for the lesson
// AS11b: the bot as the forecast reads it (AS.27): its health, its pace on foot without a slow, and the slow on it now
// for its remaining length (a root or stun takes all of it; an aura without an end lasts FLIGHT_NEVER_MS)
AwarenessRules::FlightSelf BotFlightSelf(Player* bot)
{
    AwarenessRules::FlightSelf self;
    self.x = bot->GetPositionX();
    self.y = bot->GetPositionY();
    self.health = bot->GetMaxHealth() ? static_cast<double>(bot->GetHealth()) / bot->GetMaxHealth() : 0.0;
    auto lasting = [bot](AuraType type)
    {
        std::uint32_t ms = 0;
        for (AuraEffect const* effect : bot->GetAuraEffectsByType(type))
        {
            int32 const left = effect->GetBase()->GetDuration();
            ms = std::max(ms, left < 0 ? AwarenessRules::FLIGHT_NEVER_MS : static_cast<std::uint32_t>(left));
        }
        return ms;
    };
    float const pace = bot->GetSpeed(MOVE_RUN);
    std::uint32_t const held = std::max(lasting(SPELL_AURA_MOD_ROOT), lasting(SPELL_AURA_MOD_STUN));
    float const share = std::clamp(
        -static_cast<float>(bot->GetMaxNegativeAuraModifier(SPELL_AURA_MOD_DECREASE_SPEED)) / 100.0f, 0.0f, 1.0f);
    self.speed = held || share >= 1.0f ? (held ? pace : AwarenessRules::FLIGHT_RUN_YARDS) : pace / (1.0f - share);
    self.slowShare = held ? 1.0f : share;
    self.slowMs = held ? held : (share > 0.0f ? lasting(SPELL_AURA_MOD_DECREASE_SPEED) : 0);
    return self;
}

// AU22b (§3.9): the table's big Damage rows (an Instead row's own trigger decides it), each spell once, as the leave
// counts them: ready (off its cooldown; a school lockout is one), castable by the bot's own state (known, paid, not
// silenced, pacified or held; range and facing are not asked, the fight brings the target in reach), running (its aura
// on the bot) and presses (item use's answer on its knowledge as it stands, asked only for an entry that could count;
// a bot that overlooks its big cooldowns for the moment, Overlook.h, presses none). Per judgement, O(rows)
void FillCooldowns(Player* bot, Unit* target, AwarenessRules::FightInput& fight)
{
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    SpecTableStrategy* const strategy = botAI ? SpecTableStrategy::Of(botAI) : nullptr;
    if (!strategy)
        return;
    AiObjectContext* const context = botAI->GetAiObjectContext();
    spec::TableView const& view = strategy->Table();
    uint32 const now = getMSTime();
    bool const held = bot->HasUnitState(UNIT_STATE_CONTROLLED);
    bool const overlooked = botAI->GetBotSkill().Overlooks(Overlook::Kind::Cooldown);
    std::array<uint32, AwarenessRules::FIGHT_COOLDOWNS_MAX> ids{};
    for (std::size_t i = 0; i < view.count && fight.cooldownCount < AwarenessRules::FIGHT_COOLDOWNS_MAX; ++i)
    {
        spec::Row const& row = view.rows[i];
        if (row.kind != spec::Kind::Cooldown || row.use != spec::CooldownUse::Damage || !row.instead.empty())
            continue;
        CastSpellAction* const cast = dynamic_cast<CastSpellAction*>(context->GetAction(std::string(row.action)));
        uint32 const id = cast ? context->GetValue<uint32>("spell id", cast->getSpell())->Get() : 0;
        SpellInfo const* const info = id ? sSpellMgr->GetSpellInfo(id) : nullptr;
        if (!CombatRecord::BigCooldown(info) ||
            std::find(ids.begin(), ids.begin() + fight.cooldownCount, id) != ids.begin() + fight.cooldownCount)
            continue;
        AwarenessRules::FightCooldown& cooldown = fight.cooldowns[fight.cooldownCount];
        cooldown.use = static_cast<std::uint8_t>(row.use);
        cooldown.ready = !bot->GetSpellHistory()->HasCooldown(id);
        cooldown.castable =
            strategy->StandingAt(i, now) == spec::Standing::Known && !held &&
            !(info->PreventionType == SPELL_PREVENTION_TYPE_SILENCE && bot->HasUnitFlag(UNIT_FLAG_SILENCED)) &&
            !(info->PreventionType == SPELL_PREVENTION_TYPE_PACIFY && bot->HasUnitFlag(UNIT_FLAG_PACIFIED)) &&
            CanPayNow(bot, info);
        cooldown.running = bot->HasAura(id);
        cooldown.presses = cooldown.ready && cooldown.castable && !cooldown.running && !overlooked &&
                           ItemUse::PressesForLeave(botAI, target, id);
        ids[fight.cooldownCount++] = id;
    }
}

AwarenessRules::FightInput FightInputOf(Player* bot, Store& store, AwarenessRules::FightWhy why,
                                        std::array<std::uint64_t, AwarenessRules::FIGHT_MEMBERS_MAX>& memberGuids)
{
    AwarenessRules::FightInput fight;
    fight.why = why;
    fight.healthPct = bot->GetHealthPct();
    fight.worth = AwarenessRules::WorthOf(store.worth);
    fight.gear = GearFactorOf(bot, WornBy(bot));
    FillSide(bot, &store, fight.petShare, fight.petPct);
    fight.playerClass = bot->getClass();
    fight.level = static_cast<std::uint8_t>(bot->GetLevel());
    fight.instanced = bot->GetMap() && bot->GetMap()->Instanceable();
    fight.fled = store.fled;
    AwarenessRules::FlightSelf const self = BotFlightSelf(bot);
    fight.speed = self.speed;
    fight.slowShare = self.slowShare;
    fight.slowMs = self.slowMs;
    fight.x = bot->GetPositionX();
    fight.y = bot->GetPositionY();
    ObjectGuid const own = bot->GetGUID();
    // AU51b: who strikes the bot's enemies besides it and what it owns (a pet or guardian by its owner), at most
    // STRIKERS_KEPT; one more is an ally the list cannot weigh
    constexpr std::size_t STRIKERS_KEPT = 16;
    std::array<std::uint64_t, STRIKERS_KEPT> strikers{};
    std::size_t strikerCount = 0;
    bool unweighed = false;
    auto struck = [&](Unit const* striker)
    {
        ObjectGuid const guid = striker->IsControlledByPlayer() && !striker->ToPlayer()
                                    ? striker->GetCharmerOrOwnerGUID()
                                    : striker->GetGUID();
        if (guid == own)
            return;
        std::uint64_t const raw = guid.GetRawValue();
        if (std::find(strikers.begin(), strikers.begin() + strikerCount, raw) != strikers.begin() + strikerCount)
            return;
        if (strikerCount < strikers.size())
            strikers[strikerCount++] = raw;
        else
            unweighed = true;
    };
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot);
    auto add = [&](auto const& refs)
    {
        for (auto const& [guid, ref] : refs)
        {
            Unit* unit = ref->GetOther(bot);
            if (!unit)
                continue;
            // A hidden player or pet: only that a player is in the fight, and that scope needs no record
            if (HiddenMemory::Judge(botAI, unit).by != HiddenRules::Answer::Live)
            {
                fight.player = true;
                continue;
            }
            if (!unit->IsAlive() || fight.count >= AwarenessRules::FIGHT_UNITS_MAX)
                continue;
            Creature const* creature = unit->ToCreature();
            if (creature && creature->IsInEvadeMode())
                continue;
            Seen const seen = DescribeOne(bot, store, unit);
            fight.player = fight.player || seen.type != UnitType::Creature;
            fight.units[fight.count++] = AwarenessRules::FightUnit{
                seen.guid, seen.levelDiff, seen.rank, seen.healthPct, seen.homeX, seen.homeY, seen.x, seen.y};
            // AS28 (AS.43): a creature's casting, strike reach and pace for the forecast; a player and a pet as melee
            if (creature && !unit->IsControlledByPlayer())
            {
                AwarenessRules::FightUnit& added = fight.units[fight.count - 1];
                Casting const casting = CastingOf(creature);
                added.casts = casting.casts;
                added.reachYards = std::max(creature->GetMeleeRange(bot), casting.reachYards);
                added.pace = creature->GetSpeed(MOVE_RUN);
            }
            fight.units[fight.count - 1].acting = AwarenessRules::ActingOf(StatesOf(bot, unit));
            for (Unit const* striker : unit->getAttackers())
                if (striker != bot)
                    struck(striker);
        }
    };
    CombatManager const& combat = bot->GetCombatManager();
    add(combat.GetPvECombatRefs());
    add(combat.GetPvPCombatRefs());
    // AU51b: the members, from the picture's allied players; a striker no member names is of unknown strength
    std::array<bool, STRIKERS_KEPT> named{};
    Picture const& picture = store.picture;
    for (std::size_t i = 0; store.built && i < picture.count && fight.memberCount < AwarenessRules::FIGHT_MEMBERS_MAX;
         ++i)
    {
        Seen const& seen = picture.units[i];
        if (seen.side != Side::Ally || seen.type != UnitType::Player || seen.guid == own.GetRawValue() ||
            (seen.kind != Kind::Group && seen.kind != Kind::Player))
            continue;
        auto const at = std::find(strikers.begin(), strikers.begin() + strikerCount, seen.guid);
        bool const fights = at != strikers.begin() + strikerCount && seen.busy != Busy::Dead;
        bool const standsBy = AwarenessRules::StandsBy(seen, fight.x, fight.y);
        if (!fights && !standsBy)
            continue;
        if (fights)
            named[static_cast<std::size_t>(at - strikers.begin())] = true;
        bool const inGroup = seen.kind == Kind::Group;
        memberGuids[fight.memberCount] = seen.guid;
        fight.members[fight.memberCount++] =
            AwarenessRules::FightMember{inGroup ? seen.worthHundredths : 0u,
                                        seen.busy == Busy::Dead ? 0.0f : seen.healthPct, inGroup, fights, standsBy};
    }
    for (std::size_t i = 0; i < strikerCount && !unweighed; ++i)
        unweighed = !named[i];
    fight.helped = unweighed;
    Unit const* victim = bot->GetVictim();
    fight.target = victim ? victim->GetGUID().GetRawValue() : bot->GetTarget().GetRawValue();
    fight.waitTarget = store.finishWait.target;
    fight.waitedMs = getMSTime() - store.finishWait.sinceMs;
    Unit* const target = fight.target ? ObjectAccessor::GetUnit(*bot, ObjectGuid(fight.target)) : nullptr;
    FillCooldowns(bot, HiddenMemory::Shown(botAI, target) ? target : nullptr, fight);
    return fight;
}

// AT5a: a chaser judged as not acting acts now (one dead or gone is the edge `fewer`'s); O(1) with none watched
bool ActsAgain(Player* bot, Store const& store)
{
    AwarenessRules::FightAnswer const& answer = store.fightAnswer;
    for (std::uint8_t i = 0; answer.still && i < answer.chaserCount; ++i)
    {
        if (!((answer.still >> i) & 1u))
            continue;
        Unit* unit = ObjectAccessor::GetUnit(*bot, ObjectGuid(answer.chasers[i]));
        if (HiddenMemory::Shown(GET_PLAYERBOT_AI(bot), unit) && unit->IsAlive() &&
            AwarenessRules::ActingOf(StatesOf(bot, unit)) == AwarenessRules::Acting::Acts)
            return true;
    }
    return false;
}

// Asks the fight judgement and keeps its answer; a `decision fight` row when the verdict changed (the open's start
// value is stay; AU22b: or the stay's debt to the cooldowns changed): choice the verdict, reason the moment (open,
// joined, hurt) or, for a stay the scope answered, the scope's word, `cooldown` for a stay the counted cooldowns make,
// value the units' strength, alternatives the two ends, the bot's worth (ours follows from the three) and the counted
// cooldowns, ref the units judged
void JudgeOpenFight(Player* bot, Store& store, AwarenessRules::FightWhy why)
{
    PerfMonitorOperation* pmo =
        PerfMonitor::IsEnabled() ? sPerfMonitor.start(PERF_MON_VALUE, "awareness fight", nullptr) : nullptr;
    std::array<std::uint64_t, AwarenessRules::FIGHT_MEMBERS_MAX> memberGuids{};
    AwarenessRules::FightInput const input = FightInputOf(bot, store, why, memberGuids);
    AwarenessRules::FightAnswer const answer = AwarenessRules::JudgeFight(input);
    // AU51b: an ally of unknown strength keeps the fight from teaching; the members who fought, kept for the credit
    // at their worth and health as each first fought (OnFightClose, LessonShare)
    store.fightBeside = store.fightBeside || input.helped;
    for (std::size_t i = 0; i < input.memberCount; ++i)
    {
        if (!input.members[i].fights)
            continue;
        auto const end = store.fightMemberGuids.begin() + store.fightMemberCount;
        if (std::find(store.fightMemberGuids.begin(), end, memberGuids[i]) != end ||
            store.fightMemberCount >= AwarenessRules::FIGHT_MEMBERS_MAX)
            continue;
        store.fightMemberGuids[store.fightMemberCount] = memberGuids[i];
        store.fightMembers[store.fightMemberCount++] = input.members[i];
    }
    // AT5a: a finishing wait begun or ended writes its row too (stay `finishing`; at the kill leave, or stay dropped)
    bool const changed = answer.verdict != store.fightAnswer.verdict ||
                         answer.finishing != store.fightAnswer.finishing || answer.owed != store.fightAnswer.owed;
    double const worth = GearedWorth(&store, input.gear);
    // The leave the forecast refused (once, when the state turns true; a refused take already wrote its row)
    if (AwarenessRules::LeaveRefused(answer) && !AwarenessRules::LeaveRefused(store.fightAnswer))
        EventLog::Emit(bot, EventLog::EventType::Retreat, "refused", answer.chaserCount,
                       AwarenessRules::RetreatRefusedAmount(answer.leaveEnd, answer.stayEnd, answer.theirs, worth));
    store.fightAnswer = answer;
    store.finishWait = AwarenessRules::KeptWait(store.finishWait, input, answer.finishing, getMSTime());
    store.fightJudgedPct = input.healthPct;
    if (changed)
    {
        char const* reason = answer.scope != AwarenessRules::FightScope::Judged ? AwarenessRules::Word(answer.scope)
                             : answer.finishing                                 ? "finishing"
                             : answer.owed                                      ? "cooldown"
                                                                                : AwarenessRules::Word(answer.why);
        WorldLog::Decision(
            bot, WorldLogFormat::DecisionKind::Fight, AwarenessRules::Word(answer.verdict), reason,
            static_cast<float>(Figure(answer.theirs)),
            {{"stay", static_cast<float>(answer.stayEnd)},
             {"leave", static_cast<float>(answer.leaveEnd)},
             {"worth", static_cast<float>(worth)},
             {"cd", static_cast<float>(AwarenessRules::CountedCooldowns(input))},
             {"share", static_cast<float>(AwarenessRules::StayShare(
                           input, AwarenessRules::FoughtWorth(input),
                           AwarenessRules::SidePct(input.healthPct, input.petShare, input.petPct) / 100.0))}},
            answer.chaserCount);
    }
    if (pmo)
        pmo->finish();
}

}  // namespace

void NoteNamed(PlayerbotAI* botAI, std::uint64_t targetGuid)
{
    if (!botAI || !botAI->awareness || !EventLog::Wanted(EventLog::EventType::FightEnemy))
        return;
    Player* bot = botAI->GetBot();
    if (!bot || !bot->IsInWorld())
        return;
    Picture const& picture = Read(botAI, true);
    std::int16_t const slot = AwarenessRules::SlotOf(picture, targetGuid);
    // The joiners on this same picture, as JudgeTarget names them; a target outside the picture names none
    KeepNamed(*botAI->awareness, picture, targetGuid,
              slot == AwarenessRules::NOT_IN_PICTURE ? AwarenessRules::UnitList{}
                                                     : JoinersIn(bot, picture, slot, AwarenessRules::CallReach::Chain));
}

void NoteAttack(PlayerbotAI* botAI, std::uint64_t targetGuid, std::string_view action)
{
    if (!botAI || !EventLog::Wanted(EventLog::EventType::FightScene))
        return;
    Store& store = OwnStore(botAI);
    store.notedCaller =
        AwarenessRules::KeptCaller(store.notedTarget, store.notedCaller, targetGuid, AwarenessRules::CallerOf(action));
    store.notedTarget = targetGuid;
}

void OnFightOpen(PlayerbotAI* botAI)
{
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot || !bot->IsInWorld())
        return;
    Store& store = OwnStore(botAI);
    std::uint32_t const nowMs = getMSTime();
    Unit* first = bot->GetCombatManager().GetAnyTarget();
    std::uint64_t const firstGuid = first ? first->GetGUID().GetRawValue() : 0;
    AwarenessRules::BeginFacts facts;
    facts.firstEnemy = firstGuid;
    facts.notedTarget = store.notedTarget;
    facts.notedCaller = store.notedCaller;
    Unit* victim = bot->GetVictim();
    facts.victim = victim ? victim->GetGUID().GetRawValue() : 0;
    facts.selection = bot->GetTarget().GetRawValue();
    AwarenessRules::Beginning const beginning = AwarenessRules::HowBegan(facts);
    // AW54: the fight on the target the last pick took marks the joiners named there
    store.fightNamed = store.namedTarget && (store.namedTarget == facts.notedTarget ||
                                             store.namedTarget == facts.victim || store.namedTarget == firstGuid);
    store.notedTarget = 0;
    store.fightEnemyCount = 0;
    store.fightStartMs = nowMs;
    store.rest.Note(nowMs, false);  // AU.26: a fight ends the rest; its own time is FightedMs's
    // AW54: the fight as the worth reads it, kept whether or not a row is wanted; a fight's open ends the pick's wait
    store.fightOpen = true;
    store.fightCreaturesOnly = true;
    // AS.59: the fight's side, fixed at the open: the pet out and alive now, at its maximum health now
    Pet const* pet = SidePet(bot);
    store.fightPetGuid = pet ? pet->GetGUID().GetRawValue() : 0;
    store.fightPetShare = PetShareOf(bot, pet);
    store.fightOwnStartPct = bot->GetHealthPct();
    store.fightOwnLowestPct = store.fightOwnStartPct;
    store.fightStartPct =
        AwarenessRules::SidePct(store.fightOwnStartPct, store.fightPetShare, pet ? pet->GetHealthPct() : 0.0f);
    store.fightLowestPct = store.fightStartPct;
    store.fightGear = GearFactorOf(bot, WornBy(bot));
    EndWait(store, bot, AwarenessRules::ClockEvent::FightOpen);

    // The units in the fight now, judged against the picture before it (Look rebuilds it below)
    std::array<EnemyLine, OPEN_ROWS + 1> lines;
    std::size_t count = 0;
    bool const chosen = beginning.began == AwarenessRules::Began::Chosen;
    if (first && Enter(bot, store, first, chosen, !chosen, nowMs, lines[count]))
        ++count;
    CombatManager const& combat = bot->GetCombatManager();
    auto others = [&](auto const& refs)
    {
        for (auto const& [guid, ref] : refs)
            if (count < lines.size() && !InFight(store, guid.GetRawValue()) &&
                Enter(bot, store, ref->GetOther(bot), false, false, nowMs, lines[count]))
                ++count;
    };
    others(combat.GetPvECombatRefs());
    others(combat.GetPvPCombatRefs());

    Picture const& picture = Look(botAI);
    AwarenessRules::SceneCounts const counts = AwarenessRules::CountScene(picture, firstGuid);
    // AU51b: an ally of unknown strength, set by the judgements (FightInputOf); a group member or another player is
    // weighed there (before, WS.61's FightBeside: anyone beside the bot, a group in an instance)
    store.fightBeside = false;
    // AW57: the fight judgement at the open, from stay; AW17: a fight that opens during a flight is that flight's
    store.fightAnswer = AwarenessRules::FightAnswer{};
    store.finishWait = AwarenessRules::FinishWait{};
    store.fightRefs = CombatRefs(bot);
    store.fled = store.fleeing;
    if (!store.fleeing)
    {
        store.fightTakePct = -1.0f;
        store.fightStill = 0;
        store.fightMemberCount = 0;
    }
    // TT25: a fight the bot did not choose has no decision row; the watch gets the fact the scene's word carries,
    // ahead of the judgement's row, so "it attacked me" is said before a "Leaving the fight"
    if (!chosen)
        BotWatch::NoteAttacked(bot, first);
    JudgeOpenFight(bot, store, AwarenessRules::FightWhy::Open);
    if (!EventLog::Wanted(EventLog::EventType::FightScene))
        return;
    AwarenessRules::SceneRow row;
    row.level = picture.self.level;
    row.healthPct = Rounded(picture.self.healthPct);
    row.powerPct = Rounded(picture.self.powerPct);
    row.itemLevel = Rounded(picture.self.avgItemLevel);
    row.roseSeconds = RoseSeconds(store, nowMs);
    row.group = counts.group;
    row.guards = counts.guards;
    row.allies = counts.allies;
    row.nearby = counts.nearby;
    row.moving = bot->isMoving();
    // A held trip with no legs waits for a route: no leg under way
    HeldTrip const* trip = botAI->GetTravel().Trip();
    row.onLeg = trip && trip->CurrentLeg();
    row.worth = Rounded(static_cast<float>(picture.self.worth * 100.0));
    EventLog::Emit(bot, EventLog::EventType::FightScene, AwarenessRules::Word(beginning), AwarenessRules::SceneId(row),
                   static_cast<int64>(AwarenessRules::SceneAmount(row)));
    for (std::size_t i = 0; i < count; ++i)
        Write(bot, lines[i]);
}

std::uint32_t FightedMs(PlayerbotAI* botAI, std::uint32_t since, std::uint32_t now)
{
    Player* const bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot || !since)
        return 0;
    if (!botAI->awareness)
        return bot->IsInCombat() ? now - since : 0;
    Store const& store = *botAI->awareness;
    if (!store.fightStartMs)
        return 0;
    // the last fight: from its open to its close, or to now while it is open; the span's part of it
    std::uint32_t const to = store.fightOpen ? now : store.fightCloseMs;
    std::uint32_t const from = static_cast<std::int32_t>(store.fightStartMs - since) > 0 ? store.fightStartMs : since;
    return static_cast<std::int32_t>(to - from) > 0 ? to - from : 0;
}

static_assert(TravelProgress::REST_PAUSE_MAX_MS >= AwarenessRules::RECOVER_NET_SECONDS * 1000,
              "a whole recovery is not walking time (AU.26)");

void NoteRest(PlayerbotAI* botAI)
{
    Player* const bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot || !botAI->awareness)
        return;
    Store& store = *botAI->awareness;
    store.rest.Note(getMSTime(), bot->IsAlive() && !bot->IsInCombat() && (store.recovery.on || store.restingToFull));
}

void NoteRestToFull(PlayerbotAI* botAI, bool resting)
{
    if (!botAI->awareness && !resting)
        return;
    OwnStore(botAI).restingToFull = resting;
    NoteRest(botAI);
}

bool RestPauses(PlayerbotAI* botAI, std::uint32_t now)
{
    return botAI && botAI->awareness && botAI->awareness->rest.Pauses(now);
}

std::uint32_t RestedMs(PlayerbotAI* botAI, std::uint32_t now)
{
    return botAI && botAI->awareness ? botAI->awareness->rest.PausedMs(now) : 0;
}

void OnFightClose(PlayerbotAI* botAI)
{
    if (!botAI || !botAI->awareness)
        return;
    Store& store = *botAI->awareness;
    store.notedTarget = 0;
    Player* bot = botAI->GetBot();
    if (!bot || !store.fightOpen)
        return;
    // AS.59: the side's lowest with its health now (the fight's pet, 0 when it died or went)
    float const ownNow = bot->GetHealthPct();
    float const sideNow = AwarenessRules::SidePct(ownNow, store.fightPetShare, FightPetPct(bot, store));
    store.fightOpen = false;
    store.fightCloseMs = getMSTime();
    // More enemies than the store keeps: an F it does not know. AU.8: a fight with a flight teaches as a loss (Learned)
    bool const many = store.fightEnemyCount >= FIGHT_ENEMIES_KEPT;
    // AW54 (§3.9 part 1): not from a fight the tally split (a running part lasts SPLIT_MS) or a logout closed
    bool const split = getMSTimeDiff(store.fightStartMs, getMSTime()) >= CombatTally::SPLIT_MS;
    bool const logout = bot->GetSession() && bot->GetSession()->PlayerLogout();
    AwarenessRules::FightLesson lesson;
    lesson.closed = !split && !logout;
    lesson.died = !bot->IsAlive();
    lesson.fled = store.fled;
    lesson.startPct = store.fightStartPct;
    lesson.lowestPct = std::min(store.fightLowestPct, sideNow);
    lesson.takePct = store.fightTakePct;
    lesson.still = store.fightStill;
    lesson.beside = store.fightBeside;
    // AU51b (AU.11): an instance teaches nothing; the members who fought beside the bot share the credit
    lesson.instanced = bot->GetMap() && bot->GetMap()->Instanceable();
    lesson.members = store.fightMembers;
    lesson.memberCount = store.fightMemberCount;
    lesson.gear = store.fightGear;
    lesson.enemies = store.fightEnemyCount;
    lesson.creaturesOnly = store.fightCreaturesOnly;
    lesson.strength = AwarenessRules::Price(store.fightPriced.data(), store.fightEnemyCount);
    AwarenessRules::Worth const next = many ? store.worth : AwarenessRules::Learned(store.worth, lesson);
    // AS.59: a row for every closed fight, its word the first gate that kept the worth from learning
    if (EventLog::Wanted(EventLog::EventType::FightLesson))
        EventLog::Emit(bot, EventLog::EventType::FightLesson, AwarenessRules::LessonWord(lesson, many, split, logout),
                       AwarenessRules::LessonId(lesson, store.fightPetShare),
                       static_cast<int64>(AwarenessRules::LessonAmount(lesson, AwarenessRules::WorthOf(next),
                                                                       store.fightOwnStartPct,
                                                                       std::min(store.fightOwnLowestPct, ownNow))));
    store.worth = next;
    // AT61: the fight's seconds, from its open to its close, toward the bot's own fight time
    store.fightTime = AwarenessRules::Timed(store.fightTime, lesson, getMSTimeDiff(store.fightStartMs, getMSTime()));
}

void OnFightTick(PlayerbotAI* botAI)
{
    Store* store = botAI->awareness.get();
    Player* bot = botAI->GetBot();
    if (!store || !bot)
        return;
    // AW54: the fight's lowest health, the worth's cost
    // AS.59: the side's, the fight's pet counting with 0 once it died or went
    if (store->fightOpen)
    {
        float const own = bot->GetHealthPct();
        store->fightOwnLowestPct = std::min(store->fightOwnLowestPct, own);
        store->fightLowestPct = std::min(store->fightLowestPct,
                                         AwarenessRules::SidePct(own, store->fightPetShare, FightPetPct(bot, *store)));
    }
    // AW57, AW17: a change of the units fighting the bot, a join (an enemy entered below, or more references than the
    // last tick: a fight past its kept enemies enters nobody) or a drop (fewer references and nobody entered)
    std::uint32_t const refs = CombatRefs(bot);
    std::uint32_t const lastRefs = store->fightRefs;
    store->fightRefs = refs;
    bool newcomer = false;
    if (store->fightEnemyCount < FIGHT_ENEMIES_KEPT)
    {
        // A tick that enters nobody compares the few combat references with the fight's few enemies and writes
        // nothing; an enemy enters the worth's fight whether or not its row is wanted
        bool const rows = EventLog::Wanted(EventLog::EventType::FightEnemy);
        CombatManager const& combat = bot->GetCombatManager();
        auto entered = [&](auto const& refs)
        {
            for (auto const& [guid, ref] : refs)
            {
                std::uint64_t const raw = guid.GetRawValue();
                EnemyLine line;
                if (InFight(*store, raw) ||
                    !Enter(bot, *store, ref->GetOther(bot), raw == store->notedTarget, false, getMSTime(), line))
                    continue;
                newcomer = true;
                if (rows)
                    Write(bot, line);
            }
        };
        entered(combat.GetPvECombatRefs());
        entered(combat.GetPvPCombatRefs());
    }
    if (!(botAI->GetWork() & BotWork::Hidden))
        for (auto const& [guid, ref] : bot->GetCombatManager().GetPvPCombatRefs())
            HiddenMemory::Meet(botAI, ref->GetOther(bot));
    // A dead bot's fight is not judged (its references drop at the death)
    AwarenessRules::FightWhy why = AwarenessRules::UnitsChanged(lastRefs, refs, newcomer);
    // AT5a: an enemy that could not act acts again: judged again, as at a join
    if (why == AwarenessRules::FightWhy::Count && store->fightOpen && store->fightAnswer.still &&
        ActsAgain(bot, *store))
        why = AwarenessRules::FightWhy::Acts;
    if (why != AwarenessRules::FightWhy::Count && store->fightOpen && bot->IsInWorld() && bot->IsAlive())
        JudgeOpenFight(bot, *store, why);
}

void OnFightHurt(PlayerbotAI* botAI)
{
    Store* store = botAI ? botAI->awareness.get() : nullptr;
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    if (!store || !bot || !store->fightOpen || !bot->IsInWorld() || !bot->IsAlive())
        return;
    // AW17: a changed count of the units is the tick's change (a cast holds the bot's updates, so a joiner's first
    // blow or an enemy's death is judged here, before the engine reads the answer); else a fall
    if (CombatRefs(bot) != store->fightRefs)
        OnFightTick(botAI);
    else if (AwarenessRules::FallJudged(store->fightJudgedPct, bot->GetHealthPct()))
        JudgeOpenFight(bot, *store, AwarenessRules::FightWhy::Hurt);
}

AwarenessRules::FightAnswer const* FightJudgement(PlayerbotAI* botAI)
{
    Store const* store = botAI ? botAI->awareness.get() : nullptr;
    return store && store->fightOpen ? &store->fightAnswer : nullptr;
}

namespace
{
// AS11b: the flight's entries live FLIGHT_LAPSE_MS and are renewed every FLIGHT_RENEW_MS, or at once on a change of
// the chasers or the trail's step; a bot whose updates stop is handed back by the lapse
constexpr std::uint32_t FLIGHT_LAPSE_MS = 2000;
constexpr std::uint32_t FLIGHT_RENEW_MS = 1000;
// AS27b: the flight's step runs on this clock at the bot's update, not at the AI's checks, which in a flight can come
// later than the lapse (the scheduler's fallback, a hold); the slow watch's ring is spaced alike
constexpr std::uint32_t FLIGHT_TICK_MS = 250;
// AS27b: a bot this near the take of its fight's flight that found no ground stands on the same ground
constexpr float FLIGHT_SAME_SPOT_YARDS = 2.0f;

// AS11b: the chasers now (AS.27), read again at each step: the creatures on the bot's PvE combat references, alive and
// not evading, each at its place with its home, its strike reach (its melee reach, or the distance it keeps to attack
// from range), the core's leash timer and the bot's last strike on it (kept from the take, which stands for the last
// strike; a joiner's is its first sight). One striking someone else than the bot or its minions gets no entry and no
// cost. `inReach`: the strike-reach entry of one that fights the bot is broken, the bot stands within that reach
// (AS12a's moment `fleeing in reach`); `nearest`: the nearest such chaser. AS12b (AS.36, tentative): the last strike is
// the core's own leash clock (Creature::GetLastLeashExtensionTime, whole seconds): any hostile spell or strike on the
// creature restarts it, a stun, fear or disorient extends it while it lasts. True on a change of the set
bool ReadChasers(Player* bot, Store& store, std::uint32_t nowMs, bool& inReach, Creature*& nearest)
{
    AwarenessRules::FlightChasers const before = store.flightChasers;
    AwarenessRules::FlightChasers& now = store.flightChasers;
    now.count = 0;
    inReach = false;
    nearest = nullptr;
    float nearestYards = 0.0f;
    std::int64_t const gameNow = GameTime::GetGameTime().count();
    bool changed = false;
    ObjectGuid const own = bot->GetGUID();
    for (auto const& [guid, ref] : bot->GetCombatManager().GetPvECombatRefs())
    {
        Unit* other = ref->GetOther(bot);
        Creature* creature = other ? other->ToCreature() : nullptr;
        if (!creature || !creature->IsAlive() || creature->IsInEvadeMode() || now.count >= now.units.size())
            continue;
        std::uint64_t const raw = creature->GetGUID().GetRawValue();
        AwarenessRules::FlightChaser& chaser = now.units[now.count];
        auto const keptEnd = before.units.begin() + before.count;
        auto const kept = std::find_if(before.units.begin(), keptEnd,
                                       [raw](AwarenessRules::FlightChaser const& one) { return one.guid == raw; });
        if (kept != keptEnd)
            chaser = *kept;
        else
        {
            Seen const seen = DescribeOne(bot, store, creature);
            chaser = AwarenessRules::FlightChaser{};
            chaser.guid = raw;
            chaser.homeX = seen.homeX;
            chaser.homeY = seen.homeY;
            chaser.lastStrikeMs = nowMs;
            chaser.costPerSecond = AwarenessRules::FlightCostEstimate(bot->getClass(), seen.rank, seen.levelDiff);
            changed = true;
        }
        bool const fought = chaser.fightsBot;
        Unit const* victim = creature->GetVictim();
        chaser.fightsBot = !victim || victim == bot || victim->GetCharmerOrOwnerGUID() == own;
        changed = changed || (kept != keptEnd && fought != chaser.fightsBot);
        chaser.x = creature->GetPositionX();
        chaser.y = creature->GetPositionY();
        // AS28 (AS.43): one the engine keeps at a spell's range strikes from that range, at its own pace
        Casting const casting = CastingOf(creature);
        chaser.reachYards = std::max(creature->GetMeleeRange(bot), casting.reachYards);
        chaser.casts = casting.casts;
        chaser.pace = creature->GetSpeed(MOVE_RUN);
        chaser.timerSeconds = creature->GetLeashTimer();
        std::int64_t const sinceMs =
            std::clamp<std::int64_t>((gameNow - creature->GetLastLeashExtensionTime()) * 1000, 0, nowMs);
        chaser.lastStrikeMs = nowMs - static_cast<std::uint32_t>(sinceMs);
        // The layer's measure of the entry (FlightEntriesOf: farther than the reach from the unit, planar)
        float const yards = bot->GetExactDist2d(creature);
        if (chaser.fightsBot && yards < chaser.reachYards)
        {
            inReach = true;
            if (!nearest || yards < nearestYards)
            {
                nearest = creature;
                nearestYards = yards;
            }
        }
        ++now.count;
    }
    return changed || now.count != before.count;
}

// AS12b (AS.36, tentative): the nearest chaser in strike reach is the bot's target while there is one, set without an
// attack (no Attack call, no strike: the core's leash clock is not touched), so a hinder row on the target reaches it;
// none in reach: no target
void AimAtChaser(PlayerbotAI* botAI, Player* bot, Unit* nearest)
{
    Value<Unit*>* const target = botAI->GetAiObjectContext()->GetValue<Unit*>("current target");
    if (target->Get() == nearest)
        return;
    target->Set(nearest);
    bot->SetSelection(nearest ? nearest->GetGUID() : ObjectGuid::Empty);
}

// AS12b (AS.27): what a ready spell does in the forecast, from its data in memory. A hostile spell strikes (restarts
// the timer) the nearest chaser that fights the bot, or each one within its radius around the bot; a root holds, a
// stun, fear or disorient holds and pauses (AwarenessRules::FlightTool); a speed aura on the bot is a Speed tool, a
// heal, a heal over time and an absorb a Health tool (damage reductions and immunities not counted)
void AddSpellTools(Player* bot, SpellInfo const* info, AwarenessRules::FlightChasers const& chasers,
                   std::size_t nearest, AwarenessRules::FlightTools& tools)
{
    std::uint32_t const duration = static_cast<std::uint32_t>(std::max(0, info->GetDuration()));
    float radius = 0.0f;
    bool hold = false;
    bool pause = false;
    float speed = 0.0f;
    double health = 0.0;
    for (SpellEffectInfo const& effect : info->GetEffects())
    {
        if (!effect.IsEffect())
            continue;
        if (effect.HasRadius())
            radius = std::max(radius, effect.CalcRadius(bot));
        int32 const value = std::max(0, effect.CalcValue(bot));
        if (effect.Effect == SPELL_EFFECT_HEAL)
            health += value;
        switch (effect.ApplyAuraName)
        {
            case SPELL_AURA_MOD_ROOT:
                hold = true;
                break;
            case SPELL_AURA_MOD_STUN:
            case SPELL_AURA_MOD_FEAR:
            case SPELL_AURA_MOD_CONFUSE:
                hold = pause = true;
                break;
            case SPELL_AURA_MOD_INCREASE_SPEED:
                speed = std::max(speed, value / 100.0f);
                break;
            case SPELL_AURA_SCHOOL_ABSORB:
                health += value;
                break;
            case SPELL_AURA_PERIODIC_HEAL:
                if (effect.Amplitude > 0)
                    health += static_cast<double>(value) * (duration / static_cast<std::uint32_t>(effect.Amplitude));
                break;
            default:
                break;
        }
    }
    if (!info->IsPositive())
    {
        AwarenessRules::FlightTool tool{
            hold ? AwarenessRules::FlightToolKind::Hold : AwarenessRules::FlightToolKind::Strike,
            0,
            hold ? duration : 0,
            0.0f,
            true,
            pause};
        for (std::size_t i = 0; i < chasers.count; ++i)
        {
            AwarenessRules::FlightChaser const& chaser = chasers.units[i];
            bool const inside = radius > 0.0f ? chaser.fightsBot && std::hypot(chaser.x - bot->GetPositionX(),
                                                                               chaser.y - bot->GetPositionY()) <= radius
                                              : i == nearest;
            tool.chaser = static_cast<std::uint8_t>(i);
            if (inside && !AwarenessRules::AddFlightTool(tools, tool))
                return;
        }
        return;
    }
    if (speed > 0.0f && duration > 0)
        AwarenessRules::AddFlightTool(
            tools, AwarenessRules::FlightTool{AwarenessRules::FlightToolKind::Speed, 0, duration, speed});
    if (health > 0.0 && bot->GetMaxHealth())
        AwarenessRules::AddFlightTool(tools,
                                      AwarenessRules::FlightTool{AwarenessRules::FlightToolKind::Health, 0, 0,
                                                                 static_cast<float>(health / bot->GetMaxHealth())});
}

// AS12b (AS.27, AS.28): the ready rows of the flight's purposes in the bot's table (a defensive, a heal of one, a
// hinder, a move tool to get away or free), each spell counted once as what it does; ready is the row's standing
// Known, an instant spell and no cooldown on it. A get-free row counts as the slow on the bot ending now. Read at the
// take, after each cast and on a change of the chasers, never per tick; no query. AS.48: a mounted bot rides, so a
// spell the core refuses to a rider is not ready (the flight's multiplier does not ask it either)
void ReadFlightTools(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t nowMs)
{
    store.flightTools = AwarenessRules::FlightTools{};
    LastSpellCast const& last = botAI->GetAiObjectContext()->GetValue<LastSpellCast&>("last spell cast")->Get();
    store.flightCastId = last.id;
    store.flightCastTime = static_cast<std::int64_t>(last.timer);
    SpecTableStrategy* const strategy = SpecTableStrategy::Of(botAI);
    if (!strategy)
        return;
    AwarenessRules::FlightChasers const& chasers = store.flightChasers;
    // AS13 (AS12b review): a one-target tool counts on the nearest chaser in strike reach only, as the gate and
    // AimAtChaser use it: the forecast holds what the bot can do now
    std::size_t nearest = chasers.count;
    float nearestYards = 0.0f;
    for (std::size_t i = 0; i < chasers.count; ++i)
    {
        float const yards =
            std::hypot(chasers.units[i].x - bot->GetPositionX(), chasers.units[i].y - bot->GetPositionY());
        if (chasers.units[i].fightsBot && yards < chasers.units[i].reachYards &&
            (nearest == chasers.count || yards < nearestYards))
        {
            nearest = i;
            nearestYards = yards;
        }
    }
    AiObjectContext* const context = botAI->GetAiObjectContext();
    spec::TableView const& view = strategy->Table();
    std::vector<uint32> counted;
    bool freed = false;
    for (std::size_t i = 0; i < view.count; ++i)
    {
        spec::Row const& row = view.rows[i];
        bool const getFree = row.kind == spec::Kind::MoveTool && row.purpose == spec::Purpose::Free;
        bool const purpose = row.kind == spec::Kind::Defensive || row.kind == spec::Kind::Shed ||
                             row.kind == spec::Kind::Control ||
                             (row.kind == spec::Kind::Heal &&
                              (row.scope == spec::HealScope::One || row.scope == spec::HealScope::Self)) ||
                             (row.kind == spec::Kind::MoveTool && row.purpose != spec::Purpose::Close);
        if (!purpose || (getFree && freed) || strategy->StandingAt(i, nowMs) != spec::Standing::Known)
            continue;
        CastSpellAction* const cast = dynamic_cast<CastSpellAction*>(context->GetAction(std::string(row.action)));
        uint32 const id = cast ? context->GetValue<uint32>("spell id", cast->getSpell())->Get() : 0;
        SpellInfo const* const info = id ? sSpellMgr->GetSpellInfo(id) : nullptr;
        if (!info || info->CalcCastTime(bot) > 0 || info->IsChanneled() || bot->GetSpellHistory()->HasCooldown(id) ||
            (bot->IsMounted() && !info->HasAttribute(SPELL_ATTR0_ALLOW_WHILE_MOUNTED)))
            continue;
        if (getFree)
        {
            freed = AwarenessRules::AddFlightTool(store.flightTools,
                                                  AwarenessRules::FlightTool{AwarenessRules::FlightToolKind::Free});
            continue;
        }
        if (std::find(counted.begin(), counted.end(), id) != counted.end())
            continue;
        counted.push_back(id);
        AddSpellTools(bot, info, chasers, nearest, store.flightTools);
    }
}

// The planar distance from (x, y) to the nearest home of a chaser that fights the bot; 0 with none
float NearestHome(AwarenessRules::FlightChasers const& chasers, float x, float y)
{
    float nearest = 0.0f;
    bool any = false;
    for (std::size_t i = 0; i < chasers.count; ++i)
        if (chasers.units[i].fightsBot)
        {
            float const yards = std::hypot(chasers.units[i].homeX - x, chasers.units[i].homeY - y);
            nearest = any ? std::min(nearest, yards) : yards;
            any = true;
        }
    return nearest;
}

// A flight row's place in the layer's one rank table
constexpr Steering::Rank SteeringRankOf(AwarenessRules::FlightRank rank)
{
    switch (rank)
    {
        case AwarenessRules::FlightRank::Home:
            return Steering::Rank::FlightHome;
        case AwarenessRules::FlightRank::Reach:
            return Steering::Rank::FlightReach;
        default:
            return Steering::Rank::FlightTrail;
    }
}

// AS.26's entries (AwarenessRules::FlightEntriesOf) onto the layer as Source::Flight, at most the layer's list
void SetFlightEntries(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t nowMs)
{
    AwarenessRules::FlightEntries flight;
    // AS29: once no creature fights the bot, the last chasers' entries go on, so it keeps moving through the quiet
    // second
    auto const last = store.flightChasers.units.begin() + store.flightChasers.count;
    if (std::any_of(store.flightChasers.units.begin(), last,
                    [](AwarenessRules::FlightChaser const& one) { return one.fightsBot; }))
        store.flightEntryChasers = store.flightChasers;
    AwarenessRules::FlightEntriesOf(flight, store.flightEntryChasers, store.flightTrail, store.flightTrailStep,
                                    bot->GetMapId(), store.flight.takeMs, 0);
    std::array<SteeringRules::Entry, SteeringRules::LIST_MAX> entries{};
    std::size_t const count = std::min<std::size_t>(flight.count, entries.size());
    for (std::size_t i = 0; i < count; ++i)
    {
        AwarenessRules::FlightEntry const& from = flight.entries[i];
        SteeringRules::Entry& to = entries[i];
        to.anchor = from.anchor == AwarenessRules::FlightAnchor::Unit ? SteeringRules::Anchor::Unit
                                                                      : SteeringRules::Anchor::Point;
        to.unitId = from.unitId;
        to.x = from.x;
        to.y = from.y;
        to.kind = from.kind == AwarenessRules::FlightKind::Within     ? SteeringRules::Kind::Within
                  : from.kind == AwarenessRules::FlightKind::AwayFrom ? SteeringRules::Kind::AwayFrom
                                                                      : SteeringRules::Kind::FartherThan;
        to.range = from.range;
        to.rank = Steering::RankValue(SteeringRankOf(from.rank));
        to.source = Steering::SourceValue(Steering::Source::Flight);
    }
    Steering::Set(botAI, Steering::Source::Flight, entries.data(), count, FLIGHT_LAPSE_MS);
    store.flightSetMs = nowMs;
}

// AS27b: the layer's last step, when it is the flight's (it states that the bot flees). The fresh creatures its step
// enters become pulls, each once, with its head start from where the step passes it (AS.41: its run pace against the
// bot's); the nearest pass is kept for the `moves` row. True when the ground left the fleeing bot no way (AS.39): the
// flight ends `ground` in this tick; so does one on no ground (no polygon under it: no step the layer can order). A bot
// that cannot move reports CannotMove, never either
bool ReadFlightStep(Player* bot, Store& store, SteeringRules::Report const* report, std::uint32_t nowMs)
{
    store.flightNoGround = report && report->state == SteeringRules::State::NoGround;
    if (!report || !report->flees)
        return false;
    for (std::size_t i = 0; i < report->enteredCount; ++i)
    {
        SteeringRules::Entered const& entered = report->entered[i];
        store.flightNearest = store.flightNearest < 0.0f ? entered.yards : std::min(store.flightNearest, entered.yards);
        auto known = [&entered](AwarenessRules::FlightChasers const& list)
        {
            auto const end = list.units.begin() + list.count;
            return std::find_if(list.units.begin(), end, [&entered](AwarenessRules::FlightChaser const& one)
                                { return one.guid == entered.id; }) != end;
        };
        if (store.flightPulls.count >= store.flightPulls.units.size() || known(store.flightPulls) ||
            known(store.flightChasers))
            continue;
        Creature* creature = ObjectAccessor::GetCreature(*bot, ObjectGuid(entered.id));
        if (!creature || !creature->IsAlive())
            continue;
        Seen const seen = DescribeOne(bot, store, creature);
        AwarenessRules::FlightChaser& pull = store.flightPulls.units[store.flightPulls.count++];
        pull = AwarenessRules::FlightChaser{};
        pull.guid = entered.id;
        pull.x = creature->GetPositionX();
        pull.y = creature->GetPositionY();
        pull.homeX = seen.homeX;
        pull.homeY = seen.homeY;
        pull.reachYards = std::max(creature->GetMeleeRange(bot), CastingOf(creature).reachYards);
        pull.timerSeconds = creature->GetLeashTimer();
        pull.lastStrikeMs = nowMs;
        pull.costPerSecond = AwarenessRules::FlightCostEstimate(bot->getClass(), seen.rank, seen.levelDiff);
        pull.catchMs =
            AwarenessRules::FlightCatchMs(entered.yards, pull.reachYards, creature->GetSpeed(MOVE_RUN), entered.casts);
        ++store.flightPulled;
    }
    return report->state == SteeringRules::State::NoWay || report->state == SteeringRules::State::NoGround;
}

// The forecast with the pulls it counts now (AS.41)
AwarenessRules::FlightForecast FlightForecastNow(Player* bot, Store const& store, std::uint32_t nowMs)
{
    AwarenessRules::FlightChasers const pulls =
        AwarenessRules::PullsLive(store.flightPulls, store.flightChasers, nowMs);
    return AwarenessRules::ForecastFlight(store.flightChasers, BotFlightSelf(bot), store.flightTools, nowMs, &pulls);
}

// AS29b (AS.46): the turn asked (AwarenessRules::JudgeTurn) on the picture (Read, strict) at the bot's place and health
// now: the aim the nearest of the `fighting` chasers that fight the bot, the engine's call at its place (JoinersIn),
// the careful stretch as the target judgement keeps it. A turn makes the aim the target the end gives back
bool TurnNow(PlayerbotAI* botAI, Player* bot, Store& store, std::uint8_t fighting)
{
    std::uint64_t aim = 0;
    float nearest = 0.0f;
    for (std::size_t i = 0; i < store.flightChasers.count; ++i)
    {
        AwarenessRules::FlightChaser const& chaser = store.flightChasers.units[i];
        float const yards = std::hypot(chaser.x - bot->GetPositionX(), chaser.y - bot->GetPositionY());
        if (chaser.fightsBot && (!aim || yards < nearest))
        {
            aim = chaser.guid;
            nearest = yards;
        }
    }
    if (!aim)
        return false;
    Picture const& picture = Read(botAI, true);
    std::int16_t const slot = AwarenessRules::SlotOf(picture, aim);
    store.flightTurn = AwarenessRules::JudgeTurn(picture, slot, JoinersIn(bot, picture, slot), fighting,
                                                 CareStretch(botAI), store.flightUnfightable);
    if (store.flightTurn.take)
        store.flightTarget = aim;
    return store.flightTurn.take;
}

// AS15 (INTERFACE.md §19.5): the recovery's net under the test constraint shortgiveup (a case sees the net's end in
// seconds; the net's own length is RECOVER_NET_SECONDS)
constexpr std::uint32_t RECOVER_SHORT_NET_MS = 20 * 1000;

// AS.30: grouped bots, instances and bots with a player keep what they had; a battleground's and a real player's bot
// has no recovery (as RecoverFactsOf reads it)
bool RecoversHere(PlayerbotAI* botAI, Player* bot) { return !SidePlans::InMatch(bot) && !botAI->HasGameClientMaster(); }

// The `decision recover` row (AS15): choice begin or the end's word, reason what began it, value the seconds since
// its begin; the alternatives health and a mana user's mana in %
void RecoveryRow(Player* bot, std::string_view choice, AwarenessRules::RecoverFrom from, std::uint32_t seconds)
{
    WorldLogFormat::Alternatives alternatives;
    alternatives.Add({"health", bot->GetHealthPct()});
    if (std::uint32_t const maxMana = bot->GetMaxPower(POWER_MANA))
        alternatives.Add(
            {"mana", 100.0f * static_cast<float>(bot->GetPower(POWER_MANA)) / static_cast<float>(maxMana)});
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Recover, choice, AwarenessRules::RecoverWord(from),
                       static_cast<float>(seconds), alternatives, 0);
}

// AS15 (AS.30, AS.58; INTERFACE.md §19.5): the recovery's step at every update of a bot whose recovery is due or runs
// (PlayerbotAI's flight line; OnFlightTick while it does not flee): a due one begins at the combat flag's fall, a
// running one ends at death, a fight, rested (Upkeep::RestFull) or the net. A begin arms the layer's watch (a rise's
// begin waits for this first update alive), an end moves the careful stretch's clock (StretchAtRecoveryEnd)
void RecoveryTick(PlayerbotAI* botAI, Player* bot, Store& store)
{
    if (!AwarenessRules::RecoveryLive(store.recovery))
        return;
    AwarenessRules::RecoverNow now;
    now.nowMs = getMSTime();
    if (TestConstraints::GiveUpShortened(botAI->testConstraints))
        now.netMs = RECOVER_SHORT_NET_MS;
    now.dead = !bot->IsAlive();
    now.inCombat = bot->IsInCombat();
    now.attacked = !bot->getAttackers().empty();
    std::uint32_t const maxMana = bot->GetMaxPower(POWER_MANA);
    now.full = Upkeep::RestFull(bot->GetHealthPct(), maxMana ? Upkeep::REST_FULL_PERCENT *
                                                                   static_cast<float>(bot->GetPower(POWER_MANA)) /
                                                                   static_cast<float>(maxMana)
                                                             : -1.0f);
    AwarenessRules::RecoverStepOut const out = AwarenessRules::RecoveryStep(store.recovery, now);
    if (out.begun)
        RecoveryRow(bot, "begin", out.from, 0);
    if (out.end != AwarenessRules::RecoverEnd::None)
    {
        store.recoverArm = false;
        RecoveryRow(bot, AwarenessRules::RecoverWord(out.end), out.from, out.seconds);
        AwarenessRules::StretchAtRecoveryEnd(store.stretch, out, now.nowMs);
        return;
    }
    if (out.begun || store.recoverArm)
    {
        store.recoverArm = false;
        Steering::Recover(botAI);
    }
}

// The end (AS11b, INTERFACE.md §19.2): the layer's source cleared, the `Retreat` row (the word of FlightNext; id the
// yards walked | seconds << 16, amount the health lost in % of the maximum, all of it at a death), AS.26's watch row
// `pressed` for a flight the layer was pressed in, the held stances back, the moments cleared, the end as a
// `decision fight` row (choice the end's word, reason flight, value the seconds since the take, ref the chasers left).
// `ground` and `bound` (AS29): the bot turns, its target back (else the nearest chaser that fights it), and the fight
// is judged again with the chasers left (one flight per fight: scope Fled, stay). The fight's answer stays `stay`
// until it closes; no engine changes. `turned` (AS29b, AS.46) does the same with the turn's aim as the target; its
// decision row's alternatives are the turn's ours and weight, and it opens no careful stretch (AfterFlight)
void EndFlight(PlayerbotAI* botAI, Player* bot, Store& store, AwarenessRules::FlightOutcome end)
{
    // AS15 (AS.58): a reset begins the recovery, ground, bound and turned mark it due (it begins at the combat flag's
    // fall), a death drops it. A reset's stay is set before the flight's entries go (Steering::Recover, when a
    // creature is near), so the layer does not hand the bot back and wake it in between. Its row follows the end's
    bool recoveryBegun = false;
    if (RecoversHere(botAI, bot))
    {
        bool const opensStretch =
            (end == AwarenessRules::FlightOutcome::Reset || end == AwarenessRules::FlightOutcome::Ground ||
             end == AwarenessRules::FlightOutcome::Bound) &&
            !store.flightNoGround;
        AwarenessRules::RecoveryAtEnd(store.recovery, end, opensStretch, getMSTime());
        recoveryBegun = store.recovery.on;
        if (recoveryBegun)
            Steering::Recover(botAI);
    }
    else
        store.recovery = AwarenessRules::Recovery{};
    Steering::Clear(botAI, Steering::Source::Flight);
    std::uint32_t const lowest = end == AwarenessRules::FlightOutcome::Died ? 0 : store.fleeLowestHealth;
    EventLog::Emit(bot, EventLog::EventType::Retreat, AwarenessRules::Word(end),
                   AwarenessRules::RetreatEndId(store.fleeWalked, getMSTimeDiff(store.flight.takeMs, getMSTime())),
                   AwarenessRules::RetreatLostPct(store.fleeStartHealth, lowest, bot->GetMaxHealth()));
    // AS27b (F1 settled 2): with every end, the turns of more than 90 degrees, the creatures pulled and the nearest
    // pass
    EventLog::Emit(bot, EventLog::EventType::Retreat, "moves",
                   AwarenessRules::RetreatMovesId(store.flightWatch.turns, store.flightPulled),
                   AwarenessRules::RetreatNearestAmount(store.flightNearest));
    // AS31: what the flight used, for every bot: a row per spell (id the spell, amount its casts)
    for (std::size_t i = 0; i < store.flightCasts.count; ++i)
        EventLog::Emit(bot, EventLog::EventType::Retreat, "tool", store.flightCasts.spells[i],
                       store.flightCasts.casts[i]);
    if (store.flightPressed)
        EventLog::Emit(bot, EventLog::EventType::Retreat, "pressed", store.flightPressed,
                       static_cast<int64>(store.flightPressedAway));
    EncounterHelpers::SetMinionStancesForHold(bot, false, store.stances);
    store.stances.clear();
    store.fleeing = false;
    // AS13 (AS.29): every end the bot survives where the layer found ground opens the careful stretch at the take's
    // place; a flight taken in it raises danger once (the `Retreat danger` row: id the cause, amount the seconds from
    // the stretch's start to this take). No order ends here: callers read the danger (ReadAfterFlight)
    AwarenessRules::FlightSeen seen;
    seen.take = AwarenessRules::StretchAt{store.flight.takeMs, store.fleeMapId, store.takeX, store.takeY};
    seen.end = AwarenessRules::StretchAt{getMSTime(), bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY()};
    seen.outcome = end;
    seen.noGround = store.flightNoGround;
    std::uint32_t const stretchMs = store.stretch.startMs;
    AwarenessRules::DangerCause const danger = AwarenessRules::AfterFlight(store.stretch, seen);
    if (danger != AwarenessRules::DangerCause::None)
    {
        EventLog::Emit(bot, EventLog::EventType::Retreat, "danger", static_cast<uint32>(danger),
                       static_cast<int64>(getMSTimeDiff(stretchMs, store.flight.takeMs) / 1000));
        // Logic cost LG17: the order reads this danger at its next look (ReadAfterFlight): the bot looks at once. The
        // dangers RaiseOrderDanger raises need no wake: each of its callers ends the order in the same check
        botAI->Notify(BotEvents::Work);
    }
    float const flightSeconds = static_cast<float>(getMSTimeDiff(store.flight.takeMs, getMSTime()) / 1000);
    float const worth = static_cast<float>(WorthNow(GET_PLAYERBOT_AI(bot)));
    if (end == AwarenessRules::FlightOutcome::Turned)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Fight, AwarenessRules::Word(end), "flight", flightSeconds,
                           {{"ours", static_cast<float>(Figure(store.flightTurn.ours))},
                            {"weight", static_cast<float>(Figure(store.flightTurn.weight))},
                            {"worth", worth}},
                           store.flightChasers.count);
    else
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Fight, AwarenessRules::Word(end), "flight", flightSeconds,
                           {{"worth", worth}}, store.flightChasers.count);
    if ((end == AwarenessRules::FlightOutcome::Ground || end == AwarenessRules::FlightOutcome::Bound ||
         end == AwarenessRules::FlightOutcome::Turned) &&
        bot->IsAlive())
    {
        Unit* target = store.flightTarget ? ObjectAccessor::GetUnit(*bot, ObjectGuid(store.flightTarget)) : nullptr;
        if (!target || !target->IsAlive() || !bot->IsInCombatWith(target))
        {
            target = nullptr;
            float nearest = 0.0f;
            for (std::size_t i = 0; i < store.flightChasers.count; ++i)
            {
                AwarenessRules::FlightChaser const& chaser = store.flightChasers.units[i];
                Creature* creature =
                    chaser.fightsBot ? ObjectAccessor::GetCreature(*bot, ObjectGuid(chaser.guid)) : nullptr;
                if (!creature || !creature->IsAlive())
                    continue;
                float const yards = bot->GetExactDist2d(creature);
                if (!target || yards < nearest)
                {
                    target = creature;
                    nearest = yards;
                }
            }
        }
        if (target)
        {
            botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Set(target);
            bot->SetSelection(target->GetGUID());
        }
        JudgeOpenFight(bot, store, store.fightAnswer.why);
    }
    else  // AS13 (AS12b review): the chaser AimAtChaser set is no target after any other end
        AimAtChaser(botAI, bot, nullptr);
    store.moments = AwarenessRules::FleeMoments{};
    if (recoveryBegun)
        RecoveryRow(bot, "begin", store.recovery.from, 0);
}

}  // namespace

bool Fleeing(PlayerbotAI const* botAI) { return botAI && botAI->awareness && botAI->awareness->fleeing; }

AwarenessRules::FleeMoments Moments(PlayerbotAI const* botAI)
{
    return botAI && botAI->awareness ? botAI->awareness->moments : AwarenessRules::FleeMoments{};
}

bool TakeFlight(PlayerbotAI* botAI, FlightCause cause)
{
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    Store* store = botAI ? botAI->awareness.get() : nullptr;
    if (!bot || !store || !store->fightOpen || store->fleeing ||
        !AwarenessRules::MayTakeFlight(store->fled, cause == FlightCause::Unfightable, Steering::Carried(bot)) ||
        !bot->IsInWorld() || !bot->IsAlive())
        return false;
    // AS27b (AS.39): the engine rule's leave asks again while the bot is unfightable; a flight of this fight that found
    // no ground under the bot is not taken again from the same spot (it would end `ground` at once, its stop costing
    // the bot its fight each time)
    if (store->fled && store->flightNoGround &&
        std::hypot(bot->GetPositionX() - store->takeX, bot->GetPositionY() - store->takeY) < FLIGHT_SAME_SPOT_YARDS)
        return false;
    PerfMonitorOperation* pmo =
        PerfMonitor::IsEnabled() ? sPerfMonitor.start(PERF_MON_VALUE, "awareness retreat", nullptr) : nullptr;
    std::uint32_t const nowMs = getMSTime();
    bool inReach = false;
    Creature* nearest = nullptr;
    store->flightChasers = AwarenessRules::FlightChasers{};
    ReadChasers(bot, *store, nowMs, inReach, nearest);
    ReadFlightTools(botAI, bot, *store, nowMs);
    AwarenessRules::FlightForecast const forecast =
        AwarenessRules::ForecastFlight(store->flightChasers, BotFlightSelf(bot), store->flightTools, nowMs);
    // AS.27: a flight the bot would not live through is not taken; it fights on, the answer stay until the next moment
    // judges again. The engine rule's leave (Unfightable) has no fight to stay in
    if (cause != FlightCause::Unfightable && !AwarenessRules::TakesFlight(store->fightAnswer, forecast))
    {
        store->fightAnswer.verdict = AwarenessRules::FightVerdict::Stay;
        EventLog::Emit(bot, EventLog::EventType::Retreat, "refused", forecast.chasing,
                       AwarenessRules::RetreatRefusedAmount(forecast.healthEnd, store->fightAnswer.stayEnd,
                                                            store->fightAnswer.theirs, WorthNow(botAI)));
        if (pmo)
            pmo->finish();
        return false;
    }
    Unit const* target = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
    store->flightTarget = target ? target->GetGUID().GetRawValue() : bot->GetTarget().GetRawValue();
    store->flight = AwarenessRules::FlightClock{};
    store->flight.takeMs = nowMs;
    store->flight.chaserCount = forecast.chasing;
    // The trail as kept at the take: the flight's own way adds no point to it (KeepTrail skips a fleeing bot)
    store->flightTrail = store->trail;
    store->flightTrailStep =
        AwarenessRules::FlightTrailStep(store->flightTrail, 0, bot->GetPositionX(), bot->GetPositionY());
    store->flightHomeYards = NearestHome(store->flightChasers, bot->GetPositionX(), bot->GetPositionY());
    store->flightPressed = 0;
    store->flightPressedAway = 0;
    store->flightCasts = AwarenessRules::FlightCasts{};
    store->flightNoGround = false;
    store->flightPulls = AwarenessRules::FlightChasers{};
    store->flightPulled = 0;
    store->flightNearest = -1.0f;
    store->flightWatch = AwarenessRules::WatchFrom(bot->GetPositionX(), bot->GetPositionY(), nowMs);
    store->flightTickMs = nowMs;
    store->flightFoughtMs = nowMs;
    store->flightEntryChasers = AwarenessRules::FlightChasers{};
    store->flightUnfightable = cause == FlightCause::Unfightable;
    store->flightTurnAskMs = nowMs;
    store->flightTurn = AwarenessRules::TargetAnswer{};
    // AU3c: the fight's first take is what its lesson reads, the side's health and the leave's price of what stood
    if (!store->fled)
    {
        store->fightTakePct =
            AwarenessRules::SidePct(bot->GetHealthPct(), store->fightPetShare, FightPetPct(bot, *store));
        store->fightStill = store->fightAnswer.theirs;
    }
    store->fleeing = true;
    store->fled = true;
    store->fleeMapId = bot->GetMapId();
    store->fleeLastX = bot->GetPositionX();
    store->fleeLastY = bot->GetPositionY();
    store->takeX = store->fleeLastX;
    store->takeY = store->fleeLastY;
    store->fleeWalked = 0.0f;
    store->fleeStartHealth = bot->GetHealth();
    store->fleeLowestHealth = store->fleeStartHealth;

    // The stop (AW.56): the attack, the casts (Auto Shot too), the target; the pets and guardians with pet controls
    // called back and held passive (their stances kept). The ban on every action stays (a strike restarts a timer)
    bot->AttackStop();
    bot->InterruptNonMeleeSpells(true);
    botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Set(nullptr);
    bot->SetSelection(ObjectGuid::Empty);
    // A minion already passive is not held, but may strike on an order: every one is called back
    EncounterHelpers::CallBackPets(bot);
    EncounterHelpers::SetMinionStancesForHold(bot, true, store->stances);
    // AS30: a flight taken before the fight reached the combat engine enters it now, without the engine rule's attack
    // (the flight holds the rule at leaving), so its tools run as in any flight and its target is kept; whatever the
    // take's end, the ends leave the engine as they leave a flight taken in combat
    if (botAI->GetState() == BOT_STATE_NON_COMBAT)
        botAI->ChangeEngine(BOT_STATE_COMBAT);
    // The layer moves the bot from here on: the flight issues no move of its own (INTERFACE.md §19.2). AS27b: its first
    // step is taken now (the next update would take it), so the forecast counts the creatures that step's way enters
    SetFlightEntries(botAI, bot, *store, nowMs);
    Steering::Update(botAI, bot);
    bool const noWay = ReadFlightStep(bot, *store, Steering::Read(botAI), nowMs);
    AwarenessRules::FlightForecast const pulled = FlightForecastNow(bot, *store, nowMs);
    AimAtChaser(botAI, bot, nearest);
    store->flight.boundMs = AwarenessRules::FlightBoundOf(store->flightChasers, pulled.lastResetMs);

    // The take row's amount: the forecast's seconds until the last chaser resets, the flight's expected length
    EventLog::Emit(bot, EventLog::EventType::Retreat, "take", pulled.chasing,
                   static_cast<int64>(std::lround(pulled.lastResetMs / 1000.0)));
    // The fight is marked fled: judged once more it answers stay (scope Fled), so the trigger reads only the answer
    JudgeOpenFight(bot, *store, store->fightAnswer.why);
    store->moments = AwarenessRules::MomentsOf(AwarenessRules::FleeFacts{true, inReach});
    // AS.39: no way on the ground, and the flight ends `ground` at once. AT.7: the forecast with the first step's pulls
    // ends nothing (the take's gate was TakesFlight's); it gives the take row and the bound
    if (noWay)
        EndFlight(botAI, bot, *store, AwarenessRules::FlightOutcome::Ground);
    if (pmo)
        pmo->finish();
    return true;
}

void KeepTrail(PlayerbotAI* botAI)
{
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot || !bot->IsInWorld() || !bot->IsAlive() || bot->IsInFlight() || bot->GetTransport())
        return;
    // AU12b: from the first check after the login, so a bot that fights at once knows the way it came
    Store& store = OwnStore(botAI);
    if (store.fleeing)
        return;
    AwarenessRules::KeepOnTrail(store.trail, bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), getMSTime());
}

void OnSpellCast(Spell const* spell, Unit* caster)
{
    Player* player = caster ? caster->ToPlayer() : nullptr;
    if (!player || !spell || spell->IsTriggered() || spell->IsAutoRepeat())
        return;
    PlayerbotAI* const botAI = PlayerbotsMgr::instance().GetPlayerbotAI(player);
    Store* store = botAI ? botAI->awareness.get() : nullptr;
    if (store && store->fleeing)
        AwarenessRules::NoteFlightCast(store->flightCasts, spell->GetSpellInfo()->Id);
}

void OnFlightTick(PlayerbotAI* botAI)
{
    Store* store = botAI ? botAI->awareness.get() : nullptr;
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    if (!store || !bot)
        return;
    // AS15: the line also runs while a recovery is due or runs; it steps that recovery once the bot does not flee
    if (!store->fleeing)
    {
        RecoveryTick(botAI, bot, *store);
        NoteRest(botAI);  // AU.26
        return;
    }
    std::uint32_t const nowMs = getMSTime();
    if (getMSTimeDiff(store->flightTickMs, nowMs) < FLIGHT_TICK_MS)
        return;
    store->flightTickMs = nowMs;
    if (bot->IsAlive())
        store->fleeLowestHealth = std::min(store->fleeLowestHealth, bot->GetHealth());
    if (bot->GetMapId() == store->fleeMapId)
    {
        store->fleeWalked += std::hypot(bot->GetPositionX() - store->fleeLastX, bot->GetPositionY() - store->fleeLastY);
        store->fleeLastX = bot->GetPositionX();
        store->fleeLastY = bot->GetPositionY();
    }
    // AS13: the layer's last step; one with no ground leaves no careful stretch at the flight's end (AfterFlight).
    // AS27b: its pulls and whether the ground left no way
    SteeringRules::Report const* report = Steering::Read(botAI);
    bool const noWay = ReadFlightStep(bot, *store, report, nowMs);
    // AS11b: the chasers read again and the forecast asked who still fights the bot (AT.7: its verdict ends nothing);
    // the step of AS11a (FlightNext) ends the flight or goes on
    AwarenessRules::FlightNow now;
    now.dead = !bot->IsAlive();
    now.takeMs = store->flight.takeMs;
    now.boundMs = store->flight.boundMs;
    now.nowMs = nowMs;
    bool inReach = false;
    bool changed = false;
    if (!now.dead)
    {
        Creature* nearest = nullptr;
        changed = ReadChasers(bot, *store, nowMs, inReach, nearest);
        // AS12b: the tools read again after a cast of the bot and on a change of the chasers (a tool names one)
        LastSpellCast const& last = botAI->GetAiObjectContext()->GetValue<LastSpellCast&>("last spell cast")->Get();
        if (changed || last.id != store->flightCastId || static_cast<std::int64_t>(last.timer) != store->flightCastTime)
            ReadFlightTools(botAI, bot, *store, nowMs);
        AimAtChaser(botAI, bot, nearest);
        AwarenessRules::FlightForecast const forecast = FlightForecastNow(bot, *store, nowMs);
        now.fighting = forecast.chasing;
        now.noGround = noWay;
        if (now.fighting)
            store->flightFoughtMs = nowMs;
        now.foughtMs = store->flightFoughtMs;
        // AS29b (AS.46): the fight judged again on a change of the chasers and once a second
        if (now.fighting && AwarenessRules::TurnAsked(changed, store->flightTurnAskMs, nowMs))
        {
            store->flightTurnAskMs = nowMs;
            now.turns = TurnNow(botAI, bot, *store, now.fighting);
        }
    }
    AwarenessRules::FlightOutcome const outcome = AwarenessRules::FlightNext(now);
    if (outcome != AwarenessRules::FlightOutcome::On)
    {
        EndFlight(botAI, bot, *store, outcome);
        return;
    }
    // AS.26's watch: an update whose last layer step was pressed, and whether the bot still gained on the nearest home
    float const x = bot->GetPositionX();
    float const y = bot->GetPositionY();
    float const home = NearestHome(store->flightChasers, x, y);
    if (report && report->state == SteeringRules::State::Pressed)
    {
        ++store->flightPressed;
        store->flightPressedAway += home > store->flightHomeYards;
    }
    store->flightHomeYards = home;
    // AS27b (F1 settled 3): the turns, and the first 3 s the bot, free to move, advanced under 3 yd
    float advanced = 0.0f;
    bool const held = !bot->CanFreeMove() || (report && report->state == SteeringRules::State::CannotMove);
    if (AwarenessRules::WatchStep(store->flightWatch, x, y, nowMs, held, advanced))
        EventLog::Emit(bot, EventLog::EventType::Retreat, "slow", getMSTimeDiff(store->flight.takeMs, nowMs) / 1000,
                       static_cast<int64>(std::lround(advanced * 10.0f)));
    std::uint8_t const step = AwarenessRules::FlightTrailStep(store->flightTrail, store->flightTrailStep, x, y);
    changed = changed || step != store->flightTrailStep;
    store->flightTrailStep = step;
    if (changed || getMSTimeDiff(store->flightSetMs, nowMs) >= FLIGHT_RENEW_MS)
        SetFlightEntries(botAI, bot, *store, nowMs);
    store->moments = AwarenessRules::MomentsOf(AwarenessRules::FleeFacts{true, inReach});
}

namespace
{
// The rule's last step names the rise when it is at most this old: a Rise is carried out by the next action of the
// same tick or retried every tick, the healer's revive happens inside the step's own call
constexpr std::uint32_t RISE_ORDER_MS = 5000;
// AW38b: the nodes the leaving's place is chosen from, nearest first: enough to reach past LEAVE_AWAY_YARDS where the
// graph is densest (a town), asked once per leaving
constexpr std::size_t LEAVE_NODES = 256;

// AS.64: this death took the healer at the danger wait's end (the rule's fact dangerHealer)
bool DangerHealer(DeadMemo const& memo)
{
    return memo.healerChosen && memo.healerReason == AwarenessRules::DeadReason::GraveDanger;
}

DeadMemo const& AskAndKeep(DeadMemo& memo)
{
    memo.last = AwarenessRules::NextOfDead(memo.facts);
    // AW50: the bound's steps taken where no way was left stay the death's (a teleport moves the ghost to a grave
    // whose ground no longer closes the way)
    memo.boundTaken = memo.boundTaken || memo.last.reason == AwarenessRules::DeadReason::NoWay ||
                      AwarenessRules::NoWayLeft(memo.facts);
    memo.facts.boundTaken = memo.boundTaken;
    if (AwarenessRules::ChoosesHealer(memo.last) && !memo.healerChosen && !memo.boundTaken)
    {
        memo.healerChosen = true;
        memo.healerReason = memo.last.reason;
    }
    memo.lastMs = std::max<std::uint32_t>(getMSTime(), 1);
    // AW50a: the walked yards count from the first wait (the step's row is written in the same tick)
    memo.waited = memo.waited || memo.last.act == AwarenessRules::DeadAct::Wait;
    // AW33b: a step that does not walk ends the walk's window, unless the walk stalled
    if (!AwarenessRules::WalkOfDead(memo.last.act))
        memo.walk = AwarenessRules::WatchPause(memo.walk, memo.lastMs);
    return memo;
}
}  // namespace

DeadMemo const& NextOfDead(PlayerbotAI* botAI, Corpse const* corpse)
{
    Player* bot = botAI->GetBot();
    Store& store = OwnStore(botAI);
    DeadMemo& memo = store.dead;
    std::uint32_t const nowMs = std::max<std::uint32_t>(getMSTime(), 1);
    // A new death starts a fresh memo; the corpse coming onto the ghost's map does not (AwarenessRules::DeathKey)
    std::uint32_t const corpseTime = corpse ? static_cast<std::uint32_t>(corpse->GetGhostTime()) : 0;
    std::uint32_t const death = AwarenessRules::DeathKey(store.died, memo.death, corpseTime);
    if (memo.death != death)
    {
        memo = DeadMemo{};
        memo.death = death;
        memo.startMs = nowMs;
    }
    AwarenessRules::DeadFacts& facts = memo.facts;
    facts = AwarenessRules::DeadFacts{};
    memo.gate = AwarenessRules::WalkGate::None;
    facts.inBattleground = SidePlans::InMatch(bot);
    facts.released = bot->HasPlayerFlag(PLAYER_FLAGS_GHOST);
    facts.ownedByPlayer = botAI->HasGameClientMaster();
    facts.corpseHere = corpse != nullptr;
    facts.healerChosen = memo.healerChosen;
    facts.dangerHealer = DangerHealer(memo);
    facts.boundTaken = memo.boundTaken;
    facts.lookedAround = memo.lookedAround;
    facts.graveWithoutHealer = memo.graveWithoutHealer;
    facts.deathsInRow = std::max<std::uint32_t>(1, store.row);
    // The grave's facts stay at their defaults here (known, not at it): they decide only which step of the healer's
    // way or of the bound, which the spirit healer action asks again with them (NextOfDeadAtGrave)
    // The seconds as a ghost: from the corpse when it lies here, else from the death edge or the memo's first ask
    std::int64_t const now = static_cast<std::int64_t>(GetEpochTime().count());
    AwarenessRules::GhostClock clock;
    clock.corpse = corpse != nullptr;
    clock.sinceCorpse = corpse ? now - static_cast<std::int64_t>(corpse->GetGhostTime()) : 0;
    clock.edge = store.died != 0;
    clock.sinceEdge = now - static_cast<std::int64_t>(store.died);
    clock.sinceMemo = getMSTimeDiff(memo.startMs, nowMs) / 1000;
    clock.sinceLogin = GetMSTimeDiffToNow(botAI->rpgMemos.loginMs) / 1000;
    std::int64_t const ghostSeconds =
        TestConstraints::DeathAgeSeconds(AwarenessRules::GhostSecondsOf(clock), botAI->testConstraints);
    facts.ghostSeconds = static_cast<std::uint32_t>(std::clamp<std::int64_t>(ghostSeconds, 0, UINT32_MAX));
    if (!corpse)
        return AskAndKeep(memo);

    // AW38a: the corpse's ground for the bot healthy; the grave's as its revive leaves the bot, for a persistent bot
    // (the others keep upstream's choice of grave, GetGrave, and a quiet one)
    facts.corpseGround = GroundAt(corpse->GetMapId(), corpse->GetPositionX(), corpse->GetPositionY(),
                                  corpse->GetPositionZ(), bot->GetLevel(), bot->GetTeamId());
    if (botAI->KeepsPossessions())
    {
        PerfMonitorScope graveScope(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "find corpse grave")
                                                             : nullptr);
        facts.graveGround = GraveGround(botAI, GraveOf(botAI));
    }
    facts.corpseYards = bot->GetExactDist2d(corpse);
    facts.reclaimHere = corpse->IsWithinDistInMap(bot, CORPSE_RECLAIM_RADIUS, true);
    Player* leader = botAI->GetGroupLeader();
    if (leader && leader != bot)
    {
        facts.leaderAtCorpse = leader->IsAlive() && corpse->IsWithinDistInMap(leader, AwarenessRules::RISE_YARDS);
        facts.atLeader = bot->IsWithinDistInMap(leader, sPlayerbotAIConfig.SpellDistance);
        facts.leaderDown = !GET_PLAYERBOT_AI(leader) && leader->isDead() && leader->GetCorpse() &&
                           bot->IsWithinDistInMap(leader, sPlayerbotAIConfig.FarDistance);
    }
    // The ghost sees what stands near its corpse only (INTERFACE.md §3.1): its own place and the search around the
    // corpse within GHOST_LOOK_YARDS of it
    if (facts.released && facts.corpseYards <= AwarenessRules::GHOST_LOOK_YARDS)
    {
        facts.own = JudgePoint(botAI, *bot);
        AwarenessRules::SafePoint const searched = [&]
        {
            PerfMonitorScope safeScope(
                PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "find corpse safe point") : nullptr);
            return FindSafePoint(botAI, *corpse, AwarenessRules::RISE_YARDS - AwarenessRules::ARRIVE_YARDS);
        }();
        // AW50, Addendum 3: the wait as the clock stands before this look
        bool const afterWait = memo.unclearStartMs &&
                               getMSTimeDiff(memo.unclearStartMs, nowMs) / 1000 >= AwarenessRules::UNCLEAR_WAIT_SECONDS;
        // AW55: the rise's one line reads the bot's own worth (AW.41), on every way
        facts.worth = WorthNow(botAI);
        // AW50: line 8 looks from the corpse once a death; the bot keeps that it looked, not what it saw
        memo.lookedAround = AwarenessRules::LooksAround(memo.lookedAround, searched, facts.corpseYards);
        facts.lookedAround = memo.lookedAround;
        // AW50: the point the ghost waits at is kept for the death and judged again at each look; the search's winner
        // replaces it only as MovesOn allows. Addendum 3: the clock reads that point, the one lines 7 and 8 read
        if (memo.point.found)
            memo.point.answer = JudgePoint(botAI, Position(memo.point.x, memo.point.y, memo.point.z));
        memo.point = AwarenessRules::KeepPoint(memo.point, memo.pointMs, searched, nowMs, afterWait, facts.worth);
        memo.unclearStartMs = AwarenessRules::UnclearStart(memo.unclearStartMs, memo.point, nowMs);
        facts.unclearSeconds = memo.unclearStartMs ? getMSTimeDiff(memo.unclearStartMs, nowMs) / 1000 : 0;
        facts.winnerRises = AwarenessRules::WinnerRises(searched, afterWait, facts.worth);
        facts.best = memo.point;
        facts.atBest = AwarenessRules::AtBest(facts.best, bot->GetPositionX(), bot->GetPositionY());
        // World PvP WP61: a ghost that players keep from its corpse takes its choice to fight back, whatever killed it:
        // its flag then ends by the core's timer, and with it the longer reach
        if (TestConstraints::GiveUpShortened(botAI->testConstraints))
            facts.playerWaitSeconds /= AwarenessRules::PLAYER_WAIT_SHORT;
        if (facts.best.onlyPlayers)
            WorldPvp::Drop(botAI, WorldPvp::FlagReason::Willing);
    }
    return AskAndKeep(memo);
}

DeadMemo const& NextOfDeadWalkFailed(PlayerbotAI* botAI)
{
    DeadMemo& memo = OwnStore(botAI).dead;
    if (AwarenessRules::WaitsWhereItStands(memo.facts, memo.last))
    {
        Player const* const bot = botAI->GetBot();
        memo.facts =
            AwarenessRules::StandingAtPoint(memo.facts, bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
        memo.point = memo.facts.best;
        memo.pointMs = std::max<std::uint32_t>(getMSTime(), 1);
        memo.walk = {};
        return AskAndKeep(memo);
    }
    // AW50, Addendum 3: line 8's walk to look from the corpse that cannot go on is the look; any other walk has failed
    memo.facts = AwarenessRules::AfterWalkFailed(memo.facts, memo.last);
    memo.lookedAround = memo.lookedAround || memo.facts.lookedAround;
    memo.facts.healerChosen = memo.healerChosen;
    memo.facts.dangerHealer = DangerHealer(memo);
    memo.facts.graveWithoutHealer = memo.graveWithoutHealer;
    return AskAndKeep(memo);
}

WalkStart NoteWalkOrder(PlayerbotAI* botAI, bool stepChanged, float x, float y, float yards)
{
    DeadMemo& memo = OwnStore(botAI).dead;
    if (!AwarenessRules::WalkStartDue(stepChanged || !(memo.walkStep == memo.last), memo.walkStarted, memo.walkX,
                                      memo.walkY, x, y))
        return {false, memo.walked};
    memo.walkStep = memo.last;
    memo.walkStarted = true;
    memo.walkX = x;
    memo.walkY = y;
    if (memo.waited)
        memo.walked += yards;
    return {true, memo.walked};
}

void NoteWalkRefused(PlayerbotAI* botAI, AwarenessRules::WalkGate gate, std::uint32_t pathType)
{
    DeadMemo& memo = OwnStore(botAI).dead;
    memo.gate = gate;
    memo.lastGate = gate;
    memo.gatePathType = pathType;
}

bool WalkStalled(PlayerbotAI* botAI, AwarenessRules::WalkKind kind, float x, float y)
{
    DeadMemo& memo = OwnStore(botAI).dead;
    Player const* bot = botAI->GetBot();
    std::uint32_t const nowMs = std::max<std::uint32_t>(getMSTime(), 1);
    // PB15a: a walk begun anew has no way yet, and a way to another target says nothing of this one
    if (memo.walk.kind != kind ||
        AwarenessRules::PlanarDistance(memo.wayX, memo.wayY, x, y) > AwarenessRules::WALK_PROGRESS_YARDS)
        memo.way.clear();
    bool const byWay = !memo.way.empty();
    float const yards =
        byWay ? AwarenessRules::WayLeft(memo.way, bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()) +
                    AwarenessRules::PlanarDistance(memo.way.back().x, memo.way.back().y, memo.wayX, memo.wayY)
              : bot->GetExactDist2d(x, y);
    memo.walk = AwarenessRules::WatchWalk(memo.walk, kind, x, y, yards, nowMs, byWay);
    return AwarenessRules::WalkStalled(memo.walk, nowMs);
}

void NoteWalkWay(PlayerbotAI* botAI, std::span<G3D::Vector3 const> way, float x, float y)
{
    if (way.size() < 2)
        return;
    DeadMemo& memo = OwnStore(botAI).dead;
    memo.way.clear();
    memo.way.reserve(way.size());
    for (G3D::Vector3 const& point : way)
        memo.way.push_back({point.x, point.y, point.z});
    memo.wayX = x;
    memo.wayY = y;
}

DeadMemo const& NextOfDeadAtGrave(PlayerbotAI* botAI, GraveFacts const& grave)
{
    DeadMemo& memo = OwnStore(botAI).dead;
    // AW33b: the searches at the grave, for the healer_wait row
    if (grave.looked)
        memo.healerFound = grave.healerInRange ? 1 : 0;
    memo.healerSearched = memo.healerSearched || grave.searched;
    memo.facts.graveKnown = grave.known;
    memo.facts.atGravePoint = grave.atGravePoint;
    memo.facts.healerInRange = grave.healerInRange;
    memo.facts.graveWalkFailed = grave.walkFailed;
    memo.facts.teleportSeen = grave.seen;
    memo.facts.healerChosen = memo.healerChosen;
    memo.facts.dangerHealer = DangerHealer(memo);
    // AW30b: the ghost stood at its grave and a search near its point found no living spirit healer: this death's
    // healer's way is closed while its corpse lies on this map (AwarenessRules::NextOfDead, line 3)
    memo.graveWithoutHealer =
        AwarenessRules::GraveWithoutHealer(memo.graveWithoutHealer, grave.atGrave, grave.searched, grave.healerInRange);
    memo.facts.graveWithoutHealer = memo.graveWithoutHealer;
    return AskAndKeep(memo);
}

DeadMemo const* LastOfDead(PlayerbotAI* botAI) { return botAI->awareness ? &botAI->awareness->dead : nullptr; }

namespace
{
// AW38a: the sides each grave serves (bit 0 the Alliance, bit 1 the Horde), written once by LoadGraveSides before the
// world runs and only read afterwards
std::unordered_map<std::uint32_t, std::uint8_t> graveSides;

bool SideMayUse(std::uint32_t graveId, TeamId side)
{
    auto const it = graveSides.find(graveId);
    return side < TEAM_NEUTRAL && it != graveSides.end() && ((it->second >> side) & 1u) != 0;
}

// As the spirit healer's revive leaves the bot (ReviveAtGrave): half its health, sick where it pays for the revive at a
// level the sickness reaches (Player::ResurrectPlayer)
DangerRules::Condition ReviveCondition(Player* bot)
{
    bool const pays = !Upkeep::Granted(bot, UpkeepKind::Resurrect);
    std::int32_t const sickFrom = sWorld->getIntConfig(CONFIG_DEATH_SICKNESS_LEVEL);
    return {static_cast<std::uint8_t>(AwarenessRules::RISE_HEALTH_PCT),
            pays && static_cast<std::int32_t>(bot->GetLevel()) >= sickFrom};
}

// The nearest grave of the ghost's map its side may use whose ground is not deadly as the revive leaves it; 0 for none
std::uint32_t SurvivableGrave(Player* bot)
{
    DangerRules::Condition const condition = ReviveCondition(bot);
    std::uint32_t best = 0;
    float bestYards = 0.0f;
    for (auto const& [id, grave] : sGraveyard->GetGraveyardData())
    {
        if (grave.Map != bot->GetMapId() || !SideMayUse(id, bot->GetTeamId()))
            continue;
        float const yards = bot->GetExactDist2d(grave.x, grave.y);
        if ((best && yards >= bestYards) || GroundAt(grave.Map, grave.x, grave.y, grave.z, bot->GetLevel(),
                                                     bot->GetTeamId(), condition) == AwarenessRules::Ground::Deadly)
            continue;
        best = id;
        bestYards = yards;
    }
    return best;
}
}  // namespace

GraveyardStruct const* GraveOf(PlayerbotAI* botAI)
{
    Player* bot = botAI->GetBot();
    GraveyardStruct const* game = sGraveyard->GetClosestGraveyard(bot, bot->GetTeamId());
    DeadMemo& memo = OwnStore(botAI).dead;
    // AW50: the bound's grave also for the bound's steps taken before it where no way was left
    if (memo.facts.ghostSeconds < AwarenessRules::GHOST_BOUND_SECONDS && !memo.boundTaken)
        return game;
    if (!memo.boundGraveChosen)
    {
        memo.boundGraveChosen = true;
        memo.boundGrave = SurvivableGrave(bot);
    }
    GraveyardStruct const* bound = memo.boundGrave ? sGraveyard->GetGraveyard(memo.boundGrave) : nullptr;
    return bound ? bound : game;
}

AwarenessRules::Ground GraveGround(PlayerbotAI* botAI, GraveyardStruct const* grave)
{
    if (!grave)
        return AwarenessRules::Ground::Quiet;
    DeadMemo& memo = OwnStore(botAI).dead;
    if (memo.groundGrave != grave->ID)
    {
        Player* bot = botAI->GetBot();
        memo.groundGrave = grave->ID;
        memo.graveGround =
            GroundAt(grave->Map, grave->x, grave->y, grave->z, bot->GetLevel(), bot->GetTeamId(), ReviveCondition(bot));
    }
    return memo.graveGround;
}

void LoadGraveSides()
{
    std::uint32_t const started = getMSTime();
    graveSides.clear();
    std::size_t links = 0;
    if (QueryResult result = WorldDatabase.Query("SELECT ID, Faction FROM graveyard_zone"))
    {
        do
        {
            Field* fields = result->Fetch();
            std::uint32_t const faction = fields[1].Get<uint16>();
            // The core's links (Graveyard::LoadGraveyardZones): 0 serves both sides, a player faction its own
            std::uint8_t const sides = faction == 0          ? 3
                                       : faction == ALLIANCE ? 1u << TEAM_ALLIANCE
                                       : faction == HORDE    ? 1u << TEAM_HORDE
                                                             : 0;
            if (!sides)
                continue;
            graveSides[fields[0].Get<uint32>()] |= sides;
            ++links;
        } while (result->NextRow());
    }
    LOG_INFO("server.loading", ">> Loaded the sides of {} graves from {} graveyard links (awareness) in {} ms",
             graveSides.size(), links, GetMSTimeDiffToNow(started));
}

AwarenessRules::SelfRiseAct SelfRise(PlayerbotAI* botAI, std::uint32_t* bodySeconds)
{
    Store& store = OwnStore(botAI);
    Player* bot = botAI->GetBot();
    std::uint32_t const nowMs = std::max<std::uint32_t>(getMSTime(), 1);
    if (store.selfRiseAskMs != nowMs)
    {
        // The seconds since the death edge; a death without its stamp counts from the body's first ask
        if (!store.died && !store.selfRiseStartMs)
            store.selfRiseStartMs = nowMs;
        std::uint32_t const wall = static_cast<std::uint32_t>(GetEpochTime().count());
        AwarenessRules::SelfRiseFacts& facts = store.selfRiseFacts;
        facts.inBattleground = SidePlans::InMatch(bot) || bot->InArena();
        facts.ownedByPlayer = botAI->HasGameClientMaster();
        facts.bodySeconds =
            store.died ? wall - std::min(wall, store.died) : getMSTimeDiff(store.selfRiseStartMs, nowMs) / 1000;
        facts.own = JudgePoint(botAI, *bot);
        store.selfRiseAct = AwarenessRules::SelfRiseStep(facts);
        store.selfRiseAskMs = nowMs;
    }
    if (bodySeconds)
        *bodySeconds = store.selfRiseFacts.bodySeconds;
    return store.selfRiseAct;
}

void OrderSelfRise(PlayerbotAI* botAI) { OwnStore(botAI).selfRiseOrderedMs = std::max<std::uint32_t>(getMSTime(), 1); }

void ChooseHealer(PlayerbotAI* botAI) { OwnStore(botAI).dead.healerChosen = true; }

std::uint32_t DeathsInRow(PlayerbotAI* botAI)
{
    return std::max<std::uint32_t>(1, botAI->awareness ? botAI->awareness->row : 0);
}

std::uint32_t SecondsSinceDeath(PlayerbotAI* botAI)
{
    if (!botAI->awareness || !botAI->awareness->died)
        return 0;

    std::uint32_t const wall = static_cast<std::uint32_t>(GetEpochTime().count());
    return wall - std::min(wall, botAI->awareness->died);
}

bool RecoverFactsOf(PlayerbotAI* botAI, AwarenessRules::RecoverFacts& facts)
{
    Store const* store = botAI->awareness.get();
    Player* bot = botAI->GetBot();
    if (!store || !bot || !bot->IsAlive() || SidePlans::InMatch(bot) || botAI->HasGameClientMaster())
        return false;
    // AS15: the recovery runs after a flight's end as after a rise; the sickness counts for a bot that rose (AW41)
    // World PvP WP61: a bot that rose near a player it keeps away from walks off first
    facts.resting = store->recovery.on && !(store->leaving.active && store->leaving.fromRise);
    facts.sick = store->rose && bot->HasAura(Upkeep::SPELL_RESURRECTION_SICKNESS);
    return true;
}

void OnRise(Player* bot, std::string_view how)
{
    PlayerbotAI* botAI = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
    if (!botAI)
        return;
    // AW9: every rise is the store's, a rule reads it (the row, the recovery)
    Store& store = OwnStore(botAI);
    // AW8: where the bot rose by the rule of the dead, from the return's memo, which ends here
    {
        DeadMemo& memo = store.dead;
        if (EventLog::Wanted(EventLog::EventType::Rise))
        {
            bool const ordered = memo.lastMs && GetMSTimeDiffToNow(memo.lastMs) <= RISE_ORDER_MS;
            // AW33b: a self-resurrection the self-rise rule ordered
            bool const self = store.selfRiseOrderedMs && GetMSTimeDiffToNow(store.selfRiseOrderedMs) <= RISE_ORDER_MS;
            AwarenessRules::RiseRow row;
            row.ghostSeconds = memo.lastMs ? memo.facts.ghostSeconds : 0;
            row.corpseYards = memo.lastMs && memo.facts.corpseHere
                                  ? std::min(Rounded(memo.facts.corpseYards), AwarenessRules::YARDS_NONE)
                                  : AwarenessRules::YARDS_NONE;
            row.deathsInRow = std::max<std::uint32_t>(1, store.row);
            row.reaching = JudgePoint(botAI, *bot).reaching;
            EventLog::Emit(bot, EventLog::EventType::Rise,
                           AwarenessRules::RiseWord(memo.last, ordered, how == EventLog::RESURRECT_CORPSE, self), 0,
                           static_cast<int64>(AwarenessRules::RiseAmount(row)));
        }
        memo = DeadMemo{};
    }
    store.selfRiseAskMs = 0;
    store.selfRiseStartMs = 0;
    store.selfRiseOrderedMs = 0;
    store.row = AwarenessRules::RowAtRise(store.row);
    store.died = 0;
    store.rose = true;
    AwarenessRules::StretchAtRise(store.stretch);  // AS13: the rise is the careful stretch's newest start
    // AS15 (AS.30): a rise begins the recovery at once; the layer's watch arms at its first update alive
    // (RecoveryTick)
    if (RecoversHere(botAI, bot))
    {
        AwarenessRules::RecoveryAtRise(store.recovery, getMSTime());
        store.recoverArm = true;
        RecoveryRow(bot, "begin", AwarenessRules::RecoverFrom::Rise, 0);
    }
    store.roseMs = getMSTime();
    store.roseMap = bot->GetMapId();
    store.roseX = bot->GetPositionX();
    store.roseY = bot->GetPositionY();
    // AW38b: the leaving judges the rise on the first tick alive, where the sickness is on (LeaveDue)
    store.leaveDue = true;
}

void OnDeath(Player* bot, Unit* killer, std::uint32_t killerEntry)
{
    PlayerbotAI* botAI = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
    if (!botAI || !bot->IsInWorld())
        return;
    Store& store = OwnStore(botAI);
    std::uint32_t const nowMs = getMSTime();
    EndWait(store, bot, AwarenessRules::ClockEvent::Death);
    // AW9: the row of deaths (INTERFACE.md §3.5) against the last rise and (AW55) the last death's place, and the
    // death's stamp (the return's key), whether or not the DeathScene row is wanted. A battleground's death is not of
    // the row and leaves the place as it was
    if (!SidePlans::InMatch(bot))
    {
        AwarenessRules::RowDeath death;
        death.rose = store.rose;
        death.sinceRiseSeconds = store.rose ? getMSTimeDiff(store.roseMs, nowMs) / 1000 : 0;
        death.sameMap = store.deathPlaced && store.deathMap == bot->GetMapId();
        death.deathYards =
            AwarenessRules::PlanarDistance(store.deathX, store.deathY, bot->GetPositionX(), bot->GetPositionY());
        store.row = AwarenessRules::RowAfterDeath(store.row, death);
        store.deathPlaced = true;
        store.deathMap = bot->GetMapId();
        store.deathX = bot->GetPositionX();
        store.deathY = bot->GetPositionY();
    }
    store.died = std::max<std::uint32_t>(static_cast<std::uint32_t>(GetEpochTime().count()), 1);
    store.leaveDue = false;
    // The death ends the leaving; its walk is not the bot's own goal and is not walked again after the rise, also
    // after the leaving's `done` (AS33)
    HeldTrip const* const held = botAI->GetTravel().Trip();
    if (std::uint32_t const drop =
            AwarenessRules::TripDeathDrops(held ? held->tripId : 0, LeaveWalks(botAI), store.leaveTrip))
        store.droppedWalk = drop;
    store.leaveTrip = 0;
    store.leaving = Leaving{};
    store.selfRiseAskMs = 0;
    store.selfRiseStartMs = 0;
    store.selfRiseOrderedMs = 0;
    if (!EventLog::Wanted(EventLog::EventType::DeathScene))
        return;
    Picture const& picture = Look(botAI);
    AwarenessRules::DeathRow row;
    if (killer && killer != bot)
    {
        Seen const seen = DescribeOne(bot, store, killer);
        row.killerLevelDiff = seen.levelDiff;
        row.killerRank = seen.rank;
        row.killerType = static_cast<std::uint32_t>(seen.type);
    }
    // The fight's enemies still alive (the core ends the bot's combat before this hook, so no link names it)
    bool killerCounted = false;
    std::uint8_t const fought =
        AwarenessRules::DeathReadsFight(store.fightOpen, getMSTimeDiff(store.fightCloseMs, nowMs))
            ? store.fightEnemyCount
            : 0;
    for (std::uint8_t i = 0; i < fought; ++i)
    {
        Unit* unit = ObjectAccessor::GetUnit(*bot, ObjectGuid(store.fightEnemies[i]));
        if (unit && unit->IsAlive())
        {
            ++row.enemies;
            killerCounted = killerCounted || unit == killer;
        }
    }
    if (killer && killer != bot && !killerCounted && killer->IsAlive())
        ++row.enemies;
    row.roseSeconds = RoseSeconds(store, nowMs);
    if (store.rose && store.roseMap == bot->GetMapId())
        row.roseYards = std::min(
            Rounded(AwarenessRules::PlanarDistance(store.roseX, store.roseY, bot->GetPositionX(), bot->GetPositionY())),
            AwarenessRules::YARDS_NONE);
    AwarenessRules::Helper const helper = AwarenessRules::NearestHelper(picture, store.fightEnemies.data(), fought);
    if (helper.found)
        row.helperYards = std::min(Rounded(helper.yards), AwarenessRules::HELPER_NONE - 1);
    EventLog::Emit(bot, EventLog::EventType::DeathScene, AwarenessRules::Word(helper), killerEntry,
                   static_cast<int64>(AwarenessRules::DeathAmount(row)));
}

namespace
{
constexpr char const* WAY_USAGE =
    "Usage: .playerbots aw way <bot> <map> <x> <y> <z> "
    "[expect=<clear|least|routed|safe|nosafe|passablegoal|quietwalk|noquietwalk,..>]";
constexpr char const* WAYS_USAGE = "Usage: .playerbots aw ways <alliance|horde> <level 1..80> | all";
constexpr char const* TERM_USAGE = "Usage: .playerbots aw term <off|on>";
// `aw ways`: each band's lines in the reply (Playerbots.log has every line); `all` asks these levels for both sides
constexpr std::size_t WAYS_LISTED = 30;
constexpr int WAYS_BAND_STEP = 5;
constexpr int WAYS_BAND_TOP = 80;
constexpr std::uint32_t WAYS_MONEY = 100000000;  // a purse no fare refuses
// The capitals `aw ways` starts from (TravelPlaces' names), by Snapshot::team, with the race whose start flight points
// a bot there has
struct CapitalName
{
    char const* name;
    std::uint32_t race;
};
constexpr std::array<CapitalName, 3> CAPITALS_ALLIANCE{
    {{"stormwind", RACE_HUMAN}, {"ironforge", RACE_DWARF}, {"darnassus", RACE_NIGHTELF}}};
constexpr std::array<CapitalName, 4> CAPITALS_HORDE{{{"orgrimmar", RACE_ORC},
                                                     {"undercity", RACE_UNDEAD_PLAYER},
                                                     {"thunderbluff", RACE_TAUREN},
                                                     {"silvermoon", RACE_BLOODELF}}};

struct Capital
{
    TravelPlaces::Place const* place = nullptr;
    std::uint32_t race = 0;
};

// The side's flight points with their zones' brackets, as the factory reads them (AddHistoryFlightNodes)
std::vector<StartingHistory::NodeInZone> TeamNodes(std::uint8_t team)
{
    std::vector<StartingHistory::NodeInZone> nodes;
    for (auto const& [dbGuid, info] : sTravelMgr.GetFlightMasters(team ? TEAM_HORDE : TEAM_ALLIANCE))
    {
        StartingHistory::NodeInZone spot;
        spot.node = info.taxiNodeId;
        spot.hasBracket = sTravelMgr.GetZoneBracket(info.zoneId, spot.bracket.low, spot.bracket.high);
        nodes.push_back(spot);
    }
    return nodes;
}

// The flight points the factory gives a bot of this race and level (PlayerbotFactory AddHistoryFlightNodes): its
// race's start nodes and every node of the side's zones whose bracket ends below the level
std::array<std::uint32_t, TravelRoute::TAXI_MASK_SIZE> HistoryMask(
    std::uint32_t race, std::uint8_t level, std::vector<StartingHistory::NodeInZone> const& teamNodes)
{
    PlayerTaxi raceStart;
    raceStart.InitTaxiNodesForLevel(race, CLASS_WARRIOR, level);
    std::vector<std::uint32_t> startNodes;
    for (std::uint32_t node = 1; node < sTaxiNodesStore.GetNumRows(); ++node)
        if (raceStart.IsTaximaskNodeKnown(node))
            startNodes.push_back(node);
    TravelRoute::Snapshot snapshot;
    for (std::uint32_t const node : StartingHistory::HistoryNodes(level, startNodes, teamNodes))
        snapshot.LearnTaxiNode(node);
    return snapshot.knownTaxi;
}

// The facts that make a link deadly, as `aw ways` prints them: guards, or each counted rank's letter, level and count
// (N31x1, E48x2+N40x3)
std::string FactsWord(DangerRules::CellFacts const& facts)
{
    if (facts.guards)
        return "guards";
    static constexpr std::array<char, 4> LETTERS{'N', 'E', 'R', 'B'};
    std::string word;
    for (std::size_t r = 0; r < DangerRules::RANK_COUNT && r < LETTERS.size(); ++r)
        if (facts.count[r])
            word += Acore::StringFormat("{}{}{}x{}", word.empty() ? "" : "+", LETTERS[r], int(facts.level[r]),
                                        int(facts.count[r]));
    return word.empty() ? "-" : word;
}

char const* VerdictWord(DangerRules::WayVerdict verdict)
{
    switch (verdict)
    {
        case DangerRules::WayVerdict::Clear:
            return "clear";
        case DangerRules::WayVerdict::LeastDeadly:
            return "least_deadly";
        case DangerRules::WayVerdict::Refused:
            return "no_safe_way";
    }
    return "?";
}

DangerRules::Place PlaceOf(TravelRoute::Point const& point) { return {point.mapId, point.x, point.y, point.z}; }

std::string AreaName(std::uint32_t id)
{
    AreaTableEntry const* const entry = sAreaTableStore.LookupEntry(id);
    return entry && entry->area_name[0] ? entry->area_name[0] : "?";
}

char const* SideWord(std::uint8_t team) { return team ? "horde" : "alliance"; }

// The route's legs and nodes: two answers alike take the same way
std::vector<std::uint32_t> RouteKey(TravelRoute::Result const& result)
{
    std::vector<std::uint32_t> key;
    for (TravelRoute::Leg const& leg : result.legs)
    {
        key.push_back(0x80000000u | static_cast<std::uint32_t>(leg.type));
        key.insert(key.end(), leg.nodes.begin(), leg.nodes.end());
    }
    return key;
}

// What a pass of searches cost, each search timed alone
struct PassTime
{
    double mean = 0.0;
    std::uint32_t p50 = 0;
    std::uint32_t p95 = 0;
    std::uint32_t max = 0;
};

PassTime TimeOf(std::vector<std::uint32_t> micros)
{
    PassTime time;
    if (micros.empty())
        return time;
    std::sort(micros.begin(), micros.end());
    double sum = 0.0;
    for (std::uint32_t const us : micros)
        sum += us;
    time.mean = sum / static_cast<double>(micros.size());
    time.p50 = micros[micros.size() / 2];
    time.p95 = micros[std::min(micros.size() - 1, micros.size() * 95 / 100)];
    time.max = micros.back();
    return time;
}

std::vector<TravelRoute::Result> SearchPass(TravelGraph const& graph, std::vector<TravelRoute::Request> const& requests,
                                            TravelRoute::Params const& params, std::vector<std::uint32_t>& micros)
{
    TravelRoute::StuckEdges const none{};
    std::vector<TravelRoute::Result> results;
    results.reserve(requests.size());
    micros.clear();
    micros.reserve(requests.size());
    for (TravelRoute::Request const& request : requests)
    {
        auto const started = std::chrono::steady_clock::now();
        results.push_back(TravelRoute::Search(graph, request, none, params));
        micros.push_back(static_cast<std::uint32_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count()));
    }
    return results;
}

// One side and level of `aw ways`: its lines (the summary first) and what the whole command sums
struct BandOutcome
{
    std::vector<std::string> lines;
    std::size_t ownZones = 0;  // zones of the level's own bracket the band asks
    std::size_t ownCut = 0;    // of them cut off
    std::size_t searches = 0;
    std::vector<std::uint32_t> onMicros;
    std::vector<std::uint32_t> offMicros;
};

// A hub's zone against the level: its bracket holds the level, starts above it (at most ZONE_LEVELS_ABOVE, Plays)
// or ends below it
enum class ZoneKind : std::uint8_t
{
    Own,
    Ahead,
    Below
};
constexpr std::array<char const*, 3> ZONE_KIND_WORDS{"own", "ahead", "below"};

BandOutcome WaysBand(Planner::PlannerIndexes const& indexes, std::uint8_t team, std::uint8_t level)
{
    BandOutcome outcome;
    TravelGraph const& graph = TravelGraph::Instance();
    DangerRules::Known const* const known = DangerRules::Published();
    bool const termOn = DangerRules::TermOn();
    TravelRoute::Params const params = TravelRoute::ConfiguredParams();

    std::vector<Capital> capitals;
    auto const addCapital = [&capitals](CapitalName const& capital)
    {
        for (TravelPlaces::Place const& place : TravelPlaces::All())
            if (std::string_view(place.name) == capital.name)
                capitals.push_back({&place, capital.race});
    };
    if (team)
        for (CapitalName const& capital : CAPITALS_HORDE)
            addCapital(capital);
    else
        for (CapitalName const& capital : CAPITALS_ALLIANCE)
            addCapital(capital);
    std::vector<StartingHistory::NodeInZone> const teamNodes = TeamNodes(team);
    // The flight points of a bot from each capital at a level, built once per level
    auto const masksAt = [&capitals, &teamNodes](std::uint8_t at)
    {
        std::vector<std::array<std::uint32_t, TravelRoute::TAXI_MASK_SIZE>> masks;
        for (Capital const& capital : capitals)
            masks.push_back(HistoryMask(capital.race, at, teamNodes));
        return masks;
    };
    // A bot of the capital's race with the flight points the factory gives its level, no hearthstone and no flying
    // mount, with money for any fare: it flies where it knows both ends, rides ships, zeppelins, lifts and portals and
    // walks the ground
    auto const requestOf = [&capitals, team](std::size_t c, Planner::Hub const& hub, std::uint8_t at,
                                             std::array<std::uint32_t, TravelRoute::TAXI_MASK_SIZE> const& mask)
    {
        TravelRoute::Request request;
        request.snapshot.position = capitals[c].place->at;
        request.snapshot.team = team;
        request.snapshot.level = at;
        request.snapshot.money = WAYS_MONEY;
        request.snapshot.allowTransport = true;
        request.snapshot.knownTaxi = mask;
        request.goal = {hub.mapId, hub.x, hub.y, hub.z};
        return request;
    };

    // The hubs of the zones the level plays (SkillPathBridge::Plays), the side's own and the neutral ones
    struct HubAsk
    {
        std::size_t hub = 0;
        ZoneKind kind = ZoneKind::Own;
    };
    std::vector<HubAsk> hubs;
    std::size_t otherSide = 0;
    std::size_t noZone = 0;
    Planner::PlaceSide const enemy = team ? Planner::PlaceSide::Alliance : Planner::PlaceSide::Horde;
    for (std::size_t i = 0; i < indexes.hubs.size(); ++i)
    {
        Planner::Hub const& hub = indexes.hubs[i];
        if (hub.mapId != 0 && hub.mapId != 1 && hub.mapId != 530 && hub.mapId != 571)
            continue;
        if (hub.side == enemy)
        {
            ++otherSide;
            continue;
        }
        Planner::ZoneRecord const* const zone = indexes.FindZone(hub.zoneId);
        if (!zone)
        {
            ++noZone;
            continue;
        }
        bool const open = zone->side == Planner::ZoneSide::Contested || zone->side == Planner::ZoneSide::Sanctuary ||
                          (zone->side == Planner::ZoneSide::Alliance) == (team == 0);
        if (!SkillPathBridge::Plays({zone->zoneId, zone->low, zone->high, zone->mapId, open}, level))
            continue;
        ZoneKind const kind = zone->low > level    ? ZoneKind::Ahead
                              : zone->high < level ? ZoneKind::Below
                                                   : ZoneKind::Own;
        hubs.push_back({i, kind});
    }

    std::vector<TravelRoute::Request> requests;
    requests.reserve(hubs.size() * capitals.size());
    std::vector<std::array<std::uint32_t, TravelRoute::TAXI_MASK_SIZE>> const masks = masksAt(level);
    for (HubAsk const& ask : hubs)
        for (std::size_t c = 0; c < capitals.size(); ++c)
            requests.push_back(requestOf(c, indexes.hubs[ask.hub], level, masks[c]));
    outcome.searches = requests.size();

    // The pass as published, then the same requests without the term on this thread alone (DangerRules::Unpriced):
    // no other thread's search loses its term meanwhile
    std::vector<TravelRoute::Result> const on = SearchPass(graph, requests, params, outcome.onMicros);
    std::vector<TravelRoute::Result> off;
    {
        DangerRules::Unpriced const unpriced;
        off = SearchPass(graph, requests, params, outcome.offMicros);
    }

    struct ZoneTally
    {
        ZoneKind kind = ZoneKind::Own;
        std::size_t reached = 0;
        std::size_t noSafe = 0;
        std::vector<std::size_t> asks;  // its hubs, by index into `hubs`
    };
    std::map<std::uint32_t, ZoneTally> zones;
    std::vector<std::string> hubLines;
    std::vector<std::string> changedLines;
    std::size_t noSafeHubs = 0;
    std::size_t unreached = 0;
    std::size_t changed = 0;
    std::size_t okDiffers = 0;
    std::size_t const perHub = capitals.size();
    for (std::size_t h = 0; h < hubs.size(); ++h)
    {
        Planner::Hub const& hub = indexes.hubs[hubs[h].hub];
        DangerRules::Place const goal{hub.mapId, hub.x, hub.y, hub.z};
        std::size_t reached = 0;
        std::size_t safe = 0;
        std::size_t goalDeadly = 0;
        std::size_t best = perHub;
        DangerRules::DangerPart bestPart;
        for (std::size_t c = 0; c < perHub; ++c)
        {
            std::size_t const r = h * perHub + c;
            TravelRoute::Result const& result = on[r];
            DangerRules::Place const start = PlaceOf(capitals[c].place->at);
            if (result.ok != off[r].ok)
                ++okDiffers;
            if (!result.ok)
                continue;
            ++reached;
            DangerRules::DangerPart part;
            if (known)
                part = DangerRules::WayDanger(*known, DangerRules::WalkLinksOf(graph, result.legs), start, goal, team,
                                              level);
            if (part.goal == DangerRules::Ground::Deadly)
                ++goalDeadly;
            if (!DangerRules::Refuses(part))
                ++safe;
            else if (best == perHub || part.deadlyLinks < bestPart.deadlyLinks ||
                     (part.deadlyLinks == bestPart.deadlyLinks &&
                      result.totalSeconds < on[h * perHub + best].totalSeconds))
            {
                best = c;
                bestPart = part;
            }
            if (!off[r].ok || RouteKey(result) == RouteKey(off[r]))
                continue;
            ++changed;
            DangerRules::DangerPart offPart;
            if (known)
                offPart = DangerRules::WayDanger(*known, DangerRules::WalkLinksOf(graph, off[r].legs), start, goal,
                                                 team, level);
            float const plain = result.totalSeconds - part.penaltySeconds;
            changedLines.push_back(
                Acore::StringFormat("AW ways {} {} changed {} -> hub #{} {} / {}: off {} deadly links {:.0f} yd {:.0f} "
                                    "s; on {} deadly links "
                                    "{:.0f} yd {:.0f} s plain ({:+.0f} s)",
                                    SideWord(team), level, capitals[c].place->name, hubs[h].hub, AreaName(hub.zoneId),
                                    AreaName(hub.areaId), offPart.deadlyLinks, offPart.deadlyYards, off[r].totalSeconds,
                                    part.deadlyLinks, part.deadlyYards, plain, plain - off[r].totalSeconds));
        }
        ZoneTally& zone = zones[hub.zoneId];
        zone.kind = hubs[h].kind;
        zone.asks.push_back(h);
        if (!reached)
        {
            ++unreached;
            continue;
        }
        ++zone.reached;
        if (safe)
            continue;
        ++noSafeHubs;
        ++zone.noSafe;
        TravelRoute::Result const& way = on[h * perHub + best];
        // Each deadly link of the best way: its yards, the yards of it deadly at the level and the facts that decide it
        std::string deadlyLinks;
        if (known)
            for (std::uint32_t const index : DangerRules::WalkLinksOf(graph, way.legs))
            {
                DangerRules::LinkDanger const* const link = known->LinkOf(index, team);
                if (!link || !DangerRules::TermOf(*link, level).deadly)
                    continue;
                deadlyLinks +=
                    Acore::StringFormat("{}#{} {}/{:.0f} {}", deadlyLinks.empty() ? "" : " ", index, link->yards,
                                        DangerRules::DeadlyYardsOfLink(*known, graph, index, team, level),
                                        FactsWord(DangerRules::DecidingFactsOfLink(*known, graph, index, team, level)));
            }
        hubLines.push_back(Acore::StringFormat(
            "AW ways {} {} hub #{} {} (zone {}, {}) / {}: map {} {:.0f} {:.0f} {:.0f}, no safe way from {} of {} (goal "
            "deadly {}); best from {}: {} deadly links {:.0f} yd [link yd/deadly yd facts: {}], start {} goal {}, "
            "{:.0f} s (penalty {:.0f} s)",
            SideWord(team), level, hubs[h].hub, AreaName(hub.zoneId), hub.zoneId,
            ZONE_KIND_WORDS[static_cast<std::size_t>(hubs[h].kind)], AreaName(hub.areaId), hub.mapId, hub.x, hub.y,
            hub.z, reached, perHub, goalDeadly, capitals[best].place->name, bestPart.deadlyLinks, bestPart.deadlyYards,
            deadlyLinks, GroundWord(bestPart.start), GroundWord(bestPart.goal), way.totalSeconds,
            bestPart.penaltySeconds));
    }

    // The first level above the band's at which a hub of the zone has a safe way, its hubs asked from each capital
    // with that level's flight points; 0 when none has one up to the zone's top
    TravelRoute::StuckEdges const noStuck{};
    std::map<std::uint8_t, std::vector<std::array<std::uint32_t, TravelRoute::TAXI_MASK_SIZE>>> masksByLevel;
    auto const opensAt = [&](ZoneTally const& zone, std::uint32_t high)
    {
        for (std::uint32_t at = level + 1u; at <= std::min<std::uint32_t>(high, WAYS_BAND_TOP); ++at)
        {
            std::uint8_t const up = static_cast<std::uint8_t>(at);
            auto found = masksByLevel.find(up);
            if (found == masksByLevel.end())
                found = masksByLevel.emplace(up, masksAt(up)).first;
            for (std::size_t const h : zone.asks)
            {
                Planner::Hub const& hub = indexes.hubs[hubs[h].hub];
                for (std::size_t c = 0; c < capitals.size(); ++c)
                {
                    TravelRoute::Result const result =
                        TravelRoute::Search(graph, requestOf(c, hub, up, found->second[c]), noStuck, params);
                    if (result.ok && known &&
                        !DangerRules::Refuses(DangerRules::WayDanger(
                            *known, DangerRules::WalkLinksOf(graph, result.legs), PlaceOf(capitals[c].place->at),
                            {hub.mapId, hub.x, hub.y, hub.z}, team, up)))
                        return at;
                }
            }
        }
        return 0u;
    };

    // A zone is cut off when every hub of it the search reached has no safe way; one of the own bracket says from
    // which level it opens
    std::array<std::string, 3> cut;
    std::array<std::size_t, 3> kinds{};
    for (auto const& [zoneId, zone] : zones)
    {
        ++kinds[static_cast<std::size_t>(zone.kind)];
        if (!zone.reached || zone.noSafe != zone.reached)
            continue;
        std::string& list = cut[static_cast<std::size_t>(zone.kind)];
        list += Acore::StringFormat("{}{} ({})", list.empty() ? "" : ", ", AreaName(zoneId), zoneId);
        if (zone.kind != ZoneKind::Own)
            continue;
        ++outcome.ownCut;
        Planner::ZoneRecord const* const record = indexes.FindZone(zoneId);
        std::uint32_t const high = record ? record->high : level;
        std::uint32_t const opens = opensAt(zone, high);
        list += opens ? Acore::StringFormat(" from {}", opens) : Acore::StringFormat(" none to {}", high);
    }
    outcome.ownZones = kinds[static_cast<std::size_t>(ZoneKind::Own)];
    PassTime const onTime = TimeOf(outcome.onMicros);
    PassTime const offTime = TimeOf(outcome.offMicros);
    outcome.lines.push_back(Acore::StringFormat(
        "AW ways {} {}: {} hubs in {} zones (own {}, ahead {}, below {}; other side {}, no zone {}), {} capitals, {} "
        "searches a pass | no safe way: {} hubs; zones cut off: own [{}] ahead [{}] below [{}] | unreached {} hubs | "
        "changed by the term {} (ok differs {}) | search on mean {:.0f} p50 {} p95 {} max {} us, off mean {:.0f} p50 "
        "{} p95 {} max {} us | term {}, store {}",
        SideWord(team), level, hubs.size(), zones.size(), kinds[0], kinds[1], kinds[2], otherSide, noZone,
        capitals.size(), requests.size(), noSafeHubs, cut[0], cut[1], cut[2], unreached, changed, okDiffers,
        onTime.mean, onTime.p50, onTime.p95, onTime.max, offTime.mean, offTime.p50, offTime.p95, offTime.max,
        termOn ? "on" : "off", known ? known->build : "none"));
    outcome.lines.insert(outcome.lines.end(), hubLines.begin(), hubLines.end());
    outcome.lines.insert(outcome.lines.end(), changedLines.begin(), changedLines.end());
    return outcome;
}
}  // namespace

DangerRules::DangerPart WayOf(std::span<TravelRoute::Leg const> legs, TravelRoute::Point const& start,
                              TravelRoute::Point const& goal, TeamId side, std::uint8_t level)
{
    DangerRules::Known const* const known = DangerRules::Published();
    if (!known)
        return {};
    TravelGraph const& graph = TravelGraph::Instance();
    std::vector<std::uint32_t> const walks =
        graph.IsReady() ? DangerRules::WalkLinksOf(graph, legs) : std::vector<std::uint32_t>{};
    return DangerRules::WayDanger(*known, walks, PlaceOf(start), PlaceOf(goal), SideIndex(side), level);
}

namespace
{
// AW38c (INTERFACE.md §3.6): the walk on foot the search answers now, from the bot to a place. None: no store with
// folded links, the term off, the graph not ready, no answer, or a leg that is no walk; Unquiet: the bot's ground or
// the way is not quiet; Quiet: QuietWay
enum class FootWay : std::uint8_t
{
    None,
    Unquiet,
    Quiet
};

char const* FootWord(FootWay way)
{
    return way == FootWay::Quiet ? "quiet" : way == FootWay::Unquiet ? "unquiet" : "none";
}

// QuietWalk's lines in their order, the first that fails answers. The search is asked as the bot's trip asks it
// (NewRpgTravelAction::RequestRoute: its snapshot, the live entries of its record, the stuck edges, the configured
// params) but on foot: no stone, no taxi, no transport, no own flying and no flight maps (contract C3). Map thread
FootWay FootWayOf(PlayerbotAI* botAI, TravelRoute::Point const& goal)
{
    DangerRules::Known const* const known = DangerRules::Published();
    TravelGraph const& graph = TravelGraph::Instance();
    // Without links no link counts, and every way would read quiet
    if (!known || known->links.empty() || !DangerRules::TermOn() || !graph.IsReady())
        return FootWay::None;
    Player* bot = botAI->GetBot();
    TeamId const side = bot->GetTeamId();
    std::uint8_t const level = static_cast<std::uint8_t>(std::min<std::uint32_t>(bot->GetLevel(), 255));
    // Quiet ground is the same for a sick bot (Q2): one lookup, and a bot on other ground asks no search (AW.29)
    if (GroundAt(bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), level, side) !=
        DangerRules::Ground::Quiet)
        return FootWay::Unquiet;
    PerfMonitorOperation* pmo =
        PerfMonitor::IsEnabled() ? sPerfMonitor.start(PERF_MON_VALUE, "awareness quiet walk", nullptr) : nullptr;
    TravelRoute::Snapshot snapshot = TravelRoute::FillSnapshot(bot, 0);
    snapshot.hasHearthstone = false;
    snapshot.teleports.clear();
    snapshot.allowTransport = false;
    snapshot.knownTaxi.fill(0);
    snapshot.flyOutland = snapshot.flyNorthrend = false;
    snapshot.flySpeed = 0.0f;
    TravelRoute::Request request{snapshot, goal};
    request.refused = FailedAttempts::LiveEntries(botAI->GetTravel().Failures(), getMSTime());
    static TravelRoute::StuckEdges const noStuck{};
    std::shared_ptr<TravelRoute::StuckEdges const> const stuck = TravelRoute::StuckBook::Instance().Current();
    TravelRoute::Params params = TravelRoute::ConfiguredParams();
    params.flightMaps = nullptr;
    TravelRoute::Result const result = TravelRoute::Search(graph, request, stuck ? *stuck : noStuck, params);
    if (pmo)
        pmo->finish();
    if (!result.ok || std::any_of(result.legs.begin(), result.legs.end(),
                                  [](TravelRoute::Leg const& leg) { return leg.type != TravelRoute::LegType::Walk; }))
        return FootWay::None;
    return DangerRules::QuietWay(WayOf(result.legs, snapshot.position, goal, side, level)) ? FootWay::Quiet
                                                                                           : FootWay::Unquiet;
}
}  // namespace

bool QuietWalk(PlayerbotAI* botAI, TravelRoute::Point const& goal) { return FootWayOf(botAI, goal) == FootWay::Quiet; }

bool WayJudgeDue(PlayerbotAI* botAI)
{
    HeldTrip const* const trip = botAI->GetTravel().Trip();
    if (!trip)
        return false;
    DangerRules::JudgedPair const last = botAI->awareness ? botAI->awareness->judged : DangerRules::JudgedPair{};
    return DangerRules::WayDue(true, trip->route.waiting, !trip->trip.legs.empty(), trip->tripId, trip->route.requestId,
                               last);
}

void JudgeTripWay(PlayerbotAI* botAI)
{
    HeldTrip const* const trip = botAI->GetTravel().Trip();
    if (!trip || trip->trip.legs.empty())
        return;
    std::unique_ptr<Store>& own = botAI->awareness;
    if (!own)
        own = std::make_unique<Store>();
    own->judged = {trip->tripId, trip->route.requestId};
    // `aw term off` (a lab's walk test) judges nothing: the route was searched without the term
    if (!DangerRules::TermOn())
        return;
    Player* const bot = botAI->GetBot();
    TravelRoute::Point const goal{trip->dest.GetMapId(), trip->dest.GetPositionX(), trip->dest.GetPositionY(),
                                  trip->dest.GetPositionZ()};
    std::uint8_t const level = static_cast<std::uint8_t>(std::min<std::uint32_t>(bot->GetLevel(), 255));
    DangerRules::DangerPart const part =
        WayOf(trip->trip.legs, trip->trip.legs.front().from, goal, bot->GetTeamId(), level);
    // Spared: a GM's order (`route go` names its place), the leaving's walk out (§4.5: out of deadly ground the
    // search's price gives the least deadly way) and a gathered dungeon party's walk in (dungeons WD8a)
    bool const spared =
        !trip->place.empty() || LeaveWalks(botAI) || (DangerRules::Refuses(part) && DungeonCatalog::PartyWalksIn(bot));
    DangerRules::WayVerdict const verdict = DangerRules::JudgeWay(part, spared);
    char const* const choice = DangerRules::WayChoice(verdict);
    if (!choice)
        return;
    std::uint32_t const tripId = trip->tripId;
    char const* const goalWord = RpgStatus::TripGoal(botAI, trip->bindInn);
    DangerRules::WayEffects const effects = DangerRules::EffectsOf(verdict);
    for (std::uint8_t i = 0; i < effects.count; ++i)
        switch (effects.order[i])
        {
            case DangerRules::WayEffect::Record:
            {
                // W2: before the end, so the next search and pick for this goal read the entry
                FailedAttempts::Failure failure;
                failure.goal = TravelLegs::FailurePoint(goal);
                failure.spot = TravelLegs::FailurePoint(
                    {bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()});
                botAI->GetTravel().NoteFailure(DangerRules::RECORD_WORD, failure, tripId);
                break;
            }
            case DangerRules::WayEffect::Row:
                // The value is the goal's ground (0 quiet, 1 passable, 2 deadly)
                WorldLog::Decision(
                    bot, WorldLogFormat::DecisionKind::Way, choice, goalWord, static_cast<float>(part.goal),
                    {{"deadly_yd", part.deadlyYards}, {"deadly_links", static_cast<float>(part.deadlyLinks)}}, tripId);
                break;
            case DangerRules::WayEffect::End:
                // Last: the end releases the trip
                RpgStatus::End(botAI, StatusEnd::Outcome::Danger,
                               {.source = DangerRules::END_SOURCE, .text = "no safe way"});
                return;
        }
}

bool LeaveDue(PlayerbotAI* botAI)
{
    Store const* const store = botAI->awareness.get();
    // AW55: a test's `leavehold` row holds the judgement (not a leaving under way) until the fixture has placed the bot
    bool const judged = store && store->leaveDue && TestConstraints::LeaveJudged(botAI->testConstraints);
    return store && (judged || store->leaving.active) && botAI->GetBot() && botAI->GetBot()->IsAlive();
}

bool Leaves(PlayerbotAI const* botAI)
{
    Store const* const store = botAI->awareness.get();
    return store && (store->leaveDue || store->leaving.active);
}

bool WalksFromPlayer(PlayerbotAI* botAI)
{
    Store const* const store = botAI->awareness.get();
    return store && store->leaving.cause == AwarenessRules::LeaveCause::Player && LeaveWalks(botAI);
}

void BeginPlayerLeaving(PlayerbotAI* botAI, std::uint32_t mapId, float x, float y, bool fromRise)
{
    Leaving& leaving = OwnStore(botAI).leaving;
    leaving = Leaving{};
    leaving.active = true;
    leaving.cause = AwarenessRules::LeaveCause::Player;
    leaving.startMs = getMSTime();
    leaving.originMap = mapId;
    leaving.originX = x;
    leaving.originY = y;
    leaving.fromRise = fromRise;
    if (fromRise)
        Steering::Clear(botAI, Steering::Source::Recover);
}

void EndLeaving(PlayerbotAI* botAI)
{
    Store& store = OwnStore(botAI);
    // The recovery's watch is armed anew where the bot is now (RecoveryTick)
    store.recoverArm = store.recoverArm || (store.leaving.fromRise && store.recovery.on);
    store.leaving = Leaving{};
}

bool LeaveWalks(PlayerbotAI* botAI)
{
    Store const* const store = botAI->awareness.get();
    if (!store || !store->leaving.active)
        return false;
    Leaving const& leaving = store->leaving;
    HeldTrip const* const trip = botAI->GetTravel().Trip();
    return trip &&
           AwarenessRules::IsLeaveWalk(leaving.walkBegun, leaving.placeMap, leaving.placeX, leaving.placeY,
                                       trip->dest.GetMapId(), trip->dest.GetPositionX(), trip->dest.GetPositionY());
}

void FindLeavePlace(PlayerbotAI* botAI)
{
    Store* const store = botAI->awareness.get();
    Player* const bot = botAI->GetBot();
    if (!store || !bot || store->leaving.searched)
        return;
    Leaving& leaving = store->leaving;
    leaving.searched = true;
    TravelGraph const& graph = TravelGraph::Instance();
    if (!graph.IsReady() || bot->GetMapId() != leaving.originMap)
        return;
    bool const fromPlayer = leaving.cause == AwarenessRules::LeaveCause::Player;
    WorldPvp::Cover const threats = fromPlayer ? WorldPvp::LookForCover(botAI) : WorldPvp::Cover();
    std::uint8_t const level = static_cast<std::uint8_t>(std::min<std::uint32_t>(bot->GetLevel(), 255));
    float const bx = bot->GetPositionX();
    float const by = bot->GetPositionY();
    float best = AwarenessRules::LEAVE_SEARCH_YARDS;
    WorldPvp::Retreat bestWay = WorldPvp::Retreat::Past;
    for (std::uint32_t const index : graph.NearestNodes(bot->GetMapId(), bx, by, bot->GetPositionZ(), LEAVE_NODES))
    {
        TravelGraphNode const& node = graph.GetNode(index);
        float const yards = AwarenessRules::PlanarDistance(bx, by, node.x, node.y);
        WorldPvp::Retreat const way =
            fromPlayer ? WorldPvp::JudgeRetreat(threats, {bx, by, bot->GetPositionZ()}, {node.x, node.y, node.z},
                                                AwarenessRules::PICTURE_YARDS)
                       : bestWay;
        if (node.waitStop || yards > AwarenessRules::LEAVE_SEARCH_YARDS || way < bestWay ||
            (way == bestWay && yards > best) ||
            AwarenessRules::PlanarDistance(leaving.originX, leaving.originY, node.x, node.y) <
                AwarenessRules::LEAVE_AWAY_YARDS ||
            (leaving.walkedBefore && AwarenessRules::PlanarDistance(leaving.beforeX, leaving.beforeY, node.x, node.y) <
                                         AwarenessRules::LEAVE_AWAY_YARDS) ||
            GroundAt(node.mapId, node.x, node.y, node.z, level, bot->GetTeamId()) == DangerRules::Ground::Deadly)
            continue;
        best = yards;
        bestWay = way;
        leaving.placeFound = true;
        leaving.placeMap = node.mapId;
        leaving.placeX = node.x;
        leaving.placeY = node.y;
        leaving.placeZ = node.z;
    }
}

void JudgeLeave(PlayerbotAI* botAI)
{
    Store* const store = botAI->awareness.get();
    Player* const bot = botAI->GetBot();
    if (!store || !bot || !bot->IsAlive())
        return;
    store->leaveDue = false;
    // The walk a death cut ends first, so the judgement reads no trip: Interrupted records no failed attempt, and the
    // Status row and the trip's abort row name why
    if (HeldTrip const* const walk = botAI->GetTravel().Trip(); walk && walk->tripId == store->droppedWalk)
    {
        StatusEnd::Note note;
        note.word = "leave_died";
        RpgStatus::End(botAI, StatusEnd::Outcome::Interrupted, note);
    }
    store->droppedWalk = 0;
    AwarenessRules::LeaveFacts facts;
    facts.sick = bot->HasAura(Upkeep::SPELL_RESURRECTION_SICKNESS);
    std::uint8_t const level = static_cast<std::uint8_t>(std::min<std::uint32_t>(bot->GetLevel(), 255));
    facts.ground = GroundAt(bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), level,
                            bot->GetTeamId(), facts.sick ? DangerRules::SICK : DangerRules::HEALTHY);
    facts.deathsInRow = DeathsInRow(botAI);
    facts.ownedByPlayer = BotKind::StandsWithPerson(botAI);  // GC5: a company member stays where it was raised
    facts.inBattleground = SidePlans::InMatch(bot);
    AwarenessRules::LeaveCause const cause = AwarenessRules::LeaveAtRise(facts);
    if (cause == AwarenessRules::LeaveCause::Stay)
        return;
    HeldTrip const* const trip = botAI->GetTravel().Trip();
    TravelRoute::Point const spot{bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    TravelRoute::Point goal = spot;
    std::uint32_t tripId = 0;
    bool sickEndRecords = false;
    if (trip)
    {
        goal = {trip->dest.GetMapId(), trip->dest.GetPositionX(), trip->dest.GetPositionY(), trip->dest.GetPositionZ()};
        tripId = trip->tripId;
        // The sickness rule's end of this trip writes the goal itself after the trip's third death (AbortTrip)
        sickEndRecords = facts.sick && TravelLegs::SickEndFailure(trip->trip, goal, spot).has_value();
    }
    AwarenessRules::LeaveEffects const effects =
        AwarenessRules::LeaveEffectsOf(cause, facts.sick, trip != nullptr, sickEndRecords);
    for (std::uint8_t i = 0; i < effects.count; ++i)
        switch (effects.order[i])
        {
            case AwarenessRules::LeaveEffect::Record:
            {
                // Before the end, so the planner's next pick and the next search read the entry (V7)
                FailedAttempts::Failure failure;
                failure.goal = TravelLegs::FailurePoint(goal);
                failure.spot = TravelLegs::FailurePoint(spot);
                botAI->GetTravel().NoteFailure(DangerRules::RECORD_WORD, failure, tripId);
                break;
            }
            case AwarenessRules::LeaveEffect::Row:
                // The value is the row's deaths; the ground where the bot rose (0 quiet, 1 passable, 2 deadly)
                WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Leave, "leave", AwarenessRules::LeaveWord(cause),
                                   static_cast<float>(facts.deathsInRow),
                                   {{"ground", static_cast<float>(facts.ground)}, {"sick", facts.sick ? 1.0f : 0.0f}},
                                   tripId);
                break;
            case AwarenessRules::LeaveEffect::End:
                // Last: the goal is given up, the bot rests and recovers (the held trip's abort: abort:danger)
                RpgStatus::Start(botAI, NewRpgInfo::Rest{}, "leave", StatusEnd::Outcome::Danger);
                // The leaving's steps follow from the next tick (LeaveStep, the action `leave danger`)
                store->leaving = Leaving{};
                store->leaving.active = true;
                store->leaving.cause = cause;
                store->leaving.startMs = store->roseMs;
                store->leaving.originMap = store->roseMap;
                store->leaving.originX = store->roseX;
                store->leaving.originY = store->roseY;
                return;
        }
}

bool HandleWayCommand(ChatHandler* handler, PlayerbotAI* botAI, std::string_view rest)
{
    std::vector<std::string_view> words = Words(rest);
    std::vector<std::string_view> expect;
    if (!words.empty() && words.back().substr(0, 7) == "expect=")
    {
        if (!ParseExpect(words.back().substr(7), expect,
                         {"clear", "least", "routed", "safe", "nosafe", "passablegoal", "quietwalk", "noquietwalk"}))
        {
            handler->SendErrorMessage(WAY_USAGE);
            return false;
        }
        words.pop_back();
    }
    bool const four = words.size() == 4;
    Optional<std::uint32_t> const map = four ? Acore::StringTo<std::uint32_t>(words[0]) : std::nullopt;
    Optional<float> const gx = four ? Acore::StringTo<float>(words[1]) : std::nullopt;
    Optional<float> const gy = four ? Acore::StringTo<float>(words[2]) : std::nullopt;
    Optional<float> const gz = four ? Acore::StringTo<float>(words[3]) : std::nullopt;
    TravelGraph const& graph = TravelGraph::Instance();
    if (!map || !gx || !gy || !gz || !graph.IsReady())
    {
        handler->SendErrorMessage(graph.IsReady() ? WAY_USAGE : "AW way: the travel graph is not ready");
        return false;
    }
    Player* bot = botAI->GetBot();
    // The request the bot's trip would make now (NewRpgTravelAction::RequestRoute): its snapshot, its constraints and
    // the live entries of its record of failed attempts, with the stuck edges flagged now
    TravelRoute::Snapshot snapshot = TravelRoute::FillSnapshot(bot, 0);
    if (!TestConstraints::HearthAllowed(botAI->testConstraints))
    {
        snapshot.hasHearthstone = false;
        snapshot.teleports.clear();
    }
    snapshot.allowTransport = true;
    if (!TestConstraints::TaxiAllowed(botAI->testConstraints))
        snapshot.knownTaxi.fill(0);
    if (!TestConstraints::OwnFlyingAllowed(botAI->testConstraints))
        snapshot.flyOutland = snapshot.flyNorthrend = false;
    TravelRoute::Request request{snapshot, {*map, *gx, *gy, *gz}};
    request.refused = FailedAttempts::LiveEntries(botAI->GetTravel().Failures(), getMSTime());
    request.freeRides = TestConstraints::RidesFree(botAI->testConstraints);
    static TravelRoute::StuckEdges const noStuck{};
    std::shared_ptr<TravelRoute::StuckEdges const> const stuck = TravelRoute::StuckBook::Instance().Current();
    TravelRoute::StuckEdges const& edges = stuck ? *stuck : noStuck;
    auto const started = std::chrono::steady_clock::now();
    TravelRoute::Result const result = TravelRoute::Search(graph, request, edges, TravelRoute::ConfiguredParams());
    auto const micros =
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count();

    TeamId const side = bot->GetTeamId();
    std::uint8_t const level = static_cast<std::uint8_t>(std::min<std::uint32_t>(bot->GetLevel(), 255));
    std::span<TravelRoute::Leg const> const legs =
        result.ok ? std::span<TravelRoute::Leg const>(result.legs) : std::span<TravelRoute::Leg const>();
    DangerRules::DangerPart const part = WayOf(legs, snapshot.position, request.goal, side, level);
    DangerRules::WayVerdict const own = DangerRules::JudgeWay(part, false);
    DangerRules::WayVerdict const order = DangerRules::JudgeWay(part, true);
    bool const refuses = DangerRules::Refuses(part);
    // AW38c: the answer on foot, as a sick bot's safe areas ask it (QuietWalk); `quietwalk` and `noquietwalk` (unquiet
    // or none: no road) are the fixture's words
    FootWay const foot = FootWayOf(botAI, request.goal);
    std::size_t walks = 0;
    DangerRules::Known const* const known = DangerRules::Published();
    for (std::size_t i = 0; i < legs.size(); ++i)
    {
        TravelRoute::Leg const& leg = legs[i];
        std::vector<std::uint32_t> const links = DangerRules::WalkLinksOf(graph, legs.subspan(i, 1));
        walks += links.size();
        std::string deadly;
        for (std::uint32_t const index : links)
        {
            DangerRules::LinkDanger const* const link = known ? known->LinkOf(index, SideIndex(side)) : nullptr;
            if (!link || !DangerRules::TermOf(*link, level).deadly)
                continue;
            TravelGraphLink const& graphLink = graph.GetLink(index);
            deadly += Acore::StringFormat("{}{} -> {} {} yd ({:.0f} deadly)", deadly.empty() ? ", deadly: " : "; ",
                                          graph.GetName(graphLink.from), graph.GetName(graphLink.to), link->yards,
                                          DangerRules::DeadlyYardsOfLink(*known, graph, index, SideIndex(side), level));
        }
        LOG_INFO("playerbots",
                 "AW way {} leg {}/{}: {} {:.0f} s map {} {:.0f} {:.0f} {:.0f} -> {:.0f} {:.0f} {:.0f}, {} nodes, {} "
                 "walk links{}",
                 bot->GetName(), i + 1, legs.size(), TravelRoute::LegTypeWord(leg.type), leg.seconds, leg.from.mapId,
                 leg.from.x, leg.from.y, leg.from.z, leg.to.x, leg.to.y, leg.to.z, leg.nodes.size(), links.size(),
                 deadly);
        if (leg.type != TravelRoute::LegType::Walk || leg.nodes.empty())
            continue;
        std::string points;
        for (std::uint32_t const node : leg.nodes)
        {
            TravelGraphNode const& at = graph.GetNode(node);
            points += Acore::StringFormat("{}{:.0f},{:.0f}", points.empty() ? "" : " ", at.x, at.y);
        }
        LOG_INFO("playerbots", "AW way {} leg {} points: {}", bot->GetName(), i + 1, points);
    }
    std::string const line = Acore::StringFormat(
        "AW way {}: {} level {} map {} {:.0f} {:.0f} {:.0f} -> map {} {:.0f} {:.0f} {:.0f}: {}, {} legs, {:.0f} s "
        "(penalty {:.0f} s), {} walk links | deadly {} links {:.0f} yd, unquiet {}, start {} goal {} | "
        "safe {}, own {}, order {} | walk {} | term {} | search {} us",
        bot->GetName(), SideWord(SideIndex(side)), level, snapshot.position.mapId, snapshot.position.x,
        snapshot.position.y, snapshot.position.z, *map, *gx, *gy, *gz,
        result.ok ? "ok" : TravelRoute::FailureWord(result.failure), result.legs.size(), result.totalSeconds,
        part.penaltySeconds, walks, part.deadlyLinks, part.deadlyYards, part.unquietLinks, GroundWord(part.start),
        GroundWord(part.goal), refuses ? "no" : "yes", VerdictWord(own), VerdictWord(order), FootWord(foot),
        DangerRules::TermOn() ? "on" : "off", micros);
    LOG_INFO("playerbots", "{}", line);
    if (expect.empty())
    {
        handler->SendSysMessage(line);
        return true;
    }
    std::string missed;
    for (std::string_view const word : expect)
    {
        bool const holds = word == "quietwalk"      ? foot == FootWay::Quiet
                           : word == "noquietwalk"  ? foot != FootWay::Quiet
                           : !result.ok             ? false
                           : word == "clear"        ? own == DangerRules::WayVerdict::Clear
                           : word == "least"        ? own == DangerRules::WayVerdict::LeastDeadly
                           : word == "safe"         ? !refuses
                           : word == "nosafe"       ? refuses
                           : word == "passablegoal" ? part.goal == DangerRules::Ground::Passable
                                                    : true;  // routed
        if (!holds)
            missed += Acore::StringFormat("{}{}", missed.empty() ? "" : ",", word);
    }
    handler->SendSysMessage(
        missed.empty() ? Acore::StringFormat("FIXTURE check {}: ok, {}", bot->GetName(), line)
                       : Acore::StringFormat("FIXTURE check {}: gap, want {}; {}", bot->GetName(), missed, line));
    return true;
}

bool HandleWaysCommand(ChatHandler* handler, std::string_view rest)
{
    std::vector<std::string_view> const words = Words(rest);
    bool const all = words.size() == 1 && words[0] == "all";
    Optional<std::uint32_t> const level = words.size() == 2 ? Acore::StringTo<std::uint32_t>(words[1]) : std::nullopt;
    std::uint8_t const team = words.size() == 2 && (words[0] == "horde" || words[0] == "1") ? 1 : 0;
    bool const sideGiven = words.size() == 2 && (team == 1 || words[0] == "alliance" || words[0] == "0");
    if (!all && (!sideGiven || !level || *level < 1 || *level > static_cast<std::uint32_t>(WAYS_BAND_TOP)))
    {
        handler->SendErrorMessage(WAYS_USAGE);
        return false;
    }
    std::shared_ptr<Planner::PlannerIndexes const> const indexes = Planner::Indexes();
    if (!indexes || !TravelGraph::Instance().IsReady())
    {
        handler->SendErrorMessage("AW ways: the planner's indexes or the travel graph are not ready");
        return false;
    }
    std::string const before = TravelRoute::RouteServiceStatus();
    auto const started = std::chrono::steady_clock::now();
    std::vector<std::string> reply;
    std::size_t bands = 0;
    std::size_t cutBands = 0;
    std::size_t bandsWithoutOwn = 0;
    std::size_t searches = 0;
    std::vector<std::uint32_t> onMicros;
    std::vector<std::uint32_t> offMicros;
    auto const band = [&](std::uint8_t side, std::uint8_t at)
    {
        BandOutcome const outcome = WaysBand(*indexes, side, at);
        for (std::string const& line : outcome.lines)
            LOG_INFO("playerbots", "{}", line);
        std::size_t const shown = all ? 1 : std::min(outcome.lines.size(), WAYS_LISTED + 1);
        reply.insert(reply.end(), outcome.lines.begin(), outcome.lines.begin() + shown);
        ++bands;
        cutBands += outcome.ownCut ? 1 : 0;
        bandsWithoutOwn += outcome.ownCut == outcome.ownZones ? 1 : 0;
        searches += outcome.searches;
        onMicros.insert(onMicros.end(), outcome.onMicros.begin(), outcome.onMicros.end());
        offMicros.insert(offMicros.end(), outcome.offMicros.begin(), outcome.offMicros.end());
    };
    if (all)
    {
        for (std::uint8_t side = 0; side < 2; ++side)
            for (int at = WAYS_BAND_STEP; at <= WAYS_BAND_TOP; at += WAYS_BAND_STEP)
                band(side, static_cast<std::uint8_t>(at));
    }
    else
        band(team, static_cast<std::uint8_t>(*level));
    auto const waited =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    PassTime const onTime = TimeOf(std::move(onMicros));
    PassTime const offTime = TimeOf(std::move(offMicros));
    std::string const total = Acore::StringFormat(
        "AW ways {}: {} bands, {} with a zone of their own bracket cut off, bands without a zone of their own bracket "
        "safe: {} | {} searches a pass, on mean {:.0f} p50 {} p95 {} max {} us, off mean {:.0f} p50 {} p95 {} max {} "
        "us | the world thread waited {} ms",
        all ? "all" : "band", bands, cutBands, bandsWithoutOwn, searches, onTime.mean, onTime.p50, onTime.p95,
        onTime.max, offTime.mean, offTime.p50, offTime.p95, offTime.max, waited);
    LOG_INFO("playerbots", "{}", total);
    LOG_INFO("playerbots", "AW ways route service before: {}", before);
    LOG_INFO("playerbots", "AW ways route service after: {}", TravelRoute::RouteServiceStatus());
    for (std::string const& line : reply)
        handler->SendSysMessage(line);
    handler->SendSysMessage(total);
    return true;
}

bool HandleTermCommand(ChatHandler* handler, std::string_view rest)
{
    std::vector<std::string_view> const words = Words(rest);
    if (words.size() != 1 || (words[0] != "off" && words[0] != "on"))
    {
        handler->SendErrorMessage(TERM_USAGE);
        return false;
    }
    if (!DangerRules::SetTerm(words[0] == "on"))
    {
        handler->SendErrorMessage("AW term: the fold has not published its store yet");
        return false;
    }
    // A lab's switch (§4.5, AW.25): a night's Server.log must not hold this line
    if (words[0] == "off")
        LOG_WARN("server.loading",
                 "danger term off: bots are routed by time alone, through any ground, until `aw term on` (a lab's "
                 "switch, never main or lab5)");
    DangerRules::Known const* const known = DangerRules::Published();
    std::string const line = Acore::StringFormat("AW term {}: store {} with {} link entries of a graph of {} links",
                                                 words[0], known ? known->build : "none",
                                                 known ? known->links.size() : 0, known ? known->graphLinks : 0);
    LOG_INFO("playerbots", "{}", line);
    handler->SendSysMessage(line);
    return true;
}
}  // namespace Awareness
