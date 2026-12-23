/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <array>
#include <optional>
#include <span>
#include <string>

#include "AiObjectContext.h"
#include "BattlegroundEY.h"
#include "BattlegroundWS.h"
#include "GroupIntentsBot.h"
#include "Live.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "ProtectRules.h"
#include "ReachRule.h"
#include "SpecRowTrigger.h"
#include "SpecTableStrategy.h"
#include "SurvivalPick.h"
#include "WorldLog.h"

namespace Survival
{
namespace
{
// A control of the bot's table is due now
bool ControlReady(PlayerbotAI* botAI)
{
    SpecTableStrategy* const strategy = SpecTableStrategy::Of(botAI);
    if (!strategy)
        return false;
    AiObjectContext* const context = botAI->GetAiObjectContext();
    for (std::size_t i = 0; i < strategy->Table().count; ++i)
    {
        if (strategy->Table().rows[i].kind != spec::Kind::Control)
            continue;
        std::string const name = std::string(spec::ROW_TRIGGER) + "::" + spec::RowQualifier(strategy->getName(), i);
        SpecRowTrigger* const due = dynamic_cast<SpecRowTrigger*>(context->GetTrigger(name));
        if (due && due->Live())
            return true;
    }
    return false;
}

bool CarriesFlag(Player const* player)
{
    return player->HasAura(BG_WS_SPELL_WARSONG_FLAG) || player->HasAura(BG_WS_SPELL_SILVERWING_FLAG) ||
           player->HasAura(BG_EY_NETHERSTORM_FLAG_SPELL);
}
}  // namespace

std::optional<Unit*> MateToProtect(PlayerbotAI* botAI, uint32 spellId)
{
    Player* const bot = botAI->GetBot();
    std::array<ProtectRules::Mate, MAXRAIDSIZE> mates;
    std::array<Player*, MAXRAIDSIZE> players{};
    std::size_t count = 0;
    bool fight = Live::FightsPlayers(bot);
    bool const ready = Ready(bot, spellId);
    for (Player* const member : ReachRule::MembersInReach(bot))
    {
        if (!member || member == bot || !member->IsAlive() || member->IsGameMaster() || !member->IsInMap(bot) ||
            !Live::FightsPlayers(member))
            continue;
        fight = true;
        if (!ready)
            break;
        if (count == mates.size())
            break;
        Live::Reading const reading = Live::Of(botAI, member);
        if (!reading.known || reading.liveS >= ProtectRules::DANGER_SECONDS)
            continue;
        ProtectRules::Mate& mate = mates[count];
        mate.liveS = reading.liveS;
        mate.lossShare = reading.burstS > 0.0f ? member->GetHealthPct() / 100.0f / reading.burstS : 0.0f;
        mate.physicalShare = PhysicalShare(botAI, member);
        mate.covered = Protected(member, mate.physicalShare);
        mate.attacksWell = !PlayerbotAI::IsCaster(member) && !PlayerbotAI::IsHeal(member);
        mate.tank = PlayerbotAI::IsTank(member);
        mate.flagCarrier = CarriesFlag(member);
        mate.claimed = GroupIntents::ProtectedByMate(botAI, member);
        players[count++] = member;
    }
    if (!fight)
        return std::nullopt;
    if (!count)
        return nullptr;

    ProtectRules::Asker asker;
    asker.heals = PlayerbotAI::IsHeal(bot) && !bot->HasUnitFlag(UNIT_FLAG_SILENCED);
    asker.controlReady = ControlReady(botAI);
    std::size_t const pick =
        ProtectRules::Pick(std::span<ProtectRules::Mate const>(mates.data(), count), ToolOf(spellId), asker,
                           [&](std::size_t i) { return botAI->CanCastSpell(spellId, players[i]); });
    return pick == ProtectRules::NOBODY ? nullptr : players[pick];
}

void NoteProtects(PlayerbotAI* botAI, Unit* mate, std::string_view reason, std::string const& spell)
{
    if (!mate || !mate->IsPlayer() || !Live::FightsPlayers(mate))
        return;
    GroupIntents::WriteProtect(botAI, mate);
    WorldLog::Decision(botAI->GetBot(), WorldLogFormat::DecisionKind::Survive, "protect", reason,
                       Live::Of(botAI, mate).liveS, {},
                       botAI->GetAiObjectContext()->GetValue<uint32>("spell id", spell)->Get());
}
}  // namespace Survival
