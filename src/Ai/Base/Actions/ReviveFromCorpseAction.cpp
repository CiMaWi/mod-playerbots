/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ReviveFromCorpseAction.h"

#include <optional>

#include "Awareness.h"
#include "BotEvents.h"
#include "BotTravel.h"
#include "CellImpl.h"
#include "Corpse.h"
#include "DeathRowRules.h"
#include "Event.h"
#include "EventLog.h"
#include "FoodActions.h"
#include "GameGraveyard.h"
#include "GoToRules.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "MapMgr.h"
#include "NewRpgStatusEnd.h"
#include "PathGenerator.h"
#include "PerfMonitor.h"
#include "PlayerbotTextMgr.h"
#include "Playerbots.h"
#include "PvpPlace.h"
#include "PvpThreat.h"
#include "RandomPlayerbotMgr.h"
#include "RpgMemos.h"
#include "ServerFacade.h"
#include "SpellMgr.h"
#include "StartingHistoryRules.h"
#include "Steering.h"
#include "TestConstraints.h"
#include "Timer.h"
#include "Upkeep.h"
#include "World.h"
#include "WorldLog.h"
#include "WorldTravelRules.h"

namespace
{
// The seconds since the bot's death (the corpse's ghost time; a test's agedeath constraint ages it)
int64 DeadSeconds(PlayerbotAI* botAI, Corpse const* corpse)
{
    return TestConstraints::DeathAgeSeconds(GetEpochTime().count() - corpse->GetGhostTime(), botAI->testConstraints);
}

// The event that hands a step of the healer's way or of the bound to the spirit healer action (its other caller is a
// real player's chat command)
constexpr char const* DEAD_STEP_EVENT = "dead step";

// How often a ghost that waits near its corpse looks again (a picture is at most 1000 ms old)
constexpr uint32 DEAD_WAIT_RECHECK_MS = 1000;

void StopGhost(Player* bot)
{
    if (!bot->isMoving())
        return;
    bot->GetMotionMaster()->Clear();
    bot->StopMoving();
}

// The memo of a ghost's way back belongs to one death, so a new death starts fresh whichever way the last ended
void GhostMemoFor(RpgMemos& memo, uint32 death)
{
    if (memo.ghostRowDeath == death)
        return;

    memo.ghostRowWay = 0;
    memo.ghostRowReason = 0;
    memo.ghostRowDeath = death;
}

// WU34: a persistent ghost whose corpse is on another map (Player::GetCorpse is map local: a death in an instance, or
// the game's repop sent the ghost to another continent's grave) has no corpse to walk to and takes the spirit healer
bool GhostWithoutCorpse(PlayerbotAI* botAI, Player* bot)
{
    return botAI->KeepsPossessions() && !botAI->HasGameClientMaster() && bot->HasPlayerFlag(PLAYER_FLAGS_GHOST) &&
           !bot->GetCorpse();
}

// AW50a: a refused walk's gate as one number, gate * 1000 + the type of the path search that refused it (0 where none
// did); 0 for no refusal. `gate` is this tick's (the row the refusal leads to) or (AW50) the death's last (the revive
// row); the memo's type belongs to both
float GateValue(AwarenessRules::WalkGate gate, Awareness::DeadMemo const& dead)
{
    if (gate == AwarenessRules::WalkGate::None)
        return 0.0f;
    return static_cast<float>(static_cast<std::uint32_t>(gate) * 1000 + dead.gatePathType);
}

// AS33 (AS32 fault 6): where a corpse walk MoveTo refused goes (AwarenessRules::CorpseNearPoint): the walk's own path
// search to each point of the corpse's line in turn (the corpse at its own height, the others on the ground below
// it), the first path that is a way to the corpse (ReachesCorpse; its last point is where the walk goes); none: no way
std::optional<Movement::PointsArray> CorpseNearWay(Player* bot, float x, float y, float z)
{
    constexpr float GROUND_ABOVE_YARDS = 2.0f;
    for (std::uint32_t n = 0; n < AwarenessRules::CORPSE_NEAR_POINTS; ++n)
    {
        AwarenessRules::Spot const at =
            AwarenessRules::CorpseNearPoint(x, y, bot->GetPositionX(), bot->GetPositionY(), n);
        float atZ = z;
        if (n)
        {
            float const ground = bot->GetMapHeight(at.x, at.y, z + GROUND_ABOVE_YARDS);
            if (ground != INVALID_HEIGHT)
                atZ = ground;
        }
        PathGenerator path(bot);
        path.SetCaller(Acore::CornerPath::Caller::Corpse);
        path.CalculatePath(at.x, at.y, atZ, false);
        G3D::Vector3 const& end = path.GetActualEndPosition();
        uint32 const type = path.GetPathType();
        bool const found = (type & (PATHFIND_NORMAL | PATHFIND_INCOMPLETE)) && !(type & PATHFIND_NOPATH);
        if (AwarenessRules::ReachesCorpse(found, AwarenessRules::PlanarDistance(end.x, end.y, x, y)))
            return path.GetPath();
    }
    return std::nullopt;
}

// WU33a: the ghost's way back on record. One `death` row when the step or its reason differs from the last row's of
// this death, and a repeat row every GHOST_ROW_REPEAT_MS; never a row per tick. Only persistent bots. The row's words
// come from the rule's step (AwarenessRules::DeathRowOf, AW9). `corpse` is null when it lies on another map (value -1
// then). The alternatives: corpse_yards, grave_yards and login_seconds; for the wait at a grave without a healer
// (healer_wait/no_healer, AW33b) grave_yards, searched (a search ran near the grave's point) and found (the last
// search's healer: -1 none yet, 0 none, 1 one).
// AW50a (INTERFACE.md §3.4, AW50 Rows; the layouts in world-log.md):
// - a walk-start row (`start` due): corpse_walk with the rule's reason (moving to the corpse, clear, no_clear_point,
//   reached_one, reached_holds), written whatever the last row; corpse_yards, walk_yards and walked. A repeat row
//   carries no walk_yards;
// - the row a refused walk leads to (the memo's gate this tick): gate (GateValue), corpse_yards and grave_yards
//   (healer_wait/no_healer: grave_yards and found);
// - a wait row (`ruleGrave`): ref is the rule's grave (Awareness::GraveOf); with a best point found, its reaching, top
//   level difference and the nearest reaching unit's entry.
void LogGhostWay(PlayerbotAI* botAI, Player* bot, Corpse const* corpse, Awareness::DeadMemo const& dead,
                 GraveyardStruct const* grave, Awareness::WalkStart const& start = {}, float walkYards = 0.0f,
                 bool ruleGrave = false)
{
    WorldTravel::GhostWayResult const now = AwarenessRules::DeathRowOf(dead.last, dead.healerReason);
    if (now.Way == WorldTravel::GhostWay::None || !botAI->KeepsPossessions())
        return;

    RpgMemos& memo = botAI->rpgMemos;
    GhostMemoFor(memo, dead.death);

    WorldTravel::GhostWayResult const last{static_cast<WorldTravel::GhostWay>(memo.ghostRowWay),
                                           static_cast<WorldTravel::GhostReason>(memo.ghostRowReason)};
    if (!start.due && !WorldTravel::GhostRowDue(last, GetMSTimeDiffToNow(memo.ghostRowTs), now))
        return;

    memo.ghostRowWay = static_cast<uint8>(now.Way);
    memo.ghostRowReason = static_cast<uint8>(now.Reason);
    memo.ghostRowTs = getMSTime();

    if (ruleGrave && !grave)
        grave = Awareness::GraveOf(botAI);
    float const deadSeconds = corpse ? static_cast<float>(DeadSeconds(botAI, corpse)) : -1.0f;
    float const corpseYards = corpse && corpse->GetMapId() == bot->GetMapId() ? bot->GetDistance(corpse) : -1.0f;
    float const graveYards = grave && grave->Map == bot->GetMapId() ? bot->GetDistance2d(grave->x, grave->y) : -1.0f;
    bool const healerWait =
        now.Way == WorldTravel::GhostWay::HealerWait && now.Reason == WorldTravel::GhostReason::NoHealer;
    char const* reason = WorldTravel::GhostReasonWord(now.Reason);
    WorldLogFormat::Alternatives weighed;
    if (start.due)
    {
        reason =
            dead.last.act == AwarenessRules::DeadAct::WalkCorpse ? "moving" : AwarenessRules::Word(dead.last.reason);
        if (WorldLog::Active())
        {
            weighed.Add({"corpse_yards", corpseYards});
            weighed.Add({"walk_yards", walkYards});
            weighed.Add({"walked", start.walked});
        }
    }
    else if (dead.gate != AwarenessRules::WalkGate::None)
    {
        if (WorldLog::Active())
        {
            weighed.Add({"gate", GateValue(dead.gate, dead)});
            weighed.Add(healerWait ? WorldLogFormat::Alternative{"grave_yards", graveYards}
                                   : WorldLogFormat::Alternative{"corpse_yards", corpseYards});
            weighed.Add(healerWait ? WorldLogFormat::Alternative{"found", static_cast<float>(dead.healerFound)}
                                   : WorldLogFormat::Alternative{"grave_yards", graveYards});
        }
    }
    else if (WorldLog::Active())
    {
        AwarenessRules::SafePoint const& best = dead.facts.best;
        if (dead.last.act == AwarenessRules::DeadAct::Wait && best.found)
        {
            weighed.Add({"reaching", static_cast<float>(best.answer.reaching)});
            weighed.Add({"top_level", static_cast<float>(best.answer.topLevelDiff)});
            weighed.Add({"nearest_entry",
                         best.answer.nearest ? static_cast<float>(ObjectGuid(best.answer.nearest).GetEntry()) : 0.0f});
        }
        else
        {
            if (!healerWait)
                weighed.Add({"corpse_yards", corpseYards});
            weighed.Add({"grave_yards", graveYards});
            if (healerWait)
            {
                weighed.Add({"searched", dead.healerSearched ? 1.0f : 0.0f});
                weighed.Add({"found", static_cast<float>(dead.healerFound)});
            }
            else
                weighed.Add({"login_seconds", static_cast<float>(GetMSTimeDiffToNow(memo.loginMs) / 1000)});
        }
    }
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Death, WorldTravel::GhostWayWord(now.Way), reason,
                       deadSeconds, weighed, grave ? grave->ID : 0);
}
}  // namespace

