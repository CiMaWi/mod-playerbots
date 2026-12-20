/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "AutoMaintenanceOnLevelupAction.h"

#include "BankRulesInput.h"
#include "BotKind.h"
#include "BroadcastHelper.h"
#include "ClassQuestCompletion.h"
#include "EventLog.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotFactory.h"
#include "RandomPlayerbotMgr.h"
#include "SharedDefines.h"
#include "SpellMgr.h"
#include "StartingHistoryRules.h"
#include "Upkeep.h"
#include "WorldLog.h"

namespace
{
constexpr char const* SOURCE_LEVELUP = "levelup_maintenance";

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
    // The world log's mark that the level-up maintenance ran, also for a bot it hands nothing out to (WU15b)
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
    AutoUpgradeEquip();
    BankMail::RefreshCarriedKeeps(botAI);  // the kept gear is decided again at the new level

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
    bool const isRandomBot = sRandomPlayerbotMgr.IsRandomBot(bot);
    if (!(isRandomBot ? sPlayerbotAIConfig.AutoPickTalents
                      : sPlayerbotAIConfig.AutoPickTalentsForPlayerControlledBots))
        return;

    PlayerbotFactory factory(bot, bot->GetLevel());
    // The core adds the level's point to the active group only: the free points are the active group's, and the
    // second group of a random bot learns its link on all the same (loadouts WLO1b; InitTalentsTree does it below).
    // While a random bot's group 2 is active (a battleground, WLO3) both passes learn nothing
    if (bot->GetFreeTalentPoints() <= 0)
    {
        if (isRandomBot)
            factory.InitSecondTalentGroup(false);
        return;
    }

    // The free points are spent as a player does; the premade spec is laid over the choices (reset) only for a bot
    // granted the kind, so a persistent bot keeps the talents it has
    bool const reset = isRandomBot && Upkeep::Granted(bot, UpkeepKind::Talent);
    factory.InitTalentsTree(true, true, reset);
    if (reset)
        EventLog::Honesty(bot, EventLog::HonestyKind::Talent, SOURCE_LEVELUP);
    factory.InitPetTalents();
}

void AutoMaintenanceOnLevelupAction::AutoLearnSpell()
{
    std::ostringstream out;
    LearnSpells(&out);

    if (!out.str().empty())
    {
        std::string const temp = out.str();
        out.seekp(0);
        out << "Learned spells: ";
        out << temp;
        out.seekp(-2, out.cur);
        out << ".";
        botAI->TellMaster(out);
    }
    return;
}

void AutoMaintenanceOnLevelupAction::LearnSpells(std::ostringstream* out)
{
    BroadcastHelper::BroadcastLevelup(botAI, bot);
    if (sPlayerbotAIConfig.AutoLearnTrainerSpells && sRandomPlayerbotMgr.IsRandomBot(bot))
        LearnTrainerSpells(out);

    // The class quests due at the level-up (upkeep WU21a): a governed bot's automatic and failed ones always; for a
    // random bot not governed (it keeps no possessions), every one at or below its level while AutoLearnQuestSpells
    // is on
    if (Planner::ClassQuestCompletion::Governed(bot) ||
        (sPlayerbotAIConfig.AutoLearnQuestSpells && sRandomPlayerbotMgr.IsRandomBot(bot)))
        Planner::ClassQuestCompletion::Request(bot, Planner::ClassQuests::When::LevelUp);
}

void AutoMaintenanceOnLevelupAction::LearnTrainerSpells(std::ostringstream* /*out*/)
{
    PlayerbotFactory factory(bot, bot->GetLevel());
    bool const persistentBot = BotKind::IsPersistentBot(bot);
    // InitSkills ends with the professions, which hand themselves out (kind Profession, one row)
    if (!Upkeep::HandOut(bot, UpkeepKind::WeaponSkill, persistentBot, SOURCE_LEVELUP,
                         [&factory] { factory.InitSkills(); }))
        factory.InitProfessionSkills(SOURCE_LEVELUP);
    Upkeep::HandOut(
        bot, UpkeepKind::TrainerSpell, persistentBot, SOURCE_LEVELUP, [&factory] { factory.InitClassSpells(); },
        [&factory] { factory.InitAvailableSpells(); });
    Upkeep::HandOut(bot, UpkeepKind::Pet, persistentBot, SOURCE_LEVELUP, [&factory] { factory.InitPet(); });
}

std::string const AutoMaintenanceOnLevelupAction::FormatSpell(SpellInfo const* sInfo)
{
    std::ostringstream out;
    std::string const rank = sInfo->Rank[0];

    if (rank.empty())
        out << "|cffffffff|Hspell:" << sInfo->Id << "|h[" << sInfo->SpellName[LOCALE_enUS] << "]|h|r";
    else
        out << "|cffffffff|Hspell:" << sInfo->Id << "|h[" << sInfo->SpellName[LOCALE_enUS] << " " << rank << "]|h|r";

    return out.str();
}

void AutoMaintenanceOnLevelupAction::AutoUpgradeEquip()
{
    if (!sRandomPlayerbotMgr.IsRandomBot(bot))
        return;

    PlayerbotFactory factory(bot, bot->GetLevel());
    bool const keepsPossessions = BotKind::KeepsPossessions(bot);
    bool const persistentBot = BotKind::IsPersistentBot(bot);
    bool had = keepsPossessions && HasHearthstone(bot);

    // The cleanup clears the way for the restock below: a bot not granted it keeps what it bought (the five
    // consumable kinds are honest together, UpkeepRules.h)
    if (Upkeep::Granted(bot, UpkeepKind::Consumable, persistentBot))
    {
        factory.CleanupConsumables();
        NoteHearthstoneLoss(bot, had, "cleanup consumables");
    }

    Upkeep::HandOut(bot, UpkeepKind::Ammo, persistentBot, SOURCE_LEVELUP, [&factory] { factory.InitAmmo(); });
    Upkeep::HandOut(bot, UpkeepKind::Reagent, persistentBot, SOURCE_LEVELUP, [&factory] { factory.InitReagents(); });
    Upkeep::HandOut(bot, UpkeepKind::Food, persistentBot, SOURCE_LEVELUP, [&factory] { factory.InitFood(); });
    auto const consumables = [&factory] { factory.InitConsumables(); };
    auto const potions = [&factory] { factory.InitPotions(); };
    if (bot->getClass() == CLASS_ROGUE)  // a rogue's consumables are its poisons
    {
        Upkeep::HandOut(bot, UpkeepKind::Poison, persistentBot, SOURCE_LEVELUP, consumables);
        Upkeep::HandOut(bot, UpkeepKind::Consumable, persistentBot, SOURCE_LEVELUP, potions);
    }
    else
        Upkeep::HandOut(bot, UpkeepKind::Consumable, persistentBot, SOURCE_LEVELUP, consumables, potions);
    NoteHearthstoneLoss(bot, had, "restock");

    // A persistent bot's gear comes from the world: the factory only creates it
    if (sPlayerbotAIConfig.AutoUpgradeEquip && Upkeep::Granted(persistentBot))
    {
        factory.InitEquipment(true);
        NoteHearthstoneLoss(bot, had, "equipment");
        EventLog::Honesty(bot, EventLog::HonestyKind::Item, SOURCE_LEVELUP);
    }
}
