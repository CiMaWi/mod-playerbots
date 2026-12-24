/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "FlagAction.h"
#include "Event.h"
#include "PlayerbotTextMgr.h"
#include "Playerbots.h"
#include "PvpFlag.h"
#include "Timer.h"
#include "WorldPvpConfig.h"

bool FlagAction::TellUsage()
{
    botAI->TellError("Usage: flag cloak/helm/pvp on/set/off/clear/toggle/?");
    return false;
}

// The person's order (WP58): the flag's owner keeps it until the person takes it back
bool FlagAction::OrderPvpFlag(bool raise)
{
    if (!sPlayerbotAIConfig.WorldPvp.Enable)
    {
        botAI->TellMaster(PlayerbotTextMgr::instance().GetBotTextOrDefault("pvp_flag_switched_off",
                                                                           "World PvP is off on this server.", {}));
        return false;
    }
    if (raise)
        WorldPvp::Raise(botAI, WorldPvp::FlagReason::Order);
    else
        WorldPvp::Drop(botAI, WorldPvp::FlagReason::Order);
    // Now, so that the answer below tells the flag as it is
    WorldPvp::UpdateFlag(botAI, bot, getMSTime());
    if (WorldPvp::Reasons(botAI) || !bot->HasPlayerFlag(PLAYER_FLAGS_IN_PVP))
        return true;
    botAI->TellMaster(PlayerbotTextMgr::instance().GetBotTextOrDefault(
        "pvp_flag_waits_clear", "I will turn my PvP flag off once no enemy is near.", {}));
    return false;
}

bool FlagAction::Execute(Event event)
{
    std::string const cmd = event.getParam();
    std::vector<std::string> ss = split(cmd, ' ');
    if (ss.size() != 2)
        return TellUsage();

    bool setFlag = (ss[1] == "set" || ss[1] == "on");
    bool clearFlag = (ss[1] == "clear" || ss[1] == "off");
    bool toggleFlag = (ss[1] == "toggle");
    if (ss[0] == "pvp")
    {
        if (botAI->IsPersistentBot())
        {
            bool const ordered = WorldPvp::HasReason(WorldPvp::Reasons(botAI), WorldPvp::FlagReason::Order);
            if ((setFlag || clearFlag || toggleFlag) && !OrderPvpFlag(setFlag || (toggleFlag && !ordered)))
                return true;
        }
        else if (setFlag)
            bot->SetPvP(true);
        else if (clearFlag)
            bot->SetPvP(false);
        else if (toggleFlag)
            bot->SetPvP(!bot->IsPvP());

        std::ostringstream out;
        out << ss[0] << " flag is " << chat->FormatBoolean(bot->IsPvP());
        botAI->TellMaster(out.str());
        return true;
    }

    uint32 playerFlags = 0;
    if (ss[0] == "cloak")
        playerFlags = PLAYER_FLAGS_HIDE_CLOAK;
    else if (ss[0] == "helm")
        playerFlags = PLAYER_FLAGS_HIDE_HELM;
    else
        return TellUsage();

    if (clearFlag)
        bot->SetFlag(PLAYER_FLAGS, playerFlags);
    else if (setFlag)
        bot->RemoveFlag(PLAYER_FLAGS, playerFlags);
    else if (toggleFlag && bot->HasFlag(PLAYER_FLAGS, playerFlags))
        bot->RemoveFlag(PLAYER_FLAGS, playerFlags);
    else if (toggleFlag && !bot->HasFlag(PLAYER_FLAGS, playerFlags))
        bot->SetFlag(PLAYER_FLAGS, playerFlags);

    std::ostringstream out;
    out << ss[0] << " flag is " << chat->FormatBoolean(!bot->HasFlag(PLAYER_FLAGS, playerFlags));
    botAI->TellMaster(out.str());
    return true;
}
