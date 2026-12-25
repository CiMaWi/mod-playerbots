/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "CastWatch.h"

#include <algorithm>

#include "AiObjectContext.h"
#include "BotEvents.h"
#include "BotSkill.h"
#include "BotTactics.h"
#include "BotTacticsInternal.h"
#include "CombatTally.h"
#include "GroupClaimsBot.h"
#include "Log.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "PerfMonitor.h"
#include "Pet.h"
#include "PetCast.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "ThreatManager.h"
#include "Timer.h"

namespace
{
// The longest reach of a spell that answers a cast, with talents
constexpr float WATCH_YARDS = 45.0f;

using SkillReaction::Kind;

uint32 IdentityOf(Spell const* spell) { return std::max(1u, GroupClaims::CastIdentity(spell)); }

bool InMatch(Unit const* unit)
{
    Map const* const map = unit->FindMap();
    return map && map->IsBattlegroundOrArena();
}

// The bots of the caster's match, with inReach only the living ones within WATCH_YARDS (the cheapest test first: a
// battle has up to 80 players). The map's own list: it changes on this thread only
template <typename Visit>
void ForMatchBots(Unit const* caster, bool inReach, Visit&& visit)
{
    Map::PlayerList const& players = caster->FindMap()->GetPlayers();
    for (Map::PlayerList::const_iterator it = players.begin(); it != players.end(); ++it)
    {
        Player* const player = it->GetSource();
        if (!player || player == caster ||
            (inReach && (!player->IsAlive() || !player->IsWithinDist(caster, WATCH_YARDS))))
            continue;

        if (PlayerbotAI* const botAI = GET_PLAYERBOT_AI(player))
            visit(botAI, player);
    }
}

void End(PlayerbotAI* botAI, Unit const* caster, uint32 spellId, uint32 identity, uint32 nowMs, uint32 leftMs)
{
    BotReactions& reactions = botAI->GetBotSkill().Reactions();
    SkillReaction::Event* const event = reactions.Latest(Kind::Cast, caster->GetGUID().GetRawValue());
    if (!event || event->BarGone || event->What.Id != spellId || event->What.Identity != identity)
        return;

    reactions.Ended(*event, nowMs, nowMs + leftMs);
    LOG_TRACE("playerbots.reaction",
              "reaction gone bot {} skill {} unit {} id {} at {} due {} gone {} lag {} ranout {} picked {} answered {} "
              "missed {} aimed {} dist {} power {} identity {}",
              botAI->GetBot()->GetGUID().GetCounter(), botAI->GetPvpSkill(), event->What.Unit, spellId, event->AtMs,
              event->DueMs, nowMs, event->LagMs, event->RanOut ? 1 : 0, event->Picked ? 1 : 0, event->Answered ? 1 : 0,
              event->Missed ? 1 : 0, botAI->GetBot()->GetTarget() == caster->GetGUID() ? 1 : 0,
              static_cast<uint32>(botAI->GetBot()->GetDistance(caster)),
              botAI->GetBot()->GetPower(botAI->GetBot()->getPowerType()), identity);
}

// The cast of an event whose bar is gone, as GroupClaimsBot reads a running one
GroupClaims::Cast CastOf(SkillReaction::Event const& event, Unit const* unit)
{
    SpellInfo const* const info = sSpellMgr->GetSpellInfo(event.What.Id);
    if (!info)
        return {};

    return {true,
            info->IsChanneled(),
            info->Id,
            event.What.Identity,
            info->InterruptFlags,
            info->ChannelInterruptFlags,
            static_cast<uint32>(info->PreventionType),
            unit->m_spellImmune[IMMUNITY_MECHANIC].count(MECHANIC_INTERRUPT) != 0};
}

bool IsLate(SkillReaction::Event const& event, uint32 nowMs)
{
    return event.Picked && event.BarGone && event.What.Type == Kind::Cast && SkillReaction::Ready(event, nowMs);
}
}  // namespace

