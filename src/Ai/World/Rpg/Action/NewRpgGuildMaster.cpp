/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <limits>
#include <memory>
#include <variant>

#include "BankMailState.h"
#include "Creature.h"
#include "ErrandTasks.h"
#include "GuildBook.h"
#include "GuildRules.h"
#include "NewRpgAction.h"
#include "NewRpgErrandInternal.h"
#include "NewRpgInfo.h"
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
#include "Visit.h"
#include "WorldLog.h"
#include "WorldTravelRules.h"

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

bool ActAtGuildMaster(PlayerbotAI* botAI, Creature* master, NewRpgInfo::ErrandWork& work)
{
    Player* bot = botAI->GetBot();
    if (!work.masterTask)
    {
        // The stops before this one may have spent the gold
        work.masterTask = PayableMasterTask(bot, CopperKept(botAI));
        work.masterAskedMs = getMSTime();
        if (work.masterTask)
        {
            PlayerbotWorldThreadProcessor::instance().RunNowOrQueue(
                std::make_unique<GuildMasterOperation>(bot->GetGUID(), master->GetGUID()));
            return false;
        }
    }
    // Done once the book has it no longer
    else if (static_cast<uint8>(Guilds::MasterTaskOf(bot->GetGUID().GetCounter())) != work.masterTask)
    {
        Planner::NoteErrandGot(botAI, Planner::Goals::ErrandPurpose::Charter);
        return true;
    }
    else if (botAI->Waits(work.masterAskedMs, ANSWER_WAIT_MS, BotEvents::Due::Errand))
        return false;

    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "skip",
                       work.masterTask ? "guild_master_refused" : "guild_master_short",
                       static_cast<float>(bot->GetMoney()), {}, master->GetEntry());
    return true;
}
}  // namespace NewRpgInternal

// The errand stop's guild master visit (the visit kind `guild_master`, Visit.h)
namespace BankMail
{
namespace
{
ObjectGuid FindGuildMaster(Player* bot, VisitState const& visit)
{
    Creature const* found =
        bot->FindNearestCreature(visit.entry, WorldTravel::STOP_JOIN_YARDS + NewRpgErrandsAction::VENDOR_SEARCH_YARDS);
    return found ? found->GetGUID() : ObjectGuid();
}

WorldObject const* ResolveGuildMaster(Player* bot, ObjectGuid object)
{
    Creature const* master = ObjectAccessor::GetCreature(*bot, object);
    return master && master->IsAlive() ? master : nullptr;
}

bool GuildMasterInReach(Player* bot, WorldObject const& master, float& /*range*/)
{
    return bot->IsWithinDistInMap(&master, INTERACTION_DISTANCE);
}

VisitTurn ServeAtGuildMaster(PlayerbotAI* botAI, Player* bot)
{
    auto* errands = std::get_if<NewRpgInfo::Errands>(&botAI->rpgInfo.data);
    if (!errands || !botAI->rpgInfo.RunningErrandTask())
        return {VisitNext::End, VisitEnd::Reset};
    Creature* master = ObjectAccessor::GetCreature(*bot, botAI->bankMail.visit.object);
    if (!master)
        return {VisitNext::End, VisitEnd::NoSpot};

    bool const over = NewRpgInternal::ActAtGuildMaster(botAI, master, errands->work);
    return {over ? VisitNext::End : VisitNext::Pending, VisitEnd::Done};
}

bool WriteGuildMasterEnd(PlayerbotAI* botAI, Player* bot, VisitState const& visit, VisitEnd end)
{
    if (end == VisitEnd::NoSpot || end == VisitEnd::Unreached)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "skip", "guild_master", 0.0f, {}, visit.entry);
    else
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand, "guild_master",
                           VisitEndWord(VisitKind::GuildMaster, end), 0.0f, {}, visit.entry);
    // As a trainer: a trip that reached the guild master's stop did something there
    NewRpgInternal::EndStopVisit(botAI, end, WorldTravel::StateAfterVisit(end) != WorldTravel::TaskState::ToDo);
    return false;
}

constexpr VisitKindRow GUILD_MASTER_VISIT{
    .startWord = "guild_master",
    .searchYards = WorldTravel::STOP_JOIN_YARDS + NewRpgErrandsAction::VENDOR_SEARCH_YARDS,
    .missing = VisitEnd::NoSpot,
    .limitSeconds = &ErrandVisitSeconds,
    .find = &FindGuildMaster,
    .resolve = &ResolveGuildMaster,
    .reach = &GuildMasterInReach,
    .approach = nullptr,
    .awaited = nullptr,
    .act = &ServeAtGuildMaster,
    .end = &WriteGuildMasterEnd};
}  // namespace

VisitKindRow const& GuildMasterVisitRow() { return GUILD_MASTER_VISIT; }
}  // namespace BankMail
