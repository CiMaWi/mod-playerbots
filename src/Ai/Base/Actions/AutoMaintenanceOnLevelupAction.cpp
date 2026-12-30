/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "AutoMaintenanceOnLevelupAction.h"

#include "AiFactory.h"
#include "BankRulesInput.h"
#include "BotKind.h"
#include "BroadcastHelper.h"
#include "ClassQuestCompletion.h"
#include "DruidAiObjectContext.h"
#include "EventLog.h"
#include "GlyphReader.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotFactory.h"
#include "RandomPlayerbotMgr.h"
#include "StartingHistoryRules.h"
#include "WorldLog.h"
#include "SharedDefines.h"
#include "SpellInfo.h"
#include "SpellMgr.h"

namespace
{
bool HasHearthstone(Player* bot) { return bot->HasItemCount(StartingHistory::ITEM_HEARTHSTONE, 1, true); }

// Names the level-up step after which a persistent bot's hearthstone is gone; WT5 saw every level-up lose it
// without finding the step
void NoteHearthstoneLoss(Player* bot, bool& had, char const* step)
{
    if (!had || HasHearthstone(bot))
        return;

    had = false;
    LOG_INFO("playerbots", "[Hearthstone] {} level {}: gone at level-up step {}", bot->GetName(), bot->GetLevel(),
             step);
}
}  // namespace

bool AutoMaintenanceOnLevelupAction::Execute(Event /*event*/)
{
    bool const keepsPossessions = BotKind::KeepsPossessions(bot);
    // The world log's mark that the level-up maintenance ran (WU15b); it hands nothing out to any bot (planner PW25)
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "levelup", keepsPossessions ? "keeps" : "granted",
                       static_cast<float>(bot->GetLevel()));
    bool had = keepsPossessions;
    NoteHearthstoneLoss(bot, had, "before");
    AutoPickTalents();
    NoteHearthstoneLoss(bot, had, "talents");
    AutoLearnSpell();
    NoteHearthstoneLoss(bot, had, "spells");
    AutoTeleportForLevel();
    NoteHearthstoneLoss(bot, had, "teleport");
    BankMail::ReadCarriedKeeps(botAI);  // the kept gear is decided again at the new level

    // Persistent bots keep their hearthstone (WT.3)
    if (keepsPossessions && !HasHearthstone(bot) && bot->StoreNewItemInBestSlots(StartingHistory::ITEM_HEARTHSTONE, 1))
        EventLog::Honesty(bot, EventLog::HonestyKind::Item, "hearthstone_restored", StartingHistory::ITEM_HEARTHSTONE,
                          1);

    return true;
}

void AutoMaintenanceOnLevelupAction::AutoTeleportForLevel()
{
    if (!sPlayerbotAIConfig.AutoTeleportForLevel || !sRandomPlayerbotMgr.IsRandomBot(bot))
        return;

    if (botAI->HasGameClientMaster())
        return;

    // Persistent bots change zones by travelling (the planner's move_zone goal, WT20).
    if (botAI->IsPersistentBot())
        return;

    sRandomPlayerbotMgr.RandomTeleportForLevel(bot);
    return;
}

void AutoMaintenanceOnLevelupAction::AutoPickTalents()
{
    // A player-controlled bot's points are its player's to spend
    if (!sPlayerbotAIConfig.AutoPickTalents || !sRandomPlayerbotMgr.IsRandomBot(bot))
        return;

    PlayerbotFactory factory(bot, bot->GetLevel());
    // The core adds the level's point to the active group only: the free points are the active group's, and the
    // second group of a random bot learns its link on all the same (loadouts WLO1b; InitTalentsTree does it below).
    // While a random bot's group 2 is active (a battleground, WLO3) both passes learn nothing
    // a level may open a glyph slot or make a listed glyph usable (economy EC62b); read after the talents
    GlyphReader::RefreshSoon(bot);
    if (bot->GetFreeTalentPoints() <= 0)
    {
        factory.InitSecondTalentGroup(false);
        return;
    }

    // The free points are spent as a player does: the talents the bot has stay
    uint8 const tab = AiFactory::GetPlayerSpecTab(bot);
    bool const playedCat = druid::PlaysCat(bot);
    factory.InitTalentsTree(true, true, false);
    factory.InitPetTalents();
    // The engines are built for the tree: the first point can move the bot off its class's default one, and Thick Hide
    // a feral druid from cat to bear
    if (AiFactory::GetPlayerSpecTab(bot) != tab || druid::PlaysCat(bot) != playedCat)
        botAI->ResetStrategies();
}

// The level-up's announcement and class quests; the bot learns no spell here (planner PW25)
void AutoMaintenanceOnLevelupAction::AutoLearnSpell()
{
    BroadcastHelper::BroadcastLevelup(botAI, bot);

    // The class quests due at the level-up (upkeep WU21a): a governed bot's automatic and failed ones
    if (Planner::ClassQuestCompletion::Governed(bot))
        Planner::ClassQuestCompletion::Request(bot, Planner::ClassQuests::When::LevelUp);
}
