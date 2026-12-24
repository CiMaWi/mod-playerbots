/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ControlHooks.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <vector>

#include "ArenaCc.h"
#include "ArenaCcSpells.h"
#include "Battleground.h"
#include "BotTactics.h"
#include "BotTacticsInternal.h"
#include "CcState.h"
#include "ControlAuras.h"
#include "FocusBasics.h"
#include "Group.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PvpTestCounters.h"
#include "PvpTestUtil.h"
#include "ReachRule.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "SpellAuraDefines.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include "Tune.h"

namespace
{
// CF.340: a loss of control or a root, as dispel cc on party reads one (CcDispelWorth)
bool CcDispelCountWorth(Aura const* aura)
{
    SpellInfo const* const info = aura->GetSpellInfo();
    CcKind kind = CcKind::Root;
    return !info->IsPositive() && CcKindOfAura(info->GetAllEffectsMechanicMask(), CcAuraBits(info), kind) &&
           CcDispelWorth(kind);
}

// The DR memory's feed: on the map of an arena or a battleground always (the Cc tactic is the rule there, CF.338),
// elsewhere once a bot's mask has held the tactic (CF.335)
bool CcFeedOn(Unit const* unit)
{
    if (tacticsSeen.load(std::memory_order_relaxed) & TacticBit(TacticId::Cc))
        return true;

    Map const* const map = unit->FindMap();
    return map && map->IsBattlegroundOrArena();
}

constexpr float CC_SEEN_YARDS = 100.0f;  // an arena's length: there every bot of the team sees it

// The bots that see a CC land on or leave the unit (DT.12: the combat log of their own fight): the caster and the
// bots of its group near the unit, within the caster's reach on its map (this thread's: their state is safe to write,
// C3), with the Cc tactic enabled here. A battleground's raid fights in several places, and the DR memory holds few
// enemies
template <typename Fn>
void CcForEachTeamBot(Unit* unit, Player* caster, Fn const& fn)
{
    auto const visit = [&](Player* member)
    {
        if (!ReachRule::InReach(caster, member) ||
            (member != caster && !member->IsWithinDistInMap(unit, CC_SEEN_YARDS)))
            return;

        PlayerbotAI* const memberAI = GET_PLAYERBOT_AI(member);
        if (memberAI && memberAI->TacticEnabledHere(TacticId::Cc))
            fn(member, memberAI->GetTactics().GetCcState());
    };

    Group* const group = caster->GetGroup();
    if (!group)
    {
        visit(caster);
        return;
    }

    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        visit(ref->GetSource());
}

// Those of them with DR awareness feed their DR memory (below it the bot believes every CC lands in full: PickCc
// ignores the levels)
template <typename Fn>
void CcForEachObserver(Unit* unit, Player* caster, Fn const& fn)
{
    CcForEachTeamBot(unit, caster,
                     [&](Player* member, CcBotState& state)
                     {
                         if (state.Params.DrAware)
                             fn(member, state);
                     });
}

// G4c: a loss-of-control CC of the team landing on the enemy. The caster's gap to the team's previous one on it (that
// one still up or ended within CC_CHAIN_WINDOW_MS) is counted while the harness counts and traced for the spread
// (Logger.playerbots=6): as a chain only for the landing of the caster's own team cc cast that it picked as a chain
// (G4c-d F2), else as a re-CC (a freed target CC'd again, a rotation, racial or pet stun); then every team bot's
// clock takes the new end.
void CcNoteChainLanding(Unit* unit, Player* caster, Aura const* aura, uint8 group, uint32 nowMs, uint32 durationMs)
{
    uint64 const enemy = unit->GetGUID().GetRawValue();
    PlayerbotAI* const casterAI = GET_PLAYERBOT_AI(caster);
    if (casterAI && casterAI->TacticEnabledHere(TacticId::Cc))
    {
        CcBotState& state = casterAI->GetTactics().GetCcState();
        bool const own = state.CastAuraSpell && state.CastAuraSpell == aura->GetId() &&
                         getMSTimeDiff(state.CastAtMs, nowMs) <= CC_CHAIN_LANDING_MS;
        bool const planned = own && state.CastWasChain;
        bool const busy = planned && state.CastWasBusy;
        if (own)
            state.CastAuraSpell = 0;

        int32 signedGapMs = 0;
        uint8 previousGroup = 0;
        if (state.Chain.Gap(enemy, nowMs, CC_CHAIN_WINDOW_MS, signedGapMs, previousGroup))
        {
            uint32 const gapMs = static_cast<uint32>(signedGapMs < 0 ? -signedGapMs : signedGapMs);
            if (planned)
            {
                ++state.ChainsLanded;
                state.LastChainGapMs = signedGapMs;
                casterAI->CountTactic(TacticCounter::ChainGapMs, gapMs);
                casterAI->CountTactic(TacticCounter::Chains);
                if (signedGapMs < 0)
                    casterAI->CountTactic(TacticCounter::ChainEarlyMs, gapMs);

                if (busy)
                    casterAI->CountTactic(TacticCounter::ChainBusy);
            }
            else
            {
                ++state.ReCcsLanded;
                casterAI->CountTactic(TacticCounter::ReCcGapMs, gapMs);
                casterAI->CountTactic(TacticCounter::ReCcs);
            }

            LOG_TRACE(
                "playerbots",
                "CC {}: {} (skill {}, lead {} ms) {} ({}) on {} after {}, gap {} ms, lasts {} ms, at {} ms, react "
                "{} ms, busy {}",
                planned ? "chain" : "re-cc", caster->GetName(), casterAI->GetPvpSkill(),
                Tune::Value(casterAI, Tune::Key::CcLead, state.Params.ChainLeadMs), aura->GetSpellInfo()->SpellName[0],
                PVPTEST_DR_GROUP_NAMES[group % PVPTEST_DR_GROUP_COUNT], unit->GetName(),
                PVPTEST_DR_GROUP_NAMES[previousGroup % PVPTEST_DR_GROUP_COUNT], signedGapMs, durationMs, nowMs,
                state.ChainReactMs, busy ? "yes" : "no");
        }
    }

    CcForEachTeamBot(unit, caster,
                     [&](Player* /*member*/, CcBotState& state) { state.Chain.Land(enemy, group, nowMs, durationMs); });
}

// tactics.ccHeldMs (G4c, the CC uptime): how long the caster's loss of control held on an enemy player, whatever
// ended it (the aura's DR'd and capped duration less what was left)
void CcCountHeld(Unit const* unit, Player* caster, Aura const* aura)
{
    if (!PvpTestHooksOn() || !unit->IsPlayer())
        return;

    PlayerbotAI* const casterAI = GET_PLAYERBOT_AI(caster);
    int32 const maxMs = aura->GetMaxDuration();
    if (!casterAI || !casterAI->IsPvpTestCounting() || maxMs <= 0)
        return;

    casterAI->CountTactic(TacticCounter::CcHeldMs,
                          static_cast<uint32>(maxMs - std::clamp<int32>(aura->GetDuration(), 0, maxMs)));
}

// A CC aura of a hostile player (or his pet) on a player or a player's pet: its DR group, else DIMINISHING_NONE
DiminishingGroup CcObservedGroup(Unit* unit, Aura const* aura, Player*& casterPlayer)
{
    casterPlayer = nullptr;
    DiminishingGroup const group = CcAuraGroup(aura);
    if (!IsPvpTestCcGroup(static_cast<uint32>(group)) || !unit->GetCharmerOrOwnerPlayerOrPlayerItself())
        return DIMINISHING_NONE;

    Unit* const caster = aura->GetCaster();
    casterPlayer = caster ? caster->GetCharmerOrOwnerPlayerOrPlayerItself() : nullptr;
    if (!casterPlayer || !caster->IsHostileTo(unit))
        return DIMINISHING_NONE;

    return group;
}

// The last damage events of this map thread that hit an enemy in a team breakable CC (G4b-b), one slot per victim. A
// damage shield's reverse damage (Unit.cpp DealDamageShieldDamage, before the outer hit's aura removal) is a nested
// event on another victim and no longer wipes the outer one (G4b-b review NOTE 1); every team breakable aura on the
// victim is kept, so the hit's removal of a later one counts when the first is spared (NOTE 6). The break is counted
// in OnAuraRemove, only when that damage really removed the aura: the core spares the aura's own spell (frost nova's
// damage, a root's ticks) and spells with SPELL_ATTR4_DAMAGE_DOESNT_BREAK_AURAS, Unit.cpp DealDamage.
constexpr uint8 CC_PENDING_SLOTS = 2;  // the outer damage event and a nested one

struct CcPendingBreak
{
    ObjectGuid Source;             // the bot; looked up on the victim's map at the removal (no pointer is kept)
    Unit const* Victim = nullptr;  // compared, never dereferenced
    std::array<Aura const*, CC_PENDING_AURAS> Auras{};
    uint32 AtMs = 0;
    // For the cause and the break's log line: the damage's spell (0 melee) and whether it ticked, whether a pet dealt
    // it, what the bot aimed at
    SpellInfo const* DamageSpell = nullptr;
    bool Periodic = false;
    bool ByPet = false;
    bool OnTarget = false;
    bool KeptOut = false;
};

thread_local std::array<CcPendingBreak, CC_PENDING_SLOTS> ccPendingBreaks;
// The spell of the damage being dealt on this thread and whether it is a periodic tick (ModifySpellDamageTaken /
// ModifyPeriodicDamageAurasTick set it, ModifyMeleeDamage clears it); read only for a pending break's cause
thread_local SpellInfo const* ccDamageSpell = nullptr;
thread_local bool ccDamagePeriodic = false;

// G4c-b: what broke it, for the harness's tactics.ownBreakPet / ownBreakAoe / ownBreakDot (aimed: none of them)
char const* CcCountBreakCause(PlayerbotAI* botAI, CcPendingBreak const& pending)
{
    if (pending.ByPet)
    {
        botAI->CountTactic(TacticCounter::OwnBreakPet);
        return "pet";
    }

    if (pending.DamageSpell && CcResolveSpellArea(pending.DamageSpell).Centre != CcAreaCentre::None)
    {
        botAI->CountTactic(TacticCounter::OwnBreakAoe);
        return "area";
    }

    if (pending.Periodic)
    {
        botAI->CountTactic(TacticCounter::OwnBreakDot);
        return "periodic";
    }

    return "aimed";
}

// Whether a pending damage event removed the aura (counted when its bot counts)
bool CcConsumeOwnBreak(Unit const* unit, Aura const* aura, AuraRemoveMode mode)
{
    for (CcPendingBreak& pending : ccPendingBreaks)
    {
        if (pending.Victim != unit)
            continue;

        auto const hit = std::find(pending.Auras.begin(), pending.Auras.end(), aura);
        if (hit == pending.Auras.end())
            continue;

        *hit = nullptr;
        // RemoveAurasWithInterruptFlags removes with the default mode, in the same DealDamage call as the hook
        if (mode != AURA_REMOVE_BY_DEFAULT || getMSTimeDiff(pending.AtMs, getMSTime()) > 1)
            return false;

        Player* const source = ObjectAccessor::GetPlayer(*unit, pending.Source);
        PlayerbotAI* const botAI = source ? GET_PLAYERBOT_AI(source) : nullptr;
        if (!botAI || !botAI->IsPvpTestCounting())
            return true;

        CcBotState& state = botAI->GetTactics().GetCcState();
        if (state.OwnBreakAura == aura && state.OwnBreakApplyTime == aura->GetApplyTime())
            return true;

        state.OwnBreakAura = aura;
        state.OwnBreakApplyTime = aura->GetApplyTime();
        botAI->CountPvpTestOwnBreak();
        char const* const cause = CcCountBreakCause(botAI, pending);
        Unit const* const caster = aura->GetCaster();
        // Diagnostic only, at trace level (Logger.playerbots=6): the dist's level 5 keeps it out of the default logs
        LOG_TRACE(
            "playerbots",
            "CC own break: {} broke {} ({}) on {} by {} {} ({}), {}, aura {} ms old, bot target {}, kept out "
            "{}, cache {} ms",
            source->GetName(), aura->GetSpellInfo()->SpellName[0], caster ? caster->GetName() : "?", unit->GetName(),
            pending.ByPet ? "pet" : "self", pending.DamageSpell ? pending.DamageSpell->SpellName[0] : "melee",
            pending.DamageSpell ? pending.DamageSpell->Id : 0, cause, aura->GetMaxDuration() - aura->GetDuration(),
            pending.OnTarget ? "yes" : "no", pending.KeptOut ? "yes" : "no",
            FocusBefore(pending.AtMs, state.ExcludedUntilMs)
                ? static_cast<int32>(CC_EXCLUDE_REFRESH_MS - (state.ExcludedUntilMs - pending.AtMs))
                : -1);
        return true;
    }

    return false;
}

// G4c-b opponent memory (Cc.OpponentMemoryEnable): the team's loss of control on an enemy player left early and not by
// damage: a dispel (AURA_REMOVE_BY_ENEMY_SPELL; its delay from landing) or a trinket (CcSelfTrinketOn). Each DR-aware
// team bot that sees it remembers it for this match; the harness counts it per bot (oppDispels, oppTrinkets).
void CcNoteOpponentAnswer(Unit* unit, Player* caster, Aura const* aura, AuraRemoveMode mode, uint32 nowMs)
{
    bool const dispel = mode == AURA_REMOVE_BY_ENEMY_SPELL;
    if (!dispel && (mode != AURA_REMOVE_BY_DEFAULT || !CcSelfTrinketOn(unit)))
        return;

    uint64 const enemy = unit->GetGUID().GetRawValue();
    uint32 const matchKey = unit->GetInstanceId();
    uint32 const afterMs =
        static_cast<uint32>(std::max<int32>(aura->GetMaxDuration() - std::max<int32>(aura->GetDuration(), 0), 0));
    CcForEachObserver(unit, caster,
                      [&](Player* member, CcBotState& state)
                      {
                          // G5a: a trinket its immunity aura already showed (CcNoteEnemyTrinket) is not counted again
                          bool learned = true;
                          if (dispel)
                              state.Opponents.Dispelled(matchKey, enemy, afterMs, nowMs);
                          else
                              learned = state.Opponents.Trinketed(matchKey, enemy, nowMs);

                          PlayerbotAI* const memberAI = GET_PLAYERBOT_AI(member);
                          if (learned && memberAI && memberAI->IsPvpTestCounting())
                              memberAI->CountTactic(dispel ? TacticCounter::OppDispels : TacticCounter::OppTrinkets);
                      });
    LOG_TRACE("playerbots", "CC answer: {} {} {} ({}) after {} ms, at {} ms", unit->GetName(),
              dispel ? "dispelled" : "trinketed", aura->GetSpellInfo()->SpellName[0], caster->GetName(), afterMs,
              nowMs);
}

// G5a review: a CC that a group bot's dispel cc on party was cast for left the unit by a dispel within
// CC_DISPEL_CONFIRM_MS: that bot logs it (tactics show's dispels). CF.340: a loss of control or a root that left a
// party member other than the dispeller within that window of a counting bot's dispel at it, whoever decided the
// dispel, counts there (cc.partnerDispel, tactics.partnerDispelMs). The unit's own bot first (a root on itself), then
// its group's bots on its map within its reach
void CcNoteDispelRemoval(Unit* unit, Aura const* aura)
{
    Player* const player = unit->ToPlayer();
    bool const tactic = (tacticsSeen.load(std::memory_order_relaxed) & TacticBit(TacticId::Dispel)) != 0;
    if (!player || (!tactic && !PvpTestHooksOn()))
        return;

    uint32 const nowMs = getMSTime();
    uint64 const target = unit->GetGUID().GetRawValue();
    uint32 const ageMs =
        static_cast<uint32>(std::max<int32>(aura->GetMaxDuration() - std::max<int32>(aura->GetDuration(), 0), 0));
    bool logged = !tactic;
    bool counted = !PvpTestHooksOn() || !CcDispelCountWorth(aura);
    auto const visit = [&](Player* member)
    {
        PlayerbotAI* const memberAI = GET_PLAYERBOT_AI(member);
        if (!memberAI)
            return;

        bool const counts = !counted && member != player && memberAI->IsPvpTestCounting();
        if (logged && !counts)
            return;

        CcBotState& state = memberAI->GetTactics().GetCcState();
        if (counts && state.CountedDispel.Target == target &&
            nowMs - state.CountedDispel.CastMs <= CC_DISPEL_CONFIRM_MS)
        {
            memberAI->CountPvpTestPartnerDispel(ageMs);
            state.CountedDispel = CcPendingDispel();
            counted = true;
        }

        if (logged || !CcDispelFreed(state.PendingDispel, target, aura->GetId(), true, nowMs, CC_DISPEL_CONFIRM_MS))
            return;

        if (member != player)
        {
            ++state.Dispels;
            state.LastDispelAgeMs = ageMs;
        }

        LOG_TRACE("playerbots", "Dispel CC: {} freed {} {} ({}) after {} ms with {} cast {} ms before, at {} ms",
                  member->GetName(), member == player ? std::string("itself") : player->GetName(),
                  aura->GetSpellInfo()->SpellName[0], aura->GetId(), ageMs,
                  state.PendingDispel.Spell ? state.PendingDispel.Spell : "?", nowMs - state.PendingDispel.CastMs,
                  nowMs);
        state.PendingDispel = CcPendingDispel();
        logged = true;
    };

    visit(player);
    Group* const group = player->GetGroup();
    if (!group)
        return;

    for (GroupReference* ref = group->GetFirstMember(); ref && !(logged && counted); ref = ref->next())
    {
        Player* const member = ref->GetSource();
        if (member && member != player && ReachRule::InReach(player, member))
            visit(member);
    }
}

// G5a opponent memory (Cc.OpponentMemoryEnable): an enemy player's trinket use seen by its immunity aura landing
// (DT.12: the combat log shows it), whether or not a CC of the team was on it. Every hostile bot on the battleground
// or arena map with the Cc tactic and DR awareness remembers it (Trinkets, LastTrinketMs: TrinketReadyMs); the same
// use seen again by the CC it removed counts once (CcOpponentMemory::Trinketed). The open world keeps the removal
// source only (no walk over a continent's players).
void CcNoteEnemyTrinket(Unit* unit, Aura const* aura)
{
    if (!unit->IsPlayer() || aura->GetCasterGUID() != unit->GetGUID())
        return;

    Map* const map = unit->GetMap();
    if (!map || !map->IsBattlegroundOrArena())
        return;

    uint64 const enemy = unit->GetGUID().GetRawValue();
    uint32 const matchKey = unit->GetInstanceId();
    uint32 const nowMs = getMSTime();
    uint32 seenBy = 0;
    Map::PlayerList const& players = map->GetPlayers();
    for (Map::PlayerList::const_iterator itr = players.begin(); itr != players.end(); ++itr)
    {
        Player* const member = itr->GetSource();
        PlayerbotAI* const memberAI =
            member && member != unit && member->IsHostileTo(unit) ? GET_PLAYERBOT_AI(member) : nullptr;
        if (!memberAI || !memberAI->TacticEnabledHere(TacticId::Cc))
            continue;

        CcBotState& state = memberAI->GetTactics().GetCcState();
        if (!state.Params.DrAware || !state.Opponents.Trinketed(matchKey, enemy, nowMs))
            continue;

        ++seenBy;
        memberAI->CountTactic(TacticCounter::OppTrinkets);
    }

    LOG_TRACE("playerbots", "CC answer: {} used {} ({}), seen by {} bots, ready again at {} ms, at {} ms",
              unit->GetName(), aura->GetSpellInfo()->SpellName[0], aura->GetId(), seenBy,
              nowMs + CC_OPPONENT_TRINKET_COOLDOWN_MS, nowMs);
}

// The DR memory's feed (the aura hooks) everywhere; the damage hooks only with the harness's hooks (CS25b: every hit
// of every unit passes them, for the own-break count). Never an empty list: UnitScript
// enables every hook for one.
std::vector<uint16> CcTacticHooks(bool harness)
{
    std::vector<uint16> hooks = {UNITHOOK_ON_AURA_APPLY, UNITHOOK_ON_AURA_REMOVE};
    if (harness)
        hooks.insert(hooks.end(), {UNITHOOK_ON_DAMAGE, UNITHOOK_MODIFY_PERIODIC_DAMAGE_AURAS_TICK,
                                   UNITHOOK_MODIFY_MELEE_DAMAGE, UNITHOOK_MODIFY_SPELL_DAMAGE_TAKEN});

    return hooks;
}

class CcTacticUnitScript : public UnitScript
{
public:
    explicit CcTacticUnitScript(bool harness) : UnitScript("CcTacticUnitScript", true, CcTacticHooks(harness)) {}

