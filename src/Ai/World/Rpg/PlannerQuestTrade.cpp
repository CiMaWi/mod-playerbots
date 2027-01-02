/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The traded items of the bot's quests (QuestTradeRules.h): what it lacks, read from its log, bags and mail

#include "PlannerQuestTrade.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <vector>

#include "AiObjectContext.h"
#include "AuctionIndex.h"
#include "BankMailService.h"
#include "GoalInterface.h"
#include "GuildBankStore.h"
#include "GuildOrderBoard.h"
#include "ItemTemplate.h"
#include "ItemWorthRules.h"
#include "ObjectMgr.h"
#include "PlannerBotState.h"
#include "PlannerIndexViews.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "QuestDef.h"
#include "QuestIndex.h"
#include "QuestTakeRules.h"
#include "QuestTradeRules.h"
#include "SkillPathTypes.h"
#include "WorldTravelConfig.h"

namespace Planner
{
namespace
{
// `whole`: what all the traded items the quest asks for cost, the held ones too (QuestTrade::WantsOf)
std::vector<QuestTrade::Lack> LacksOf(Player* bot, PlayerbotAI* botAI, QuestRecord const& record,
                                      double* whole = nullptr)
{
    std::shared_ptr<AuctionIndex::Snapshot const> const market = AuctionIndex::Current();
    std::vector<QuestTrade::Lack> lacks;
    for (QuestObjective const& objective : record.objectives)
    {
        ItemTemplate const* const item = objective.trade ? sObjectMgr->GetItemTemplate(objective.target) : nullptr;
        if (!item)
            continue;
        AuctionIndex::ItemEntry const* const entry = market ? market->Find(item->ItemId) : nullptr;
        QuestTrade::Lack lack{item->ItemId, objective.count, entry ? entry->typical.unitPrice : 0u,
                              QuestTrade::PayoutOf(item->SellPrice, std::max(item->BuyPrice, 0))};
        if (whole)
            *whole += QuestTrade::WeightOf(lack) * lack.units;
        lack.units = QuestTrade::UnitsLacking(objective.count, GuildBankStore::InBags(bot, item->ItemId),
                                              Guilds::HeldForCrafts(bot->GetGUID().GetCounter(), item->ItemId),
                                              BankMail::UnitsOf(botAI->bankMail.mail.units, item->ItemId));
        if (lack.units)
            lacks.push_back(lack);
    }
    return lacks;
}

// What the vendors ask for the quest's items the bot lacks, copper; none when one is not sold to it for its standing
std::optional<uint64> VendorCostOf(Player* bot, QuestRecord const& record)
{
    uint64 cost = 0;
    for (QuestObjective const& objective : record.objectives)
        if (ItemTemplate const* const item =
                objective.bring.how == BringHow::Buy ? sObjectMgr->GetItemTemplate(objective.target) : nullptr)
        {
            uint32 const lot = std::max<uint32>(item->BuyCount, 1);
            uint32 const held = Guilds::OwnInBags(bot, item->ItemId);
            uint32 const lacking = objective.count > held ? objective.count - held : 0;
            if (lacking && item->RequiredReputationFaction &&
                static_cast<uint32>(bot->GetReputationRank(item->RequiredReputationFaction)) <
                    item->RequiredReputationRank)
                return std::nullopt;
            cost += static_cast<uint64>((lacking + lot - 1) / lot) * static_cast<uint64>(item->BuyPrice);
        }
    return cost;
}

// The partner quests' part (QuestRecord::partnerOf)
bool PartnersInReach(Player* bot, QuestRecord const& record)
{
    std::shared_ptr<QuestIndex const> const index = Quests();
    if (!index)
        return true;
    if (record.partnerOf)
    {
        QuestRecord const* const served = index->Find(record.partnerOf);
        // It pays for the hand-in at a dead ender: the quest itself is complete
        if (served && index->LacksReviver(served->id, [bot](uint32 item) { return bot->HasItemCount(item); }))
            return bot->GetQuestStatus(served->id) == QUEST_STATUS_COMPLETE;
        return served && bot->GetQuestStatus(served->id) == QUEST_STATUS_INCOMPLETE &&
               std::any_of(served->objectives.begin(), served->objectives.end(),
                           [bot, &record](QuestObjective const& objective)
                           {
                               return objective.partner == record.id &&
                                      Guilds::OwnInBags(bot, objective.target) < objective.count;
                           });
    }
    return std::none_of(record.objectives.begin(), record.objectives.end(),
                        [bot, &index](QuestObjective const& objective)
                        {
                            QuestRecord const* const partner =
                                objective.partner && Guilds::OwnInBags(bot, objective.target) < objective.count
                                    ? index->Find(objective.partner)
                                    : nullptr;
                            return partner && (Listed(*partner) || partner->minLevel > bot->GetLevel() ||
                                               !partner->AllowsRaces(bot->getRaceMask()) ||
                                               RefusedFor(*partner, static_cast<std::uint8_t>(bot->GetTeamId(true))));
                        });
}

// A repeatable quest whose reward starts a class quest (QuestRecord::starts): only while that one is wanted
bool StarterInReach(Player* bot, QuestRecord const& record)
{
    if (!record.starts)
        return true;
    Quest const* const started = sObjectMgr->GetQuestTemplate(record.starts);
    return Take::StarterWanted(started && bot->CanTakeQuest(started, false),
                               bot->HasItemCount(record.startItem, 1, true));
}

// Profession coverage WPC44a: a quest of traded items takes no unit the bot's skill path uses for something else
bool SparesPath(Player* bot, PlayerbotAI* botAI, QuestRecord const& record)
{
    GoalApply::BotGoals const* const goals = botAI->planner.goals.get();
    SkillPath::Path const* const path = goals ? goals->path.get() : nullptr;
    return !path || std::all_of(record.objectives.begin(), record.objectives.end(),
                                [bot, path, &record](QuestObjective const& objective)
                                {
                                    return !objective.trade ||
                                           QuestTrade::Spares(Guilds::OwnInBags(bot, objective.target),
                                                              SkillPath::UsedBeside(*path, record.id, objective.target),
                                                              objective.count);
                                });
}

uint64 BudgetOf(Player* bot, PlayerbotAI* botAI, Quest const& quest)
{
    WorldTravel::SlotRates const rates = WorldTravel::CurrentRates(
        botAI->GetAiObjectContext()->GetValue<WorldTravel::SlotMeasure>("slot measure")->RefGet(),
        sPlayerbotAIConfig.WorldTravel.SlotBands[WorldTravel::LevelBand(bot->GetLevel())]);
    return QuestTrade::Budget(rates.EarnCopperPerMinute, quest.GetRewOrReqMoney(bot->GetLevel()));
}
}  // namespace

std::vector<QuestTrade::Want> QuestTradeWants(PlayerbotAI* botAI)
{
    std::vector<QuestTrade::Want> wants;
    Player* const bot = botAI->GetBot();
    std::shared_ptr<QuestIndex const> const index = QuestsReady() ? Quests() : nullptr;
    if (!index)
        return wants;
    for (auto const& [id, progress] : bot->getQuestStatusMap())
    {
        QuestRecord const* const record = progress.Status == QUEST_STATUS_INCOMPLETE ? index->Find(id) : nullptr;
        Quest const* const quest = record ? sObjectMgr->GetQuestTemplate(id) : nullptr;
        if (!quest || !QuestTrade::HasTrade(*record))
            continue;
        double whole = 0.0;
        std::vector<QuestTrade::Lack> const lacks = LacksOf(bot, botAI, *record, &whole);
        for (QuestTrade::Want const& want : QuestTrade::WantsOf(lacks, BudgetOf(bot, botAI, *quest), whole))
        {
            // Two quests that want one item: their units together, at the higher worth
            auto const known = std::find_if(wants.begin(), wants.end(),
                                            [&want](QuestTrade::Want const& other) { return other.item == want.item; });
            if (known == wants.end())
            {
                wants.push_back(want);
                continue;
            }
            known->units += want.units;
            known->worthEach = std::max(known->worthEach, want.worthEach);
        }
    }
    return wants;
}

bool ItemsInReach(Player* bot, QuestRecord const& record, Quest const& quest)
{
    if (!StarterInReach(bot, record) || !PartnersInReach(bot, record))
        return false;
    std::optional<uint64> const cost = VendorCostOf(bot, record);
    if (!cost || !QuestTrade::PaysVendors(*cost, bot->GetMoney()))
        return false;
    if (!QuestTrade::HasTrade(record))
        return true;
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot);
    std::shared_ptr<QuestIndex const> const index = Quests();
    if (!botAI || !index || !SparesPath(bot, botAI, record))
        return false;
    std::vector<QuestTrade::Lack> const lacks = LacksOf(bot, botAI, record);
    // A bot whose possessions are not its own buys nothing at the auction house
    if (!lacks.empty() && !botAI->KeepsPossessions())
        return false;
    std::size_t waiting = 0;
    for (auto const& [id, progress] : bot->getQuestStatusMap())
        if (progress.Status == QUEST_STATUS_INCOMPLETE)
            if (QuestRecord const* const held = index->Find(id); held && QuestTrade::HasTrade(*held))
                ++waiting;
    uint64 const fee = std::max(-quest.GetRewOrReqMoney(bot->GetLevel()), 0);
    return QuestTrade::Takes(lacks, BudgetOf(bot, botAI, quest), bot->GetMoney(), fee, waiting);
}
}  // namespace Planner
