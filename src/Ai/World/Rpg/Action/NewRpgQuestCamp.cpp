/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Camp groups in the quest executor (groups-guilds WS.40-WS.42): the camp trigger, a party stop's mates and the step
// to them, and awareness's judgement of a target with the danger entry it writes. Split from NewRpgQuestExec.cpp

#include "NewRpgQuestCamp.h"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <optional>
#include <string_view>
#include <variant>
#include <vector>

#include "Awareness.h"
#include "AwarenessRules.h"
#include "BotTravel.h"
#include "Creature.h"
#include "DungeonAsk.h"
#include "EliteQuestRules.h"
#include "EventLog.h"
#include "GoalInterface.h"
#include "Group.h"
#include "HeldTrip.h"
#include "NewRpgAction.h"
#include "NewRpgInfo.h"
#include "NewRpgStatusEnd.h"
#include "ObjectAccessor.h"
#include "PlannerBotState.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "QuestGroupConfig.h"
#include "QuestGroupRules.h"
#include "QuestTakeRules.h"
#include "Steering.h"
#include "Timer.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"

using NewRpgInternal::CampTrigger;
using NewRpgInternal::QUEST_SCAN_YARDS;

namespace
{
// A quest_exec decision row (world-log.md): ref is the quest
void Trace(Player* bot, std::string_view choice, std::string_view reason, float value, uint32 questId,
           WorldLogFormat::Alternatives const& alternatives = {})
{
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestExec, choice, reason, value, alternatives, questId);
    // A transition of the executor: its next step in the same check when this one took no time (questing WQ55)
    if (PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot))
        botAI->ChainOn();
}

// Groups and guilds WS13c: whether the other bot's running quest order seeks the creature kind (its published need:
// the order's seeks, kills and drops alike). The other is on the bot's map, so its map thread is the bot's
bool SeeksKind(Player* other, uint32 entry)
{
    PlayerbotAI* ai = GET_PLAYERBOT_AI(other);
    auto const* doing = ai ? std::get_if<NewRpgInfo::DoQuest>(&ai->rpgInfo.data) : nullptr;
    if (!doing || !doing->order)
        return false;
    for (Planner::QuestOrderSeek const& seek : doing->order->seeks)
        if (!seek.object && seek.entry == entry)
            return true;
    return false;
}
}  // namespace