// Top of the default start-zone brackets (Playerbots.ZoneBracket.*).
constexpr uint32 START_ZONE_GRAVEYARD_MAX_LEVEL = 12;

bool ReviveFromCorpseAction::Execute(Event event)
{
    // BG ghosts are revived by spirit healer waves; teleporting to a world graveyard removes them from the BG.
    if (bot->InBattleground())
        return false;

    Player* groupLeader = botAI->GetGroupLeader();
    Corpse* corpse = bot->GetCorpse();

    // follow group Leader when group Leader revives
    WorldPacket& p = event.getPacket();
    if (!p.empty() && p.GetOpcode() == CMSG_RECLAIM_CORPSE && groupLeader && !corpse && bot->IsAlive())
    {
        if (ServerFacade::instance().IsDistanceLessThan(AI_VALUE2(float, "distance", "group leader"),
                                                        sPlayerbotAIConfig.FarDistance))
        {
            if (!botAI->HasStrategy("follow", BOT_STATE_NON_COMBAT))
            {
                botAI->TellMasterNoFacing("Welcome back!");
                botAI->ChangeStrategy("+follow,-stay", BOT_STATE_NON_COMBAT);
                return true;
            }
        }
    }

    if (!corpse)
        return false;

    // A ghost's trip decides where it goes: `find corpse` did not judge this tick, so its false is no Rise
    if (botAI->GetTravel().HoldsGhostTrip())
        return false;

    // if (corpse->GetGhostTime() + bot->GetCorpseReclaimDelay(corpse->GetType() == CORPSE_RESURRECTABLE_PVP) >
    // time(nullptr))
    //     return false;

    if (groupLeader)
    {
        if (!GET_PLAYERBOT_AI(groupLeader) && groupLeader->isDead() && groupLeader->GetCorpse() &&
            ServerFacade::instance().IsDistanceLessThan(AI_VALUE2(float, "distance", "group leader"),
                                                        sPlayerbotAIConfig.FarDistance))
            return false;
    }

    // Whether and where to rise is the rule of the dead's (awareness AW8): `find corpse` asks it every tick and
    // returns false only on its Rise, which lets this action, queued below it by `corpse near`, send the reclaim

    LOG_DEBUG("playerbots", "Bot {} {}:{} <{}> revives at body", bot->GetGUID().ToString().c_str(),
              bot->GetTeamId() == TEAM_ALLIANCE ? "A" : "H", bot->GetLevel(), bot->GetName().c_str());

    bot->GetMotionMaster()->Clear();
    bot->StopMoving();

    WorldPacket packet(CMSG_RECLAIM_CORPSE);
    packet << bot->GetGUID();
    bot->GetSession()->HandleReclaimCorpseOpcode(packet);

    return true;
}

