/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_AWARENESSINTERNAL_H
#define PLAYERBOTS_AWARENESSINTERNAL_H

// What the files of Awareness.h's functions share; only they include this header

#include <atomic>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include "Awareness.h"
#include "AwarenessStore.h"
#include "BotEvents.h"
#include "CombatRecord.h"
#include "Creature.h"
#include "CreatureFacts.h"
#include "GearLevelRules.h"
#include "Group.h"
#include "MotionMaster.h"
#include "MoveSpline.h"
#include "PathGenerator.h"
#include "Pet.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "PvpCover.h"
#include "PvpFlag.h"
#include "PvpFlagRules.h"
#include "PvpThreat.h"
#include "SpecTableStrategy.h"
#include "SpellAuraEffects.h"
#include "Steering.h"
#include "TestConstraints.h"
#include "TravelPlaces.h"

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

// Tuning value: the sight range, the range `possible targets` uses; planar, so a count of spawns compares
constexpr float SIGHT_YARDS = 100.0f;

// Tuning value: how far an observed aggro distance may lie from the reach the picture named (PLAN AW4); a
// check's within= sets another bound
constexpr float REACH_BOUND_YARDS = 2.0f;

// AW38b: the nodes the leaving's place is chosen from, nearest first: enough to reach past LEAVE_AWAY_YARDS where the
// graph is densest (a town), asked once per leaving
constexpr std::size_t LEAVE_NODES = 256;

// AW38c (INTERFACE.md §3.6): the walk on foot the search answers now, from the bot to a place. None: no store with
// folded links, the term off, the graph not ready, no answer, or a leg that is no walk; Unquiet: the bot's ground or
// the way is not quiet; Quiet: QuietWay
enum class FootWay : std::uint8_t
{
    None,
    Unquiet,
    Quiet
};

extern std::atomic<std::uint64_t> reads;
extern std::atomic<std::uint64_t> fills;
extern std::atomic<std::uint64_t> fillsFull;
extern std::atomic<std::uint64_t> fillsAttackerLeftOut;
extern std::atomic<std::uint64_t> fillMicros;

std::uint16_t StatesOf(Player* bot, Unit* unit);
std::size_t SideIndex(Side side);
Rank RankOf(Creature const* creature);
Motion MotionOf(Unit const* unit, bool byGenerator, MovementGeneratorType generator);
void RouteAhead(Creature* creature, Movement::MoveSpline const* spline, AwarenessRules::Seen& seen);
Unit* CastsAt(Player* bot, Unit* unit);
std::uint64_t FightsGuidOf(Player* bot, Unit* unit);
Pet* SidePet(Player* bot);
float PetShareOf(Player* bot, Pet const* pet);
float FightPetPct(Player* bot, Store const& store);
void FillSide(Player* bot, Store const* store, float& petShare, float& petPct);
GearLevelRules::Worn WornBy(Player* bot);
double ConditionFactorOf(Player* bot, GearLevelRules::Worn const& worn);
double GearedWorth(Store const* store, double gear);
double WorthNow(PlayerbotAI* botAI);
void Fill(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t nowMs,
          std::vector<std::uint32_t>* dead = nullptr);
Picture const& Read(PlayerbotAI* botAI, bool strict);
Store& OwnStore(PlayerbotAI* botAI);
Seen DescribeOne(Player* bot, Store& store, Unit* unit);
std::uint32_t RoseSeconds(Store const& store, std::uint32_t nowMs);
std::uint32_t Rounded(float value);
AwarenessRules::FlightSelf BotFlightSelf(Player* bot);
// AX2: how far the bot stands from the nearest take of its open fight
float YardsFromTakes(Player const* bot, Store const& store);
// The open fight as the judgement reads it (JudgeOpenFight, and since AZ12 the flight's turn), its members from the
// last picture, their guids in `memberGuids`. On the bot's map thread
AwarenessRules::FightInput FightInputOf(Player* bot, Store& store, AwarenessRules::FightWhy why,
                                        std::array<std::uint64_t, AwarenessRules::FIGHT_MEMBERS_MAX>& memberGuids);
void JudgeOpenFight(Player* bot, Store& store, AwarenessRules::FightWhy why);
float AssistRadius();
bool AnswersUnsighted(Creature const* caller, Creature const* callee, Player const* bot, bool hidden);
bool Hidden(Player const* bot);
AwarenessRules::UnitList JoinersIn(Player* bot, Picture const& picture, std::int16_t slot,
                                   AwarenessRules::CallReach reach = AwarenessRules::CallReach::OneHop);
AwarenessRules::HoldSet HoldsFor(PlayerbotAI* botAI, Picture const& picture, std::int16_t slot,
                                 AwarenessRules::UnitList const& joins);
