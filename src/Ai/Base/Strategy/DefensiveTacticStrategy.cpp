/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "DefensiveTacticStrategy.h"

#include <algorithm>
#include <array>
#include <span>
#include <vector>

#include "AiFactory.h"
#include "ArenaDefensive.h"
#include "Battleground.h"
#include "BotTactics.h"
#include "CcState.h"
#include "Group.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PvpTestCounters.h"
#include "Spell.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Tactics.h"
#include "Timer.h"

// G5d: the Defensive and Protect tactics, the game side (policy in ArenaDefensive.h)
namespace
{
// Below the classes' critical-health defensives (ACTION_EMERGENCY and up), above the heals and rotations
constexpr float SelfDefensiveRelevance = ACTION_EMERGENCY - 5.0f;
constexpr float BurstStoneRelevance = ACTION_EMERGENCY - 6.0f;
constexpr float BurstPotionRelevance = ACTION_EMERGENCY - 7.0f;

constexpr uint32 SpellIceBlock = 45438;
constexpr uint32 SpellDivineShield = 642;
constexpr uint32 SpellHypothermia = 41425;  // no ice block while it lasts
constexpr uint32 SpellForbearance = 25771;  // no divine shield while it lasts
constexpr uint32 SpellPainSuppression = 33206;
// The focused scan reads at most this many entries of the bot's attackers (players, pets and NPCs alike)
constexpr uint32 DefensiveFocusMaxReads = 12;

// The class's self-defensives in the order tried (the spec's talents decide through "spell id")
std::span<char const* const> SelfDefensiveSpells(Player* bot)
{
    static constexpr std::array<char const*, 1> Mage = {"ice block"};
    static constexpr std::array<char const*, 1> Paladin = {"divine shield"};
    static constexpr std::array<char const*, 2> Rogue = {"cloak of shadows", "evasion"};
    static constexpr std::array<char const*, 1> DeathKnight = {"icebound fortitude"};
    static constexpr std::array<char const*, 1> Hunter = {"deterrence"};
    static constexpr std::array<char const*, 2> Druid = {"barkskin", "survival instincts"};
    static constexpr std::array<char const*, 2> Priest = {"pain suppression", "dispersion"};
    static constexpr std::array<char const*, 1> Warrior = {"shield wall"};
    switch (bot->getClass())
    {
        case CLASS_MAGE:
            return Mage;
        case CLASS_PALADIN:
            return Paladin;
        case CLASS_ROGUE:
            return Rogue;
        case CLASS_DEATH_KNIGHT:
            return DeathKnight;
        case CLASS_HUNTER:
            return Hunter;
        case CLASS_DRUID:
            return Druid;
        case CLASS_PRIEST:
            return Priest;
        case CLASS_WARRIOR:
            // Shield wall needs a shield: Protection only
            if (AiFactory::GetPlayerSpecTab(bot) == WARRIOR_TAB_PROTECTION)
                return Warrior;
            return {};
        default:
            return {};
    }
}

uint32 DefensiveSpellId(PlayerbotAI* botAI, char const* name)
{
    return botAI->GetAiObjectContext()->GetValue<uint32>("spell id", name)->Get();
}

// Rounded up: a live unit is never at 0 (0 is dead for the policy)
uint32 DefensiveHealthPct(Unit const* unit)
{
    if (!unit->IsAlive())
        return 0;

    return static_cast<uint32>(std::clamp(std::ceil(unit->GetHealthPct()), 1.0f, 100.0f));
}

// The unit an enemy aims at as a player sees it: its cast bar's target while it casts at a unit (a healer healing
// its partner or itself aims at no one of ours, whoever its melee victim is), else its victim (melee, wand, shots)
Unit* DefensiveAimedAt(Unit* enemy)
{
    for (CurrentSpellTypes const type : {CURRENT_GENERIC_SPELL, CURRENT_CHANNELED_SPELL})
        if (Spell* const spell = enemy->GetCurrentSpell(type))
            if (Unit* const target = ObjectAccessor::GetUnit(*enemy, spell->m_targets.GetUnitTargetGUID()))
                return target;

    return enemy->GetVictim();
}

// A disc priest with Protect active keeps pain suppression (3 min cooldown) for a living partner: on itself only at
// the critical reason, never on focused, burst or the opener
bool SelfDefensiveHeldForPartner(PlayerbotAI* botAI, Player* bot, uint32 spellId, DefensiveReason reason)
{
    if (spellId != SpellPainSuppression || reason == DefensiveReason::Critical ||
        !botAI->GetTactics().TacticActive(TacticId::Protect))
        return false;

    Group* const group = bot->GetGroup();
    if (!group)
        return false;

    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* const member = ref->GetSource();
        if (member && member != bot && member->IsAlive() && member->IsInMap(bot))
            return true;
    }

