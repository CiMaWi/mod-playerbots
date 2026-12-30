/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <string_view>

#include "AiObjectContext.h"
#include "Chat.h"
#include "ChatCommandTags.h"
#include "CommandShared.h"
#include "FightListValue.h"
#include "PlayerbotAI.h"
#include "PvpFlag.h"
#include "PvpPlace.h"
#include "PvpThreat.h"
#include "ScriptMgr.h"
#include "WorldPvp.h"

using namespace Acore::ChatCommands;

class playerbots_fight_commandscript : public CommandScript
{
public:
    playerbots_fight_commandscript() : CommandScript("playerbots_fight_commandscript") {}

    ChatCommandTable GetCommands() const override
    {
        // World PvP (WP23): enthusiasm shows a bot's value and thresholds and sets the value. list (VW5): who is in a
        // bot's fight, with the names of players around it, so it is for game masters. flag (WP58): the bot's PvP flag
        // and why; it also raises the flag for a test, and the bot's own choice (WP59). threats (WP66): which enemy
        // players around the bot it keeps away from. choose (dungeons-5 DN11): a chosen fight that has not begun
        static ChatCommandTable playerbotsFightCommandTable = {
            {"enthusiasm", HandleFightEnthusiasmCommand, SEC_GAMEMASTER, Console::Yes},
            {"list", HandleFightListCommand, SEC_GAMEMASTER, Console::Yes},
            {"flag", HandleFightFlagCommand, SEC_GAMEMASTER, Console::Yes},
            {"threats", HandleFightThreatsCommand, SEC_GAMEMASTER, Console::Yes},
            {"place", HandleFightPlaceCommand, SEC_PLAYER, Console::Yes},
            {"choose", HandleFightChooseCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsCommandTable = {
            {"fight", playerbotsFightCommandTable},
        };

        static ChatCommandTable commandTable = {
            {"playerbots", playerbotsCommandTable},
        };

        return commandTable;
    }

    // `playerbots fight enthusiasm <bot> [set|rise <0..100>]`: the bot's enthusiasm, its thresholds and the cached
    // terms; `set` and `rise` write the value (a cheat). The world thread runs commands between map updates, so the
    // bot's AI is read and written here directly
    static bool HandleFightEnthusiasmCommand(ChatHandler* handler, PlayerIdentifier target, Tail rest)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        return botAI && WorldPvp::HandleEnthusiasmCommand(handler, botAI, std::string_view(rest));
    }

    // `playerbots fight list <bot> [expect=..]` (VW5): who is in the bot's fight and why (FightListValue.h)
    static bool HandleFightListCommand(ChatHandler* handler, PlayerIdentifier target, Tail rest)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        return botAI && FightListValue::HandleCommand(handler, botAI, std::string_view(rest));
    }

    // `playerbots fight flag <bot> [test|willing on|off] | clear | expire` (WP58): the bot's PvP flag, its reasons and
    // timer (PvpFlag.h)
    static bool HandleFightFlagCommand(ChatHandler* handler, PlayerIdentifier target, Tail rest)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        return botAI && WorldPvp::HandleFlagCommand(handler, botAI, std::string_view(rest));
    }

    // `playerbots fight threats <bot> [expect=..]` (WP66): the enemy players the bot sees and what each is to it
    // (PvpThreat.h)
    static bool HandleFightThreatsCommand(ChatHandler* handler, PlayerIdentifier target, Tail rest)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        return botAI && WorldPvp::HandleThreatsCommand(handler, botAI, std::string_view(rest));
    }

    // `playerbots fight place <bot> [expect=elsewhere]` (WP68): the grounds the bot gave up (PvpPlace.h)
    static bool HandleFightPlaceCommand(ChatHandler* handler, PlayerIdentifier target, Tail rest)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        return botAI && WorldPvp::HandlePlaceCommand(handler, botAI, std::string_view(rest));
    }

    // `playerbots fight choose <bot> <entry>` (a test's fixture, dungeons-5 DN11): the nearest living creature of the
    // entry within 60 yd becomes the bot's victim and its combat engine starts, no blow struck and nobody in combat:
    // the state a dungeon tank's walk-in leaves when the creature then fights nobody
    static bool HandleFightChooseCommand(ChatHandler* handler, PlayerIdentifier target, uint32 entry)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;
        Player* const bot = botAI->GetBot();
        Creature* const creature = bot->FindNearestCreature(entry, 60.0f);
        if (!creature || !bot->IsValidAttackTarget(creature))
        {
            handler->SendErrorMessage("FIGHT choose {}: no creature {} to attack within 60 yd", bot->GetName(), entry);
            return false;
        }
        bot->SetSelection(creature->GetGUID());
        botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Set(creature);
        bool const attacks = bot->Attack(creature, PlayerbotAI::IsMelee(bot));
        botAI->ChangeEngine(BOT_STATE_COMBAT);
        handler->PSendSysMessage("FIGHT choose {}: {}, {:.1f} yd, combat {}", bot->GetName(),
                                 attacks ? "ok" : "error, no attack", bot->GetDistance(creature),
                                 bot->IsInCombat() ? 1 : 0);
        return true;
    }
};

void AddPlayerbotsFightCommandscript() { new playerbots_fight_commandscript(); }
