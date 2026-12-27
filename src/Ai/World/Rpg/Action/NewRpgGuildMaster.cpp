/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <limits>
#include <memory>

#include "Creature.h"
#include "GuildBook.h"
#include "GuildRules.h"
#include "NewRpgErrandInternal.h"
#include "ObjectAccessor.h"
#include "PlannerIndexViews.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotOperations.h"
#include "PlayerbotWorldThreadProcessor.h"
#include "Timer.h"
#include "UpkeepIndex.h"
#include "UpkeepNeedRules.h"
#include "WorldLog.h"

namespace
{
constexpr uint32 ANSWER_WAIT_MS = 5000;

class GuildMasterOperation : public PlayerbotOperation
{
public:
    GuildMasterOperation(ObjectGuid botGuid, ObjectGuid master) : _botGuid(botGuid), _master(master) {}

    bool Execute() override
    {
        Player* bot = ObjectAccessor::FindPlayer(_botGuid);
        if (!bot)
            return false;

        GuildBook::Instance().ActAtMaster(bot, _master);
        return true;
    }

    ObjectGuid GetBotGuid() const override { return _botGuid; }

    uint32 GetPriority() const override { return 50; }

    std::string GetName() const override { return "GuildMaster"; }

    bool IsValid() const override { return ObjectAccessor::FindPlayer(_botGuid) != nullptr; }

private:
    ObjectGuid _botGuid;
    ObjectGuid _master;
};
}  // namespace

namespace NewRpgInternal
{
uint64 CopperKept(PlayerbotAI* botAI)
{
    std::shared_ptr<Planner::UpkeepIndex const> const index =
        Planner::UpkeepIndexReady() ? Planner::CurrentUpkeepIndex() : nullptr;
    std::shared_ptr<UpkeepNeeds::VisitNeeds const> const needs = index ? ErrandNeeds(botAI, index) : nullptr;
    return needs ? UpkeepNeeds::MarketKept(needs->needs) : std::numeric_limits<uint64>::max();
}

uint8 PayableMasterTask(Player* bot, uint64 kept)
{
    GuildRules::MasterTask const task = Guilds::MasterTaskOf(bot->GetGUID().GetCounter());
    return GuildRules::Affords(task, bot->GetMoney(), kept) ? static_cast<uint8>(task) : 0;
}

bool ActAtGuildMaster(PlayerbotAI* botAI, Creature* master, NewRpgInfo::ErrandStop& stop)
{
    Player* bot = botAI->GetBot();
    if (!stop.masterTask)
    {
        // The stops before this one may have spent the gold
        stop.masterTask = PayableMasterTask(bot, CopperKept(botAI));
        stop.masterAskedMs = getMSTime();
        if (stop.masterTask)
        {
            PlayerbotWorldThreadProcessor::instance().RunNowOrQueue(
                std::make_unique<GuildMasterOperation>(bot->GetGUID(), master->GetGUID()));
            return false;
        }
    }
    // Done once the book has it no longer
    else if (static_cast<uint8>(Guilds::MasterTaskOf(bot->GetGUID().GetCounter())) != stop.masterTask)
    {
        Planner::NoteErrandGot(botAI, Planner::Goals::ErrandPurpose::Charter);
        return true;
    }
    else if (GetMSTimeDiffToNow(stop.masterAskedMs) < ANSWER_WAIT_MS)
        return false;

    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "skip",
                       stop.masterTask ? "guild_master_refused" : "guild_master_short",
                       static_cast<float>(bot->GetMoney()), {}, master->GetEntry());
    return true;
}
}  // namespace NewRpgInternal
