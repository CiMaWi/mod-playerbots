/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "AcceptQuestAction.h"
#include "Event.h"
#include "EventLog.h"
#include "NewRpgHelpers.h"
#include "PlayerbotTextMgr.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "WorldLog.h"

bool AcceptAllQuestsAction::ProcessQuest(Quest const* quest, Object* questGiver)
{
    // A bot's own accept-all asks the quest log's one accept when the rule covers it (questing WQ34); a master's
    // "accept" command does not
    if (!byCommand && !NewRpgHelpers::LogAccepts(botAI, bot, quest))
        return false;

    if (!AcceptQuest(quest, questGiver->GetGUID())) return false;

    auto text_quest = ChatHelper::FormatQuest(quest);
    bot->PlayDistanceSound(620);

    if (botAI->HasStrategy("debug quest", BotState::BOT_STATE_NON_COMBAT) || botAI->HasStrategy("debug rpg", BotState::BOT_STATE_COMBAT))
    {
        LOG_INFO("playerbots", "{} => Quest [{}] accepted", bot->GetName(), quest->GetTitle());
        std::string text = PlayerbotTextMgr::instance().GetBotTextOrDefault(
            "quest_accept_debug",
            "Quest [%quest] accepted",
            {{"%quest", text_quest}});
        bot->Say(text, LANG_UNIVERSAL);
    }

    return true;
}

bool AcceptQuestAction::Execute(Event event)
{
    Player* requester = event.getOwner() ? event.getOwner() : GetMaster();
    if (!requester)
        return false;

    Player* bot = botAI->GetBot();
    uint64_t guid = 0;
    uint32 quest = 0;

    std::string const text = event.getParam();
    PlayerbotChatHandler ch(requester);
    quest = ch.extractQuestId(text);

    bool hasAccept = false;

    if (event.getPacket().empty())
    {
        GuidVector npcs = AI_VALUE(GuidVector, "nearest npcs");
        for (auto i = npcs.begin(); i != npcs.end(); i++)
        {
            Unit* unit = botAI->GetUnit(*i);
            if (unit && quest && unit->hasQuest(quest))
            {
                guid = unit->GetGUID().GetRawValue();
                break;
            }
            if (unit && text == "*" && bot->GetDistance(unit) <= INTERACTION_DISTANCE)
                hasAccept |= QuestAction::ProcessQuests(unit);
        }
        GuidVector gos = AI_VALUE(GuidVector, "nearest game objects no los");
        for (auto i = gos.begin(); i != gos.end(); i++)
        {
            GameObject* go = botAI->GetGameObject(*i);
            if (go && quest && go->hasQuest(quest))
            {
                guid = go->GetGUID().GetRawValue();
                break;
            }
            if (go && text == "*" && bot->GetDistance(go) <= INTERACTION_DISTANCE)
                hasAccept |= QuestAction::ProcessQuests(go);
        }
    }
    else
    {
        WorldPacket& p = event.getPacket();
        p.rpos(0);
        p >> guid >> quest;
    }

    if (!quest || !guid)
        return false;

    Quest const* qInfo = sObjectMgr->GetQuestTemplate(quest);
    if (!qInfo)
        return false;

    hasAccept |= AcceptQuest(qInfo, ObjectGuid(guid));

    if (hasAccept)
    {
        std::stringstream ss;
        ss << "AcceptQuestAction [" << qInfo->GetTitle() << "] - [" << std::to_string(qInfo->GetQuestId()) << "]";
        LOG_DEBUG("playerbots", "{}", ss.str().c_str());
        // botAI->TellMaster(ss.str());
    }

    return hasAccept;
}