namespace NewRpgInternal
{
namespace
{
// The camp trigger's search: of `first` and the players the bot sees, the one on its map within CampYards of `at` that
// `seeks` (the cause's test of the other's order), the best fit with the bot's party (WS17d), then the nearest, then
// the lower guid; one search a look at most (`lookMs`, the scan's QUEST_SCAN_MS); the board's Ask holds the free
// test, the interlude refusal and the pair limit
template <typename Seeks>
void CampAsk(PlayerbotAI* botAI, Player* bot, WorldObject const* at, Player* first, Seeks const& seeks,
             QuestGroupBoard::Trigger cause, uint32& lookMs)
{
    uint32 const now = getMSTime();
    if ((lookMs && getMSTimeDiff(lookMs, now) < QUEST_SCAN_MS) || !QuestGroupBoard::MayForm(botAI))
        return;
    lookMs = now ? now : 1;
    float const reach = static_cast<float>(QuestGroupConfigStorage().CampYards);
    auto const fits = [bot, at, reach, &seeks](Player* other)
    {
        return other && other != bot && other->IsInWorld() && other->GetMap() == bot->GetMap() &&
               other->GetDistance(at) <= reach && seeks(other);
    };
    // WS17d (WS.51): the best fit with the bot's party among those in reach, then the nearest, then the lower guid; the
    // tapper has no first place. Each candidate's seat is a Player read, O(the bots in reach)
    namespace Rules = Planner::QuestGroupRules;
    std::vector<Rules::Seat> mine{DungeonAsk::SeatOf(bot)};
    if (Group* group = bot->GetGroup())
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
            if (Player* member = ref->GetSource(); member && member != bot)
                mine.push_back(DungeonAsk::SeatSeenBy(member, bot));  // a member on another map: its class
    Player* partner = nullptr;
    Rules::Partner best;
    auto const consider = [&](Player* other)
    {
        if (!fits(other))
            return;
        Rules::Partner const candidate{Rules::Fit(DungeonAsk::SeatOf(other), mine, QuestGroupConfigStorage()),
                                       other->GetDistance(at), other->GetGUID().GetRawValue()};
        if (!partner || Rules::BetterPartner(candidate, best))
        {
            partner = other;
            best = candidate;
        }
    };
    consider(first);
    for (ObjectGuid const& guid : botAI->GetAiObjectContext()->GetValue<GuidVector>("nearest friendly players")->Get())
        consider(ObjectAccessor::GetPlayer(*bot, guid));
    if (partner)
        QuestGroupBoard::Instance().NoteCamp(bot, partner, cause);
}
}  // namespace

// Groups and guilds WS16d-2, the camp trigger (WS.41, in place of WS13c's trigger 1): the bot on a field order passes
// over `creature`, tapped by another (cause Tap) or left by awareness's judgement (cause Left), and a bot on its map
// within CampYards of the creature works an order that seeks its kind too, of the tapper and the players the bot sees
// (its "nearest friendly players", a look the AI keeps anyway); a pack judged creature by creature asks once
void CampTrigger(PlayerbotAI* botAI, Player* bot, Creature* creature, QuestGroupBoard::Trigger cause, uint32& lookMs)
{
    uint32 const entry = creature->GetEntry();
    CampAsk(
        botAI, bot, creature, creature->GetLootRecipient(), [entry](Player* other) { return SeeksKind(other, entry); },
        cause, lookMs);
}

// Planner-3 PV7 (PV.2, the camp trigger's cause spawn): the bot waits at its empty node for its target's respawn
// (QuestFieldExec::AwaitsRespawn), and a bot within CampYards of it waits there too for a creature kind its order
// seeks: the two would compete for the one spawn, as a party both are credited by its kill. The other's order is read
// as SeeksKind reads it (the bot's map thread)
void SpawnTrigger(PlayerbotAI* botAI, Player* bot, Planner::QuestOrderRun const& run, uint32& lookMs)
{
    auto const waitsWith = [&run](Player* other)
    {
        PlayerbotAI* const ai = GET_PLAYERBOT_AI(other);
        auto const* doing = ai ? std::get_if<NewRpgInfo::DoQuest>(&ai->rpgInfo.data) : nullptr;
        if (!doing || !doing->order || !Planner::QuestFieldExec::AwaitsRespawn(*doing->order))
            return false;
        for (Planner::QuestOrderSeek const& theirs : doing->order->seeks)
            for (Planner::QuestOrderSeek const& ours : run.seeks)
                if (!theirs.object && !ours.object && theirs.entry == ours.entry)
                    return true;
        return false;
    };
    CampAsk(botAI, bot, bot, nullptr, waitsWith, QuestGroupBoard::Trigger::Spawn, lookMs);
}

// Groups-guilds WS17f (WS.49): `QuestGroup spot` (id the stop's node; amount 0 set, 1 moved) and `quest_exec spot`
// (reason set or move, value the member's yards to the spot, alternatives the spot's x, y and node) by the member that
// set or moved it, outside the board's lock
void NoteSpot(Player* bot, uint32 node, bool moved, float x, float y, uint32 questId)
{
    EventLog::Emit(bot, EventLog::EventType::QuestGroup, "spot", node, moved ? 1 : 0);
    Trace(bot, "spot", moved ? "move" : "set", bot->GetExactDist2d(x, y), questId,
          {{"x", x}, {"y", y}, {"node", static_cast<float>(node)}});
}

// Groups-guilds WS17f (WS.50): at a party stop a member begins no fight until the members with it (present, within
// helpYards of the member itself, as awareness counts a fight's helpers, or of a busy spot, QuestGroupRules::
// WithParty; the member always) hold together against the
// stop's foes (QuestGroupRules::PartyReady): the node's danger entry in the member's memory and the strongest target of
// an elite or group quest it works there (a foe it knows: none, no wait). The step is QuestGroupRules::PartyStepOf
// (round 10): a ready party takes, a member not with one walks to the spot (`there` false) or waits there, and says
// so once a wait (`quest_exec wait_party`, reason `wait` when its clock starts, `away` when the wait lasted WaitSeconds
// and the board marked the missing away; value the members missing, alternatives those with it, the node and the
// spot's x, y). The member's map thread: the group's members on its map are read there
Planner::QuestGroupRules::PartyStep PartyStepAt(Player* bot, Planner::QuestOrderRun const& run, float spotX,
                                                float spotY, bool waiting, bool there, bool spotBusy, uint32 questId)
{
    using Planner::QuestGroupRules::PartyStep;
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot);
    Group* const group = bot->GetGroup();
    if (!botAI || !group)
        return PartyStep::Take;
    float const help = AwarenessRules::STRENGTH.helpYards;
    std::vector<Planner::EliteQuest::Fighter> atSpot;
    std::vector<uint64> missing;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* const member = ref->GetSource();
        if (!member || (member != bot && (!member->IsInWorld() || member->GetMap() != bot->GetMap() ||
                                          !member->IsAlive() || QuestGroupBoard::InInterlude(member))))
            continue;  // on another map, dead or in an interlude: away by the members' views, not missing here
        if (member != bot && !Planner::QuestGroupRules::WithParty(member->GetExactDist2d(bot),
                                                                  member->GetExactDist2d(spotX, spotY), spotBusy, help))
        {
            missing.push_back(member->GetGUID().GetRawValue());
            continue;
        }
        PlayerbotAI* const memberAI = GET_PLAYERBOT_AI(member);
        atSpot.push_back({memberAI ? Awareness::WorthHundredths(memberAI) : 0,
                          static_cast<uint8>(std::clamp(std::lround(member->GetHealthPct()), 0L, 100L)),
                          static_cast<uint8>(member->GetLevel())});
    }
    Planner::QuestGroupRules::PartyFoe foe;
    if (botAI->planner.goals)
        for (Planner::GoalApply::DangerSeen const& seen : botAI->planner.goals->danger)
            if (seen.entry.node == run.order.node)
                foe.danger = seen.entry;
    if (std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests())
        for (Planner::QuestOrderNeed const& need : run.order.expected)
        {
            Planner::QuestRecord const* const quest =
                need.objective != Planner::ORDER_HAND_IN && need.objective != Planner::ORDER_TAKE
                    ? index->Find(need.quest)
                    : nullptr;
            if (!quest || !(quest->flags & Planner::Take::GROUP_FLAGS) ||
                (quest->flags & Planner::EliteQuest::NEVER_FLAGS))
                continue;
            Planner::EliteQuest::Foe const of = Planner::EliteQuest::FoeOf(*quest);
            if (!foe.elite || Planner::EliteQuest::Stronger(of, *foe.elite))
                foe.elite = of;
        }
    uint64 const guid = bot->GetGUID().GetRawValue();
    // A party stop whose foe the member's own memory does not name (the group's plan joined another member's danger
    // entry, GroupRoute's JoinMemory) has nothing to weigh those at the spot against: no wait, the member's judgement
    // of each target (awareness, which counts the helpers near) decides its fights as at any stop
    bool const ready = !(foe.danger || foe.elite) || Planner::QuestGroupRules::PartyReady(atSpot, foe);
    PartyStep const step = Planner::QuestGroupRules::PartyStepOf(ready, there);
    if (step != PartyStep::Wait)
    {
        if (ready && waiting)
            QuestGroupBoard::Instance().NotePartyReady(guid);
        return step;
    }
    QuestGroupBoard::PartyWait const wait = QuestGroupBoard::Instance().NotePartyWait(guid, run.order.node, missing);
    if (wait.begun || wait.over)
        Trace(bot, "wait_party", wait.over ? "away" : "wait", static_cast<float>(missing.size()), questId,
              {{"at", static_cast<float>(atSpot.size())},
               {"node", static_cast<float>(run.order.node)},
               {"x", spotX},
               {"y", spotY}});
    return step;
}