    return false;
}

// A self-defensive is ready for the reason: known, off cooldown, not blocked by hypothermia or forbearance and not
// held for a partner (also the check at a death, with the critical reason: hypothermia and forbearance are read
// before the death removes them)
bool SelfDefensiveReady(PlayerbotAI* botAI, Player* bot, DefensiveReason reason)
{
    for (char const* name : SelfDefensiveSpells(bot))
    {
        uint32 const spellId = DefensiveSpellId(botAI, name);
        if (!spellId || bot->GetSpellHistory()->HasCooldown(spellId) ||
            SelfDefensiveHeldForPartner(botAI, bot, spellId, reason))
            continue;

        if ((spellId == SpellIceBlock && bot->HasAura(SpellHypothermia)) ||
            (spellId == SpellDivineShield && bot->HasAura(SpellForbearance)))
            continue;

        return true;
    }

    return false;
}
}  // namespace

void TacticDefensiveStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    // The class switch is SelfDefensiveSpells: a class without self-defensives gets only the potions
    if (!SelfDefensiveSpells(botAI->GetBot()).empty())
        triggers.push_back(new TriggerNode("burst", {NextAction("self defensive", SelfDefensiveRelevance)}));

    if (sPlayerbotAIConfig.TacticDefensive.PotionEnable)
        triggers.push_back(new TriggerNode("burst potion", {NextAction("healthstone", BurstStoneRelevance),
                                                            NextAction("healing potion", BurstPotionRelevance)}));
}

namespace
{
// 13e-decide: the enemy team's size at the match's start (the arena's type; 0 outside arenas: large or unknown)
uint32 DefensiveEnemyTeam(Player const* bot)
{
    Battleground const* const bg = bot->GetBattleground();
    return bg && bg->isArena() ? bg->GetArenaType() : 0;
}
}  // namespace

bool BurstTrigger::IsActive()
{
    if (!bot->IsAlive() || !botAI->GetTactics().TacticActive(TacticId::Defensive))
        return false;

    uint32 const nowMs = getMSTime();
    DefensiveBotState& state = botAI->GetTactics().GetDefensiveState();
    DefensiveInput input;
    input.HpPct = DefensiveHealthPct(bot);
    input.LostPct = state.Ring.LostPct(nowMs, input.HpPct, state.Params.WindowMs);
    input.FocusedBy = state.FocusedBy;
    input.EnemyTeam = DefensiveEnemyTeam(bot);
    input.OpenerDue = DefensiveOpenerDue(state.OpenerDrawn, state.CombatSinceMs, nowMs);
    DefensiveReason const reason = SelfDefensiveReason(input, state.Params);
    if (potion)
        return state.Params.PotionEnable && reason != DefensiveReason::None && input.HpPct <= state.Params.PotionHpPct;

    if (!DefensiveDue(reason, state.PendingSinceMs, state.LastUseMs, nowMs, state.Params))
        return false;

    state.LastReason = reason;
    return true;
}

// Not while a defensive is up or every self-defensive is on cooldown or held for a partner (no failing press on every
// tick)
bool SelfDefensiveAction::isUseful()
{
    return bot->IsAlive() && !DefensiveAuraUp(bot) &&
           SelfDefensiveReady(botAI, bot, botAI->GetTactics().GetDefensiveState().LastReason);
}

