/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PetitionSignAction.h"

#include "ArenaTeam.h"
#include "CharacterCache.h"
#include "Battleground.h"
#include "Event.h"
#include "GuildBook.h"
#include "PetitionMgr.h"
#include "PetitionPackets.h"
#include "PlayerbotOperations.h"
#include "PlayerbotWorldThreadProcessor.h"
#include "Playerbots.h"
#include "RandomPlayerbotMgr.h"

namespace
{
// The petition is shared by its owner and the other signers: the world thread reads it and gives the answer (MC34b)
class PetitionAnswerOperation : public PlayerbotOperation
{
public:
    PetitionAnswerOperation(ObjectGuid botGuid, ObjectGuid petition) : _botGuid(botGuid), _petition(petition) {}

    bool Execute() override
    {
        Player* bot = ObjectAccessor::FindPlayer(_botGuid);
        PlayerbotAI* botAI = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
        Petition const* petition = sPetitionMgr->GetPetition(_petition);
        if (!botAI || !petition || petition->ownerGuid == _botGuid)
            return false;

        // A bot's guild charter is the guild book's
        bool const isArena = petition->petitionType != GUILD_CHARTER_TYPE;
        if (!isArena &&
            sPlayerbotAIConfig.IsInRandomAccountList(sCharacterCache->GetCharacterAccountIdByGuid(petition->ownerGuid)))
        {
            GuildBook::Instance().AnswerOffer(bot, _petition);
            return true;
        }

        Player* owner = ObjectAccessor::FindPlayer(petition->ownerGuid);
        if (!owner)
            return false;

        bool const mayJoin = MayJoin(bot, botAI, petition->petitionType);
        // A random bot answers a person's guild charter by its own rule
        if (mayJoin && !isArena && sRandomPlayerbotMgr.IsRandomBot(bot) && IsPersonPlayer(owner))
        {
            GuildBook::Instance().AnswerPersonCharter(bot, owner, _petition);
            return true;
        }

        bool const accept =
            mayJoin && botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_INVITE, false, owner, true);
        WorldPacket packet = accept ? PetitionPackets::Sign(_petition) : PetitionPackets::Decline(_petition);
        if (accept)
        {
            bot->GetSession()->HandlePetitionSignOpcode(packet);
            bot->Say("Thanks for the invite!", LANG_UNIVERSAL);
        }
        else
            bot->GetSession()->HandlePetitionDeclineOpcode(packet);

        LOG_INFO("playerbots", "Bot {} <{}> {} {} invite", bot->GetGUID().ToString(), bot->GetName(),
                 accept ? "accepts" : "declines", isArena ? "Arena" : "Guild");
        return true;
    }

    ObjectGuid GetBotGuid() const override { return _botGuid; }

    uint32 GetPriority() const override { return 50; }

    std::string GetName() const override { return "PetitionAnswer"; }

    bool IsValid() const override { return ObjectAccessor::FindPlayer(_botGuid) != nullptr; }

private:
    static bool MayJoin(Player* bot, PlayerbotAI* botAI, uint8 type)
    {
        char const* refusal = nullptr;
        if (type != GUILD_CHARTER_TYPE)
        {
            if (bot->GetArenaTeamId(ArenaTeam::GetSlotByType(type)))
                refusal = "Sorry, I am already in such team";
        }
        else if (bot->GetGuildId())
            refusal = "Sorry, I am in a guild already";
        else if (bot->GetGuildIdInvited())
            refusal = "Sorry, I am invited to a guild already";
        if (refusal)
            botAI->TellError(refusal);

        return !refusal;
    }

    ObjectGuid _botGuid;
    ObjectGuid _petition;
};
}  // namespace

bool PetitionSignAction::Execute(Event event)
{
    WorldPacket p(event.getPacket());
    p.rpos(0);
    ObjectGuid petitionGuid;
    p >> petitionGuid;

    return PlayerbotWorldThreadProcessor::instance().RunNowOrQueue(
        std::make_unique<PetitionAnswerOperation>(bot->GetGUID(), petitionGuid));
}
