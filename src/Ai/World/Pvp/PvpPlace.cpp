/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PvpPlace.h"

#include <memory>
#include <string>
#include <vector>

#include "Awareness.h"
#include "AwarenessRules.h"
#include "BotTravel.h"
#include "Chat.h"
#include "CombatManager.h"
#include "FailedAttemptRules.h"
#include "Group.h"
#include "HeldTrip.h"
#include "Log.h"
#include "NewRpgAction.h"
#include "NewRpgInfo.h"
#include "NewRpgStatusEnd.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PvpCover.h"
#include "PvpFlag.h"
#include "PvpThreat.h"
#include "PvpThreatRules.h"
#include "Spell.h"
#include "StatusEndRules.h"
#include "Steering.h"
#include "StringFormat.h"
#include "TestConstraints.h"
#include "ThreatWalkRules.h"
#include "Timer.h"
#include "Upkeep.h"
#include "WorldLog.h"
#include "WorldPvp.h"

namespace WorldPvp
{
namespace
{
static_assert(PLACE_SHORT == SteeringRules::THREAT_PATIENCE_SHORT && PLACE_SHORT == AwarenessRules::LEAVE_PLAYER_SHORT,
              "shortgiveup shortens them alike");
static_assert(PLACE_COVERED_MS < SteeringRules::THREAT_PATIENCE_MS, "a bot judges its place before it goes past");
static_assert(FailedAttempts::AREA_YARDS == AwarenessRules::LEAVE_AWAY_YARDS, "the bot leaves the ground it gives up");

// The Status row's word of a place given up
constexpr char const* STATUS_WORD = "player";

PlaceMemo& MemoOf(PlayerbotAI* botAI)
{
    if (!botAI->pvpPlace)
        botAI->pvpPlace = std::make_unique<PlaceMemo>();
    return *botAI->pvpPlace;
}

// Whether the bot could leave now, whatever the reason: it stands on its own feet in the open world, its own master or
// the leader of its group, and no other rule moves it
bool MayLeave(PlayerbotAI* botAI, Player* bot)
{
    if (!bot->IsAlive() || !bot->IsInWorld() || bot->IsInCombat() || bot->IsInFlight() || bot->GetTransport() ||
        bot->GetVehicle() || !bot->GetCombatManager().GetPvPCombatRefs().empty())
        return false;
    // A cast with a time of its own (the hearthstone) runs out first
    if (bot->GetCurrentSpell(CURRENT_GENERIC_SPELL) || bot->HasAura(Upkeep::SPELL_RESURRECTION_SICKNESS))
        return false;
    Group const* const group = bot->GetGroup();
    if (group && group->GetLeaderGUID() != bot->GetGUID())
        return false;
    return !Awareness::Leaves(botAI) && !Awareness::Fleeing(botAI) && !NewRpgTravelAction::AtTransport(botAI) &&
           KeepsAway(botAI);
}

struct PlaceLook
{
    PlaceWhy why = PlaceWhy::None;
    uint32 ms = 0;  // how long the reason has held
    CoveredWork work;
};

PlaceLook LookAtPlace(PlayerbotAI* botAI, Player* bot, PlaceMemo const& memo, uint32 nowMs)
{
    PlaceLook look;
    if (!MayGiveUp(memo, nowMs) || !MayLeave(botAI, bot))
        return look;
    PlaceFacts facts;
    facts.flagged = bot->IsPvP();
    facts.left = LeftFight(memo, nowMs);
    facts.shortened = TestConstraints::GiveUpShortened(botAI->testConstraints);
    if (botAI->pvpThreats && botAI->pvpThreats->count)
    {
        // The look keeps the stay of a threat unbroken for a bot that does nothing which asks for one
        if (facts.flagged)
            LookForThreats(botAI);
        facts.threatMs = LongestStayMs(*botAI->pvpThreats, nowMs);
        look.work = WorkUnderCover(botAI);
        facts.coveredMs = look.work.ms;
        facts.passes = facts.coveredMs && Steering::HeldByThreat(botAI, false);
    }
    look.why = WhyGivesUp(facts);
    look.ms = look.why == PlaceWhy::Driven ? facts.threatMs : look.why == PlaceWhy::Covered ? facts.coveredMs : 0;
    return look;
}

void Row(Player* bot, char const* choice, char const* reason, PlaceLook const& look, bool flagged, uint32 tripId)
{
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Leave, choice, reason,
                       static_cast<float>(look.ms / IN_MILLISECONDS),
                       {{Word(look.why), 1.0f}, {"flag", flagged ? 1.0f : 0.0f}}, tripId);
}
}  // namespace