    void OnDamage(Unit* attacker, Unit* victim, uint32& /*damage*/) override { CcCountOwnBreak(attacker, victim); }

    // One store each; only the own-break log line reads it
    void ModifyPeriodicDamageAurasTick(Unit* /*target*/, Unit* /*attacker*/, uint32& /*damage*/,
                                       SpellInfo const* spellInfo) override
    {
        ccDamageSpell = spellInfo;
        ccDamagePeriodic = true;
    }

    void ModifyMeleeDamage(Unit* /*target*/, Unit* /*attacker*/, uint32& /*damage*/) override
    {
        ccDamageSpell = nullptr;
        ccDamagePeriodic = false;
    }

    void ModifySpellDamageTaken(Unit* /*target*/, Unit* /*attacker*/, int32& /*damage*/,
                                SpellInfo const* spellInfo) override
    {
        ccDamageSpell = spellInfo;
        ccDamagePeriodic = false;
    }

    // Fires for every aura of every unit: the config flags, then the aura's DR group, before anything else
    void OnAuraApply(Unit* unit, Aura* aura) override
    {
        if (!CcFeedOn(unit))
            return;

        // G5a: an enemy's trinket use, seen by its immunity aura (a spell id test first; no DR group)
        if (CcTrinketUseSpell(aura->GetId()))
        {
            if (sPlayerbotAIConfig.TacticCc.CcOpponentMemoryEnable)
                CcNoteEnemyTrinket(unit, aura);

            return;
        }

        Player* caster = nullptr;
        DiminishingGroup const group = CcObservedGroup(unit, aura, caster);
        int32 const durationMs = aura->GetDuration();
        if (group == DIMINISHING_NONE || durationMs <= 0)
            return;

        // The visible duration: the core has already applied DR and the PvP cap
        uint64 const enemy = unit->GetGUID().GetRawValue();
        uint32 const nowMs = getMSTime();
        CcForEachObserver(unit, caster,
                          [&](Player* member, CcBotState& state)
                          {
                              state.Memory.Observe(enemy, static_cast<uint8>(group), nowMs,
                                                   static_cast<uint32>(durationMs), state.Params.DrMissPct,
                                                   member->GetGUID().GetCounter());
                          });
        if (CcGroupLosesControl(static_cast<uint8>(group)))
            CcNoteChainLanding(unit, caster, aura, static_cast<uint8>(group), nowMs, static_cast<uint32>(durationMs));
    }