bool FindCorpseAction::Execute(Event /*event*/)
{
    if (bot->InBattleground())
        return false;

    // A ghost's trip has the bot ("ghost trip held" steps it); the rule of the dead goes on when it has ended
    if (botAI->GetTravel().HoldsGhostTrip())
        return false;

    Corpse* corpse = bot->GetCorpse();
    if (!corpse && !GhostWithoutCorpse(botAI, bot))
        return false;

    if (corpse && !botAI->KeepsPossessions() && !botAI->HasGameClientMaster() && AI_VALUE(uint32, "death count") >= 5)
    {
        // Upstream's path for a bot that does not keep its possessions: revived and teleported after five deaths
        context->GetValue<uint32>("death count")->Set(0);
        sRandomPlayerbotMgr.Revive(bot);
        return true;
    }

    // The rule of the dead (awareness AW8, INTERFACE.md §3.4) decides; this action carries out the corpse's way
    using AwarenessRules::DeadAct;
    Awareness::DeadMemo const* last = Awareness::LastOfDead(botAI);
    AwarenessRules::DeadStep const before = last ? last->last : AwarenessRules::DeadStep{};
    AwarenessRules::SafePoint const beforeBest = last ? last->facts.best : AwarenessRules::SafePoint{};
    Awareness::DeadMemo const* dead = &Awareness::NextOfDead(botAI, corpse);
    DeadAct const act = dead->last.act;
    if (act == DeadAct::WalkCorpse || act == DeadAct::WalkPoint)
    {
        // The same walk under way goes on while its point stays; a new one starts towards the corpse, the leader or
        // the best point
        bool const toBest = act == DeadAct::WalkPoint && dead->last.reason != AwarenessRules::DeadReason::Leader;
        float const pointMoved =
            toBest ? AwarenessRules::PlanarDistance(beforeBest.x, beforeBest.y, dead->facts.best.x, dead->facts.best.y)
                   : 0.0f;
        Player* leader = botAI->GetGroupLeader();
        WorldObject const* to = nullptr;
        if (act == DeadAct::WalkCorpse)
            to = corpse;
        else if (dead->last.reason == AwarenessRules::DeadReason::Leader)
            to = leader && leader != bot ? leader : nullptr;
        float const x = to ? to->GetPositionX() : dead->facts.best.x;
        float const y = to ? to->GetPositionY() : dead->facts.best.y;
        float const z = to ? to->GetPositionZ() : dead->facts.best.z;
        // AW33b: a walk that came less than WALK_PROGRESS_YARDS nearer its target over the last minute is one that
        // cannot start (walkStalled), also while it goes on
        // A test's ghoststall stands the ghost and takes the walk as under way
        bool moved = !Awareness::WalkStalled(botAI, AwarenessRules::WalkKind::Corpse, x, y);
        AwarenessRules::WalkGate gate = moved ? AwarenessRules::WalkGate::None : AwarenessRules::WalkGate::Stalled;
        std::uint32_t refusedType = 0;
        if (moved && TestConstraints::GhostWalksStand(botAI->testConstraints))
            StopGhost(bot);
        else if (moved && !AwarenessRules::WalkGoesOn(bot->isMoving(), before, dead->last, pointMoved))
        {
            // PB15a: the walk is judged by the way its order goes (Awareness::WalkStalled)
            Movement::PointsArray way;
            // A move refused only because the last order's delay still runs (at most MaxWaitForMove) or repeats it is
            // a walk under way, not a failed one: a teleported or stopped ghost walks once the delay has passed
            if (act == DeadAct::WalkPoint && dead->last.reason == AwarenessRules::DeadReason::Leader && !to)
                moved = false;
            else if (IsWaitingForLastMove(MovementPriority::MOVEMENT_NORMAL) || IsDuplicateMove(x, y, z))
                moved = true;
            else if (!(moved = MoveKeepingPath(to ? to->GetMapId() : bot->GetMapId(), x, y, z, way)))
            {
                // AW50a: why the order was refused, read here at awareness's own call (MoveTo's own tests unchanged)
                gate = bot->IsBeingTeleported() ? AwarenessRules::WalkGate::Teleport
                       : !IsMovingAllowed()     ? AwarenessRules::WalkGate::CannotMove
                                                : AwarenessRules::WalkGate::NoPath;
                if (gate == AwarenessRules::WalkGate::NoPath)
                    refusedType = lastSearch.pathType;
                // AS33 (AS32 fault 6): MoveTo's search reaches only the ground under the corpse; the walk's own path
                // search goes to the corpse or beside it (CorpseNearWay), along the core's path to that exact point.
                // A search that ended at the node limit would end there again: these points lie beside the same corpse
                if (gate == AwarenessRules::WalkGate::NoPath && act == DeadAct::WalkCorpse && to &&
                    !lastSearch.nodeLimit)
                {
                    std::optional<Movement::PointsArray> nearWay;
                    {
                        PerfMonitorScope wayScope(PerfMonitor::IsEnabled()
                                                      ? sPerfMonitor.acquire(PERF_MON_TOTAL, "find corpse near way")
                                                      : nullptr);
                        nearWay = CorpseNearWay(bot, x, y, z);
                    }
                    if (nearWay && !nearWay->empty())
                        moved = MoveTo(to->GetMapId(), nearWay->back().x, nearWay->back().y, nearWay->back().z, false,
                                       false, false, true);
                    if (moved)
                    {
                        gate = AwarenessRules::WalkGate::None;
                        way = std::move(*nearWay);
                    }
                }
            }
            Awareness::NoteWalkWay(botAI, way, x, y);
        }
        if (moved)
        {
            // AW50a: a walk to the corpse or a point starts a row when its step changed or its target moved
            Awareness::WalkStart start;
            float walkYards = 0.0f;
            if (act == DeadAct::WalkCorpse || toBest)
            {
                walkYards = bot->GetExactDist2d(x, y);
                start = Awareness::NoteWalkOrder(botAI, !(before == dead->last), x, y, walkYards);
            }
            LogGhostWay(botAI, bot, corpse, *dead, nullptr, start, walkYards);
            return true;
        }
        if (gate != AwarenessRules::WalkGate::None)
            Awareness::NoteWalkRefused(botAI, gate, refusedType);
        // The walk could not start or stalled: the rule once more, which takes the healer's way (no_path); AW50,
        // Addendum 3: a walk to look from the corpse is the look, and line 8 goes on
        dead = &Awareness::NextOfDeadWalkFailed(botAI);
    }

    switch (dead->last.act)
    {
        case DeadAct::None:
            return false;
        case DeadAct::WalkCorpse:
        case DeadAct::WalkPoint:
            return true;  // a walk the second ask names (line 8 after the look) starts next tick
        case DeadAct::Wait:
            StopGhost(bot);
            LogGhostWay(botAI, bot, corpse, *dead, nullptr, {}, 0.0f, true);
            // AW33b: never past the bound (AwarenessRules::DeadDelayMs)
            botAI->SetNextCheckDelay(AwarenessRules::DeadDelayMs(DEAD_WAIT_RECHECK_MS, dead->facts.ghostSeconds));
            return true;
        case DeadAct::Rise:
            // `revive from corpse` sends the reclaim: `corpse near` (the core's own 39 yd test, as reclaimHere) queues
            // it below this action, and the engine runs it in this tick when this one returns false. A reclaim the
            // core refuses for its delay is sent again on the next tick the rule still says Rise
            StopGhost(bot);
            return false;
        default:
            // The healer's way and the bound: the spirit healer action asks the rule once more with its grave's facts
            // and carries out the step. True also when it did nothing this time: never on to the reclaim at the corpse
            botAI->DoSpecificAction("spirit healer", Event(DEAD_STEP_EVENT, AwarenessRules::Word(dead->last.act)),
                                    true);
            return true;
    }
}

