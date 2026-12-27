/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_RPGMEMOS_H
#define PLAYERBOTS_RPGMEMOS_H

#include <cfloat>
#include <vector>

#include "Define.h"
#include "ObjectGuid.h"
#include "QuestCallRules.h"
#include "QuestGuardRules.h"
#include "QuestLogKept.h"
#include "Timer.h"
#include "TravelMgr.h"
#include "WorldTravelTypes.h"

// The scene of a quest's giver the bot guards (NewRpgQuestGuard.h); no quest: none runs
struct QuestSceneMemo
{
    uint32 quest{0};
    ObjectGuid giver;
    std::vector<uint32> foes;  // the creatures to kill the giver brings out
    WorldPosition end;         // where the quest ends, for a giver that follows the bot; none: at the giver
    uint32 item{0};            // the item the quest was given with
    Planner::QuestGuard::Run run;
    float x{0.0f};  // where the giver stood at the last look
    float y{0.0f};
    float yards{0.0f};  // the bot to the giver at the last look
    uint32 rousedAt{0};
};

// The RPG actions' memos of the bot (PlayerbotAI::rpgMemos): the ghost's searches, the quest giver
// talked to. A reset starts them fresh (StatusEnd::ResetOf); it keeps the failed attempts, which are travel's record
// (BotTravel::Failures)
struct RpgMemos
{
    // GHOST (SpiritHealerAction): the last spirit healer search
    uint32 ghostHealerTs{0};
    // The last `death` row of the ghost's way back (WU33a, AwarenessRules::DeathRowOf): its step and reason, its time
    // and the death (the return's key) it belongs to; cleared at the revive. loginMs is when this AI was created.
    uint8 ghostRowWay{0};
    uint8 ghostRowReason{0};
    uint32 ghostRowTs{0};
    uint32 ghostRowDeath{0};
    uint32 loginMs{getMSTime()};

    // QUEST GIVER
    ObjectGuid questGiver;        // giver the bot is walking to or talking with
    uint32 questGiverSpentMs{0};  // the time on it so far (QuestExec::GiverSpent)
    uint32 questGiverLastTry{0};
    uint32 questGiverLootOpens{0};  // LootObjectStack::Opens at the last try
    ObjectGuid goalGiverRefused;    // the trip's own giver that the approach could not walk to (PD.3)
    uint32 goalGiverRefusedMs{0};
    // The last look for a giver or an ender to call (NewRpgQuestCall.cpp), the last call the bot stands for, and
    // each called quest's own time
    uint32 callLookAt{0};
    uint32 calledAt{0};
    Planner::QuestCalls::Memo calls;
    ObjectGuid calledAtObject;  // the object clicked, until the bot picked an option of its talk
    // END QUEST GIVER

    QuestSceneMemo scene;

    // The log upkeep's last "nothing to drop" (OrganizeQuestLog)
    Planner::QuestLog::KeptLog keptLog;
};

#endif