bool SelfDefensiveAction::Execute(Event /*event*/)
{
    uint32 const nowMs = getMSTime();
    DefensiveBotState& state = botAI->GetTactics().GetDefensiveState();
    for (char const* name : SelfDefensiveSpells(bot))
    {
        uint32 const spellId = DefensiveSpellId(botAI, name);
        if (!spellId || SelfDefensiveHeldForPartner(botAI, bot, spellId, state.LastReason) ||
            !botAI->CanCastSpell(spellId, bot) || !botAI->CastSpell(spellId, bot))
            continue;

        uint32 const hpPct = DefensiveHealthPct(bot);
        state.LastUseMs = std::max(nowMs, 1u);
        state.LastPressMs = state.LastUseMs;
        state.PendingSinceMs = 0;
        ++state.Presses;
        botAI->CountTactic(TacticCounter::DefSelf);
        LOG_TRACE("playerbots",
                  "Defensive: {} pressed {} ({}) on {} at {} % (lost {} % in {} ms, focused by {}), skill {}, at {} ms",
                  bot->GetName(), name, spellId, DefensiveReasonName(state.LastReason), hpPct,
                  state.Ring.LostPct(nowMs, hpPct, state.Params.WindowMs), state.Params.WindowMs, state.FocusedBy,
                  botAI->GetPvpSkill(), nowMs);
        return true;
    }

    return false;
}

bool DefensiveAuraUp(Unit const* unit)
{
    auto const up = [unit](uint32 spellId) { return unit->HasAura(spellId); };
    return std::any_of(DEFENSIVE_IMMUNITY_AURAS.begin(), DEFENSIVE_IMMUNITY_AURAS.end(), up) ||
           std::any_of(DEFENSIVE_AURAS.begin(), DEFENSIVE_AURAS.end(), up);
}

namespace
{
// 13e-decide: a defensive is up on the unit that stops a physical (or a magic) attacker (DefensiveStopHolds)
bool DefensiveStopUp(Unit const* unit, bool physical, bool* immunity = nullptr)
{
    // 13e-polish: and whether the stop up is an immunity (the burst hold's cap and floor spare it)
    DefensiveStop found = DefensiveStop::None;
    auto const stops = [unit, physical, &found](uint32 spellId)
    {
        DefensiveStop const stop = ClassifyDefensiveAura(spellId);
        if (!DefensiveStopHolds(stop, physical) || !unit->HasAura(spellId))
            return false;

        found = stop;
        return true;
    };
    bool const up = std::any_of(DEFENSIVE_IMMUNITY_AURAS.begin(), DEFENSIVE_IMMUNITY_AURAS.end(), stops) ||
                    std::any_of(DEFENSIVE_AURAS.begin(), DEFENSIVE_AURAS.end(), stops);
    if (immunity)
        *immunity = up && found == DefensiveStop::Immunity;

    return up;
}

// 13e-decide: the enemy owns a major defensive that stops this attacker (what a player knows of a class and spec);
// cooldownMs = the shortest base cooldown (DBC) among them (0: none known)
bool DefensiveHasStop(Player const* enemy, bool physical, uint32& cooldownMs)
{
    bool has = false;
    cooldownMs = 0;
    for (uint32 const spellId : MAJOR_DEFENSIVE_SPELLS)
    {
        if (!DefensiveStopHolds(ClassifyDefensiveAura(spellId), physical) || !enemy->HasSpell(spellId))
            continue;

        has = true;
        SpellInfo const* const info = sSpellMgr->GetSpellInfo(spellId);
        uint32 const recoveryMs = info ? std::max(info->RecoveryTime, info->CategoryRecoveryTime) : 0;
        if (recoveryMs != 0 && (cooldownMs == 0 || recoveryMs < cooldownMs))
            cooldownMs = recoveryMs;
    }

    return has;
}
}  // namespace

