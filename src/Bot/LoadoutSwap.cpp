/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "LoadoutSwap.h"

#include <algorithm>
#include <memory>
#include <string>

#include "EventLog.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotFactory.h"
#include "PlayerbotOperation.h"
#include "PlayerbotWorldThreadProcessor.h"
#include "Playerbots.h"
#include "RandomPlayerbotMgr.h"

namespace Loadout
{
namespace
{
// The world-thread operation the hooks queue (as PvpGearWearOperation): the bot is found also while it is between
// maps; Converge decides with what it finds then
class LoadoutSwapOperation : public PlayerbotOperation
{
public:
    explicit LoadoutSwapOperation(ObjectGuid botGuid) : m_botGuid(botGuid) {}

    bool Execute() override
    {
        Player* bot = ObjectAccessor::FindConnectedPlayer(m_botGuid);
        if (!bot)
            return false;

        Converge(bot);
        return true;
    }

    ObjectGuid GetBotGuid() const override { return m_botGuid; }

    std::string GetName() const override { return "LoadoutSwap"; }

    bool IsValid() const override { return ObjectAccessor::FindConnectedPlayer(m_botGuid) != nullptr; }

private:
    ObjectGuid m_botGuid;
};

bool OnPvpMap(Player* bot)
{
    Map* const map = bot->FindMap();
    return map && map->IsBattlegroundOrArena();
}

// ActivateSpec, then what the group needs to be whole: the trained ranks carry the group's spec mask, so they are
// taught while it is active (WLO2); group 2's glyph slots that opened after its setup are filled (empty slots only)
void Apply(Player* bot, PlayerbotAI* botAI, uint8 want)
{
    PerfMonitorOperation* const pmo = sPerfMonitor.start(PERF_MON_TOTAL, "Loadout swap");
    float const healthPct = bot->GetHealthPct();
    uint32 const maxMana = bot->GetMaxPower(POWER_MANA);
    float const manaShare = maxMana ? float(bot->GetPower(POWER_MANA)) / float(maxMana) : 1.0f;

    // the core interrupts a cast, saves the action bars, removes the pet, totems and controlled units (the AI summons
    // again) and swaps the talent and glyph auras; no activation spell is cast (WLO.14)
    bot->ActivateSpec(want);

    // the shares stay (other talents change the maximum); a druid in a form loses its mana in ActivateSpec
    bot->SetHealth(std::max<uint32>(1, bot->CountPctFromMaxHealth(healthPct)));
    bot->SetPower(POWER_MANA, uint32(manaShare * float(bot->GetMaxPower(POWER_MANA)) + 0.5f));

    PlayerbotFactory factory(bot, bot->GetLevel());
    factory.LearnTalentSpellRanks();
    if (want == 1)
        factory.InitGlyphs(true);
    bot->SendTalentsInfoData(false);
    // the strategies follow the active group's tree (a healer's PvP build of a damage dealer's PvE one)
    botAI->ResetStrategies();

    if (pmo)
        pmo->finish();
}
}  // namespace

uint8_t WantedGroup(Player* bot) { return LoadoutRules::WantedGroup(OnPvpMap(bot)); }

bool OwnsBuild(Player* bot)
{
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot);
    return botAI && sRandomPlayerbotMgr.IsRandomBot(bot) && !botAI->HasGameClientMaster();
}

LoadoutRules::SwapStep Converge(Player* bot, int8_t want, uint32_t id, bool check)
{
    LoadoutRules::SwapInput in;
    in.want = want < 0 ? WantedGroup(bot) : uint8_t(want ? 1 : 0);
    in.active = bot->GetActiveSpec();
    in.groups = bot->GetSpecsCount();
    in.owned = OwnsBuild(bot);
    in.alive = bot->IsAlive();
    in.inCombat = bot->IsInCombat();
    in.inWorld = bot->IsInWorld();
    in.farTeleport = bot->IsBeingTeleportedFar();
    in.nearTeleport = bot->IsBeingTeleportedNear();
    LoadoutRules::SwapStep const step = LoadoutRules::SwapStepOf(in);
    if (step == LoadoutRules::SwapStep::Swap)
    {
        Apply(bot, GET_PLAYERBOT_AI(bot), in.want);
        // WLO2's reset rule skips a group while group 2 is active: back on group 1 it checks once (O(1) when nothing
        // differs); it tops up no free points, the next level-up's talent pass spends them
        if (check && in.want == 0)
        {
            PlayerbotFactory factory(bot, bot->GetLevel());
            factory.CheckTalentGroups();
        }
    }
    if (char const* const source = LoadoutRules::SwapRowSource(step, in.want))
        EventLog::Emit(bot, EventLog::EventType::Loadout, source, id, 0);
    return step;
}

void QueueConverge(Player* bot)
{
    if (!bot || !GET_PLAYERBOT_AI(bot))
        return;

    PlayerbotWorldThreadProcessor::instance().QueueOperation(std::make_unique<LoadoutSwapOperation>(bot->GetGUID()));
}

void OnMapChanged(Player* bot)
{
    if (!bot || bot->GetActiveSpec() == WantedGroup(bot))
        return;

    QueueConverge(bot);
}
}  // namespace Loadout