void NoteLeavesFight(PlayerbotAI* botAI)
{
    Player const* const bot = botAI->GetBot();
    PlaceMemo& memo = MemoOf(botAI);
    memo.fightKnown = true;
    memo.fightMap = bot->GetMapId();
    memo.fight = {bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
}

void NoteFightOver(PlayerbotAI* botAI, bool left)
{
    // One that died left nothing: its ghost and its rise have their own rules
    if (left && botAI->GetBot()->IsAlive())
        MemoOf(botAI).leftMs = CoverStamp(getMSTime());
    else if (botAI->pvpPlace)
        botAI->pvpPlace->leftMs = 0;
}

bool PlaceDue(PlayerbotAI* botAI)
{
    uint32 const nowMs = getMSTime();
    bool const left = botAI->pvpPlace && LeftFight(*botAI->pvpPlace, nowMs);
    if (!left && !(botAI->pvpThreats && botAI->pvpThreats->count))
        return false;
    Player* const bot = botAI->GetBot();
    PlaceMemo& memo = MemoOf(botAI);
    return bot && PlaceLookDue(memo, nowMs) && LookAtPlace(botAI, bot, memo, nowMs).why != PlaceWhy::None;
}

bool GiveUpPlace(PlayerbotAI* botAI)
{
    Player* const bot = botAI->GetBot();
    uint32 const nowMs = getMSTime();
    PlaceMemo& memo = MemoOf(botAI);
    PlaceLook const look = LookAtPlace(botAI, bot, memo, nowMs);
    if (look.why == PlaceWhy::None)
        return false;

    // Where the fight was, where the bot was to work, else where it stands
    FailedAttempts::Failure failure;
    failure.spot = {bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    failure.goal = failure.spot;
    if (look.why == PlaceWhy::Left && memo.fightKnown && memo.fightMap == bot->GetMapId())
        failure.goal = {memo.fightMap, memo.fight.x, memo.fight.y, memo.fight.z};
    else if (look.why == PlaceWhy::Covered && look.work.place)
        failure.goal = {bot->GetMapId(), look.work.place->x, look.work.place->y, look.work.place->z};

    bool const flagged = bot->IsPvP();
    HeldTrip const* const trip = botAI->GetTravel().Trip();
    uint32 const tripId = trip ? trip->tripId : 0;
    if (StaysHere(flagged, flagged || Planner::HasElsewhere(botAI, failure.goal)))
    {
        memo.stayMs = CoverStamp(nowMs);
        Row(bot, "stay", "nowhere", look, flagged, tripId);
        return false;
    }
    memo.gaveUpMs = CoverStamp(nowMs);
    memo.leftMs = 0;
    memo.stayMs = 0;
    memo.clear = {};
    // Before the status ends, so that whatever is picked next reads the entry
    botAI->GetTravel().NoteFailure(FailedAttempts::AREA_CAUSE, failure, tripId);
    Row(bot, "leave", AwarenessRules::LeaveWord(AwarenessRules::LeaveCause::Player), look, flagged, tripId);
    RpgStatus::Start(botAI, NewRpgInfo::Rest{}, STATUS_WORD, StatusEnd::Outcome::Danger, {.here = true});
    Awareness::BeginPlayerLeaving(botAI, failure.goal.MapId, failure.goal.X, failure.goal.Y);
    // A plan made before knows nothing of the entry
    Planner::SituationChanged(botAI);
    return true;
}

bool LeavingClear(PlayerbotAI* botAI)
{
    Player* const bot = botAI->GetBot();
    uint32 const nowMs = getMSTime();
    if (bot->IsPvP())
        return ClearLongEnough(
            MemoOf(botAI).clear, nowMs,
            [&]() { return !bot->GetCombatManager().GetPvPCombatRefs().empty() || EnemyPlayerNear(botAI, bot); });
    LookForThreats(botAI);
    return !botAI->pvpThreats || !ThreatInPicture(*botAI->pvpThreats, nowMs);
}

bool HandlePlaceCommand(ChatHandler* handler, PlayerbotAI* botAI, std::string_view rest)
{
    while (!rest.empty() && rest.back() == ' ')
        rest.remove_suffix(1);
    bool const check = rest == "expect=elsewhere";
    if (!check && !rest.empty())
    {
        handler->SendErrorMessage("Usage: .playerbots fight place <bot> [expect=elsewhere]");
        return false;
    }
    std::vector<WorldTravel::SightPoint> const areas =
        FailedAttempts::LiveAreas(botAI->GetTravel().Failures(), getMSTime());
    Planner::PlanPlaces const plan = Planner::PlacesWithin(botAI, areas);
    std::string line = Acore::StringFormat("{} grounds given up, the plan's places {}, {} of them within one",
                                           areas.size(), plan.places, plan.within);
    if (check)
    {
        bool const ok = !areas.empty() && plan.places && !plan.within;
        line = Acore::StringFormat("FIXTURE check {}: {}, {}", botAI->GetBot()->GetName(), ok ? "ok" : "gap", line);
        LOG_INFO("playerbots", "{}", line);
    }
    else
        line = Acore::StringFormat("FIGHT place: {} {}", botAI->GetBot()->GetName(), line);
    handler->SendSysMessage(line);
    return true;
}
}  // namespace WorldPvp