void FollowDefensive(PlayerbotAI* botAI, Player* bot, uint32 nowMs)
{
    DefensiveBotState& state = botAI->GetTactics().GetDefensiveState();
    // Both sides of a harness match: a death with a self-defensive ready. DefensiveNoteLethalHit counts it at the
    // lethal hit; this is the fallback for a death no damage hook saw (an instakill), once per death. A priest in
    // spirit of redemption counts as dead (the arena counted the kill).
    bool const alive = bot->IsAlive() && !bot->HasSpiritOfRedemptionAura();
    if (state.Death.OnCheck(state.WasAlive, alive) && botAI->IsPvpTestCounting() &&
        SelfDefensiveReady(botAI, bot, DefensiveReason::Critical))
    {
        botAI->CountTactic(TacticCounter::DeathsDefReady);
        LOG_TRACE("playerbots",
                  "Defensive: {} died with a self-defensive ready (seen at its check), tactic {}, skill {}, at {} ms",
                  bot->GetName(), botAI->TacticEnabledHere(TacticId::Defensive) ? "on" : "off", botAI->GetPvpSkill(),
                  nowMs);
    }

    state.WasAlive = alive;
    if (!botAI->TacticEnabledHere(TacticId::Defensive))
        return;

    // The match: its opener draw, the first combat
    Battleground* const battleground = bot->GetBattleground();
    uint32 const matchId =
        battleground && battleground->GetStatus() == STATUS_IN_PROGRESS ? battleground->GetInstanceID() : 0;
    if (matchId != state.MatchId)
    {
        state.MatchId = matchId;
        state.CombatSinceMs = 0;
        state.PendingSinceMs = 0;
        state.Ring.Clear();
        state.OpenerDrawn = DefensiveOpenerDraw(bot->GetGUID().GetCounter(), matchId, state.Params.OpenerPct);
    }

    if (matchId != 0 && state.CombatSinceMs == 0 && bot->IsInCombat())
        state.CombatSinceMs = std::max(nowMs, 1u);

    if (!alive)
    {
        state.Ring.Clear();
        state.FocusedBy = 0;
        return;
    }

    if (state.Ring.Count != 0 && nowMs - state.Ring.LastMs() < state.Params.SampleMs)
        return;

    uint32 const hpPct = DefensiveHealthPct(bot);
    state.Ring.Push(nowMs, hpPct);
    uint32 const lost = state.Ring.LostPct(nowMs, hpPct, state.Params.WindowMs);
    if (DefensiveBurst(lost, state.Params) &&
        (state.LastBurstMs == 0 || nowMs - state.LastBurstMs > state.Params.WindowMs))
    {
        state.LastBurstMs = std::max(nowMs, 1u);
        botAI->CountTactic(TacticCounter::DefBurst);
        LOG_TRACE("playerbots", "Defensive: {} under burst, lost {} % in {} ms at {} %, skill {}, at {} ms",
                  bot->GetName(), lost, state.Params.WindowMs, hpPct, botAI->GetPvpSkill(), nowMs);
    }

    // Focused: enemy players aiming at the bot, in PvP contexts only (NPCs never count), at most
    // DefensiveFocusMaxReads attackers read
    uint32 focused = 0;
    if (botAI->GetTacticContext() != TacticContext::Pve)
    {
        uint32 read = 0;
        for (ObjectGuid const& guid : botAI->GetAiObjectContext()->GetValue<GuidVector>("attackers")->LazyGet())
        {
            if (read++ >= DefensiveFocusMaxReads)
                break;

            Unit* const unit = botAI->GetUnit(guid);
            if (!unit || !unit->IsInWorld() || !unit->IsPlayer() || !unit->IsAlive() || !bot->IsHostileTo(unit))
                continue;

            if (DefensiveAimedAt(unit) == bot)
                ++focused;
        }
    }

    state.FocusedBy = static_cast<uint8>(std::min(focused, 255u));
}

void DefensiveNoteLethalHit(Unit* victim, uint32 damage)
{
    // Every damage event of every unit: players only, a lethal hit only, then the bot's counting flag
    if (!victim->IsPlayer() || damage < victim->GetHealth() || !victim->IsAlive())
        return;

    Player* const bot = victim->ToPlayer();
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot);
    // Neither dies: a duel stops at 1 health, and cheat god returns after OnDamage without the damage (both in
    // Unit::DealDamage)
    if (!botAI || !botAI->IsPvpTestCounting() || bot->duel || bot->GetCommandStatus(CHEAT_GOD))
        return;

    DefensiveBotState& state = botAI->GetTactics().GetDefensiveState();
    if (!state.Death.OnLethalHit() || !SelfDefensiveReady(botAI, bot, DefensiveReason::Critical))
        return;

    botAI->CountTactic(TacticCounter::DeathsDefReady);
    LOG_TRACE("playerbots",
              "Defensive: {} died with a self-defensive ready (at the lethal hit of {}), tactic {}, skill {}, at {} ms",
              bot->GetName(), damage, botAI->TacticEnabledHere(TacticId::Defensive) ? "on" : "off",
              botAI->GetPvpSkill(), getMSTime());
}

