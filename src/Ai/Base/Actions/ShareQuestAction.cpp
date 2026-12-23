/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ShareQuestAction.h"
#include "Event.h"
#include "ObjectAccessor.h"
#include "PlayerbotOperation.h"
#include "PlayerbotTextMgr.h"
#include "PlayerbotWorldThreadProcessor.h"
#include "Playerbots.h"
#include "QuestShare.h"

namespace
{
// The share offers the quest to the party and writes into its members: the world thread handles it (map chunks MC34).
// The group's bots answer there by their own check, as no packet of a bot's share reaches their engines
class QuestShareOperation : public PlayerbotOperation
{
public:
    QuestShareOperation(ObjectGuid botGuid, uint32 questId) : _botGuid(botGuid), _questId(questId) {}

    bool Execute() override
    {
        Player* bot = ObjectAccessor::FindPlayer(_botGuid);
        if (!bot)
            return false;

        QuestShare::GiveShare(bot, _questId, 0);
        return true;
    }

    ObjectGuid GetBotGuid() const override { return _botGuid; }
    uint32 GetPriority() const override { return 50; }
    std::string GetName() const override { return "QuestShare"; }
    bool IsValid() const override { return ObjectAccessor::FindPlayer(_botGuid) != nullptr; }

private:
    ObjectGuid _botGuid;
    uint32 _questId;
};

void ShareQuest(Player* bot, uint32 questId)
{
    PlayerbotWorldThreadProcessor::instance().RunNowOrQueue(
        std::make_unique<QuestShareOperation>(bot->GetGUID(), questId));
}
}  // namespace

bool ShareQuestAction::Execute(Event event)
{
    std::string const link = event.getParam();
    // The requester (a bridge conversation partner) stands in for a master
    Player* requester = GetMaster() ? GetMaster() : event.getOwner();
    if (!requester)
        return false;

    PlayerbotChatHandler handler(requester);
    uint32 entry = handler.extractQuestId(link);
    if (!entry)
        return false;

    Quest const* quest = sObjectMgr->GetQuestTemplate(entry);
    if (!quest)
        return false;

    // remove all quest entries for 'entry' from quest log
    for (uint16 slot = 0; slot < bot->GetQuestLogSize(); ++slot)
    {
        uint32 logQuest = bot->GetQuestSlotQuestId(slot);
        if (logQuest == entry)
        {
            ShareQuest(bot, entry);
            botAI->TellMaster(PlayerbotTextMgr::instance().GetBotTextOrDefault(
                "quest_shared", "Quest shared", {}));
            return true;
        }
    }

    return false;
}

bool AutoShareQuestAction::Execute(Event /*event*/)
{
    bool shared = false;

    for (uint16 slot = 0; slot < bot->GetQuestLogSize(); ++slot)
    {
        uint32 logQuest = bot->GetQuestSlotQuestId(slot);
        Quest const* quest = sObjectMgr->GetQuestTemplate(logQuest);

        if (!quest)
            continue;

        bool partyNeedsQuest = false;

        for (GroupReference* itr = bot->GetGroup()->GetFirstMember(); itr != nullptr; itr = itr->next())
        {
            Player* player = itr->GetSource();

            if (!player || player == bot || !player->IsInWorld() || !botAI->IsSafe(player)) // skip self
                continue;

            if (bot->GetDistance(player) > 10)
                continue;

            if (!player->SatisfyQuestStatus(quest, false))
                continue;

            if (player->GetQuestStatus(logQuest) == QUEST_STATUS_COMPLETE)
                continue;

            if (!player->CanTakeQuest(quest, false))
                continue;

            if (!player->SatisfyQuestLog(false))
                continue;

            if (player->GetDivider())
                continue;

            if (auto botAI = GET_PLAYERBOT_AI(player))
            {
                if (PAI_VALUE(uint8, "free quest log slots") < 15 || !urand(0,5))
                {
                    WorldPacket packet(CMSG_PUSHQUESTTOPARTY, 20);
                    packet << logQuest;
                    botAI->HandleMasterIncomingPacket(packet);
                }
            }
            else
                partyNeedsQuest = true;
        }

        if (!partyNeedsQuest)
            continue;

        ShareQuest(bot, logQuest);
        botAI->TellMaster(PlayerbotTextMgr::instance().GetBotTextOrDefault(
            "quest_shared", "Quest shared", {}));
        shared = true;
    }

    return shared;
}

bool AutoShareQuestAction::isUseful()
{
    return bot->GetGroup() && !IsRealPlayer(botAI->GetMaster());
}
