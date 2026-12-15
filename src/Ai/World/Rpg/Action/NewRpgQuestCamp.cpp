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
#include "Creature.h"
#include "DungeonAsk.h"
#include "EventLog.h"
#include "Group.h"
#include "NewRpgAction.h"
#include "NewRpgInfo.h"
#include "ObjectAccessor.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "QuestGroupConfig.h"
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
// Groups and guilds WS16d-2, the camp trigger (WS.41, in place of WS13c's trigger 1): the bot on a field order passes
// over `creature`, tapped by another (cause Tap) or left by awareness's judgement (cause Left), and a bot on its map
// within CampYards of the creature works an order that seeks its kind too: the best fit with the bot's party (WS17d),
// then the nearest, of the tapper and the players the bot sees (its "nearest friendly players", a look the AI keeps
// anyway). One search a look at most
// (`lookMs`, the scan's QUEST_SCAN_MS), so a pack judged creature by creature asks once; the board's Ask holds the
// free test, the interlude refusal and the pair limit
void CampTrigger(PlayerbotAI* botAI, Player* bot, Creature* creature, QuestGroupBoard::Trigger cause, uint32& lookMs)
{
    uint32 const now = getMSTime();
    if ((lookMs && getMSTimeDiff(lookMs, now) < QUEST_SCAN_MS) || !QuestGroupBoard::MayForm(botAI))
        return;
    lookMs = now ? now : 1;
    float const reach = static_cast<float>(QuestGroupConfigStorage().CampYards);
    uint32 const entry = creature->GetEntry();
    auto const fits = [bot, creature, reach, entry](Player* other)
    {
        return other && other != bot && other->IsInWorld() && other->GetMap() == bot->GetMap() &&
               other->GetDistance(creature) <= reach && SeeksKind(other, entry);
    };
    // WS17d (WS.51): the best fit with the bot's party among those in reach, then the nearest, then the lower guid; the
    // tapper has no first place. Each candidate's seat is a Player read, O(the bots in reach)
    namespace Rules = Planner::QuestGroupRules;
    std::vector<Rules::Seat> mine{DungeonAsk::SeatOf(bot)};
    if (Group* group = bot->GetGroup())
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
            if (Player* member = ref->GetSource(); member && member != bot)
                mine.push_back(DungeonAsk::SeatOf(member));
    Player* partner = nullptr;
    Rules::Partner best;
    auto const consider = [&](Player* other)
    {
        if (!fits(other))
            return;
        Rules::Partner const candidate{Rules::Fit(DungeonAsk::SeatOf(other), mine, QuestGroupConfigStorage()),
                                       other->GetDistance(creature), other->GetGUID().GetRawValue()};
        if (!partner || Rules::BetterPartner(candidate, best))
        {
            partner = other;
            best = candidate;
        }
    };
    consider(creature->GetLootRecipient());
    for (ObjectGuid const& guid : botAI->GetAiObjectContext()->GetValue<GuidVector>("nearest friendly players")->Get())
        consider(ObjectAccessor::GetPlayer(*bot, guid));
    if (partner)
        QuestGroupBoard::Instance().NoteCamp(bot, partner, cause);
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

std::optional<Planner::QuestFieldExec::SpotChoice> AskSpot(Player* bot, Planner::QuestOrderRun const& run,
                                                           std::vector<Planner::QuestFieldExec::Candidate>& candidates,
                                                           uint32 questId)
{
    if (!run.arrivedAt || !run.order.node || !bot->GetGroup())
        return std::nullopt;
    float const x = bot->GetPositionX();
    float const y = bot->GetPositionY();
    QuestGroupBoard::SpotView const view =
        QuestGroupBoard::Instance().ReadSpot(bot->GetGUID().GetRawValue(), run.order.node, x, y);
    if (!view.on)
        return std::nullopt;
    if (view.set)
        NoteSpot(bot, run.order.node, false, view.x, view.y, questId);
    Planner::QuestFieldExec::Spot spot;
    spot.set = true;
    spot.node = run.order.node;
    spot.x = view.x;
    spot.y = view.y;
    return Planner::QuestFieldExec::SpotAnswer(candidates, spot, x, y, view.idle, AwarenessRules::STRENGTH.helpYards);
}

void MoveSpot(Player* bot, Planner::QuestOrderRun const& run, float x, float y, uint32 questId)
{
    if (QuestGroupBoard::Instance().MoveSpot(bot->GetGUID().GetRawValue(), run.order.node, x, y))
        NoteSpot(bot, run.order.node, true, x, y, questId);
}
}  // namespace NewRpgInternal

bool NewRpgDoQuestAction::StepToSpot(NewRpgInfo::DoQuest& data)
{
    Planner::QuestOrderRun const& run = *data.order;
    if (!spotWord || spotNode != run.order.node || !run.arrivedAt)
        return false;
    auto const word = static_cast<Planner::QuestFieldExec::SpotWord>(spotWord - 1);
    // Another member is busy at the spot and nothing is in reach of it: the member stands until its next look
    if (word == Planner::QuestFieldExec::SpotWord::Stay)
        return true;
    if (word != Planner::QuestFieldExec::SpotWord::Walk)
        return false;
    float const reach = AwarenessRules::STRENGTH.helpYards / 2.0f;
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
        float const z = bot->GetMapHeight(spotX, spotY, bot->GetPositionZ());
        dest = WorldPosition(bot->GetMapId(), spotX, spotY, z > INVALID_HEIGHT ? z : bot->GetPositionZ());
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