namespace CastWatch
{
void Began(Spell const* spell, Unit const* caster)
{
    if (!caster->IsPlayer() || !InMatch(caster))
        return;

    PerfMonitorScope const scope(sPerfMonitor.acquire(PERF_MON_TOTAL, "CastWatch::Began"));
    uint32 const nowMs = getMSTime();
    bool const channel = spell->GetSpellInfo()->IsChanneled();
    ForMatchBots(caster, true,
                 [&](PlayerbotAI* botAI, Player* bot)
                 {
                     if (!bot->IsHostileTo(caster) || !bot->CanSeeOrDetect(caster) || !bot->IsWithinLOSInMap(caster))
                         return;

                     if (PerfMonitor::IsEnabled())
                         PerfMonitor::CountBlock(sPerfMonitor.acquire(PERF_MON_TOTAL, "CastWatch::BotReached"));

                     botAI->Notify(BotEvents::EnemyCast);
                     BotTactics& tactics = botAI->GetTactics();
                     OpponentMemory& memory = tactics.GetOpponentMemory();
                     if (channel || memory.MatchId == 0 || memory.MatchId != bot->GetBattlegroundId() ||
                         !tactics.BusyModel(botAI->GetPvpSkill()))
                         return;

                     // The bar before this one, when the bot has not looked since its end
                     uint32 const guid = caster->GetGUID().GetCounter();
                     if (OpponentMemorySlot const* const slot = memory.Find(guid);
                         slot && slot->ViewEndMs != 0 && slot->CastId != IdentityOf(spell))
                         CloseCastSeen(botAI, bot, caster, *slot, nowMs);
                     memory.NoteCast(guid, spell->GetSpellInfo()->Id, nowMs + static_cast<uint32>(spell->GetCastTime()),
                                     nowMs, sPlayerbotAIConfig.NaturalReaction.Memory.EndToleranceMs,
                                     IdentityOf(spell));
                 });
}

void Gone(Spell* spell, Unit const* caster)
{
    int32 const leftMs = spell->GetCastTimeRemaining();
    if (leftMs <= 0)
        return;

    uint32 const spellId = spell->GetSpellInfo()->Id;
    uint32 const identity = IdentityOf(spell);
    uint32 const nowMs = getMSTime();
    auto const end = [&](PlayerbotAI* botAI)
    { End(botAI, caster, spellId, identity, nowMs, static_cast<uint32>(leftMs)); };

    if (caster->IsCreature())
    {
        for (ThreatReference const* ref : caster->GetThreatMgr().GetUnsortedThreatList())
        {
            Unit const* const victim = ref->GetVictim();
            Player* const player = victim ? victim->GetCharmerOrOwnerPlayerOrPlayerItself() : nullptr;
            if (PlayerbotAI* const botAI = player && player->IsInMap(caster) ? GET_PLAYERBOT_AI(player) : nullptr)
                end(botAI);
        }

        return;
    }

    if (InMatch(caster))
    {
        PerfMonitorScope const scope(sPerfMonitor.acquire(PERF_MON_TOTAL, "CastWatch::Gone"));
        // Who has not seen this very cast has nothing of it to end
        ForMatchBots(caster, false,
                     [&](PlayerbotAI* botAI, Player* /*bot*/)
                     {
                         end(botAI);
                         botAI->GetTactics().GetOpponentMemory().NoteBroken(caster->GetGUID().GetCounter(), identity,
                                                                            nowMs);
                     });
        return;
    }

    // In the open world: the bots that attack it
    for (Unit* const attacker : caster->getAttackers())
        if (Player* const player = attacker->ToPlayer())
            if (PlayerbotAI* const botAI = GET_PLAYERBOT_AI(player))
                end(botAI);
}

Unit* LatePress(PlayerbotAI* botAI, std::string const& toolName)
{
    uint32 toolId = 0;
    uint32 const nowMs = getMSTime();
    for (SkillReaction::Event const& event : botAI->GetBotSkill().Reactions().GetRing().Events)
    {
        if (!IsLate(event, nowMs))
            continue;

        if (!toolId)
            toolId = botAI->GetAiObjectContext()->GetValue<uint32>("spell id", toolName)->Get();

        Player* const bot = botAI->GetBot();
        SpellInfo const* const tool = toolId ? sSpellMgr->GetSpellInfo(toolId) : nullptr;
        Unit* const source = PetCasts(bot, toolId) ? static_cast<Unit*>(bot->GetPet()) : bot;
        Unit* const unit = ObjectAccessor::GetUnit(*bot, ObjectGuid(event.What.Unit));
        if (!tool || !source || !unit || !unit->IsAlive() || source->GetSpellHistory()->HasCooldown(toolId) ||
            !source->IsWithinCombatRange(unit, std::max(tool->GetMaxRange(false, source), NOMINAL_MELEE_RANGE)))
            continue;

        if (GroupClaims::Stops(GroupClaims::ToolEffects(tool, unit, source), CastOf(event, unit)) &&
            !GroupClaims::SeenKey(botAI, GroupClaims::CastKey(event.What.Unit, event.What.Id, event.What.Identity)))
            return unit;
    }

    return nullptr;
}

GroupClaims::Press ReadPress(PlayerbotAI* botAI, Unit const* source, SpellInfo const* tool, Unit* target)
{
    GroupClaims::Press press = GroupClaims::ReadPress(source, tool, target);
    if (!press.unit)
        return press;
    if (press.cast.running)
    {
        // FightStops asks, of a long tool alone, whether the press goes to the unit its interrupt pick names
        press.picked = press.creature && CombatTally::LongTool(tool->RecoveryTime, tool->CategoryRecoveryTime) &&
                       GroupClaims::PickCast(botAI, tool->Id) == target;
        return press;
    }

    uint32 const nowMs = getMSTime();
    if (SkillReaction::Event* const late = botAI->GetBotSkill().Reactions().LatePick(nowMs, press.unit);
        late && IsLate(*late, nowMs))
    {
        late->AfterBar = true;
        press.cast = CastOf(*late, target);
        press.late = true;
    }

    return press;
}

void Pressed(PlayerbotAI* botAI, GroupClaims::Press const& press)
{
    if (GroupClaims::Classify(press).kind == GroupClaims::Kind::Interrupt)
        botAI->GetBotSkill().Reactions().PressAt(Kind::Cast, press.unit);
}
}  // namespace CastWatch
