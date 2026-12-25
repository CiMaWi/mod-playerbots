/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Define.h"
#include "NewRpgAction.h"
#include "NewRpgInfo.h"
#include "Object.h"
#include "ObjectAccessor.h"
#include "ObjectGuid.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PvpCover.h"
#include "Steering.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"

// The quest executor's targets near an enemy player the bot keeps away from (world PvP WP68; PvpCover.h)

bool NewRpgDoQuestAction::LeavesCovered(WorldObject const* target, bool service)
{
    if (!coverRound || !coverRound->leaves || !coverRound->cover.count || (service && !bot->IsPvP()) ||
        !WorldPvp::Covers(coverRound->cover, bot, target))
        return false;
    coverRound->seen = true;
    return true;
}

bool NewRpgDoQuestAction::AtWork(NewRpgInfo::DoQuest const& data)
{
    return data.order ? data.order->arrivedAt != 0 : data.lastReachPOI != 0;
}

bool NewRpgDoQuestAction::LetGoCovered(NewRpgInfo::DoQuest& data)
{
    // What the bot acted on already it brings to its end
    if (bot->IsInCombat() || data.held.actedAt || data.held.usePending || data.held.selected ||
        (HeldWorkOf(data) == HeldWork::Talk && !bot->IsPvP()))
        return false;
    WorldObject const* const target = ObjectAccessor::GetWorldObject(*bot, data.held.targetGuid);
    if (!target || !WorldPvp::LetsGoCovered(botAI, target))
        return false;
    // Not remembered as passed over: once nobody covers it any more it is a target as before
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestExec, "pass_over", "covered",
                       data.held.engagedMs / 1000.0f, {{"entry", static_cast<float>(data.held.targetGuid.GetEntry())}},
                       data.questId);
    botAI->ChainOn();
    ClearTarget(data);
    return true;
}

bool NewRpgDoQuestAction::SeekHeld(NewRpgInfo::DoQuest& data, uint32 only, bool* covered)
{
    CoverRound round(coverRound, WorldPvp::LookForCover(botAI));
    if (SeekWork(data, only))
    {
        // The seek may have ended the status, and data with it
        WorldPvp::PickUnderCover(botAI, WorldPvp::CoverWork::Quest, true, round.seen, false);
        return true;
    }
    if (covered)
        *covered = round.seen;
    if (!round.seen || WorldPvp::PickUnderCover(botAI, WorldPvp::CoverWork::Quest, false, true, AtWork(data)) !=
                           WorldPvp::CoverAct::All)
        return false;
    round.leaves = false;
    return SeekWork(data, only);
}

bool NewRpgDoQuestAction::SeekFoes(NewRpgInfo::DoQuest& data)
{
    CoverRound round(coverRound, WorldPvp::LookForCover(botAI));
    round.leaves = !round.cover.count || !Steering::HeldByThreat(botAI, false);
    return SeekTarget(data, sPlayerbotAIConfig.SightDistance);
}