std::optional<Planner::QuestFieldExec::SpotChoice> AskSpot(Player* bot, Planner::QuestOrderRun& run,
                                                           std::vector<Planner::QuestFieldExec::Candidate>& candidates,
                                                           uint32 questId)
{
    if (!run.order.node || !bot->GetGroup())
        return std::nullopt;
    float const x = bot->GetPositionX();
    float const y = bot->GetPositionY();
    // WS17f (WS.49): the spot is every member's wait place at the stop. A member asks it from its order's first look,
    // arrived or on its way (round 6: members of a spread stop took and killed on their way and never arrived, so no
    // spot was set and their fights stood anywhere). The first look that sees a target of the stop sets it at the
    // member's aim (its drawn wait place, else where it stands; at a party stop where it stands, FirstSpotAim), and a
    // member's wait place follows the spot, so the order's own walk and the walk to the spot have one aim (run 1: 125
    // yd apart)
    bool const drawn = run.waitSpot && run.waitSpot != GROUP_SPOT_PLACE;
    Planner::QuestGroupRules::SpotAim const aim = Planner::QuestGroupRules::FirstSpotAim(
        run.order.party, drawn, run.waitX, run.waitY, run.waitZ, x, y, bot->GetPositionZ());
    QuestGroupBoard::SpotView const view = QuestGroupBoard::Instance().ReadSpot(
        bot->GetGUID().GetRawValue(), run.order.node, aim.x, aim.y, aim.z, x, y, !candidates.empty());
    if (!view.on)
        return std::nullopt;
    // Round 10: the spot's own height (run 9: a height read from the member's own put it 10 yd under the ground)
    if (run.waitSpot != GROUP_SPOT_PLACE || std::hypot(run.waitX - view.x, run.waitY - view.y) > 1.0f)
        Planner::QuestFieldExec::TakePlace(run, GROUP_SPOT_PLACE, view.x, view.y, view.z);
    if (view.set)
        NoteSpot(bot, run.order.node, false, view.x, view.y, questId);
    Planner::QuestFieldExec::Spot spot;
    spot.set = true;
    spot.node = run.order.node;
    spot.x = view.x;
    spot.y = view.y;
    float const help = AwarenessRules::STRENGTH.helpYards;
    Planner::QuestFieldExec::SpotChoice choice =
        Planner::QuestFieldExec::SpotAnswer(candidates, spot, x, y, view.idle, help);
    // WS17f (WS.50): a take at a party stop waits for a party that holds together with the member (PartyStepAt): a
    // member not with one walks to the spot (its wait begins there), one there stands until the party holds (the look's
    // candidates stay a find, so the stop is not dry)
    using Planner::QuestFieldExec::SpotWord;
    if (run.order.party && (choice.word == SpotWord::Take || choice.word == SpotWord::Move))
    {
        bool const there = bot->GetExactDist2d(view.x, view.y) <= help;
        Planner::QuestGroupRules::PartyStep const step =
            PartyStepAt(bot, run, view.x, view.y, view.waiting, there, !view.idle, questId);
        if (step != Planner::QuestGroupRules::PartyStep::Take)
        {
            choice.word = step == Planner::QuestGroupRules::PartyStep::Wait ? SpotWord::Stay : SpotWord::Walk;
            choice.x = view.x;
            choice.y = view.y;
        }
    }
    return choice;
}

