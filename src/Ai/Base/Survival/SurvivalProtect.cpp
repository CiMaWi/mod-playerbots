/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <array>
#include <span>
#include <string>

#include "Action.h"
#include "AiObjectContext.h"
#include "BattlegroundEY.h"
#include "BattlegroundWS.h"
#include "GroupIntentsBot.h"
#include "Live.h"
#include "PartyMemberToHeal.h"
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
// Marks the mates on whose attacker a control of the bot's table is due now
void ReadControls(PlayerbotAI* botAI, std::span<ProtectRules::Mate> mates, std::span<Player* const> players)
{
    SpecTableStrategy* const strategy = SpecTableStrategy::Of(botAI);
    if (!strategy)
        return;
    AiObjectContext* const context = botAI->GetAiObjectContext();
    for (std::size_t i = 0; i < strategy->Table().count; ++i)
    {
        spec::Row const& row = strategy->Table().rows[i];
        if (row.kind != spec::Kind::Control)
            continue;
        std::string const name = std::string(spec::ROW_TRIGGER) + "::" + spec::RowQualifier(strategy->getName(), i);
        SpecRowTrigger* const due = dynamic_cast<SpecRowTrigger*>(context->GetTrigger(name));
        if (!due || !due->Live())
            continue;
        Action* const control = context->GetAction(std::string(row.action));
        Unit* const held = control ? control->GetTarget() : nullptr;
        Unit* const aim = held ? Live::AimedAt(held) : nullptr;
        for (std::size_t j = 0; aim && j < mates.size(); ++j)
            mates[j].controlReady = mates[j].controlReady || players[j] == aim;
    }
}

// The bot can cast a heal now: no stun, fear, confusion or silence holds it, and its school is not locked
bool CanHealNow(Player const* bot)
{
    SpellInfo const* const heal = PartyMemberToHeal::ProbeHeal(bot->getClass());
    return heal && !HeldBack(bot, heal->Id);
}

bool CarriesFlag(Player const* player)
{
    return player->HasAura(BG_WS_SPELL_WARSONG_FLAG) || player->HasAura(BG_WS_SPELL_SILVERWING_FLAG) ||
           player->HasAura(BG_EY_NETHERSTORM_FLAG_SPELL);
}
}  // namespace

Unit* MateToProtect(PlayerbotAI* botAI, uint32 spellId)
{
    Player* const bot = botAI->GetBot();
    if (!Ready(bot, spellId))
        return nullptr;
    std::array<ProtectRules::Mate, MAXRAIDSIZE> mates;
    std::array<Player*, MAXRAIDSIZE> players{};
    std::size_t count = 0;
    for (Player* const member : ReachRule::MembersInReach(bot))
    {
        if (!member || member == bot || !member->IsAlive() || member->IsGameMaster() || !member->IsInMap(bot) ||
            !member->IsInCombat())
            continue;
        if (count == mates.size())
            break;
        // most live long enough without a heal: theirs are not looked for
        Live::Reading const unhealed = Live::Unhealed(botAI, member);
        if (!unhealed.known || unhealed.burstS >= ProtectRules::DANGER_SECONDS)
            continue;
        Live::HealedReading const reading = Live::Of(botAI, member);
        if (reading.liveS >= ProtectRules::DANGER_SECONDS)
            continue;
        ProtectRules::Mate& mate = mates[count];
        mate.liveS = reading.liveS;
        mate.lossShare = reading.burstS > 0.0f ? member->GetHealthPct() / 100.0f / reading.burstS : 0.0f;
        mate.guessed = !reading.loss.measured && !Live::FightsPlayers(member);
        mate.physicalShare = PhysicalShare(botAI, member);
        mate.covered = Protected(member, mate.physicalShare);
        mate.attacksWell = !PlayerbotAI::IsCaster(member) && !PlayerbotAI::IsHeal(member);
        mate.tank = PlayerbotAI::IsTank(member);
        mate.flagCarrier = CarriesFlag(member);
        mate.claimed = SavedByAnother(botAI, member);
        players[count++] = member;
    }
    if (!count)
        return nullptr;

    ProtectRules::Asker asker;
    asker.heals = PlayerbotAI::IsHeal(bot) && CanHealNow(bot);
    ReadControls(botAI, std::span<ProtectRules::Mate>(mates.data(), count),
                 std::span<Player* const>(players.data(), count));
    std::size_t const pick =
        ProtectRules::Pick(std::span<ProtectRules::Mate const>(mates.data(), count), ToolOf(spellId), asker,
                           [&](std::size_t i) { return botAI->CanCastSpell(spellId, players[i]); });
    return pick == ProtectRules::NOBODY ? nullptr : players[pick];
}

bool SavedByAnother(PlayerbotAI* botAI, Unit const* mate)
{
    return ProtectRules::Saved(GroupIntents::ProtectedByMate(botAI, mate),
                               [mate](uint32 spell) { return mate->HasAura(spell); });
}

void NoteProtects(PlayerbotAI* botAI, Unit* mate, std::string_view reason, std::string const& spell)
{
    if (!mate || !mate->IsPlayer())
        return;
    GroupIntents::WriteProtect(botAI, mate);
    WorldLog::Decision(botAI->GetBot(), WorldLogFormat::DecisionKind::Survive, "protect", reason,
                       Live::Of(botAI, mate).liveS, {},
                       botAI->GetAiObjectContext()->GetValue<uint32>("spell id", spell)->Get());
}
}  // namespace Survival