// AX7d2: what is known of a target left as `many`: a pull, else a hold
void AnswerCompany(PlayerbotAI* botAI, std::uint64_t targetGuid, AwarenessRules::TargetAnswer& answer, bool mayCall);
// AX7d1: the hold this answer about the target names, for PromiseHold (HoldFirstRules::Answered)
void KeepHold(PlayerbotAI* botAI, std::uint64_t targetGuid, AwarenessRules::TargetAnswer const& answer);
// AX7d1: `target` without a hold and without a pull, for the bot now (JudgeTarget's plain answer)
AwarenessRules::TargetAnswer JudgePlain(PlayerbotAI* botAI, std::uint64_t targetGuid);
// The bot's own state lets it cast the spell: paid, not silenced, pacified or held; no cooldown, no range, no sight
bool StateLetsCast(Player* bot, SpellInfo const* info);
std::uint32_t EndBlindIn(Player* bot, Picture const& picture, std::int16_t slot, AwarenessRules::UnitList const& joins);
void EndWait(Store& store, Player* bot, AwarenessRules::ClockEvent event);
void KeepNamed(Store& store, Picture const& picture, std::uint64_t target, AwarenessRules::UnitList const& joins);
bool RecoversHere(PlayerbotAI* botAI, Player* bot);
void RecoveryRow(Player* bot, std::string_view choice, AwarenessRules::RecoverFrom from, std::uint32_t seconds);
std::uint8_t SideIndex(TeamId side);
char const* FootWord(FootWay way);
FootWay FootWayOf(PlayerbotAI* botAI, TravelRoute::Point const& goal);
double Figure(std::uint32_t thousandths);
bool ParseExpect(std::string_view text, std::vector<std::string_view>& words,
                 std::vector<std::string_view> const& known);
std::vector<std::string_view> Words(std::string_view text);
char const* GroundWord(DangerRules::Ground ground);
DangerRules::Place PlaceOf(TravelRoute::Point const& point);

// AZ11: whether this creature is one of the other side's people for the bot (AwarenessRules::EnemyFolk). `asked` keeps
// the creatures the quests ask for, read at the first one that needs them
bool EnemyFolkOf(Player* bot, Creature const* creature, bool hostile, std::optional<std::vector<std::uint32_t>>& asked);

// The one grid visit: creatures, pets and players in one pass, both sides
struct Worker
{
    Player* bot;
    Group* group;
    Store& store;
    std::vector<std::uint32_t>* dead = nullptr;                     // a test's check: the entries of the dead units
    mutable std::optional<std::vector<std::uint32_t>> questAsks{};  // EnemyFolkOf's, one reading a visit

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
            probe.side = SideOf(bot, unit, unit->IsHostileTo(bot));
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
        seen.side = SideOf(bot, unit, hostile);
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
        // AX23: from the template's modifier, not the maximum health, which auras and test fixtures move
        if (creature && !pet)
        {
            CreatureTemplate const* kind = creature->GetCreatureTemplate();
            seen.healthRaise = AwarenessRules::HealthRaise(
                seen.rank, kind->rank == CREATURE_ELITE_ELITE || kind->rank == CREATURE_ELITE_RAREELITE,
                kind->ModHealth);
        }
        seen.casts = player ? CastsByClass(seen.playerClass) : FightsFromRange(unit, pet ? nullptr : creature);
        seen.creatureType = unit->GetCreatureType();
        seen.healthPct = unit->GetHealthPct();
        seen.x = unit->GetPositionX();
        seen.y = unit->GetPositionY();
        seen.z = unit->GetPositionZ();
        // Where it will be: a creature's spawn (its leash is LeashPoint). A pet follows its owner: where it stands
        Position const& home = creature && !pet ? creature->GetHomePosition() : static_cast<Position const&>(*unit);
        seen.homeX = home.GetPositionX();
        seen.homeY = home.GetPositionY();
        seen.homeZ = home.GetPositionZ();
        // An evading creature has the reach it will have at home, `busy` says it evades (AW7). A neutral one that
        // fights the bot's side has a reach too
        if (creature && !pet && seen.side == Side::Enemy)
            seen.reachYards = AggroReach(creature, bot);
        if (creature && !pet)
            seen.bandYards = HeightBand(creature, bot);
        // AZ10: a neutral that fights the bot's side is an Enemy by `side`, and neutral still
        seen.neutral = creature && !pet && !hostile && seen.side != Side::Ally;
        if (seen.neutral)
            seen.sightJoinYards = SightJoinReach(creature, bot);
        seen.enemyFolk = creature && !pet && EnemyFolkOf(bot, creature, hostile, questAsks);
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
}  // namespace Awareness

#endif