    // Removed before its end (damage, dispel, trinket, death): the reset counts from now, or from the end of another
    // aura of the group still on the unit; the team's control ends now, or with its other loss-of-control CC there;
    // a dispel or a trinket goes into the opponent memory (G4c-b)
    void OnAuraRemove(Unit* unit, AuraApplication* aurApp, AuraRemoveMode mode) override
    {
        Aura const* const aura = aurApp->GetBase();
        // Without the damage hooks no own break is pending
        bool const byDamage = PvpTestHooksOn() && CcConsumeOwnBreak(unit, aura, mode);
        // G5a review: a CC that dispel cc on party was cast for goes by a dispel (counted there, not at the cast)
        if (mode == AURA_REMOVE_BY_ENEMY_SPELL)
            CcNoteDispelRemoval(unit, aura);

        // An expiry feeds only the harness's ccHeldMs (G4c-a review NOTE 3: without the harness G4b's cost)
        if (!CcFeedOn(unit) || (mode == AURA_REMOVE_BY_EXPIRE && !PvpTestHooksOn()))
            return;

        Player* caster = nullptr;
        DiminishingGroup const group = CcObservedGroup(unit, aura, caster);
        if (group == DIMINISHING_NONE)
            return;

        bool const control = CcGroupLosesControl(static_cast<uint8>(group));
        if (control)
            CcCountHeld(unit, caster, aura);

        if (mode == AURA_REMOVE_BY_EXPIRE)
            return;

        uint32 otherLeftMs = 0;
        uint32 teamControlLeftMs = 0;
        for (auto const& [spellId, application] : unit->GetAppliedAuras())
        {
            Aura const* const other = application->GetBase();
            if (other == aura)
                continue;

            DiminishingGroup const otherGroup = CcAuraGroup(other);
            uint32 const leftMs = static_cast<uint32>(std::max<int32>(other->GetDuration(), 0));
            if (otherGroup == group)
                otherLeftMs = std::max(otherLeftMs, leftMs);

            if (control && leftMs > teamControlLeftMs && CcGroupLosesControl(static_cast<uint8>(otherGroup)) &&
                CcTeamCaster(other->GetCaster(), caster))
                teamControlLeftMs = leftMs;
        }

        uint64 const enemy = unit->GetGUID().GetRawValue();
        uint32 const nowMs = getMSTime();
        CcForEachObserver(unit, caster, [&](Player* /*member*/, CcBotState& state)
                          { state.Memory.Ended(enemy, static_cast<uint8>(group), nowMs, otherLeftMs); });
        if (control)
            CcForEachTeamBot(unit, caster, [&](Player* /*member*/, CcBotState& state)
                             { state.Chain.Ended(enemy, nowMs, teamControlLeftMs); });

        if (control && !byDamage && sPlayerbotAIConfig.TacticCc.CcOpponentMemoryEnable && unit->IsPlayer())
            CcNoteOpponentAnswer(unit, caster, aura, mode, nowMs);
    }
};

}  // namespace

