/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <optional>

#include "ArenaDefensive.h"
#include "ArenaInterrupt.h"
#include "Battleground.h"
#include "BotSkill.h"
#include "BotTactics.h"
#include "BotTacticsInternal.h"
#include "DefensiveTacticStrategy.h"
#include "Group.h"
#include "GroupClaimsBot.h"
#include "Log.h"
#include "NaturalReaction.h"
#include "ObjectAccessor.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PvpTestCounters.h"
#include "ReactionKeys.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Unit.h"

// The GCD a spell starts (Spell::TriggerGlobalCooldown without the spell mods)
uint32 NaturalGcdMs(Player* bot, SpellInfo const* info)
{
    int32 gcd = static_cast<int32>(info->StartRecoveryTime);
    if (gcd < 1000 || gcd > 1500)
        return static_cast<uint32>(std::max(0, gcd));

    if (info->StartRecoveryCategory == 133 && gcd == 1500 && info->DmgClass != SPELL_DAMAGE_CLASS_MELEE &&
        info->DmgClass != SPELL_DAMAGE_CLASS_RANGED && !info->HasAttribute(SPELL_ATTR0_USES_RANGED_SLOT) &&
        !info->HasAttribute(SPELL_ATTR0_IS_ABILITY))
        gcd = static_cast<int32>(gcd * bot->GetFloatValue(UNIT_MOD_CAST_SPEED));

    return static_cast<uint32>(std::clamp(gcd, 1000, 1500));
}

namespace
{
// The bot's own interrupt by class (the interrupt triggers' spells; a warlock's is its pet's and needs no stop)
char const* OwnInterruptName(uint8 playerClass)
{
    switch (playerClass)
    {
        case CLASS_MAGE:
            return "counterspell";
        case CLASS_SHAMAN:
            return "wind shear";
        case CLASS_ROGUE:
            return "kick";
        case CLASS_DEATH_KNIGHT:
            return "mind freeze";
        case CLASS_HUNTER:
            return "silencing shot";
        case CLASS_PALADIN:
            return "hammer of justice";
        case CLASS_DRUID:
            return "bash";
        default:
            return nullptr;
    }
}
}  // namespace

// User note 1 (G0h3-b): a casting bot sees its target's cast bar like any player. Once its reaction is over (the due
// time of its event of that cast, Reaction.h, and the shortcut's think cost where it is not in yet) it stops its own
// cast for a ready kick of an important cast that its own cast would end too late for; the engine's kick follows in the
// same check. One stop per enemy cast (the trigger that picks the kick may not fire: a mage kicks only an enemy healer,
// a resto shaman's heal outranks its wind shear), and none within REACTION_STOP_BACKOFF_MS after a stop the kick did
// not follow.
bool StopOwnCastForKickDue(PlayerbotAI* botAI, Player* bot, uint32 ownLeftMs, uint32 nowMs)
{
    ReactionParams const& params = sPlayerbotAIConfig.NaturalReaction;
    AiObjectContext* const context = botAI->GetAiObjectContext();
    Unit* const enemy = context->GetValue<Unit*>("current target")->Get();
    if (!enemy || !enemy->IsInWorld() || !enemy->IsAlive() || !bot->IsHostileTo(enemy))
        return false;

    Spell* const cast = enemy->GetCurrentSpell(CURRENT_GENERIC_SPELL);
    if (!cast || cast->getState() != SPELL_STATE_PREPARING || cast->GetCastTime() <= 0 || !cast->GetSpellInfo())
        return false;

    uint32 const castMs = static_cast<uint32>(cast->GetCastTime());
    uint32 const enemyLeft = static_cast<uint32>(std::clamp(cast->GetCastTimeRemaining(), 0, cast->GetCastTime()));
    if (!StopOwnCastForKick(params.Reeval, castMs, enemyLeft, ownLeftMs))
        return false;

    ReactionBusyState& busy = botAI->GetTactics().GetReactionBusy();
    std::optional<SkillReaction::Key> const key = ReactionKeys::OnCast(enemy, nowMs);
    if (!key)
        return false;

    // One stop per enemy cast
    SkillReaction::Event& event = botAI->GetBotSkill().Reactions().Open(*key, nowMs);
    uint32 const thinkMs = event.Added ? 0 : botAI->GetTactics().GetReactionTypes().ThinkShortcutMs;
    uint32 const dueMs = event.DueMs + thinkMs;
    if (event.Stopped || SkillReaction::Before(nowMs, dueMs) || !busy.MayStop(nowMs))
        return false;

    char const* const kickName = OwnInterruptName(bot->getClass());
    uint32 const kickId = kickName ? context->GetValue<uint32>("spell id", kickName)->Get() : 0;
    if (!kickId || !botAI->IsInterruptableSpellCasting(enemy, kickName) || !botAI->CanCastSpell(kickId, enemy, true))
        return false;

    LOG_TRACE("playerbots.reaction", "busy stop skill {} spell {} cast {} left {} own {} late {} at {}",
              botAI->GetPvpSkill(), key->Id, castMs, enemyLeft, ownLeftMs, nowMs - dueMs, nowMs);
    event.Stopped = true;
    busy.NoteStop(nowMs, enemy->GetGUID().GetCounter(), kickId);
    if (PerfMonitor::IsEnabled())
        PerfMonitor::CountBlock(sPerfMonitor.acquire(PERF_MON_TOTAL, "NaturalReaction::StoppedOwnCast"));

    return true;
}

