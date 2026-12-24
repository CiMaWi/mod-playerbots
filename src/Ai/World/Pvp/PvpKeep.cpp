/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PvpKeep.h"

#include <memory>
#include <string>
#include <unordered_map>

#include "BotRowStore.h"
#include "DatabaseEnv.h"
#include "FightEnthusiasm.h"
#include "GameTime.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotOperation.h"
#include "PlayerbotWorldThreadProcessor.h"
#include "Playerbots.h"
#include "PlayerbotsDatabase.h"
#include "ThreadCheck.h"

namespace WorldPvp
{
namespace
{
struct KeptPolicy
{
    static char const* Name() { return "world pvp"; }

    // Both statements in one transaction: a stop between them loses nothing
    static void Save(uint32 guid, PvpKeep::Kept const& kept)
    {
        PlayerbotsDatabaseTransaction transaction = PlayerbotsDatabase.BeginTransaction();
        transaction->Append(PvpKeep::DeleteText(guid));
        std::string const insert = PvpKeep::InsertText(guid, kept);
        if (!insert.empty())
            transaction->Append(insert);
        PlayerbotsDatabase.CommitTransaction(transaction);
    }
};

using KeptStore = BotRowStore<PvpKeep::Kept, KeptPolicy>;

KeptStore& Rows() { return KeptStore::Instance(); }

// World thread: the live state into the store
void StoreNow(PlayerbotAI* botAI)
{
    PLAYERBOT_CHECK_WORLD_THREAD("WorldPvp::StoreNow");
    if (!botAI->IsPersistentBot())
        return;
    if (std::optional<PvpKeep::Kept> const kept = KeptNow(botAI))
        Rows().Replace(botAI->GetBot()->GetGUID().GetCounter(), [&kept](PvpKeep::Kept const*) { return *kept; });
}

// Carries no state, only the bot: a save that runs after the bot's logout or delete finds no bot and writes nothing
// over the logout's row
class KeptSaveOperation : public PlayerbotOperation
{
public:
    explicit KeptSaveOperation(ObjectGuid bot) : _bot(bot) {}

    bool Execute() override
    {
        Player* const bot = ObjectAccessor::FindConnectedPlayer(_bot);
        PlayerbotAI* const botAI = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
        if (!botAI)
            return false;
        StoreNow(botAI);
        return true;
    }

    ObjectGuid GetBotGuid() const override { return _bot; }
    std::string GetName() const override { return "WorldPvpKeptSave"; }

private:
    ObjectGuid _bot;
};

uint32 Now() { return static_cast<uint32>(GameTime::GetGameTime().count()); }
}  // namespace

void LoadKept()
{
    PLAYERBOT_CHECK_WORLD_THREAD("WorldPvp::LoadKept");
    std::unordered_map<uint32, PvpKeep::Kept> loaded;
    if (QueryResult result = PlayerbotsDatabase.Query("SELECT guid, kind, other, value, time FROM playerbots_bot_pvp"))
    {
        do
        {
            Field* fields = result->Fetch();
            PvpKeep::AddRow(loaded[fields[0].Get<uint32>()], {fields[1].Get<uint8>(), fields[2].Get<uint32>(),
                                                              fields[3].Get<double>(), fields[4].Get<uint32>()});
        } while (result->NextRow());
    }
    for (auto const& [guid, kept] : loaded)
        Rows().LoadRow(guid, kept);

    LOG_INFO("playerbots", "World PvP: loaded what {} bots keep", Rows().Size());
    Rows().RegisterForget();
}

std::optional<PvpKeep::Kept> FindKept(PlayerbotAI* botAI)
{
    if (!botAI->IsPersistentBot())
        return std::nullopt;
    return Rows().Find(botAI->GetBot()->GetGUID().GetCounter());
}

void SaveKept(PlayerbotAI* botAI)
{
    if (botAI->IsPersistentBot())
        PlayerbotWorldThreadProcessor::instance().RunNowOrQueue(
            std::make_unique<KeptSaveOperation>(botAI->GetBot()->GetGUID()));
}

void OnKeptLogin(PlayerbotAI* botAI)
{
    if (FindKept(botAI))
        StartEnthusiasm(botAI);
}

void OnKeptLogout(PlayerbotAI* botAI) { StoreNow(botAI); }

bool KilledBy(PlayerbotAI* botAI, ObjectGuid player)
{
    if (!botAI || !player.IsPlayer())
        return false;
    if (botAI->enthusiasm)
        return PvpKeep::Knows(botAI->enthusiasm->killers, player.GetCounter(), Now());
    std::optional<PvpKeep::Kept> const kept = FindKept(botAI);
    return kept && PvpKeep::Knows(kept->killers, player.GetCounter(), Now());
}
}  // namespace WorldPvp
