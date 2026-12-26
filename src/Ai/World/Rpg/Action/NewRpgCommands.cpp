/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <string>
#include <vector>

#include "BotTravel.h"
#include "BridgeGoals.h"
#include "NewRpgAction.h"
#include "NewRpgStatusEnd.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotTextMgr.h"
#include "QuestDef.h"
#include "SharedDefines.h"
#include "WorldSession.h"

namespace
{
// A command that changes what the bot does is its master's or a game master's; the bot's own is a game master's at the
// console (`playerbots exec`)
bool MayOrder(PlayerbotAI* botAI, Player* from)
{
    Player* const master = botAI->GetMaster();
    return from == botAI->GetBot() || (master && master->GetGUID() == from->GetGUID()) ||
           (from->GetSession() && from->GetSession()->GetSecurity() >= SEC_GAMEMASTER);
}

struct Reply
{
    char const* key;
    char const* text;
};

// CN.78: what the bot says to "do this quest"
Reply ReplyOf(Planner::GoalApply::BridgeAnswer answer)
{
    using Planner::GoalApply::BridgeAnswer;
    switch (answer)
    {
        case BridgeAnswer::Done:
            return {"rpg_do_quest_started", "I'm on it: %quest."};
        case BridgeAnswer::NotPlanner:
            return {"rpg_do_quest_not_led", "I don't go questing on my own, so I can't do %quest for you."};
        case BridgeAnswer::GoalHeld:
            return {"rpg_do_quest_group", "My group decides what we do next, so %quest has to wait."};
        case BridgeAnswer::NoSuchQuest:
            return {"rpg_do_quest_not_taken", "I don't have %quest in my quest log."};
        default:
            return {"rpg_do_quest_refused", "I can't do anything for %quest right now."};
    }
}
}  // namespace

void TellRpgStatusAction::WhisperStatusChange(Player* owner, std::string const& statusName)
{
    std::string msg = PlayerbotTextMgr::instance().GetBotTextOrDefault(
        RPG_STATUS_CHANGED_KEY, RPG_STATUS_CHANGED_DEFAULT,
        {{"%status", statusName}});
    bot->Whisper(msg, LANG_UNIVERSAL, owner);
}