bool FindCorpseAction::isUseful()
{
    if (bot->InBattleground())
        return false;

    return bot->GetCorpse() || GhostWithoutCorpse(botAI, bot);
}

GraveyardStruct const* SpiritHealerAction::GetGrave(bool startZone)
{
    GraveyardStruct const* ClosestGrave = nullptr;
    GraveyardStruct const* NewGrave = nullptr;

    ClosestGrave = sGraveyard->GetClosestGraveyard(bot, bot->GetTeamId());
    GraveyardStruct const* ownGrave = ClosestGrave;

    if (!startZone && ClosestGrave)
        return ClosestGrave;

    if (botAI->HasStrategy("follow", BOT_STATE_NON_COMBAT) && botAI->GetGroupLeader() && botAI->GetGroupLeader() != bot)
    {
        Player* groupLeader = botAI->GetGroupLeader();
        if (groupLeader && groupLeader != bot)
        {
            ClosestGrave = sGraveyard->GetClosestGraveyard(groupLeader, bot->GetTeamId());

            if (ClosestGrave)
                return ClosestGrave;
        }
    }
    else if (startZone && AI_VALUE(uint8, "durability"))
    {
        TravelTarget* travelTarget = AI_VALUE(TravelTarget*, "travel target");

        if (travelTarget->getPosition())
        {
            WorldPosition travelPos = *travelTarget->getPosition();
            if (travelPos.GetMapId() != uint32(-1))
            {
                uint32 areaId = 0;
                uint32 zoneId = 0;
                sMapMgr->GetZoneAndAreaId(bot->GetPhaseMask(), zoneId, areaId, travelPos.GetMapId(),
                                          travelPos.GetPositionX(), travelPos.GetPositionY(), travelPos.GetPositionZ());
                ClosestGrave = sGraveyard->GetClosestGraveyard(
                    travelPos.GetMapId(), travelPos.GetPositionX(), travelPos.GetPositionY(), travelPos.GetPositionZ(),
                    bot->GetTeamId(), areaId, zoneId, bot->getClass() == CLASS_DEATH_KNIGHT);

                if (ClosestGrave)
                    return ClosestGrave;
            }
        }
    }

    if (ownGrave && bot->GetLevel() > START_ZONE_GRAVEYARD_MAX_LEVEL)
        return ownGrave;

    std::vector<uint32> races;

    if (bot->GetTeamId() == TEAM_ALLIANCE)
        races = {RACE_HUMAN, RACE_DWARF, RACE_GNOME, RACE_NIGHTELF, RACE_DRAENEI};
    else
        races = {RACE_ORC, RACE_TROLL, RACE_TAUREN, RACE_UNDEAD_PLAYER, RACE_BLOODELF};

    float graveDistance = -1;

    WorldPosition botPos(bot);

    for (auto race : races)
    {
        for (uint32 cls = 0; cls < MAX_CLASSES; cls++)
        {
            PlayerInfo const* info = sObjectMgr->GetPlayerInfo(race, cls);
            if (!info)
                continue;

            uint32 areaId = 0;
            uint32 zoneId = 0;
            sMapMgr->GetZoneAndAreaId(bot->GetPhaseMask(), zoneId, areaId, info->mapId, info->positionX,
                                      info->positionY, info->positionZ);

            NewGrave = sGraveyard->GetClosestGraveyard(info->mapId, info->positionX, info->positionY, info->positionZ,
                                                       bot->GetTeamId(), areaId, zoneId, cls == CLASS_DEATH_KNIGHT);
            if (!NewGrave)
                continue;

            WorldPosition gravePos(NewGrave->Map, NewGrave->x, NewGrave->y, NewGrave->z);

            float newDist = botPos.fDist(gravePos);

            if (graveDistance < 0 || newDist < graveDistance)
            {
                ClosestGrave = NewGrave;
                graveDistance = newDist;
            }
        }
    }

    return ClosestGrave;
}

namespace
{
// A living spirit healer within range; no line of sight needed ("nearest npcs" requires it and missed healers behind
// a wall or a slope, so ghosts at their grave teleported to it again and again)
class SpiritHealerInRange
{
public:
    SpiritHealerInRange(WorldObject const* origin, float range) : _origin(origin), _range(range) {}