void MoveSpot(Player* bot, Planner::QuestOrderRun const& run, float x, float y, float z, uint32 questId)
{
    if (QuestGroupBoard::Instance().MoveSpot(bot->GetGUID().GetRawValue(), run.order.node, x, y, z))
        NoteSpot(bot, run.order.node, true, x, y, questId);
}
}  // namespace NewRpgInternal

bool NewRpgDoQuestAction::StepToSpot(NewRpgInfo::DoQuest& data)
{
    Planner::QuestOrderRun const& run = *data.order;
    if (!spotWord || spotNode != run.order.node)
        return false;
    using Planner::QuestFieldExec::SpotWord;
    auto const word = static_cast<SpotWord>(spotWord - 1);
    if (word != SpotWord::Stay && word != SpotWord::Walk)
        return false;
    float const reach = AwarenessRules::STRENGTH.helpYards / 2.0f;
    // WS17f round 9 (SpotEndsTrip): the answer holds the member, so the order's own trip to elsewhere ends here; its
    // end is read at once, so no later walk of the order takes it for its own
    BotTravel& travel = botAI->GetTravel();
    HeldTrip const* const trip = travel.Trip();
    bool const tripHeld = trip && travel.TripHolder() == static_cast<uint32>(botAI->rpgInfo.GetStatus());
    bool const tripEnds = Planner::QuestFieldExec::SpotEndsTrip(
        word, tripHeld, tripHeld ? trip->dest.GetExactDist2d(spotX, spotY) : 0.0f, reach);
    if (tripEnds)
    {
        // an interrupted trip's row names who dropped it (AbortTrip): `trip abort spot`, Travel abort:interrupted
        RpgStatus::TripEnded(botAI, StatusEnd::Outcome::Interrupted,
                             {.word = "spot", .text = "the group's spot holds the member"});
        RpgStatus::TakeTripEnd(botAI);
    }
    // Another member is busy at the spot and nothing is in reach of it, or the party is not there yet: the member
    // stands until its next look; a walk of the order under way stops (its local piece would carry it on)
    if (word == SpotWord::Stay)
    {
        if (tripEnds || data.walkDest != WorldPosition())
        {
            ResetWalk(data);
            if (bot->isMoving() && !Steering::Refuses(botAI))
                bot->StopMoving();
        }
        return true;
    }
    if (tripEnds)
        ResetWalk(data);
    if (bot->GetExactDist2d(spotX, spotY) <= reach)
    {
        spotWord = 0;  // there: the next look answers anew
        return false;
    }
    // One aim per spot: the walk is begun once (one `to_spot` row), not anew each tick
    bool const walking = data.walkDest != WorldPosition() && !data.walkToTarget &&
                         std::hypot(data.walkDest.GetPositionX() - spotX, data.walkDest.GetPositionY() - spotY) <= 1.0f;
    WorldPosition dest = data.walkDest;
    if (!walking)
    {
        // round 10: the spot's own height, which AskSpot put on the run's group place (run 9: a height read from the
        // member's own put the spot 10 yd under the ground and the walk was refused, `fragment:none`)
        bool const placed = run.waitSpot == NewRpgInternal::GROUP_SPOT_PLACE &&
                            std::hypot(run.waitX - spotX, run.waitY - spotY) <= 1.0f;
        float const ground = placed ? run.waitZ : bot->GetMapHeight(spotX, spotY, bot->GetPositionZ());
        dest = WorldPosition(bot->GetMapId(), spotX, spotY, ground > INVALID_HEIGHT ? ground : bot->GetPositionZ());
        Trace(bot, "to_spot", run.order.party ? "party" : "group", bot->GetExactDist2d(spotX, spotY), data.questId,
              {{"x", spotX}, {"y", spotY}, {"node", static_cast<float>(run.order.node)}});
    }
    return WalkOn(data, dest, bot->GetDistance(dest), false, 0, reach);
}

