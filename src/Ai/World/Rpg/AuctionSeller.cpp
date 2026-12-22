/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "AuctionSeller.h"

#include "BotTraitMgr.h"
#include "GoalModel.h"
#include "PlannerService.h"
#include "PlannerSnapshot.h"
#include "Player.h"
#include "PlayerbotAI.h"

namespace AuctionSeller
{
std::uint64_t DrawIdOf(Player const* bot) { return bot->GetGUID().GetCounter(); }

AuctionRules::SellerFacts FactsOf(PlayerbotAI* botAI)
{
    AuctionRules::SellerFacts facts;
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot)
        return facts;
    uint32 const low = bot->GetGUID().GetCounter();
    Planner::Snapshot traits;
    traits.traits = BotTraitMgr::instance().Find(low);
    Planner::Goals::Weights const weights = Planner::Goals::FromTraits(traits);
    facts.drawId = DrawIdOf(bot);
    facts.greed = weights.greed;
    facts.patience = weights.patience;
    facts.thrift = weights.thrift;
    facts.thoroughness = weights.thoroughness;
    facts.weight = Planner::CopperWeightOf(botAI);
    return facts;
}
}  // namespace AuctionSeller