    bool operator()(Creature* creature)
    {
        if (!creature->HasNpcFlag(UNIT_NPC_FLAG_SPIRITHEALER) || !creature->IsAlive() ||
            !_origin->IsWithinDistInMap(creature, _range))
            return false;

        _range = _origin->GetDistance(creature);  // the last match is the nearest
        return true;
    }

private:
    WorldObject const* _origin;
    float _range;
};

Creature* FindSpiritHealer(Player* bot, float range)
{
    Creature* healer = nullptr;
    SpiritHealerInRange check(bot, range);
    Acore::CreatureLastSearcher<SpiritHealerInRange> searcher(bot, healer, check);
    Cell::VisitObjects(bot, searcher, range);
    return healer;
}

// The spirit healer's revive at the grave: free when granted, else what a player pays
// (WorldSession::SendSpiritResurrect), with the death row of a persistent bot (its value the deaths in a row). The
// healer's revive and the bound's (reason wait_ended) share it. AW38a: the row's grave_ground is the ground of the
// grave as the revive leaves the bot (Awareness::GraveGround: 0 quiet, 1 passable, 2 deadly; -1 without a grave)
bool ReviveAtGrave(PlayerbotAI* botAI, Player* bot, AiObjectContext* context, char const* reason, uint32 deathsInRow,
                   int64 deadTime, GraveyardStruct const* grave)
{
    LOG_DEBUG("playerbots", "Bot {} {}:{} <{}> revives at spirit healer ({})", bot->GetGUID().ToString().c_str(),
              bot->GetTeamId() == TEAM_ALLIANCE ? "A" : "H", bot->GetLevel(), bot->GetName(), reason);
    PlayerbotChatHandler ch(bot);
    float const graveGround = grave ? static_cast<float>(Awareness::GraveGround(botAI, grave)) : -1.0f;
    // AW50a: the last refused walk of the death this revive ends (its gate, GateValue; AW50: kept for the death), read
    // before the resurrection, whose rise clears the dead memo (Awareness::OnRise)
    Awareness::DeadMemo const* dead = Awareness::LastOfDead(botAI);
    float const gate =
        botAI->KeepsPossessions() && WorldLog::Active() && dead && dead->lastGate != AwarenessRules::WalkGate::None
            ? GateValue(dead->lastGate, *dead)
            : 0.0f;
    bool const granted = Upkeep::Granted(bot, UpkeepKind::Resurrect);
    bot->ResurrectPlayer(0.5f, !granted);
    if (granted)
        Upkeep::Note(bot, UpkeepKind::Resurrect, "spirit_healer_free");
    else
    {
        bot->DurabilityLossAll(sWorld->getRate(RATE_DURABILITY_LOSS_ON_SPIRIT_RESURRECT) / 100.0f, true);
        if (Aura const* sickness = bot->GetAura(Upkeep::SPELL_RESURRECTION_SICKNESS))
            EventLog::Emit(bot, EventLog::EventType::Sick, "spirit_healer", Upkeep::SPELL_RESURRECTION_SICKNESS,
                           sickness->GetDuration());
    }
    // The death decision row (upkeep §3.14) of a persistent bot: why the spirit healer, not the corpse run
    if (botAI->KeepsPossessions())
    {
        WorldLogFormat::Alternatives weighed;
        if (WorldLog::Active())
        {
            weighed = {{"dead_seconds", static_cast<float>(deadTime)}, {"grave_ground", graveGround}};
            if (gate != 0.0f)
                weighed.Add({"gate", gate});
        }
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Death, "spirit_healer", reason,
                           static_cast<float>(deathsInRow), weighed);
    }
    RpgMemos& memo = botAI->rpgMemos;  // the next death starts fresh (WU33a), its first healer search too
    memo.ghostRowWay = 0;
    memo.ghostRowReason = 0;
    memo.ghostRowTs = 0;
    memo.ghostRowDeath = 0;
    memo.ghostHealerTs = 0;
    bot->SpawnCorpseBones();
    context->GetValue<Unit*>("current target")->Set(nullptr);
    bot->SetTarget();
    botAI->TellMaster(PlayerbotTextMgr::instance().GetBotTextOrDefault("hello", "Hello", {}));

    // Upstream's reset of its own count (no rule of ours reads it for a bot that keeps its possessions)
    if (context->GetValue<uint32>("death count")->Get() > 20)
        context->GetValue<uint32>("death count")->Set(0);

    return true;
}
}  // namespace