Planner::TargetJudgement NewRpgDoQuestAction::Judge(NewRpgInfo::DoQuest& data, Creature* creature)
{
    // Questing-2 QS28: nor is a critter nobody fights, which cannot fight back (awareness's picture leaves it out, so
    // its answer would be unknown and the critter of a quest never held)
    if (bot->IsFriendlyTo(creature) || (creature->IsCritter() && !creature->IsInCombat()))
        return Planner::TargetJudgement::Unasked;
    uint64 const guid = creature->GetGUID().GetRawValue();
    AwarenessRules::TargetAnswer const answer = Awareness::JudgeTarget(botAI, guid);
    if (answer.take)
    {
        // Groups-guilds WS16d-1 (WS.40): the held target's fight begun alone, which a credit at the place makes held
        if (data.order && creature->GetGUID() == data.targetGuid && !bot->GetGroup())
            Planner::QuestFieldExec::NoteTaken(*data.order, answer.weight, bot->GetLevel());
        return Planner::TargetJudgement::Take;
    }
    if (answer.reason == AwarenessRules::TargetReason::Unknown)
        return Planner::TargetJudgement::Unknown;
    if (data.order)
    {
        Planner::QuestFieldExec::NoteJudged(*data.order, Planner::TargetJudgement::Left, getMSTime());
        // Groups-guilds WS16d-3 (WS.40, PLAN 3.10 point 1): the danger entry is written at the judgement, the order's
        // lowest fight left at the bot's level, before the camp trigger's ask below reads the bot's memory. Only a
        // field order at its place works its node: a hand-in's or a walk's look judges creatures elsewhere, whose
        // entry would keep the bot from a node it never fought at (WSL3c review: entries at hand-in nodes hundreds
        // of yards from the fight)
        Planner::QuestOrderRun& run = *data.order;
        if (run.order.word == Planner::QuestOrderWord::Field && run.arrivedAt &&
            Planner::QuestFieldExec::NoteLeft(run, answer.weight, bot->GetLevel()))
            Planner::NoteDangerJudged(botAI, data.order->order, data.order->left);
        // Groups and guilds WS16d-2, the camp trigger's cause left (WS.41), at every judgement (not only its row): a
        // partner within reach makes the camp a party's
        CampTrigger(botAI, bot, creature, QuestGroupBoard::Trigger::Left, campLookMs);
    }
    std::time_t const now = std::time(nullptr);
    auto const last = leftRows.find(guid);
    if (AwarenessRules::RowDue(last == leftRows.end() ? 0 : static_cast<std::int64_t>(last->second), now))
    {
        std::erase_if(leftRows, [now](auto const& row) { return AwarenessRules::RowDue(row.second, now); });
        leftRows[guid] = now;
        // Awareness AT2a: what the watcher's sentence needs: ref the target's entry, ours, the other enemies, and
        // the first joiners as `<clause>` <entry>
        WorldLogFormat::Alternatives alternatives{{"ours", static_cast<float>(answer.ours) / 1000.0f},
                                                  {"others", static_cast<float>(answer.others)}};
        for (AwarenessRules::Joiner const& joiner : answer.named)
            if (joiner.clause != AwarenessRules::JoinClause::None)
                alternatives.Add({AwarenessRules::Word(joiner.clause), static_cast<float>(joiner.entry)});
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Target, "left", AwarenessRules::Word(answer.reason),
                           static_cast<float>(answer.weight) / 1000.0f, alternatives, creature->GetEntry());
    }
    return Planner::TargetJudgement::Left;
}