void ObserveEnemyDefensive(PlayerbotAI* botAI, Unit* enemy, uint32 nowMs)
{
    if (!DefensiveAuraUp(enemy))
        return;

    uint32 const expireMs = botAI->GetTactics().GetDefensiveState().Params.OpponentExpireMs;
    OpponentMemory& memory = botAI->GetTactics().GetOpponentMemory();
    uint32 const guid = enemy->GetGUID().GetCounter();
    bool const known = memory.DefensiveHpPct(guid, nowMs, expireMs) != 0;
    uint32 const hpPct = DefensiveHealthPct(enemy);
    memory.NoteDefensive(guid, hpPct, nowMs, expireMs);
    bool const physical = DefensiveStopUp(enemy, true);
    bool const magic = DefensiveStopUp(enemy, false);
    if (physical || magic)
        memory.NoteStop(guid, physical, magic, nowMs);
    if (!known)
        LOG_TRACE("playerbots", "Defensive seen: {} saw {} with a defensive up at {} %, skill {}, at {} ms",
                  botAI->GetBot()->GetName(), enemy->GetName(), hpPct, botAI->GetPvpSkill(), nowMs);
}

void NoteDefensiveCast(Player* caster, Spell* spell)
{
    SpellInfo const* const info = spell ? spell->GetSpellInfo() : nullptr;
    if (!caster || !info)
        return;

    SpellInfo const* const first = info->GetFirstRankSpell();
    Unit* const target = ObjectAccessor::GetUnit(*caster, spell->m_targets.GetUnitTargetGUID());
    DefensiveCastKind const kind = ClassifyDefensiveCast(first ? first->Id : info->Id, !target || target == caster);
    if (kind == DefensiveCastKind::None)
        return;

    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(caster);
    if (!botAI)
        return;

    uint32 const nowMs = getMSTime();
    DefensiveBotState& state = botAI->GetTactics().GetDefensiveState();
    if (kind == DefensiveCastKind::Self)
    {
        state.LastUseMs = std::max(nowMs, 1u);
        ++state.SelfUses;
    }
    else
    {
        state.LastPartnerMs = std::max(nowMs, 1u);
        ++state.PartnerUses;
        botAI->CountTactic(TacticCounter::DefPartner);
    }

    Unit const* const on = target ? target : caster;
    LOG_TRACE("playerbots", "Defensive cast: {} cast {} ({}) on {} at {} %, {}, skill {}, at {} ms", caster->GetName(),
              info->SpellName[0], info->Id, on->GetName(), DefensiveHealthPct(on),
              kind == DefensiveCastKind::Self ? "self" : "partner", botAI->GetPvpSkill(), nowMs);
}