bool SpiritHealerAction::Execute(Event event)
{
    // GetGrave() picks world graveyards; teleporting there from a BG removes the bot from it.
    if (bot->InBattleground())
        return false;

    Corpse* corpse = bot->GetCorpse();
    if (!corpse && !GhostWithoutCorpse(botAI, bot))
    {
        botAI->TellError("I am not a spirit");
        return false;
    }

    // A real player's order: this death takes the healer's way, which `find corpse` carries on from its next tick
    if (event.GetSource() != DEAD_STEP_EVENT)
    {
        Awareness::ChooseHealer(botAI);
        return true;
    }

    // The rule of the dead (awareness AW9) named a step of the healer's way or of the bound; this action finds the
    // grave's facts, asks the rule once more with them and carries out its step. It decides nothing itself
    Awareness::DeadMemo const* dead = Awareness::LastOfDead(botAI);
    if (!dead || !dead->lastMs)
        return false;

    // A persistent ghost's grave is the rule's (Awareness::GraveOf, AW38a): the game's, the one nearest to where it
    // stands, where the release sent it (WU34), and past the bound one whose ground it survives; a bot that does not
    // keep its possessions keeps upstream's choice by its travel target or a starting zone
    bool const keeps = botAI->KeepsPossessions();
    int64 const deadTime = corpse ? DeadSeconds(botAI, corpse) : 0;
    GraveyardStruct const* grave = keeps ? Awareness::GraveOf(botAI)
                                         : GetGrave(AI_VALUE(uint32, "death count") > 10 || deadTime > 15 * MINUTE ||
                                                    AI_VALUE(uint8, "durability") < 10);
    Awareness::GraveFacts facts;
    facts.known = grave != nullptr;
    WorldPosition const gravePos = grave ? WorldPosition(grave->Map, grave->x, grave->y, grave->z) : WorldPosition();
    if (grave)
    {
        facts.atGrave =
            grave->Map == bot->GetMapId() && bot->GetDistance2d(grave->x, grave->y) < sPlayerbotAIConfig.SightDistance;
        // AW33b: the revive happens at the grave's point; the first tick there searches again, so a healer seen from
        // afar is found on arrival
        facts.atGravePoint =
            facts.atGrave && AwarenessRules::GraveSearchCounts(bot->GetExactDist2d(grave->x, grave->y));
        RpgMemos& memo = botAI->rpgMemos;
        if (facts.atGrave && ((facts.atGravePoint && !dead->healerSearched) ||
                              WorldTravel::RetryDue(memo.ghostHealerTs != 0, GetMSTimeDiffToNow(memo.ghostHealerTs),
                                                    WorldTravel::GHOST_HEALER_RETRY_MS)))
        {
            memo.ghostHealerTs = getMSTime();
            facts.looked = true;
            facts.healerInRange = FindSpiritHealer(bot, sPlayerbotAIConfig.SightDistance) != nullptr;
            // AW30b: a search that finds none counts for the grave only near its point (the healer stands there)
            facts.searched = AwarenessRules::GraveSearchCounts(bot->GetExactDist2d(grave->x, grave->y));
            if (!facts.healerInRange)
                LOG_DEBUG("playerbots", "Bot {} <{}>: no spirit healer within {} yd at graveyard {} (map {})",
                          bot->GetGUID().ToString().c_str(), bot->GetName(), sPlayerbotAIConfig.SightDistance,
                          grave->ID, grave->Map);
        }
    }
    dead = &Awareness::NextOfDeadAtGrave(botAI, facts);

    using AwarenessRules::DeadAct;
    // The walk to the grave's point. A move refused only because the last order's delay still runs or repeats it is a
    // walk under way; so is one under a test's ghoststall, which stands the ghost
    auto const walkToGrave = [&]
    {
        if (TestConstraints::GhostWalksStand(botAI->testConstraints))
        {
            StopGhost(bot);
            return true;
        }
        if (IsWaitingForLastMove(MovementPriority::MOVEMENT_NORMAL) || IsDuplicateMove(grave->x, grave->y, grave->z))
            return true;
        if (bot->IsWithinLOS(grave->x, grave->y, grave->z))
            return MoveNear(grave->Map, grave->x, grave->y, grave->z, 0.0);
        Movement::PointsArray way;
        bool const ordered = MoveKeepingPath(grave->Map, grave->x, grave->y, grave->z, way);
        Awareness::NoteWalkWay(botAI, way, grave->x, grave->y);
        return ordered;
    };
    if (dead->last.act == DeadAct::WalkGrave && grave)
    {
        // AW33b: a walk that came less than WALK_PROGRESS_YARDS nearer the grave over the last minute is one that
        // cannot start (walkStalled)
        if (!Awareness::WalkStalled(botAI, AwarenessRules::WalkKind::Grave, grave->x, grave->y) && walkToGrave())
        {
            LogGhostWay(botAI, bot, corpse, *dead, grave);
            return true;
        }
        // The walk could not start or stalled: the rule once more, which names the teleport or, seen, the wait
        facts.walkFailed = true;
        facts.seen = sRandomPlayerbotMgr.IsTeleportSeen(bot, gravePos);
        dead = &Awareness::NextOfDeadAtGrave(botAI, facts);
    }
    // AW50: the bound's teleport taken before the bound where no way is left waits while a real player would see it
    if (dead->last.act == DeadAct::TeleportGrave && dead->last.reason == AwarenessRules::DeadReason::NoWay && grave &&
        !facts.seen)
    {
        facts.seen = sRandomPlayerbotMgr.IsTeleportSeen(bot, gravePos);
        if (facts.seen)
            dead = &Awareness::NextOfDeadAtGrave(botAI, facts);
    }

    LogGhostWay(botAI, bot, corpse, *dead, grave);
    uint32 const row = dead->facts.deathsInRow;
    switch (dead->last.act)
    {
        case DeadAct::WaitGrave:
            // The wait for a healer is at the grave's own point (AW33b: the rule's atGravePoint walks a ghost in
            // sight of the grave on to the point, which replaced the walk of the rest of the way here)
            StopGhost(bot);
            return true;
        case DeadAct::HealerRevive:
            return ReviveAtGrave(botAI, bot, context,
                                 AwarenessRules::Word(AwarenessRules::HealerCause(dead->last, dead->healerReason)), row,
                                 deadTime, grave);
        case DeadAct::ReviveGrave:
        case DeadAct::ReviveHere:
        {
            // The bound's revive at the grave without a healer in range, or where the ghost stands without a grave;
            // its word wait_ended, or (AW50) no_way where it was taken before the bound
            char const* const why = AwarenessRules::Word(dead->last.reason);
            EventLog::Honesty(bot, EventLog::HonestyKind::Resurrect, why,
                              dead->last.act == DeadAct::ReviveGrave && grave ? grave->ID : 0);
            return ReviveAtGrave(botAI, bot, context, why, row, deadTime,
                                 dead->last.act == DeadAct::ReviveGrave ? grave : nullptr);
        }
        case DeadAct::TeleportGrave:
        {
            if (!grave)
                return false;
            bot->RemoveAurasWithInterruptFlags(AURA_INTERRUPT_FLAG_TELEPORTED | AURA_INTERRUPT_FLAG_CHANGE_MAP);
            bool const teleported = bot->TeleportTo(grave->Map, grave->x, grave->y, grave->z, 0.f);
            EventLog::Honesty(bot, EventLog::HonestyKind::Teleport, "spirit_healer_fallback", grave->Map);
            return teleported;
        }
        default:
            return false;  // a step of the corpse's way: `find corpse` carries it out
    }
}

bool SpiritHealerAction::isUseful() { return bot->HasPlayerFlag(PLAYER_FLAGS_GHOST); }

// AS15 (AS.30, AS.56 to AS.58; INTERFACE.md §19.5): the bot rests where it is. The tick is held so the order pauses
// and resumes unchanged; a sick bot is not held (upkeep's sickness rule rests it)
bool RecoverAction::Execute(Event event)
{
    AwarenessRules::RecoverFacts facts;
    if (!Awareness::RecoverFactsOf(botAI, facts) || !AwarenessRules::Recovering(facts))
    {
        _tracedWord = nullptr;
        return false;
    }
    bool const hold = !facts.sick;
    // A creature near: the layer's stay is active and steps the bot out of reach; the bot stands meanwhile
    if (Steering::Active(botAI))
    {
        if (bot->getStandState() != UNIT_STAND_STATE_STAND)
            bot->SetStandState(UNIT_STAND_STATE_STAND);
        Trace("layer_stay");
        return hold;
    }
    // AW41, AS.57: a sick bot has the same recovery and the same end of it; past that end the layer's stay keeps it
    // from a creature that comes near, and upkeep's sickness rule rests it
    if (AwarenessRules::RecoveryOver(facts))
    {
        Trace("over");
        return false;
    }
    // AS.6: while the core's combat flag is up (the reset's gap) it waits standing, without a meal
    if (bot->IsInCombat())
    {
        Trace("combat");
        return hold;
    }
    // Mounted it can neither eat nor drink
    if (bot->IsMounted())
    {
        bot->RemoveAurasByType(SPELL_AURA_MOUNTED);
        Trace("mounted");
        return hold;
    }
    if (bot->isMoving() && !Steering::Refuses(botAI))
    {
        bot->GetMotionMaster()->Clear();
        bot->StopMoving();
    }
    // Needs and errands' meals (AS.57: RestToFullAction's step, a drink before food), then it sits
    Trace(RestToFullAction::Meal(botAI, bot, event, ItemUse::Caller::Recover) ? "meal" : "meal_none");
    if (bot->getStandState() == UNIT_STAND_STATE_STAND)
        bot->SetStandState(UNIT_STAND_STATE_SIT);
    return hold;
}