bool AcceptQuestShareAction::Execute(Event event)
{
    Player* bot = botAI->GetBot();

    WorldPacket& p = event.getPacket();
    p.rpos(0);
    uint32 quest;
    p >> quest;

    if (bot->GetDivider().IsEmpty())
        return false;

    Quest const* qInfo = sObjectMgr->GetQuestTemplate(quest);
    if (!qInfo)
    {
        bot->SetDivider(ObjectGuid::Empty);
        return false;
    }

    quest = qInfo->GetQuestId();

    // GC7: the sharer, who need not be the master, gets the game's party message for the answer
    Player* sharer = ObjectAccessor::FindPlayer(bot->GetDivider());
    bot->SetDivider(ObjectGuid::Empty);

    // A person's refusal writes its row here; a mate's share writes its own (QuestShare::GiveShare)
    auto const refuse = [&](QuestShareMessages message, char const* why, char const* textKey, char const* text)
    {
        if (sharer)
            sharer->SendPushToPartyResponse(bot, message);
        if (sharer && IsPersonPlayer(sharer))
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Share, "refused", why, 0.0f, {}, quest);
        botAI->TellError(PlayerbotTextMgr::instance().GetBotTextOrDefault(textKey, text, {}));
        return false;
    };

    // The core adds an auto-accept quest itself before this action runs (HandlePushQuestToParty), and marks the sharer
    // only for a bot that did not have it: holding it here is a take
    bool const coreAdded = bot->HasQuest(quest);
    if (coreAdded && !qInfo->IsAutoAccept())
        return refuse(QUEST_PARTY_MSG_HAVE_QUEST, "have", "quest_already_have_error", "I have this quest");

    if (!coreAdded && (!bot->CanTakeQuest(qInfo, false) || !bot->CanAddQuest(qInfo, false)))
        return refuse(QUEST_PARTY_MSG_CANT_TAKE_QUEST, "cant_take", "quest_cant_take_error", "I can't take this quest");

    // A bot the quest log's rule covers takes a shared quest the one accept allows (questing WQ34)
    if (!coreAdded && !NewRpgHelpers::LogAccepts(botAI, bot, qInfo))
        return refuse(QUEST_PARTY_MSG_DECLINE_QUEST, "log_rule", "quest_cant_take_error", "I can't take this quest");

    if (sharer)
        sharer->SendPushToPartyResponse(bot, QUEST_PARTY_MSG_ACCEPT_QUEST);

    // A timed quest runs on from its sharer's clock (Player::AddQuest reads only that of the giver)
    if (!coreAdded)
        bot->AddQuest(qInfo, sharer && ReachRule::InReach(bot, sharer) && sharer->HasQuest(quest) ? sharer : nullptr);
    // WS20c (WS.81): AddQuest writes no QuestAccept row (the core's hook sits above it): a share take is a take
    EventLog::Emit(bot, EventLog::EventType::QuestAccept, "share", qInfo->GetQuestId(), bot->GetQuestLevel(qInfo));

    if (bot->CanCompleteQuest(quest))
        bot->CompleteQuest(quest);

    // Runsttren: did not add typeid switch from WorldSession::HandleQuestgiverAcceptQuestOpcode!
    // I think it's not needed, cause typeid should be TYPEID_PLAYER - and this one is not handled
    // there and there is no default case also.

    if (qInfo->GetSrcSpell() > 0)
    {
        bot->CastSpell(bot, qInfo->GetSrcSpell(), true);
    }

    botAI->TellMaster(PlayerbotTextMgr::instance().GetBotTextOrDefault("quest_accept", "Quest accepted", {}));
    return true;
}

bool ConfirmQuestAction::Execute(Event event)
{
    Player* bot = botAI->GetBot();

    WorldPacket& p = event.getPacket();
    p.rpos(0);
    uint32 quest;
    p >> quest;

    // The core marked who asked (HandleQuestgiverAcceptQuestOpcode). This is the answer, taken or not: a kept mark
    // makes the bot busy for every later share
    Player* const starter = ObjectAccessor::FindPlayer(bot->GetDivider());
    bot->SetDivider(ObjectGuid::Empty);

    Quest const* qInfo = sObjectMgr->GetQuestTemplate(quest);

    if (!qInfo)
        return false;

    quest = qInfo->GetQuestId();
    // A bot the quest log's rule covers joins a party's quest the one accept allows (questing WQ34)
    if (!bot->CanTakeQuest(qInfo, false) || !NewRpgHelpers::LogAccepts(botAI, bot, qInfo))
    {
        // can't take quest
        // botAI->TellError("quest_cant_take");
        return false;
    }

    if (bot->CanAddQuest(qInfo, false))
    {
        bool const readable = starter && ReachRule::InReach(bot, starter) && starter->HasQuest(quest);
        bot->AddQuest(qInfo, readable ? starter : nullptr);
        EventLog::Emit(bot, EventLog::EventType::QuestAccept, "share", qInfo->GetQuestId(), bot->GetQuestLevel(qInfo));

        if (bot->CanCompleteQuest(quest))
            bot->CompleteQuest(quest);

        if (qInfo->GetSrcSpell() > 0)
        {
            bot->CastSpell(bot, qInfo->GetSrcSpell(), true);
        }

        // botAI->TellMaster("quest_accept");
        return true;
    }

    return false;
}