namespace
{
// G5b: whether the bot is the one of its group that counts what its side sees once (the lowest guid of the bots alive
// in its map): every bot of a side watches the same enemy heal, tactics.intHealDone counts it once
bool CountsForGroup(Player* bot)
{
    Group* const group = bot->GetGroup();
    if (!group)
        return true;

    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* const member = ref->GetSource();
        if (member && member != bot && member->IsInWorld() && member->IsAlive() && member->IsInMap(bot) &&
            member->GetGUID().GetCounter() < bot->GetGUID().GetCounter() && GET_PLAYERBOT_AI(member))
            return false;
    }

    return true;
}

// Whether the bot sees that the enemy's cast was cut and not broken off: what holds the enemy, or a press on that cast,
// its own or one of its group it has noticed
bool SeesInterrupted(PlayerbotAI* botAI, Unit const* unit, OpponentMemorySlot const& slot)
{
    if (!unit->IsAlive() || unit->HasUnitState(UNIT_STATE_STUNNED | UNIT_STATE_CONFUSED | UNIT_STATE_FLEEING) ||
        unit->HasUnitFlag(UNIT_FLAG_SILENCED))
        return true;

    uint64 const guid = unit->GetGUID().GetRawValue();
    for (SkillReaction::Event const& event : botAI->GetBotSkill().Reactions().GetRing().Events)
        if (event.What.Type == SkillReaction::Kind::Cast && event.What.Unit == guid &&
            event.What.Identity == slot.CastId && SkillReaction::CutBar(event, slot.BrokenMs))
            return true;

    return GroupClaims::SeenKey(botAI, GroupClaims::CastKey(guid, slot.SpellId, slot.CastId));
}

// The enemy still casts what it was seen to begin (damage moves the end)
bool StillCasts(Unit const* unit, OpponentMemorySlot const& slot)
{
    Spell const* const spell = unit->GetCurrentSpell(CURRENT_GENERIC_SPELL);
    return spell && spell->getState() == SPELL_STATE_PREPARING && spell->GetSpellInfo()->Id == slot.SpellId;
}
}  // namespace

// The bar the bot saw is gone: into its memory as run out, cut or broken off
void CloseCastSeen(PlayerbotAI* botAI, Player* bot, Unit const* unit, OpponentMemorySlot const& slot, uint32 nowMs)
{
    uint32 const tolerance = sPlayerbotAIConfig.NaturalReaction.Memory.EndToleranceMs;
    uint32 const goneMs = slot.BrokenMs ? slot.BrokenMs : nowMs;
    bool const interrupted = !unit || (slot.BrokenMs != 0 && SeesInterrupted(botAI, unit, slot));
    // G5b: an enemy heal seen to its end (tactics.intHealDone), once per heal for the bot's group
    if (!interrupted && botAI->IsPvpTestCounting() &&
        static_cast<int32>(slot.ViewEndMs - goneMs) <= static_cast<int32>(tolerance) &&
        ArenaInterrupt::Classify(InterruptSpellFactsOf(sSpellMgr->GetSpellInfo(slot.SpellId))) ==
            ArenaInterrupt::Kind::Heal &&
        CountsForGroup(bot))
        botAI->CountTactic(TacticCounter::IntHealDone);

    botAI->GetTactics().GetOpponentMemory().NoteCastGone(slot.Guid, goneMs, tolerance, interrupted);
}