// AU25: a casttrace bot writes the branch its recover tick ended in, once per change, as the rest trace's row
// `rest_hold recover:<word>` (RestToFullAction::NoteHold, so one row per word a rest); any other bot reads one bit
void RecoverAction::Trace(char const* word)
{
    if (!TestConstraints::RecoverTraced(botAI->testConstraints) || _tracedWord == word)
        return;
    _tracedWord = word;
    RestToFullAction::NoteHold(botAI, bot, "recover:", word);
}

bool RecoverAction::isUseful() { return bot->IsAlive(); }

bool WayDangerAction::Execute(Event /*event*/)
{
    Awareness::JudgeTripWay(botAI);
    return true;
}

bool LeaveDangerAction::Execute(Event /*event*/)
{
    Awareness::Store const* const store = botAI->awareness.get();
    if (store && store->leaveDue)
    {
        Awareness::JudgeLeave(botAI);
        // World PvP WP61: a rise near a player the bot keeps away from begins its way off, which follows from the next
        // tick
        if (!store->leaving.active)
            WorldPvp::LeaveRise(botAI);
        // The tick goes on: `recover` and, for a sick bot, the sickness rule's end of its status follow at once
        return false;
    }
    // World PvP WP68: no leaving under way, so the bot judges the place it is at
    return ((store && store->leaving.active) || WorldPvp::GiveUpPlace(botAI)) && Step();
}

namespace
{
// The hearthstone's spell (NewRpgBaseAction.cpp's HEARTHSTONE_CAST_SPELL)
constexpr uint32 LEAVE_HEARTH_SPELL = 8690;
static_assert(AwarenessRules::LEAVE_ARRIVED_YARDS == GoTo::ARRIVED_YARDS, "the leave walk's arrival is the follower's");

// AW55 (AW46's cause B): a try of the stone now would only be refused: another cast runs, or the global cooldown the
// stone's own start category shares (the core's SPELL_FAILED_NOT_READY; a druid's Rejuvenation just cast)
bool HearthCastBlocked(Player* bot)
{
    if (bot->IsNonMeleeSpellCast(false))
        return true;
    SpellInfo const* const stone = sSpellMgr->GetSpellInfo(LEAVE_HEARTH_SPELL);
    return stone && stone->StartRecoveryCategory && bot->GetSpellHistory()->HasGlobalCooldown(stone);
}

// AW55 (AW46's cause B, unknown why the step ran twice in one millisecond): one line per try or hold of the stone, with
// the scheduler's view of this update: a chain pass (the action ran in this same millisecond before) or a wake, the
// last check's cause and events, the stone's global cooldown left and whether another cast runs
void LogHearthTry(PlayerbotAI* botAI, Player* bot, Action const* self, char const* what, uint32 tries)
{
    uint32 const nowMs = getMSTime();
    Action* const last = botAI->LastRan();
    bool const chain = last == self && botAI->LastRanMs() == nowMs;
    SpellInfo const* const stone = sSpellMgr->GetSpellInfo(LEAVE_HEARTH_SPELL);
    uint32 const gcdMs =
        stone && stone->StartRecoveryCategory ? bot->GetSpellHistory()->GetRemainingGlobalCooldown(stone) : 0;
    LOG_INFO("playerbots",
             "AW leave stone {}: {} at {} ms, {} (last ran {} at {} ms), check by {}{}, gcd {} ms left {}, casting {}, "
             "tries {}",
             bot->GetName(), what, nowMs, chain ? "chain pass" : "wake", last ? last->getName() : std::string("none"),
             botAI->LastRanMs(), BotEvents::CauseName(botAI->LastCause()),
             botAI->LastCause() == BotEvents::Cause::Event ? " (" + BotEvents::Names(botAI->LastWokenBy()) + ")"
                                                           : std::string(),
             gcdMs, stone && bot->GetSpellHistory()->HasGlobalCooldown(stone) ? "on" : "off",
             bot->IsNonMeleeSpellCast(false) ? "yes" : "no", tries);
}
}  // namespace

void LeaveDangerAction::NextWalk()
{
    Awareness::Leaving& leaving = botAI->awareness->leaving;
    bool const arrived = bot->GetMapId() == leaving.placeMap &&
                         AwarenessRules::PlanarDistance(leaving.placeX, leaving.placeY, bot->GetPositionX(),
                                                        bot->GetPositionY()) <= AwarenessRules::LEAVE_ARRIVED_YARDS;
    leaving.walksFailed += arrived ? 0 : 1;
    leaving.walkedBefore = true;
    leaving.beforeX = leaving.placeX;
    leaving.beforeY = leaving.placeY;
    leaving.walkBegun = false;
    leaving.placeFound = false;
    leaving.searched = leaving.walksFailed >= AwarenessRules::LEAVE_PLAYER_WALKS_FAILED;
    leaving.lastAct = AwarenessRules::LeaveAct::Yield;
}