void CcCountOwnBreak(Unit* attacker, Unit* victim)
{
    // Every damage event of every unit: the victim's pending break goes first (a damage event that is not a counting
    // bot's leaves none, so its removal is never charged to a bot), then the harness switch, a player source, the aura
    // lists. Another victim's pending break stays (a damage shield's reverse damage nests in the outer hit). Only the
    // harness registers the hook that calls this (CS25b).
    for (CcPendingBreak& pending : ccPendingBreaks)
    {
        if (pending.Victim == victim)
            pending.Victim = nullptr;
    }

    if (!attacker || !victim || attacker == victim)
        return;

    Unit* const source = attacker->GetCharmerOrOwnerOrSelf();
    Player* const player = source ? source->ToPlayer() : nullptr;
    if (!player || source == victim)
        return;

    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(player);
    if (!botAI || !botAI->IsPvpTestCounting())
        return;

    // Counted only if this damage removes an aura (CcConsumeOwnBreak in OnAuraRemove)
    std::array<Aura const*, CC_PENDING_AURAS> auras{};
    if (!CcTeamBreakableAuras(victim, player, auras))
        return;

    // A free slot (none, or older than the removal's 1 ms), else the older one
    uint32 const nowMs = getMSTime();
    CcPendingBreak* slot = &ccPendingBreaks[0];
    for (CcPendingBreak& pending : ccPendingBreaks)
    {
        if (!pending.Victim || getMSTimeDiff(pending.AtMs, nowMs) > 1)
        {
            slot = &pending;
            break;
        }

        if (static_cast<int32>(pending.AtMs - slot->AtMs) < 0)
            slot = &pending;
    }

    std::vector<ObjectGuid> const& excluded = botAI->GetTactics().GetCcState().Excluded;
    *slot = CcPendingBreak{player->GetGUID(),
                           victim,
                           auras,
                           nowMs,
                           ccDamageSpell,
                           ccDamagePeriodic,
                           attacker != player,
                           player->GetTarget() == victim->GetGUID() || player->GetVictim() == victim,
                           std::find(excluded.begin(), excluded.end(), victim->GetGUID()) != excluded.end()};
}

void CcNoteCountedCast(PlayerbotAI* botAI, Unit* target, SpellInfo const* spellInfo)
{
    Player* const bot = botAI->GetBot();
    uint32 const spellId = spellInfo->Id;
    bool const breaks = CcTrinketUseSpell(spellId) || spellId == SPELL_ESCAPE_ARTIST;
    bool const dispel = target && target != bot && target->IsPlayer() && spellInfo->HasEffect(SPELL_EFFECT_DISPEL);
    if (!breaks && !dispel)
        return;

    CcBotState& state = botAI->GetTactics().GetCcState();
    if (dispel)
    {
        state.CountedDispel.Target = target->GetGUID().GetRawValue();
        state.CountedDispel.AuraSpell = 0;
        state.CountedDispel.CastMs = getMSTime();
        state.CountedDispel.Spell = spellInfo->SpellName[0];
        return;
    }

    CcAuraSeen worst;
    state.CountedBreakAgeMs = CcWorstOnSelf(bot, worst) ? worst.AgeMs : 0;
}

void AddCcTacticScripts(bool harness) { new CcTacticUnitScript(harness); }