// The opponent memory (G0h3-b, DT.12): in a started match, the casts of its enemies the bot saw begin and break off
// (CastWatch); at its own checks a bar that went before its end without a visible interrupt (SeesInterrupted) counts as
// cancelled, any other as run out. Cleared when the match changes or ends.
void ObserveOpponents(PlayerbotAI* botAI, Player* bot, bool observe, uint32 nowMs)
{
    OpponentMemory& memory = botAI->GetTactics().GetOpponentMemory();
    Battleground* const battleground = bot->GetBattleground();
    uint32 const matchId =
        battleground && battleground->GetStatus() == STATUS_IN_PROGRESS ? battleground->GetInstanceID() : 0;
    if (matchId != memory.MatchId)
    {
        if (memory.MatchId != 0)
        {
            uint32 enemies = 0;
            uint32 casts = 0;
            uint32 cancels = 0;
            for (OpponentMemorySlot const& slot : memory.Slots)
            {
                if (slot.Guid == 0)
                    continue;

                ++enemies;
                casts += slot.CastsSeen;
                cancels += slot.CancelsSeen;
            }

            LOG_TRACE("playerbots.reaction", "memory clear match {} skill {} enemies {} casts {} cancels {} at {}",
                      memory.MatchId, botAI->GetPvpSkill(), enemies, casts, cancels, nowMs);
        }

        memory.Clear(matchId);
    }

    if (!observe || matchId == 0)
        return;

    AiObjectContext* const context = botAI->GetAiObjectContext();
    // G5d: the enemies seen with a defensive up and their health (the Defensive tactic's opponent memory), at most
    // every DEFENSIVE_OBSERVE_MS
    bool defensiveScan = false;
    if (sPlayerbotAIConfig.TacticDefensive.OpponentEnable && botAI->TacticEnabledHere(TacticId::Defensive))
    {
        DefensiveBotState& defensive = botAI->GetTactics().GetDefensiveState();
        defensiveScan = defensive.LastObserveMs == 0 || nowMs - defensive.LastObserveMs >= DEFENSIVE_OBSERVE_MS;
        if (defensiveScan)
            defensive.LastObserveMs = std::max(nowMs, 1u);
    }

    for (OpponentMemorySlot const& slot : memory.Slots)
    {
        if (slot.Guid == 0 || slot.ViewEndMs == 0 ||
            (slot.BrokenMs == 0 && SkillReaction::Before(nowMs, slot.ViewEndMs)))
            continue;

        Unit const* const unit = ObjectAccessor::GetPlayer(*bot, ObjectGuid::Create<HighGuid::Player>(slot.Guid));
        if (unit && slot.BrokenMs == 0 && StillCasts(unit, slot))
            continue;

        CloseCastSeen(botAI, bot, unit, slot, nowMs);
    }

    if (!defensiveScan)
        return;

    uint32 seen = 0;
    auto const look = [&](Unit* unit)
    {
        if (!unit || !unit->IsInWorld() || !unit->IsPlayer() || !bot->IsHostileTo(unit))
            return;

        ++seen;
        ObserveEnemyDefensive(botAI, unit, nowMs);
    };

    Unit* const target = context->GetValue<Unit*>("current target")->Get();
    look(target);
    for (ObjectGuid const& guid : context->GetValue<GuidVector>("attackers")->LazyGet())
    {
        if (seen >= OPPONENT_MEMORY_SLOTS)
            break;

        if (!target || guid != target->GetGUID())
            look(botAI->GetUnit(guid));
    }
}