bool LeaveDangerAction::Step()
{
    Awareness::Store* const store = botAI->awareness.get();
    if (!store || !store->leaving.active || !bot->IsAlive())
        return false;
    Awareness::Leaving& leaving = store->leaving;
    bool const fromPlayer = leaving.cause == AwarenessRules::LeaveCause::Player;
    bool const walks = Awareness::LeaveWalks(botAI);
    // Something else took the bot on its way (a call to join): it goes elsewhere as it is
    bool const goesOn = fromPlayer && !walks && StatusEnd::SetsOut(botAI->rpgInfo.GetStatus());
    if (fromPlayer && leaving.walkBegun && !walks && !goesOn)
        NextWalk();
    uint8 const level = static_cast<uint8>(std::min<uint32>(bot->GetLevel(), 255));
    TeamId const side = bot->GetTeamId();
    Awareness::FindLeavePlace(botAI);

    AwarenessRules::LeaveStepFacts facts;
    facts.ground = Awareness::GroundAt(bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(),
                                       level, side);
    facts.cause = leaving.cause;
    facts.shortened = TestConstraints::GiveUpShortened(botAI->testConstraints);
    facts.clear = fromPlayer && WorldPvp::LeavingClear(botAI);
    facts.sinceRiseSeconds = GetMSTimeDiffToNow(leaving.startMs) / IN_MILLISECONDS;
    facts.otherMap = bot->GetMapId() != leaving.originMap;
    facts.riseYards =
        AwarenessRules::PlanarDistance(leaving.originX, leaving.originY, bot->GetPositionX(), bot->GetPositionY());
    facts.hearthReady = TestConstraints::HearthAllowed(botAI->testConstraints) &&
                        bot->HasItemCount(StartingHistory::ITEM_HEARTHSTONE, 1, false) &&
                        !bot->GetSpellHistory()->HasCooldown(LEAVE_HEARTH_SPELL) && !bot->IsInCombat() &&
                        Awareness::GroundAt(bot->m_homebindMapId, bot->m_homebindX, bot->m_homebindY, bot->m_homebindZ,
                                            level, side) != DangerRules::Ground::Deadly;
    facts.castBlocked = HearthCastBlocked(bot);
    facts.hearthCasts = leaving.hearthTries;
    AwarenessRules::RecoverFacts recover;
    bool const known = Awareness::RecoverFactsOf(botAI, recover);
    facts.recovering = known && AwarenessRules::Recovering(recover);
    // AS15 (AS.30): the leave begins once the layer, while the bot recovers, reports that it cannot hold the keep-outs
    SteeringRules::Report const* report = Steering::Read(botAI);
    facts.cannotHold =
        Steering::Active(botAI) && report &&
        (report->state == SteeringRules::State::Blocked || report->state == SteeringRules::State::NoProgress);
    facts.placeKnown = leaving.placeFound;
    facts.walkFailed = leaving.walkBegun && botAI->rpgInfo.GetStatus() != RPG_TRAVEL;
    // AW55 (AW46's cause A): the walk ended at its place, which lies LEAVE_AWAY_YARDS or more from the rise
    facts.walkArrived = facts.walkFailed && bot->GetMapId() == leaving.placeMap &&
                        AwarenessRules::PlanarDistance(leaving.placeX, leaving.placeY, bot->GetPositionX(),
                                                       bot->GetPositionY()) <= AwarenessRules::LEAVE_ARRIVED_YARDS;
    facts.waitSeconds = leaving.waitStartMs ? GetMSTimeDiffToNow(leaving.waitStartMs) / IN_MILLISECONDS : 0;
    facts.taken = botAI->HasGameClientMaster() || bot->InBattleground() || goesOn ||
                  (fromPlayer && !WorldPvp::PicksItsPlaces(botAI));
    AwarenessRules::LeaveAnswer const answer = AwarenessRules::LeaveStep(facts);

    // One row per change of step and one at the end; the value is the leaving's age (the rise's), the alternatives the
    // ground where the bot stands (0 quiet, 1 passable, 2 deadly), its yards from the origin and the stone's begun
    // casts
    WorldLogFormat::Alternatives const where = {{"ground", static_cast<float>(facts.ground)},
                                                {"rise_yd", facts.riseYards},
                                                {"casts", static_cast<float>(leaving.hearthTries)}};
    float const since = static_cast<float>(facts.sinceRiseSeconds);
    if (answer.act == AwarenessRules::LeaveAct::Done)
    {
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Leave, "done", AwarenessRules::LeaveEndWord(answer.end),
                           since, where);
        // AS33 (AS32 fault 4): the walk goes on to its place after the done (ASL1); a death on it still drops it
        store->leaveTrip = Awareness::LeaveWalks(botAI) ? botAI->GetTravel().Trip()->tripId : 0;
        Awareness::EndLeaving(botAI);
        return false;
    }
    // A begun cast of the stone runs out (or is broken) before any other step
    if (leaving.lastAct == AwarenessRules::LeaveAct::Hearth && bot->IsNonMeleeSpellCast(false))
        return true;
    bool const changed = answer.act != leaving.lastAct;
    leaving.lastAct = answer.act;
    switch (answer.act)
    {
        case AwarenessRules::LeaveAct::Hearth:
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Leave, "hearth", "deadly", since, where);
            LogHearthTry(botAI, bot, this, "try", leaving.hearthTries);
            // A try is counted whether the core begins the cast or not, so a refused stone cannot hold the bot; one
            // that would meet the cooldown or another cast is not tried (Hold), so only another refusal counts
            ++leaving.hearthTries;
            botAI->DoSpecificAction("hearthstone", Event(), true);
            return true;
        case AwarenessRules::LeaveAct::Walk:
            if (leaving.walkBegun)
                return false;  // the trip is held: the follower walks it
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Leave, "walk", "node", since, where);
            leaving.walkBegun = true;
            RpgStatus::Start(
                botAI,
                RpgStatus::TripTo(WorldPosition(leaving.placeMap, leaving.placeX, leaving.placeY, leaving.placeZ)),
                "leave");
            return true;
        case AwarenessRules::LeaveAct::Wait:
        {
            if (changed)
                WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Leave, "wait",
                                   leaving.walkBegun || leaving.walksFailed ? "walk_failed" : "no_place", since, where);
            if (!leaving.waitStartMs)
                leaving.waitStartMs = std::max<uint32>(getMSTime(), 1);
            // At a clear point (recover's move); where the search finds none the bot waits where it is
            AwarenessRules::PointAnswer const own =
                AwarenessRules::JudgePoint(Awareness::Look(botAI), bot->GetPositionX(), bot->GetPositionY());
            if (!own.clear)
            {
                AwarenessRules::SafePoint const safe =
                    Awareness::FindSafePoint(botAI, *bot, AwarenessRules::RISE_YARDS);
                if (safe.found && safe.clear && !IsWaitingForLastMove(MovementPriority::MOVEMENT_NORMAL) &&
                    !IsDuplicateMove(safe.x, safe.y, safe.z))
                    MoveTo(bot->GetMapId(), safe.x, safe.y, safe.z, false, false);
            }
            return true;
        }
        case AwarenessRules::LeaveAct::Hold:
            // AW55: the stone is due but would be refused now; the tick is held, no try counted, no row
            LogHearthTry(botAI, bot, this, "hold", leaving.hearthTries);
            return true;
        default:
            return false;  // Yield: `recover` moves the bot to a clear point and feeds it
    }
}