bool TellRpgStatusAction::Execute(Event event)
{
    Player* owner = event.getOwner();
    if (!owner)
        return false;

    std::string const text = event.getParam();
    if (text.empty())
    {
        std::string out = botAI->rpgInfo.ToString(botAI->GetTravel().Trip());
        bot->Whisper(out.c_str(), LANG_UNIVERSAL, owner);
        return true;
    }

    if (!MayOrder(botAI, owner))
    {
        std::string msg = PlayerbotTextMgr::instance().GetBotTextOrDefault(
            "rpg_debug_permission_error",
            "Only your master or a GM can change my rpg status.", {});
        bot->Whisper(msg, LANG_UNIVERSAL, owner);
        return false;
    }

    NewRpgStatus status = NewRpgInfo::StatusFromString(text);
    auto const start = [this](NewRpgInfo::RpgData next)
    { RpgStatus::Start(botAI, std::move(next), "order", StatusEnd::Outcome::Ordered); };

    if (status == RPG_IDLE)
    {
        botAI->GetTravel().CancelLootInteraction("order");
        RpgStatus::End(botAI, StatusEnd::Outcome::Ordered);  // a trip writes its abort rows (abort:order)
        WhisperStatusChange(owner, "IDLE");
        return true;
    }
    else if (status == RPG_REST)
    {
        start(NewRpgInfo::Rest{});
        bot->SetStandState(UNIT_STAND_STATE_SIT);
        WhisperStatusChange(owner, "REST");
        return true;
    }
    else if (status == RPG_WANDER_RANDOM)
    {
        start(NewRpgInfo::WanderRandom{});
        WhisperStatusChange(owner, "WANDER_RANDOM");
        return true;
    }
    else if (status == RPG_WANDER_NPC)
    {
        start(NewRpgInfo::WanderNpc{});
        WhisperStatusChange(owner, "WANDER_NPC");
        return true;
    }
    else if (status == RPG_GO_GRIND)
    {
        WorldPosition pos = SelectRandomGrindPos(bot);
        if (pos == WorldPosition())
        {
            std::string msg = PlayerbotTextMgr::instance().GetBotTextOrDefault(
                "rpg_no_grind_pos_error", "No grind position available.", {});
            bot->Whisper(msg, LANG_UNIVERSAL, owner);
            return false;
        }
        start(NewRpgInfo::GoGrind{pos});
        WhisperStatusChange(owner, "GO_GRIND");
        return true;
    }
    else if (status == RPG_GO_CAMP)
    {
        WorldPosition pos = SelectRandomCampPos(bot);
        if (pos == WorldPosition())
        {
            std::string msg = PlayerbotTextMgr::instance().GetBotTextOrDefault(
                "rpg_no_camp_pos_error", "No camp position available.", {});
            bot->Whisper(msg, LANG_UNIVERSAL, owner);
            return false;
        }
        start(NewRpgInfo::GoCamp{pos});
        WhisperStatusChange(owner, "GO_CAMP");
        return true;
    }
    else if (status == RPG_TRAVEL_FLIGHT)
    {
        uint32 flightMasterEntry = 0;
        WorldPosition flightMasterPos;
        std::vector<uint32> path;
        if (!SelectRandomFlightTaxiNode(flightMasterEntry, flightMasterPos, path))
        {
            std::string msg = PlayerbotTextMgr::instance().GetBotTextOrDefault(
                "rpg_no_flight_path_error", "No flight path available.", {});
            bot->Whisper(msg, LANG_UNIVERSAL, owner);
            return false;
        }
        start(NewRpgInfo::TravelFlight{flightMasterEntry, flightMasterPos, std::move(path)});
        WhisperStatusChange(owner, "TRAVEL_FLIGHT");
        return true;
    }
    else if (status == RPG_OUTDOOR_PVP)
    {
        start(NewRpgInfo::OutdoorPvP{});
        WhisperStatusChange(owner, "OUTDOOR_PVP");
        return true;
    }
    else if (status == RPG_DO_GATHER)
    {
        if (!botAI->HasSkill(SKILL_HERBALISM) && !botAI->HasSkill(SKILL_MINING))
        {
            std::string msg = PlayerbotTextMgr::instance().GetBotTextOrDefault(
                "rpg_gather_no_profession_error", "I have neither Herbalism nor Mining, so I can't gather.", {});
            bot->Whisper(msg, LANG_UNIVERSAL, owner);
            return false;
        }
        start(NewRpgInfo::DoGather{});
        WhisperStatusChange(owner, "DO_GATHER");
        return true;
    }

    std::string msg = PlayerbotTextMgr::instance().GetBotTextOrDefault(
        "rpg_unknown_status_error",
        "Unknown rpg status. Options: idle, rest, wander random, wander npc, "
        "go grind, go camp, travel flight, outdoor pvp, do gather.", {});
    bot->Whisper(msg, LANG_UNIVERSAL, owner);
    return false;
}

bool StartRpgDoQuestAction::Execute(Event event)
{
    Player* owner = event.getOwner();
    if (!owner)
        return false;

    PlayerbotTextMgr& texts = PlayerbotTextMgr::instance();
    if (!MayOrder(botAI, owner))
    {
        bot->Whisper(texts.GetBotTextOrDefault("rpg_debug_permission_error",
                                               "Only your master or a GM can change my rpg status.", {}),
                     LANG_UNIVERSAL, owner);
        return false;
    }

    std::string const text = event.getParam();
    PlayerbotChatHandler ch(owner);
    uint32 const questId = ch.extractQuestId(text);
    Quest const* const quest = sObjectMgr->GetQuestTemplate(questId);
    if (!quest)
    {
        bot->Whisper(
            texts.GetBotTextOrDefault("rpg_invalid_quest_error", "Invalid quest %quest_id", {{"%quest_id", text}}),
            LANG_UNIVERSAL, owner);
        return false;
    }
    Planner::GoalApply::BridgeAnswer const answer = Planner::DoOnlyQuest(botAI, bot, questId);
    Reply const reply = ReplyOf(answer);
    bot->Whisper(texts.GetBotTextOrDefault(reply.key, reply.text, {{"%quest", quest->GetTitle()}}), LANG_UNIVERSAL,
                 owner);
    return answer == Planner::GoalApply::BridgeAnswer::Done;
}