bool DefensiveHoldsBurst(PlayerbotAI* botAI, Unit* target)
{
    if (!target || !botAI->TacticEnabledHere(TacticId::Defensive))
        return false;

    DefensiveBotState& state = botAI->GetTactics().GetDefensiveState();
    if (!state.Params.OpponentKnows)
        return false;

    // 13e-decide (reading B): the attacker's damage type picks the defensives that hold it (melee and hunters
    // physical, casters magic); the enemy's major defensive believed ready holds it until used (capped)
    uint32 const nowMs = getMSTime();
    bool const physical = !PlayerbotAI::IsCaster(botAI->GetBot());
    BurstHoldInput input;
    input.EnemyHpPct = DefensiveHealthPct(target);
    input.DefensiveUp = DefensiveStopUp(target, physical, &input.ImmunityUp);
    Player const* const enemy = target->ToPlayer();
    input.HasStop = enemy && DefensiveHasStop(enemy, physical, input.StopCooldownMs);
    OpponentMemory& memory = botAI->GetTactics().GetOpponentMemory();
    uint32 const guid = target->GetGUID().GetCounter();
    uint32 const index = memory.IndexOf(guid);
    OpponentMemorySlot* slot = index < OPPONENT_MEMORY_SLOTS ? &memory.Slots[index] : nullptr;
    uint32 const seenMs = slot ? (physical ? slot->StopPhysicalMs : slot->StopMagicMs) : 0;
    input.StopSeen = seenMs != 0;
    input.StopSeenAgeMs = nowMs - seenMs;
    // Used since the hold began: the next hold is a new one
    if (slot && slot->BurstHoldSinceMs != 0 && seenMs != 0 && static_cast<int32>(seenMs - slot->BurstHoldSinceMs) >= 0)
        slot->BurstHoldSinceMs = 0;

    input.HeldMs = slot && slot->BurstHoldSinceMs != 0 ? nowMs - slot->BurstHoldSinceMs : 0;
    // 13e-polish: the stop's own clock, per aura episode (the ready clock above is not reset by an up episode)
    if (input.DefensiveUp)
        input.UpHeldMs = state.UpEpisode.Note(guid, nowMs);

    BurstHold const hold = DecideBurstHold(input, state.Params);
    if (hold == BurstHold::None)
        return false;

    if (hold == BurstHold::Ready)
    {
        if (!slot)
            slot = &memory.Touch(guid, nowMs);

        if (slot->BurstHoldSinceMs == 0)
            slot->BurstHoldSinceMs = std::max(nowMs, 1u);
    }

    if (state.LastHoldMs == 0 || nowMs - state.LastHoldMs > DEFENSIVE_HOLD_EPISODE_MS)
    {
        ++state.Holds;
        bool const up = hold == BurstHold::DefensiveUp;
        LOG_TRACE("playerbots", "Defensive burst hold: {} holds its burst on {} at {} % ({}, {}, held {} ms), at {} ms",
                  botAI->GetBot()->GetName(), target->GetName(), input.EnemyHpPct,
                  up && input.ImmunityUp ? "immunity" : BurstHoldName(hold), physical ? "physical" : "magic",
                  up ? input.UpHeldMs : input.HeldMs, nowMs);
    }

    state.LastHoldMs = std::max(nowMs, 1u);
    return true;
}

Unit* DefensivePartnerToProtect(PlayerbotAI* botAI)
{
    // DT.3: in PvP only (the Protect tactic's scope); elsewhere nobody, as before (hand of protection drops a tank's
    // threat)
    if (!botAI->GetTactics().TacticActive(TacticId::Protect))
        return nullptr;

    Player* const bot = botAI->GetBot();
    if (!bot->GetGroup())
        return nullptr;

    DefensiveParams const& params = botAI->GetTactics().GetDefensiveState().Params;
    float const distance = static_cast<float>(params.ProtectDistanceYards);
    Player* pick = nullptr;
    uint32 pickHpPct = 101;
    for (ObjectGuid const& guid : botAI->GetAiObjectContext()->GetValue<GuidVector>("attackers")->Get())
    {
        Unit* const unit = botAI->GetUnit(guid);
        if (!unit || !unit->IsInWorld() || !unit->IsAlive())
            continue;

        Unit* const victim = DefensiveAimedAt(unit);
        Player* const partner = victim ? victim->ToPlayer() : nullptr;
        if (!partner || partner == bot || !partner->IsAlive() || !partner->IsInMap(bot) ||
            !bot->IsInSameRaidWith(partner) || unit->GetExactDist2d(partner) > distance)
            continue;

        // A partner behind its own defensive (ice block, cloak, a save already on it) needs none from the bot
        if (DefensiveAuraUp(partner))
            continue;

        uint32 const hpPct = DefensiveHealthPct(partner);
        if (hpPct < pickHpPct && PartnerNeedsProtect(hpPct, true, PlayerbotAI::IsTank(partner), params))
        {
            pick = partner;
            pickHpPct = hpPct;
        }
    }

    return pick;
}
