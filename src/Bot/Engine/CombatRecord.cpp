/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "CombatRecord.h"

#include <algorithm>
#include <cmath>
#include <list>
#include <memory>
#include <string_view>
#include <unordered_map>
#include <utility>

#include "AllSpellScript.h"
#include "AoeValues.h"
#include "AttackersValue.h"
#include "Awareness.h"
#include "CastBreakRules.h"
#include "CellImpl.h"
#include "CombatTally.h"
#include "CombatTarget.h"
#include "CombatTrace.h"
#include "Creature.h"
#include "EventWanted.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "GroupClaimsBot.h"
#include "Item.h"
#include "ItemUsable.h"
#include "ObjectAccessor.h"
#include "PerfMonitor.h"
#include "Pet.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "ScriptMgr.h"
#include "SharedDefines.h"
#include "Spell.h"
#include "SpellAuraDefines.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include "UnitScript.h"
#include "WorldLog.h"
#include "WorldLogTypes.h"

using CombatRecordRules::DealtMode;
using CombatRecordRules::KeyNumber;
using CombatRecordRules::RemoveMode;
using WorldLogFormat::DecisionKind;

static_assert(static_cast<uint8>(RemoveMode::Default) == AURA_REMOVE_BY_DEFAULT);
static_assert(static_cast<uint8>(RemoveMode::Cancel) == AURA_REMOVE_BY_CANCEL);
static_assert(static_cast<uint8>(RemoveMode::EnemySpell) == AURA_REMOVE_BY_ENEMY_SPELL);
static_assert(static_cast<uint8>(RemoveMode::Expire) == AURA_REMOVE_BY_EXPIRE);
static_assert(static_cast<uint8>(RemoveMode::Death) == AURA_REMOVE_BY_DEATH);
static_assert(CombatRecordRules::DUMMY_FAMILY_HUNTER == SPELLFAMILY_HUNTER);
static_assert(DISPEL_MAGIC == 1 && DISPEL_CURSE == 2 && DISPEL_DISEASE == 3 && DISPEL_POISON == 4 &&
              DISPEL_ENRAGE == 9);

// combat_known's classifier reads the core's numbers through CombatKinds::Data
namespace KindData = CombatKinds::Data;
static_assert(KindData::EFFECT_HEAL == SPELL_EFFECT_HEAL && KindData::EFFECT_LEAP == SPELL_EFFECT_LEAP &&
              KindData::EFFECT_ENERGIZE == SPELL_EFFECT_ENERGIZE && KindData::EFFECT_DISPEL == SPELL_EFFECT_DISPEL &&
              KindData::EFFECT_JUMP == SPELL_EFFECT_JUMP && KindData::EFFECT_JUMP_DEST == SPELL_EFFECT_JUMP_DEST &&
              KindData::EFFECT_THREAT == SPELL_EFFECT_THREAT &&
              KindData::EFFECT_HEAL_MAX_HEALTH == SPELL_EFFECT_HEAL_MAX_HEALTH &&
              KindData::EFFECT_INTERRUPT_CAST == SPELL_EFFECT_INTERRUPT_CAST &&
              KindData::EFFECT_CHARGE == SPELL_EFFECT_CHARGE &&
              KindData::EFFECT_DISPEL_MECHANIC == SPELL_EFFECT_DISPEL_MECHANIC &&
              KindData::EFFECT_ATTACK_ME == SPELL_EFFECT_ATTACK_ME &&
              KindData::EFFECT_PULL_TOWARDS == SPELL_EFFECT_PULL_TOWARDS &&
              KindData::EFFECT_MODIFY_THREAT_PERCENT == SPELL_EFFECT_MODIFY_THREAT_PERCENT &&
              KindData::EFFECT_STEAL_BENEFICIAL_BUFF == SPELL_EFFECT_STEAL_BENEFICIAL_BUFF &&
              KindData::EFFECT_HEAL_PCT == SPELL_EFFECT_HEAL_PCT &&
              KindData::EFFECT_ENERGIZE_PCT == SPELL_EFFECT_ENERGIZE_PCT &&
              KindData::EFFECT_LEAP_BACK == SPELL_EFFECT_LEAP_BACK &&
              KindData::EFFECT_PULL_TOWARDS_DEST == SPELL_EFFECT_PULL_TOWARDS_DEST &&
              KindData::EFFECT_CHARGE_DEST == SPELL_EFFECT_CHARGE_DEST);
static_assert(KindData::AURA_MOD_POSSESS == SPELL_AURA_MOD_POSSESS &&
              KindData::AURA_MOD_CONFUSE == SPELL_AURA_MOD_CONFUSE &&
              KindData::AURA_MOD_CHARM == SPELL_AURA_MOD_CHARM && KindData::AURA_MOD_FEAR == SPELL_AURA_MOD_FEAR &&
              KindData::AURA_PERIODIC_HEAL == SPELL_AURA_PERIODIC_HEAL &&
              KindData::AURA_MOD_THREAT == SPELL_AURA_MOD_THREAT && KindData::AURA_MOD_TAUNT == SPELL_AURA_MOD_TAUNT &&
              KindData::AURA_MOD_STUN == SPELL_AURA_MOD_STUN &&
              KindData::AURA_OBS_MOD_HEALTH == SPELL_AURA_OBS_MOD_HEALTH &&
              KindData::AURA_OBS_MOD_POWER == SPELL_AURA_OBS_MOD_POWER &&
              KindData::AURA_PERIODIC_ENERGIZE == SPELL_AURA_PERIODIC_ENERGIZE &&
              KindData::AURA_MOD_ROOT == SPELL_AURA_MOD_ROOT && KindData::AURA_MOD_SILENCE == SPELL_AURA_MOD_SILENCE &&
              KindData::AURA_MOD_INCREASE_SPEED == SPELL_AURA_MOD_INCREASE_SPEED &&
              KindData::AURA_SCHOOL_IMMUNITY == SPELL_AURA_SCHOOL_IMMUNITY &&
              KindData::AURA_DAMAGE_IMMUNITY == SPELL_AURA_DAMAGE_IMMUNITY &&
              KindData::AURA_MOD_PARRY_PERCENT == SPELL_AURA_MOD_PARRY_PERCENT &&
              KindData::AURA_MOD_DODGE_PERCENT == SPELL_AURA_MOD_DODGE_PERCENT &&
              KindData::AURA_MOD_PACIFY_SILENCE == SPELL_AURA_MOD_PACIFY_SILENCE &&
              KindData::AURA_FEIGN_DEATH == SPELL_AURA_FEIGN_DEATH &&
              KindData::AURA_SCHOOL_ABSORB == SPELL_AURA_SCHOOL_ABSORB &&
              KindData::AURA_MECHANIC_IMMUNITY == SPELL_AURA_MECHANIC_IMMUNITY &&
              KindData::AURA_MOD_DAMAGE_PERCENT_TAKEN == SPELL_AURA_MOD_DAMAGE_PERCENT_TAKEN &&
              KindData::AURA_MOD_TOTAL_THREAT == SPELL_AURA_MOD_TOTAL_THREAT &&
              KindData::AURA_MOD_SPEED_ALWAYS == SPELL_AURA_MOD_SPEED_ALWAYS &&
              KindData::AURA_MOD_SPEED_NOT_STACK == SPELL_AURA_MOD_SPEED_NOT_STACK);
static_assert(KindData::AURA_PERIODIC_DAMAGE == SPELL_AURA_PERIODIC_DAMAGE &&
              KindData::AURA_MOD_PACIFY == SPELL_AURA_MOD_PACIFY &&
              KindData::AURA_MOD_DECREASE_SPEED == SPELL_AURA_MOD_DECREASE_SPEED &&
              KindData::AURA_PERIODIC_LEECH == SPELL_AURA_PERIODIC_LEECH &&
              KindData::AURA_MOD_CASTING_SPEED_NOT_STACK == SPELL_AURA_MOD_CASTING_SPEED_NOT_STACK &&
              KindData::AURA_MOD_DAMAGE_PERCENT_DONE == SPELL_AURA_MOD_DAMAGE_PERCENT_DONE &&
              KindData::AURA_PERIODIC_DAMAGE_PERCENT == SPELL_AURA_PERIODIC_DAMAGE_PERCENT &&
              KindData::AURA_MOD_MELEE_HASTE == SPELL_AURA_MOD_MELEE_HASTE &&
              KindData::AURA_MOD_RANGED_HASTE == SPELL_AURA_MOD_RANGED_HASTE &&
              KindData::AURA_HASTE_SPELLS == SPELL_AURA_HASTE_SPELLS);
static_assert(KindData::MECHANIC_CHARM == MECHANIC_CHARM && KindData::MECHANIC_DISORIENTED == MECHANIC_DISORIENTED &&
              KindData::MECHANIC_FEAR == MECHANIC_FEAR && KindData::MECHANIC_ROOT == MECHANIC_ROOT &&
              KindData::MECHANIC_SILENCE == MECHANIC_SILENCE && KindData::MECHANIC_SLEEP == MECHANIC_SLEEP &&
              KindData::MECHANIC_STUN == MECHANIC_STUN && KindData::MECHANIC_FREEZE == MECHANIC_FREEZE &&
              KindData::MECHANIC_KNOCKOUT == MECHANIC_KNOCKOUT && KindData::MECHANIC_POLYMORPH == MECHANIC_POLYMORPH &&
              KindData::MECHANIC_BANISH == MECHANIC_BANISH && KindData::MECHANIC_SHACKLE == MECHANIC_SHACKLE &&
              KindData::MECHANIC_TURN == MECHANIC_TURN && KindData::MECHANIC_HORROR == MECHANIC_HORROR &&
              KindData::MECHANIC_SAPPED == MECHANIC_SAPPED);
static_assert(KindData::MECHANIC_SNARE == MECHANIC_SNARE &&
              KindData::EFFECT_PERSISTENT_AREA_AURA == SPELL_EFFECT_PERSISTENT_AREA_AURA);
static_assert(KindData::DISPEL_TYPE_MAGIC == DISPEL_MAGIC && KindData::DISPEL_TYPE_CURSE == DISPEL_CURSE &&
              KindData::DISPEL_TYPE_DISEASE == DISPEL_DISEASE && KindData::DISPEL_TYPE_POISON == DISPEL_POISON);
static_assert(KindData::STATE_HEALTHLESS_20 == AURA_STATE_HEALTHLESS_20_PERCENT &&
              KindData::STATE_HEALTHLESS_35 == AURA_STATE_HEALTHLESS_35_PERCENT);
static_assert(POWER_MANA == 0 && POWER_RAGE == 1 && POWER_FOCUS == 2 && POWER_ENERGY == 3 && POWER_RUNIC_POWER == 6);
static_assert(CombatKinds::SHARE_WORDS.size() == CombatTally::SHARE_COUNT + 1 &&
              CombatKinds::SWINGING_WORD == CombatTally::SHARE_COUNT &&
              static_cast<std::size_t>(CombatTally::Share::Idle) == 0 &&
              static_cast<std::size_t>(CombatTally::Share::Acting) == 4);
static_assert(MAX_RUNES == 6);
static_assert(CombatRecordRules::CAST_FLAG_INTERRUPT == SPELL_INTERRUPT_FLAG_INTERRUPT &&
              CombatRecordRules::CHANNEL_FLAG_INTERRUPT == CHANNEL_INTERRUPT_FLAG_INTERRUPT &&
              CombatRecordRules::PREVENTION_SILENCE == SPELL_PREVENTION_TYPE_SILENCE);

namespace
{
using CombatRecord::State;

// Threads: the hooks run on the map thread of the unit they are given; a traced bot's block is found in the registry
// (one mutex, taken only after Any and only for a player or a player's pet), its damage table is guarded by the
// block's own mutex, and WorldLog::Decision queues a row from any thread by the bot's key: a hook keeps no Player of
// another thread. Lock order: registryLock before effectLock (Forget only); State::lock is taken alone.
std::mutex registryLock;
std::unordered_map<uint32, std::shared_ptr<State>> registry;

// An effect whose on row was written: off is written for the same bots, so the rows come in pairs (a stack's
// refresh calls the apply hook again on the same aura and writes nothing)
struct EffectKey
{
    Aura const* aura;
    Unit const* carrier;
    bool operator==(EffectKey const& other) const { return aura == other.aura && carrier == other.carrier; }
};
struct EffectKeyHash
{
    std::size_t operator()(EffectKey const& key) const
    {
        return std::hash<void const*>()(key.aura) ^ (std::hash<void const*>()(key.carrier) << 1);
    }
};
struct OpenEffect
{
    uint32 spell = 0;
    std::array<uint32, 2> bots{};
};
std::mutex effectLock;
std::unordered_map<EffectKey, OpenEffect, EffectKeyHash> openEffects;

// ModifyHealReceived's amount and spell for the OnHeal of the same call chain
thread_local CombatRecordRules::HealSlot healSlot;

// The own stops (CF11): the bot whose update runs on this thread, and the stop the code names while it interrupts
thread_local Unit const* ownUpdate = nullptr;
thread_local Unit const* stopping = nullptr;
thread_local CastBreak::Reason stopWhy = CastBreak::Reason::None;

constexpr std::string_view CHOICE_ON = "on";
constexpr std::string_view CHOICE_OFF = "off";
constexpr std::string_view CHOICE_START = "start";
constexpr std::string_view CHOICE_DONE = "done";
constexpr std::string_view CHOICE_STOPPED = "stopped";
// a channel without a cast time: its start (CFD1; the core's cast time of such a channel is 0, so it has no start row)
constexpr std::string_view CHOICE_CHANNEL = "channel";
// a hit of the bot or its own unit on an enemy under a control damage breaks (CF.165)
constexpr std::string_view CHOICE_BROKEN = "broken";
// a traced bot's own press of a spell the cast gate places an area for: the gate's reading (CF.239)
constexpr std::string_view CHOICE_AREA = "area";
// CF14e (kind A): a held unit the core's own search of a self-centred enemy area finds at that press
constexpr std::string_view CHOICE_AREA_UNIT = "area_unit";
// CF.246 (2): the break trace of traced bots
constexpr std::string_view CHOICE_HELD_PRESS = "held_press";
constexpr std::string_view CHOICE_BROKEN_TRACE = "broken_trace";
constexpr std::string_view CHOICE_WAIT_UNIT = "wait_unit";
constexpr std::string_view CHOICE_WAIT_BOT = "wait_bot";

struct Found
{
    std::shared_ptr<State> state;
    bool pet = false;
    // the traced bot itself, the owner the hook's own unit names (alive on the hook's thread)
    Player* player = nullptr;

    explicit operator bool() const { return state != nullptr; }
};

uint32 KeyOf(Unit const* unit) { return unit ? unit->GetGUID().GetCounter() : 0; }

PerformanceData* HookPerf()
{
    return PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "Combat hooks") : nullptr;
}

std::shared_ptr<State> ByKey(uint32 key)
{
    std::lock_guard<std::mutex> guard(registryLock);
    auto const it = registry.find(key);
    return it == registry.end() ? nullptr : it->second;
}

// A traced bot, or a unit a traced bot owns or charms (its pet)
Found Find(Unit* unit)
{
    if (!unit)
        return {};
    Player* const player = unit->GetCharmerOrOwnerPlayerOrPlayerItself();
    if (!player)
        return {};
    std::shared_ptr<State> state = ByKey(player->GetGUID().GetCounter());
    if (!state)
        return {};
    return {std::move(state), unit != player, player};
}

// The open effects go with the last traced bot, under the registry's lock: a Track in between cannot lose its entries,
// and an apply that passed Any() before finds Any() false under effectLock (OnAuraApply)
void Forget(uint32 key)
{
    std::lock_guard<std::mutex> guard(registryLock);
    registry.erase(key);
    CombatRecord::Traced.store(static_cast<uint32>(registry.size()), std::memory_order_relaxed);
    if (!registry.empty())
        return;
    std::lock_guard<std::mutex> effects(effectLock);
    openEffects.clear();
}

void EffectRow(uint32 bot, std::string_view choice, std::string_view reason, float value, Aura const* aura,
               Unit const* carrier)
{
    SpellInfo const* info = aura->GetSpellInfo();
    WorldLogFormat::Alternatives alternatives;
    alternatives.Add({"stacks", static_cast<float>(aura->GetStackAmount())});
    alternatives.Add({"unit", KeyNumber(KeyOf(carrier))});
    alternatives.Add({CombatRecordRules::DispelWord(info->Dispel), static_cast<float>(info->Mechanic)});
    WorldLog::Decision(bot, DecisionKind::CombatEffect, choice, reason, value, alternatives, info->Id);
}

// One row per cast: the caster's (a traced bot, its pet), else the traced bot (or its pet's owner) a hostile caster
// aims at or attacks
void CastRow(Spell* spell, Unit* caster, SpellInfo const* info, std::string_view choice, CastBreak::Reason why)
{
    if (!spell || !caster || !info || spell->IsTriggered())
        return;
    // OnSpellPrepare comes after an instant's cast: only a cast with a cast time has a start; a channel without one
    // writes its channel row instead, its value the channel's duration (CFD1: an enemy channel shows with its can_stop)
    if (choice == CHOICE_START && spell->GetCastTime() <= 0)
    {
        if (!info->IsChanneled())
            return;
        choice = CHOICE_CHANNEL;
    }

    // the target by its guid: the stored pointer can dangle when the target left the map before a cancel (a caster's
    // death interrupts a cast whose target is gone)
    Unit* const target = ObjectAccessor::GetUnit(*caster, spell->m_targets.GetUnitTargetGUID());
    Found found = Find(caster);
    std::string_view reason = "enemy";
    if (found)
    {
        if (!found.pet && choice == CHOICE_DONE)
            return;  // the bot's own finished casts are its combat_action rows (its press: PressDone, CF.247)
        reason = found.pet ? "pet" : "self";
    }
    else
    {
        if (target && target != caster && caster->IsHostileTo(target))
            found = Find(target);
        Unit* const victim = caster->GetVictim();
        if (!found && victim && caster->IsHostileTo(victim))
            found = Find(victim);
        if (!found)
            return;
    }

    WorldLogFormat::Alternatives alternatives;
    alternatives.Add({"unit", KeyNumber(KeyOf(caster))});
    alternatives.Add({"can_stop", CombatRecord::CanStop(caster, info) ? 1.0f : 0.0f});
    // a combat row keeps to three alternatives: a stop's reason code is its value
    if (choice == CHOICE_STOPPED)
        alternatives.Add({"by_self", why != CastBreak::Reason::None ? 1.0f : 0.0f});
    else
        alternatives.Add({"target", KeyNumber(KeyOf(target))});
    float const value = choice == CHOICE_START     ? CombatRecordRules::Seconds(spell->GetCastTime())
                        : choice == CHOICE_CHANNEL ? CombatRecordRules::Seconds(info->GetDuration())
                        : choice == CHOICE_STOPPED ? static_cast<float>(why)
                                                   : 0.0f;
    WorldLog::Decision(found.state->key, DecisionKind::CombatCast, choice, reason, value, alternatives, info->Id);
}

// FightActs (CFD1): the open fight of a player bot. The always-on hooks' path, after their cheapest tests; the hook
// runs on the map thread of the unit it names, which is the bot's own
CombatTally::Fight* OpenFightOf(Unit* unit)
{
    if (!unit || !unit->IsPlayer())
        return nullptr;
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(unit->ToPlayer());
    return botAI && botAI->fightTally.IsOpen() ? &botAI->fightTally : nullptr;
}

// FightActs: a bot's area spell hit an enemy under a crowd control that damage breaks (the hook comes before the
// damage, so the control is still on)
void AreaOnControlled(Unit* attacker, Unit* target, SpellInfo const* info)
{
    if (!attacker || !target || !info || !attacker->IsPlayer() || !info->IsAffectingArea())
        return;
    if (!target->HasBreakableByDamageCrowdControlAura() || !attacker->IsHostileTo(target))
        return;
    if (CombatTally::Fight* const fight = OpenFightOf(attacker))
        fight->NoteAreaOnControlled();
}

// FightActs: the core cut a bot's own cast for its own move: a cast in its cast time by Spell::update's movement test
// (a cancel by itself), a channel by its move flag (Unit::RemoveAurasWithInterruptFlags, not by itself). Not a stop
// the code names (CastBreak), and not while the bot is controlled or falling: a fear or a knockback moves it too
void OwnMoveCut(Spell* spell, Unit* caster, SpellInfo const* info, bool bySelf)
{
    if (!spell || !caster || !info || !caster->IsPlayer() || spell->IsTriggered())
        return;
    bool const cut = info->IsChanneled() ? !bySelf && spell->getState() == SPELL_STATE_CASTING &&
                                               (info->ChannelInterruptFlags & AURA_INTERRUPT_FLAG_MOVE)
                                         : bySelf && spell->getState() == SPELL_STATE_PREPARING &&
                                               (info->InterruptFlags & SPELL_INTERRUPT_FLAG_MOVEMENT);
    if (!cut || caster == stopping || !caster->isMoving() || caster->HasUnitState(UNIT_STATE_LOST_CONTROL) ||
        caster->HasUnitMovementFlag(MOVEMENTFLAG_FALLING | MOVEMENTFLAG_FALLING_FAR))
        return;
    if (CombatTally::Fight* const fight = OpenFightOf(caster))
        fight->NoteOwnMoveCut();
}

// The first control on the unit that damage breaks, as the core's HasBreakableByDamageCrowdControlAura tests them
AuraEffect const* BreakableControl(Unit const* unit)
{
    for (AuraType const type :
         {SPELL_AURA_MOD_CONFUSE, SPELL_AURA_MOD_FEAR, SPELL_AURA_MOD_STUN, SPELL_AURA_MOD_ROOT, SPELL_AURA_TRANSFORM})
        for (AuraEffect const* effect : unit->GetAuraEffectsByType(type))
            if (effect->GetSpellInfo()->AuraInterruptFlags & AURA_INTERRUPT_FLAG_TAKE_DAMAGE)
                return effect;
    return nullptr;
}

// The hit the core is about to deal (CF14c4's `by`): the damage hooks before Unit::DealDamage store its pair, its spell
// (0 a melee swing) and whether it is a periodic tick; OnDamage takes it
struct HitSlot
{
    Unit const* attacker = nullptr;
    Unit const* victim = nullptr;
    uint32 spell = 0;
    bool periodic = false;
};
thread_local HitSlot hitSlot;

struct Hit
{
    int64 spell = -1;  // a hit no hook announced (a damage shield): -1
    bool periodic = false;
};

void NoteHit(Unit const* attacker, Unit const* victim, uint32 spell, bool periodic)
{
    hitSlot = {attacker, victim, spell, periodic};
}

Hit TakeHit(Unit const* attacker, Unit const* victim)
{
    HitSlot const slot = std::exchange(hitSlot, {});
    if (slot.attacker != attacker || slot.victim != victim)
        return {};
    return {static_cast<int64>(slot.spell), slot.periodic};
}

// The core's least flight distance (Spell::AddUnitTarget)
constexpr float FLIGHT_MIN_DIST = 5.0f;

// An aura's age: its full duration less what is left (a ground area's aura is its zone's, so the zone's age); 0 for
// an aura without a duration
int64 AgeOf(Aura const* aura)
{
    int32 const full = aura ? aura->GetMaxDuration() : 0;
    return full > 0 ? std::max<int64>(0, full - aura->GetDuration()) : 0;
}

// The spell's cast time for the attacker as WorldObject::ModSpellCastTime computes it, read without the side effect of
// Player::ApplySpellMod (a charge counted into the spell the attacker is handling): the mods without charges (a charge
// went with the cast), then the haste
int64 CastMsFor(Unit* attacker, SpellInfo const* spell)
{
    if (!spell->CastTimeEntry)
        return 0;
    float ms = static_cast<float>(spell->CastTimeEntry->CastTime);
    if (spell->HasAttribute(SPELL_ATTR0_USES_RANGED_SLOT) && !spell->IsAutoRepeatRangedSpell())
        ms += 500.0f;
    if (Player* const owner = attacker->GetSpellModOwner())
    {
        float flat = 0.0f;
        float pct = 1.0f;
        for (SpellModifier* const mod : owner->GetSpellModList(SPELLMOD_CASTING_TIME))
        {
            if (!mod->ownerAura || mod->ownerAura->IsUsingCharges() || !spell->IsAffectedBySpellMod(mod))
                continue;
            if (mod->type == SPELLMOD_FLAT)
                flat += static_cast<float>(mod->value);
            else
                pct += static_cast<float>(mod->value) / 100.0f;
        }
        ms = ms + flat > 0.0f ? (ms + flat) * pct : 0.0f;
    }
    if (spell->DmgClass == SPELL_DAMAGE_CLASS_MAGIC)
        ms = attacker->CanInstantCast() ? 0.0f : ms * attacker->GetFloatValue(UNIT_MOD_CAST_SPEED);
    else if (spell->DmgClass == SPELL_DAMAGE_CLASS_RANGED)
        ms *= attacker->m_modAttackSpeedPct[RANGED_ATTACK];
    return ms > 0.0f ? static_cast<int64>(ms) : 0;
}

// The flight of the spell from the attacker to the victim: the distance, at least 5 yd, over the spell's speed
int64 FlightMs(Unit* attacker, Unit* victim, SpellInfo const* spell)
{
    if (spell->Speed <= 0.0f || attacker == victim)
        return 0;
    float const dist = std::max(
        FLIGHT_MIN_DIST, attacker->GetDistance(victim->GetPositionX(), victim->GetPositionY(), victim->GetPositionZ()));
    return static_cast<int64>(std::floor(dist / spell->Speed * 1000.0f));
}

// A periodic trigger aura's spell sends the hit's spell, two levels deep as the gate's hop (CF.185 (2)): it is that
// spell, or one of its effects triggers it
bool Sends(uint32 triggerId, uint32 hitId)
{
    if (triggerId == hitId)
        return true;
    SpellInfo const* const trigger = sSpellMgr->GetSpellInfo(triggerId);
    if (!trigger)
        return false;
    for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        if (trigger->Effects[i].TriggerSpell == hitId)
            return true;
    return false;
}

// CF.185 (2): the attacker's periodic trigger aura that sends the hit's spell, on the victim or on the attacker (a
// channel's missiles); CF.238: a periodic dummy on the victim (Explosive Shot); nullptr for none
Aura const* SenderOf(Unit* attacker, Unit* victim, uint32 hitId)
{
    for (Unit* const holder : {victim, attacker})
        for (AuraType const type : {SPELL_AURA_PERIODIC_TRIGGER_SPELL, SPELL_AURA_PERIODIC_TRIGGER_SPELL_WITH_VALUE})
            for (AuraEffect const* effect : holder->GetAuraEffectsByType(type))
                if (effect->GetCasterGUID() == attacker->GetGUID() &&
                    Sends(effect->GetSpellInfo()->Effects[effect->GetEffIndex()].TriggerSpell, hitId))
                    return effect->GetBase();
    // CF.238: a periodic dummy whose tick the core links to the hit's spell (Explosive Shot)
    for (AuraEffect const* effect : victim->GetAuraEffectsByType(SPELL_AURA_PERIODIC_DUMMY))
    {
        SpellInfo const* const info = effect->GetSpellInfo();
        if (effect->GetCasterGUID() == attacker->GetGUID() &&
            CombatRecordRules::DummySends(info->SpellFamilyName, info->SpellFamilyFlags[1], hitId))
            return effect->GetBase();
    }
    return nullptr;
}

// CF.185 (1): damage an aura delivers started at the cast that applied it: the aura's age (its last application; a
// ground area's, its zone's) plus its spell's cast time and flight as the attacker casts it
int64 AuraStart(Unit* attacker, Unit* victim, Aura const* aura)
{
    SpellInfo const* const spell = aura->GetSpellInfo();
    return AgeOf(aura) + CastMsFor(attacker, spell) + FlightMs(attacker, victim, spell);
}

// CF.248: the age of the bot's last decision's end (-1: none stamped)
int64 DecisionAge(State const& state, uint32 nowMs)
{
    std::uint64_t const stamp = state.decision.load(std::memory_order_relaxed);
    return stamp ? static_cast<int64>(getMSTimeDiff(static_cast<uint32>(stamp), nowMs)) : -1;
}

// CF.246 (2) ii: a press (spell, 0 the swing) at a unit under a control damage breaks: the gate's stored bits, the
// control rule's facts about the unit now and its verdict (value 1: RefusedForControl refuses it), the engine
void HeldPressRow(uint32 key, uint32 spell, uint32 unit, bool held, bool freeBit, bool usesTime, bool ordered,
                  bool refused, uint8 engine)
{
    WorldLogFormat::Alternatives alternatives;
    alternatives.Add({"unit", KeyNumber(unit)});
    alternatives.Add({"uses_time", usesTime ? 1.0f : 0.0f});
    alternatives.Add({"ordered", ordered ? 1.0f : 0.0f});
    alternatives.Add({"engine", static_cast<float>(engine)});
    WorldLog::Decision(key, DecisionKind::CombatCast, CHOICE_HELD_PRESS, CombatRecordRules::AreaBitsWord(held, freeBit),
                       refused ? 1.0f : 0.0f, alternatives, spell);
}

// CF.173 (2), CF.185, CF.237: the ms before the hit at which its damage started (CombatRecordRules::StartFrom): a
// swing and an unknown hit 0; a laid trap's spell its lay (the bot's stamp); a periodic tick and a hit a periodic aura
// sends the cast that applied the aura (AuraStart); a direct spell its cast time and its flight
int64 StartOf(State& state, Unit* attacker, Unit* victim, SpellInfo const* spell, bool periodic)
{
    if (!spell || !attacker)
        return 0;
    int64 layAge = -1;
    {
        std::lock_guard<std::mutex> guard(state.lock);
        layAge = CombatRecordRules::LayAge(state.lays, spell->Id, getMSTime());
    }
    int64 auraStart = -1;
    int64 senderStart = -1;
    if (layAge < 0 && periodic)
    {
        if (Aura const* const aura = victim->GetAura(spell->Id, attacker->GetGUID()))
            auraStart = AuraStart(attacker, victim, aura);
    }
    else if (layAge < 0)
    {
        if (Aura const* const sender = SenderOf(attacker, victim, spell->Id))
            senderStart = AuraStart(attacker, victim, sender);
    }
    int64 const direct =
        layAge < 0 && !periodic && senderStart < 0 ? CastMsFor(attacker, spell) + FlightMs(attacker, victim, spell) : 0;
    return CombatRecordRules::StartFrom(layAge, auraStart, senderStart, direct, periodic);
}

// CF.165, CF.173, CF.174: the hit of a traced bot (or its pet, totem, guardian) breaks a control on an enemy. The hook
// comes before the core removes the auras damage breaks, so the control is still on; a fully absorbed hit and a hit
// whose spell keeps the control (SPELL_ATTR4_DAMAGE_DOESNT_BREAK_AURAS, the core's corrections included) write
// nothing. `by` the hit's spell (0 a swing, -1 unknown), `start` the ms before the hit its damage started, `rule` the
// rule's verdict then (CombatRecordRules::RuleAtStart, the stored free bit's age: no scan in the hook; a swing or an
// auto-repeat shot inside the react delay after the landing reads Timer, CF.186)
void BrokenRow(Found const& by, Unit* attacker, Unit* victim, Hit const& hit)
{
    if (!victim || !by.player || !by.player->IsHostileTo(victim) || !victim->HasBreakableByDamageCrowdControlAura())
        return;
    SpellInfo const* const spell = hit.spell > 0 ? sSpellMgr->GetSpellInfo(static_cast<uint32>(hit.spell)) : nullptr;
    if (spell && spell->HasAttribute(SPELL_ATTR4_DAMAGE_DOESNT_BREAK_AURAS))
        return;
    AuraEffect const* const control = BreakableControl(victim);
    if (!control)
        return;
    Found const caster = Find(control->GetCaster());
    int64 const start = StartOf(*by.state, attacker, victim, spell, hit.periodic);
    bool const timer = CombatRecordRules::TimerHit(hit.spell, spell && spell->IsAutoRepeatRangedSpell());
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(by.player);
    uint32 const nowMs = getMSTime();
    int64 const controlAge = AgeOf(control->GetBase());
    int64 const freeAge = AttackersValue::StoredFreeAge(botAI, nowMs);
    int64 const decisionAge = DecisionAge(*by.state, nowMs);
    CombatRecordRules::BreakRule const rule =
        CombatRecordRules::RuleAtStart(start, controlAge, freeAge, timer, decisionAge);
    WorldLogFormat::Alternatives alternatives;
    alternatives.Add({"unit", KeyNumber(KeyOf(victim))});
    alternatives.Add({"own", caster && caster.state == by.state ? 1.0f : 0.0f});
    alternatives.Add({"rule", static_cast<float>(rule)});
    alternatives.Add({"by", static_cast<float>(hit.spell)});
    alternatives.Add({"start", static_cast<float>(start)});
    WorldLog::Decision(by.state->key, DecisionKind::CombatEffect, CHOICE_BROKEN, by.pet ? "pet" : "self",
                       CombatRecordRules::Seconds(control->GetBase()->GetDuration()), alternatives,
                       control->GetSpellInfo()->Id);

    // CF.246 (2) iii: the readings beside it; on_unit 1 the bot's swing at the hit unit, 2 its auto-repeat spell
    Spell const* const repeat = by.player->GetCurrentSpell(CURRENT_AUTOREPEAT_SPELL);
    float const onUnit = (by.player->GetVictim() == victim ? 1.0f : 0.0f) +
                         (repeat && repeat->m_targets.GetUnitTargetGUID() == victim->GetGUID() ? 2.0f : 0.0f);
    WorldLogFormat::Alternatives trace;
    trace.Add({"free_age", static_cast<float>(freeAge)});
    trace.Add({"control_age", static_cast<float>(controlAge)});
    trace.Add({"decision_age", static_cast<float>(decisionAge)});
    trace.Add({"engine", botAI ? static_cast<float>(botAI->GetState()) : -1.0f});
    trace.Add({"on_unit", onUnit});
    WorldLog::Decision(by.state->key, DecisionKind::CombatEffect, CHOICE_BROKEN_TRACE, by.pet ? "pet" : "self",
                       KeyNumber(KeyOf(victim)), trace, control->GetSpellInfo()->Id);
}

// A damage hook's amount before absorb and resist into the attacker's table (a traced bot or its pet)
void Dealt(Unit* attacker, Unit* target, uint32 amount, uint32 spell, DealtMode mode, bool periodic)
{
    if (!amount || !target)
        return;
    Found const found = Find(attacker);
    if (!found || !CombatRecordRules::CountsAsDamage(periodic, attacker->IsHostileTo(target)))
        return;

    std::lock_guard<std::mutex> guard(found.state->lock);
    found.state->dealt.Add(found.pet ? DealtMode::Pet : mode, spell, amount, KeyOf(target), getMSTime());
}

class CombatRecordUnitScript : public UnitScript
{
public:
    CombatRecordUnitScript()
        : UnitScript("CombatRecordUnitScript", true,
                     {UNITHOOK_ON_HEAL, UNITHOOK_MODIFY_HEAL_RECEIVED, UNITHOOK_ON_DAMAGE, UNITHOOK_ON_AURA_APPLY,
                      UNITHOOK_ON_AURA_REMOVE, UNITHOOK_MODIFY_MELEE_DAMAGE, UNITHOOK_MODIFY_SPELL_DAMAGE_TAKEN,
                      UNITHOOK_MODIFY_PERIODIC_DAMAGE_AURAS_TICK})
    {
    }

    void ModifyHealReceived(Unit* /*target*/, Unit* /*healer*/, uint32& heal, SpellInfo const* spellInfo) override
    {
        // always stored: OnHeal's one Take serves the fight's overheal (FightActs) and the trace alike
        healSlot.Store(heal, spellInfo ? spellInfo->Id : 0);
    }

    void OnHeal(Unit* healer, Unit* receiver, uint32& gain) override
    {
        CombatRecordRules::HealSlot const slot = healSlot.Take();
        // FightActs (CFD1): the heals of a bot and of its pets and totems, as the trace's rows count them
        if (healer && (gain || slot.amount) && (healer->IsPlayer() || healer->IsControlledByPlayer()))
            if (CombatTally::Fight* const fight = OpenFightOf(healer->GetCharmerOrOwnerPlayerOrPlayerItself()))
                fight->NoteHeal(gain, CombatRecordRules::Overheal(slot.amount, gain));
        if (!CombatRecord::Any())
            return;
        PerfMonitorScope scope(HookPerf());
        Found const found = Find(healer);
        if (!found || !receiver)
            return;

        Player* const bot = found.player;
        std::string_view reason = "ally";
        if (receiver == bot)
            reason = "self";
        else if (receiver->GetCharmerOrOwnerPlayerOrPlayerItself() == bot)
            reason = "pet";
        WorldLogFormat::Alternatives alternatives;
        alternatives.Add({"over", static_cast<float>(CombatRecordRules::Overheal(slot.amount, gain))});
        alternatives.Add({"unit", KeyNumber(KeyOf(receiver))});
        alternatives.Add({"hp", static_cast<float>(CombatRecordRules::HealthPctBefore(receiver->GetHealth(), gain,
                                                                                      receiver->GetMaxHealth()))});
        WorldLog::Decision(bot, DecisionKind::CombatHeal, "heal", reason, static_cast<float>(gain), alternatives,
                           slot.spell);

        std::lock_guard<std::mutex> guard(found.state->lock);
        found.state->dealt.totals.healed += gain;
    }

    void OnDamage(Unit* attacker, Unit* victim, uint32& damage) override
    {
        if (!CombatRecord::Any())
            return;
        PerfMonitorScope scope(HookPerf());
        Hit const hit = TakeHit(attacker, victim);
        if (!damage)
            return;
        if (Found const by = Find(attacker))
        {
            {
                std::lock_guard<std::mutex> guard(by.state->lock);
                (by.pet ? by.state->dealt.totals.pet : by.state->dealt.totals.done) += damage;
            }
            BrokenRow(by, attacker, victim, hit);
        }
        Found const on = Find(victim);
        if (on && !on.pet)
        {
            std::lock_guard<std::mutex> guard(on.state->lock);
            on.state->dealt.totals.taken += damage;
        }
    }

    void ModifyMeleeDamage(Unit* target, Unit* attacker, uint32& damage) override
    {
        if (!CombatRecord::Any())
            return;
        PerfMonitorScope scope(HookPerf());
        NoteHit(attacker, target, 0, false);
        Dealt(attacker, target, damage, 0, DealtMode::Melee, false);
    }

    void ModifySpellDamageTaken(Unit* target, Unit* attacker, int32& damage, SpellInfo const* spellInfo) override
    {
        if (damage > 0)
            AreaOnControlled(attacker, target, spellInfo);
        if (!CombatRecord::Any())
            return;
        PerfMonitorScope scope(HookPerf());
        NoteHit(attacker, target, spellInfo ? spellInfo->Id : 0, false);
        if (damage > 0)
            Dealt(attacker, target, static_cast<uint32>(damage), spellInfo ? spellInfo->Id : 0, DealtMode::Direct,
                  false);
    }

    void ModifyPeriodicDamageAurasTick(Unit* target, Unit* attacker, uint32& damage,
                                       SpellInfo const* spellInfo) override
    {
        if (damage)
            AreaOnControlled(attacker, target, spellInfo);
        if (!CombatRecord::Any())
            return;
        PerfMonitorScope scope(HookPerf());
        NoteHit(attacker, target, spellInfo ? spellInfo->Id : 0, true);
        Dealt(attacker, target, damage, spellInfo ? spellInfo->Id : 0, DealtMode::Periodic, true);
    }

    void OnAuraApply(Unit* unit, Aura* aura) override
    {
        if (!CombatRecord::Any())
            return;
        PerfMonitorScope scope(HookPerf());
        SpellInfo const* info = aura ? aura->GetSpellInfo() : nullptr;
        if (!unit || !info || info->IsPassive())
            return;

        Unit* const caster = aura->GetCaster();
        Found const byCaster = Find(caster);
        Found onCarrier = Find(unit);
        // the bot's or its pet's effect on the bot or its pet
        bool const own = byCaster && onCarrier && onCarrier.state == byCaster.state;
        if (own)
            onCarrier = {};
        std::array<std::pair<std::shared_ptr<State>, std::string_view>, 2> rows;
        std::size_t count = 0;
        if (byCaster)
            rows[count++] = {byCaster.state, own ? "self" : (caster->IsHostileTo(unit) ? "enemy" : "ally")};
        if (onCarrier)
            rows[count++] = {onCarrier.state, caster && !caster->IsHostileTo(unit) ? "from_ally" : "from_enemy"};
        // an enemy of a traced bot (or of its pet) on itself
        if (!count && caster == unit && !unit->IsControlledByPlayer())
            if (Found const attacked = Find(unit->GetVictim()))
                rows[count++] = {attacked.state, "enemy_own"};
        if (!count)
            return;

        {
            std::lock_guard<std::mutex> guard(effectLock);
            if (!CombatRecord::Any())
                return;  // the last traced bot went (Forget) after this hook's first test: no stale entry
            OpenEffect& open = openEffects[{aura, unit}];
            if (open.spell == info->Id)
                return;  // a refresh or a new stack of an open effect
            open.spell = info->Id;
            open.bots = {};
            for (std::size_t i = 0; i < count; ++i)
                open.bots[i] = rows[i].first->key;
        }
        float const duration = CombatRecordRules::Seconds(aura->GetMaxDuration());
        for (std::size_t i = 0; i < count; ++i)
            EffectRow(rows[i].first->key, CHOICE_ON, rows[i].second, duration, aura, unit);
    }

    void OnAuraRemove(Unit* unit, AuraApplication* aurApp, AuraRemoveMode mode) override
    {
        if (!CombatRecord::Any())
            return;
        PerfMonitorScope scope(HookPerf());
        Aura const* aura = aurApp ? aurApp->GetBase() : nullptr;
        if (!unit || !aura)
            return;

        OpenEffect open;
        {
            std::lock_guard<std::mutex> guard(effectLock);
            auto const it = openEffects.find({aura, unit});
            if (it == openEffects.end())
                return;
            open = it->second;
            openEffects.erase(it);
        }
        std::string_view const reason = CombatRecordRules::OffWord(static_cast<RemoveMode>(mode));
        float const left = CombatRecordRules::Seconds(aura->GetDuration());
        // only a bot still traced (its key may name a bot of another map, even one logging out: no Player is read)
        for (uint32 const key : open.bots)
            if (key && ByKey(key))
                EffectRow(key, CHOICE_OFF, reason, left, aura, unit);
    }
};

class CombatRecordSpellScript : public AllSpellScript
{
public:
    CombatRecordSpellScript()
        : AllSpellScript("CombatRecordSpellScript",
                         {ALLSPELLHOOK_ON_PREPARE, ALLSPELLHOOK_ON_CAST, ALLSPELLHOOK_ON_CAST_CANCEL})
    {
    }

    void OnSpellPrepare(Spell* spell, Unit* caster, SpellInfo const* spellInfo) override
    {
        if (!CombatRecord::Any())
            return;
        PerfMonitorScope scope(HookPerf());
        CastRow(spell, caster, spellInfo, CHOICE_START, CastBreak::Reason::None);
    }

    void OnSpellCast(Spell* spell, Unit* caster, SpellInfo const* spellInfo, bool /*skipCheck*/) override
    {
        if (!CombatRecord::Any())
            return;
        PerfMonitorScope scope(HookPerf());
        CastRow(spell, caster, spellInfo, CHOICE_DONE, CastBreak::Reason::None);
    }

    void OnSpellCastCancel(Spell* spell, Unit* caster, SpellInfo const* spellInfo, bool bySelf) override
    {
        // an automatic attack (Auto Shot, a wand's Shoot) or an on-next-swing spell is no cast: its end is no stop
        // (Spell::cancel has cleared the spell's own autorepeat flag before this hook: ask the spell data)
        if ((spellInfo && spellInfo->IsAutoRepeatRangedSpell()) ||
            (spell && spell->GetCurrentContainer() == CURRENT_MELEE_SPELL))
            return;
        OwnMoveCut(spell, caster, spellInfo, bySelf);
        if (!CombatRecord::Any())
            return;
        PerfMonitorScope scope(HookPerf());
        CastBreak::Reason const named = caster && caster == stopping ? stopWhy : CastBreak::Reason::None;
        CastRow(spell, caster, spellInfo, CHOICE_STOPPED,
                CastBreak::RowReason(named, caster && caster == ownUpdate, bySelf));
    }
};

PerformanceData* RecordPerf()
{
    return PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "Combat record") : nullptr;
}

constexpr std::string_view CHOICE_SAMPLE_SELF = "self";
constexpr std::string_view CHOICE_DANGER = "danger";
constexpr std::string_view CHOICE_ENEMY = "enemy";
constexpr std::string_view CHOICE_STACK = "stack";
constexpr std::string_view CHOICE_PET = "pet";
constexpr std::string_view CHOICE_PULL = "pull";
constexpr std::string_view CHOICE_HAS = "has";
constexpr std::string_view CHOICE_WEAPON = "weapon";

CombatKinds::Victim VictimOf(Player* bot, Unit* victim)
{
    using CombatKinds::Victim;
    if (!victim)
        return Victim::None;
    if (victim == bot)
        return Victim::Me;
    Player* const owner = victim->GetCharmerOrOwnerPlayerOrPlayerItself();
    if (owner == bot)
        return Victim::Pet;
    if (owner && bot->IsInSameGroupWith(owner))
        return Victim::Mate;
    return Victim::Other;
}

// An enemy row: its health, the yards to the bot, whom it attacks (a player's key), its entry and its bearing
void EnemyRow(Player* bot, Unit* enemy, bool target, bool attacker)
{
    Unit* const victim = enemy->GetVictim();
    WorldLogFormat::Alternatives alternatives;
    alternatives.Add({"dist", bot->GetDistance(enemy)});
    alternatives.Add({CombatKinds::VictimWord(VictimOf(bot, victim)),
                      victim && victim->IsPlayer() ? KeyNumber(KeyOf(victim)) : 0.0f});
    alternatives.Add({"entry", static_cast<float>(enemy->GetEntry())});
    // CF.146: the world angle from the bot to the enemy, for the report's cone and half-circle shapes
    alternatives.Add({"bearing", bot->GetAngle(enemy)});
    WorldLog::Decision(bot, DecisionKind::CombatSample, CHOICE_ENEMY, CombatKinds::EnemyReason(target, attacker),
                       enemy->GetHealthPct(), alternatives, KeyOf(enemy));
}

bool AttacksBot(Unit* enemy, Player* bot, Pet* pet)
{
    Unit* const victim = enemy->GetVictim();
    return victim && (victim == bot || (pet && victim == pet));
}

// The samples of one second: self, the fight's danger, the enemies (the target first, then those attacking the bot or
// its pet, 8 rows at most, from the bot's combat references: no search of the map), the bot's own stacking effects,
// its pet
void Sample(PlayerbotAI* botAI, Player* bot, State& state, CombatTally::Share share, bool swinging)
{
    Unit* target = bot->GetVictim();
    if (!target)
        target = bot->GetSelectedUnit();
    if (target == bot)
        target = nullptr;

    std::uint64_t taken = 0;
    {
        std::lock_guard<std::mutex> guard(state.lock);
        taken = state.dealt.totals.taken;
    }
    std::uint64_t const since = CombatKinds::Since(taken, state.takenAtSample);
    state.takenAtSample = taken;

    Powers const power = bot->getPowerType();
    WorldLogFormat::Alternatives self;
    self.Add({CombatKinds::PowerWord(power), static_cast<float>(CombatRecord::PowerOf(bot))});
    self.Add({"taken", static_cast<float>(since)});
    // extra: the runes' mask (death knight) or the combo points (rogue, druid), plus MOUNTED_BIT while the bot is
    // mounted (CF9e, for CF9d's T3); a class with neither writes it only when mounted
    std::uint32_t extra = bot->IsMounted() ? CombatKinds::MOUNTED_BIT : 0;
    bool const classExtra =
        bot->getClass() == CLASS_DEATH_KNIGHT || bot->getClass() == CLASS_ROGUE || bot->getClass() == CLASS_DRUID;
    if (bot->getClass() == CLASS_DEATH_KNIGHT)
    {
        std::array<uint32, MAX_RUNES> cooldowns{};
        for (uint8 i = 0; i < MAX_RUNES; ++i)
            cooldowns[i] = bot->GetRuneCooldown(i);
        extra += CombatKinds::RuneMask(cooldowns);
    }
    else if (classExtra)
        extra += bot->GetComboPoints();
    if (classExtra || extra)
        self.Add({"extra", static_cast<float>(extra)});
    WorldLog::Decision(bot, DecisionKind::CombatSample, CHOICE_SAMPLE_SELF,
                       CombatKinds::ShareWord(static_cast<std::size_t>(share), swinging), bot->GetHealthPct(), self,
                       KeyOf(target));
    // CF17a (CF.124): the danger value's five numbers, a row of their own (the self row holds five alternatives at
    // most, DECISION_ALTERNATIVES): the own danger as the value, its life seconds, the fight's, the group's
    ItemUse::FightDanger const& danger = ItemUse::GetFightDanger(botAI);
    WorldLog::Decision(bot, DecisionKind::CombatSample, CHOICE_DANGER, "", danger.danger,
                       {{"live", danger.liveS},
                        {"fight", danger.fightS},
                        {"gdanger", danger.groupDanger},
                        {"glive", danger.groupLiveS}},
                       KeyOf(target));

    Pet* const pet = bot->GetPet();
    std::size_t rows = 0;
    if (target && target->IsAlive() && bot->IsHostileTo(target))
    {
        EnemyRow(bot, target, true, AttacksBot(target, bot, pet));
        ++rows;
    }
    auto const attackers = [&](auto const& refs)
    {
        for (auto const& [guid, ref] : refs)
        {
            if (rows >= CombatKinds::ENEMY_ROWS)
                return;
            Unit* const enemy = ref->GetOther(bot);
            if (!enemy || enemy == target || !enemy->IsAlive() || !AttacksBot(enemy, bot, pet))
                continue;
            EnemyRow(bot, enemy, false, true);
            ++rows;
        }
    };
    CombatManager const& combat = bot->GetCombatManager();
    attackers(combat.GetPvECombatRefs());
    attackers(combat.GetPvPCombatRefs());

    ObjectGuid const own = bot->GetGUID();
    for (auto const& [spellId, application] : bot->GetAppliedAuras())
    {
        Aura const* const aura = application->GetBase();
        if (aura->GetStackAmount() <= 1 || aura->GetCasterGUID() != own)
            continue;
        WorldLog::Decision(bot, DecisionKind::CombatSample, CHOICE_STACK, "",
                           static_cast<float>(aura->GetStackAmount()),
                           {{"left", CombatRecordRules::Seconds(aura->GetDuration())}}, spellId);
    }

    if (pet && pet->IsInWorld())
        WorldLog::Decision(bot, DecisionKind::CombatSample, CHOICE_PET, "", pet->GetHealthPct(),
                           {{"power", static_cast<float>(CombatRecord::PowerOf(pet))}}, pet->GetEntry());
}

// Whom an effect lands on, from its first implicit target
CombatKinds::Aim AimOf(SpellEffectInfo const& effect)
{
    using CombatKinds::Aim;
    if (effect.TargetA.GetTarget() == TARGET_UNIT_CASTER)
        return Aim::Self;
    switch (effect.TargetA.GetCheckType())
    {
        case TARGET_CHECK_ENEMY:
            return Aim::Enemy;
        case TARGET_CHECK_ALLY:
        case TARGET_CHECK_PARTY:
        case TARGET_CHECK_RAID:
        case TARGET_CHECK_RAID_CLASS:
            return Aim::Ally;
        default:
            return effect.TargetA.GetTarget() == TARGET_UNIT_TARGET_ANY ? Aim::Any : Aim::Other;
    }
}

// The classifier's input from the spell data (the bot as the caster, for an amount's sign)
CombatKinds::SpellFacts FactsOf(Player* bot, SpellInfo const* info)
{
    CombatKinds::SpellFacts facts;
    facts.mechanic = info->Mechanic;
    facts.durationMs = info->GetDuration();
    facts.cooldownMs = std::max(info->RecoveryTime, info->CategoryRecoveryTime);
    facts.targetAuraState = info->TargetAuraState;
    for (std::size_t i = 0; i < std::min<std::size_t>(MAX_SPELL_EFFECTS, CombatKinds::EFFECTS); ++i)
    {
        SpellEffectInfo const& effect = info->Effects[i];
        if (!effect.IsEffect())
            continue;
        CombatKinds::Effect& out = facts.effects[i];
        out.effect = effect.Effect;
        out.aura = effect.ApplyAuraName;
        out.mechanic = effect.Mechanic;
        out.misc = effect.MiscValue;
        out.value = effect.CalcValue(bot);
        out.aim = AimOf(effect);
        out.area = effect.IsTargetingArea();
        out.chain = effect.ChainTarget;
    }
    return facts;
}

// CF14e (kind A): the held units the core's own search of a self-centred enemy area finds, as the Spell's
// SelectImplicitAreaTargets runs it (radius with the leeway, WorldObjectSpellAreaTargetCheck), before prepare
void AreaUnitsOf(PlayerbotAI* botAI, SpellInfo const* info, AreaRules::Area const* area, CombatRecord::Press& press)
{
    Player* const bot = botAI->GetBot();
    for (SpellEffectInfo const& effect : info->Effects)
    {
        if (!effect.IsEffect() || effect.TargetA.GetTarget() != TARGET_SRC_CASTER ||
            effect.TargetB.GetTarget() != TARGET_UNIT_SRC_AREA_ENEMY)
            continue;
        float const radius = effect.CalcRadius(bot) + bot->GetLeewayBonusRadius();
        std::list<WorldObject*> found;
        Acore::WorldObjectSpellAreaTargetCheck check(
            radius, bot, bot, bot, info, effect.TargetB.GetCheckType(), effect.ImplicitTargetConditions,
            Acore::WorldObjectSpellAreaTargetSearchReason::Area, effect.TargetB.GetReferenceType());
        Acore::WorldObjectListSearcher<Acore::WorldObjectSpellAreaTargetCheck> searcher(
            bot, found, check, GRID_MAP_TYPE_MASK_CREATURE | GRID_MAP_TYPE_MASK_PLAYER);
        Cell::VisitObjects(bot, searcher, radius);
        press.searchRadius = radius;
        GuidVector const& attackers = botAI->GetAiObjectContext()->GetValue<GuidVector>("attackers")->RefGet();
        auto const& threatened = bot->GetThreatMgr().GetThreatenedByMeList();
        for (WorldObject* object : found)
        {
            Unit* const unit = object->ToUnit();
            if (!unit || !unit->IsAlive() || !CombatTarget::BreakableControl(botAI, unit) ||
                press.areaUnitCount >= press.areaUnits.size())
                continue;
            CombatRecord::Press::AreaUnit& row = press.areaUnits[press.areaUnitCount++];
            row.unit = KeyOf(unit);
            row.dist = unit->GetExactDist(bot);
            row.reach = unit->GetCombatReach();
            row.refusal = static_cast<std::uint8_t>(CombatTarget::ValidRefusal(unit, bot));
            // 1 in the gate's attackers scan, 2 a threat entry on the bot, 4 inside the gate's own area
            bool const inAttackers = std::find(attackers.begin(), attackers.end(), unit->GetGUID()) != attackers.end();
            bool const inArea =
                area && AreaRules::Contains(*area, AreaPointOf(unit), unit->GetObjectSize(), unit->GetBoundaryRadius());
            row.in = (inAttackers ? 1 : 0) | (threatened.count(unit->GetGUID()) ? 2 : 0) | (inArea ? 4 : 0);
            row.victim = static_cast<std::uint8_t>(VictimOf(bot, unit->GetVictim()));
        }
        return;
    }
}
}  // namespace

namespace CombatRecord
{
State& StateOf(PlayerbotAI* botAI)
{
    if (!botAI->combatRecord)
        botAI->combatRecord = std::make_shared<State>();
    return *botAI->combatRecord;
}

void Track(Player* bot)
{
    PlayerbotAI* const botAI = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
    if (!botAI)
        return;
    State& state = StateOf(botAI);
    if (state.tracked)
        return;

    state.key = bot->GetGUID().GetCounter();
    state.tracked = true;
    std::lock_guard<std::mutex> guard(registryLock);
    registry[bot->GetGUID().GetCounter()] = botAI->combatRecord;
    Traced.store(static_cast<uint32>(registry.size()), std::memory_order_relaxed);
}

void Untrack(Player* bot)
{
    if (!bot)
        return;
    Forget(bot->GetGUID().GetCounter());
    if (PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot))
        botAI->combatRecord.reset();
}

void OnLogout(Player* bot)
{
    // the logout's fight end first (its Fight pair, then the damage rows): the world log's own logout hook runs after
    // this one (registered later, Playerbots.cpp) and would find the block gone; its second close returns nothing
    PlayerbotAI* const botAI = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
    if (botAI && botAI->combatRecord && EventLog::Wanted())
        CombatTally::OnLeave(bot, true);
    Untrack(bot);
}

void WriteDealt(Player* bot, State& state, bool written)
{
    CombatRecordRules::DealtTable table;
    {
        std::lock_guard<std::mutex> guard(state.lock);
        table = state.dealt;
        state.dealt.Clear();
    }
    if (!written)
        return;
    auto const write = [bot](CombatRecordRules::DealtRow const& row)
    {
        WorldLog::Decision(
            bot, DecisionKind::CombatDealt, "dealt", CombatRecordRules::DEALT_WORDS[static_cast<std::size_t>(row.mode)],
            static_cast<float>(row.sum),
            {{"hits", static_cast<float>(row.hits)}, {"targets", static_cast<float>(row.targets.most)}}, row.spell);
    };
    for (std::size_t i = 0; i < table.used; ++i)
        write(table.rows[i]);
    if (table.HasRest())
        write(table.rows[CombatRecordRules::DEALT_SPELLS]);

    CombatRecordRules::Totals const& totals = table.totals;
    WorldLog::Decision(bot, DecisionKind::CombatDealt, "total", "", static_cast<float>(totals.done),
                       {{"pet", static_cast<float>(totals.pet)},
                        {"taken", static_cast<float>(totals.taken)},
                        {"healed", static_cast<float>(totals.healed)}});
}

std::uint32_t PowerOf(Unit const* unit)
{
    Powers const power = unit->getPowerType();
    return CombatKinds::Points(power, unit->GetPower(power));
}

void OnTick(PlayerbotAI* botAI, CombatTally::Share share, bool swinging)
{
    State& state = StateOf(botAI);
    state.lastShare = share;
    state.lastSwinging = swinging;
    state.combatTickMs = getMSTime();
}

void OnUpdate(PlayerbotAI* botAI, uint32 nowMs)
{
    State& state = StateOf(botAI);
    if (!state.sample.Due(nowMs) || !WorldLog::Active())
        return;
    PerfMonitorScope scope(RecordPerf());
    Sample(botAI, botAI->GetBot(), state, state.lastShare, state.lastSwinging);
    CombatTrace::OffEngineStill(botAI);
    CombatTrace::OffEngineUnits(botAI, nowMs);
}

void OnEnter(PlayerbotAI* botAI, uint32 nowMs)
{
    State& state = StateOf(botAI);
    state.sample.Start(nowMs);
    state.combatTickMs = nowMs;
    {
        std::lock_guard<std::mutex> guard(state.lock);
        state.takenAtSample = state.dealt.totals.taken;
    }
    if (!WorldLog::Active())
        return;

    PerfMonitorScope scope(RecordPerf());
    Player* const bot = botAI->GetBot();
    Powers const power = bot->getPowerType();
    Pet* const pet = bot->GetPet();
    WorldLog::Decision(bot, DecisionKind::CombatSample, CHOICE_PULL, CombatKinds::PowerWord(power), bot->GetHealthPct(),
                       {{"power", static_cast<float>(PowerOf(bot))},
                        {"max", static_cast<float>(CombatKinds::Points(power, bot->GetMaxPower(power)))},
                        {"pet", pet ? static_cast<float>(pet->GetEntry()) : 0.0f}},
                       bot->GetMaxHealth());

    // every effect on the bot that is not passive: buffs, forms, what an enemy put on it before the pull
    for (auto const& [spellId, application] : bot->GetAppliedAuras())
    {
        Aura const* const aura = application->GetBase();
        if (aura->IsPassive())
            continue;
        WorldLog::Decision(bot, DecisionKind::CombatSample, CHOICE_HAS, "",
                           CombatRecordRules::Seconds(aura->GetDuration()),
                           {{"stacks", static_cast<float>(aura->GetStackAmount())}}, spellId);
    }

    Item* const main = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
    Item* const off = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND);
    WorldLog::Decision(bot, DecisionKind::CombatSample, CHOICE_WEAPON, "",
                       main ? static_cast<float>(main->GetEnchantmentId(TEMP_ENCHANTMENT_SLOT)) : 0.0f,
                       {{"off", off ? static_cast<float>(off->GetEnchantmentId(TEMP_ENCHANTMENT_SLOT)) : 0.0f},
                        {"off_item", off ? static_cast<float>(off->GetEntry()) : 0.0f}},
                       main ? main->GetEntry() : 0);
}

Known KnownOf(Player* bot, SpellInfo const* info)
{
    Known known;
    known.kinds = CombatKinds::Classify(FactsOf(bot, info));
    known.cd = static_cast<float>(std::max(info->RecoveryTime, info->CategoryRecoveryTime)) / 1000.0f;
    known.cost = CombatKinds::Points(info->PowerType, info->CalcPowerCost(bot, info->GetSchoolMask()));
    return known;
}

void StopOwnCast(Player* bot, Spell* spell, CastBreak::Reason why)
{
    if (!bot || !spell)
        return;
    Unit const* const previous = std::exchange(stopping, bot);
    CastBreak::Reason const previousWhy = std::exchange(stopWhy, why);
    bot->InterruptSpell(spell->GetCurrentContainer(), false);
    stopping = previous;
    stopWhy = previousWhy;
}

void StopOwnCasts(Player* bot, CastBreak::Reason why)
{
    if (!bot)
        return;
    for (CurrentSpellTypes const type : {CURRENT_GENERIC_SPELL, CURRENT_CHANNELED_SPELL})
        if (Spell* const spell = bot->GetCurrentSpell(type))
            StopOwnCast(bot, spell, why);
}

Press PressBefore(PlayerbotAI* botAI, SpellInfo const* info, Unit* target, float const* point)
{
    Press press;
    Player* const bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot || !info || !botAI->combatRecord || !botAI->combatRecord->tracked)
        return press;
    press.due = true;
    press.spell = info->Id;
    if (GroupClaims::Trap const trap = GroupClaims::TrapSpellOf(info); trap.spell)
        press.trap = trap.spell->Id;
    AttackersValue::StoredBits(botAI, press.held, press.freeBit);

    AreaRules::Point at{};
    if (point)
        at = {point[0], point[1], point[2]};
    AreaRules::Area area;
    if (CastAreaOf(bot, info, target, point ? &at : nullptr, true, area))
    {
        Unit* nearest = nullptr;
        for (ObjectGuid const guid : botAI->GetAiObjectContext()->GetValue<GuidVector>("attackers")->RefGet())
        {
            Unit* const unit = botAI->GetUnit(guid);
            if (!unit || !unit->IsAlive() || !CombatTarget::BreakableControl(botAI, unit))
                continue;
            AreaRules::Point const p = AreaPointOf(unit);
            float const dx = p.x - area.centre.x;
            float const dy = p.y - area.centre.y;
            float const dz = p.z - area.centre.z;
            float const dist = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (!nearest || dist < press.dist)
            {
                nearest = unit;
                press.dist = dist;
            }
        }
        press.area = true;
        press.refuses = press.held && press.freeBit && nearest && AreaHoldsHeld(botAI, area);
        press.nearest = KeyOf(nearest);
        press.radius = area.shape.radius;
        press.leeway = bot->GetLeewayBonusRadius();
        press.size = nearest ? nearest->GetObjectSize() : 0.0f;
    }
    AreaUnitsOf(botAI, info, press.area ? &area : nullptr, press);

    if (target && target != bot && CombatTarget::BreakableControl(botAI, target))
    {
        press.heldUnit = KeyOf(target);
        press.usesTime = botAI->GetAiObjectContext()->GetValue<bool>("uses time")->Get();
        press.ordered = CombatTarget::Ordered(botAI, target);
        press.refused = CombatTarget::RefusedForControl(botAI, target);
        press.engine = static_cast<uint8>(botAI->GetState());
    }
    return press;
}

void PressDone(PlayerbotAI* botAI, Press const& press)
{
    if (!press.due || !botAI || !botAI->combatRecord)
        return;
    State& state = *botAI->combatRecord;
    if (press.trap)
    {
        std::lock_guard<std::mutex> guard(state.lock);
        CombatRecordRules::NoteLay(state.lays, press.trap, getMSTime());
    }
    if (press.area)
    {
        WorldLogFormat::Alternatives alternatives;
        alternatives.Add({"unit", KeyNumber(press.nearest)});
        alternatives.Add({"dist", press.dist});
        alternatives.Add({"radius", press.radius});
        alternatives.Add({"leeway", press.leeway});
        alternatives.Add({"size", press.size});
        WorldLog::Decision(state.key, DecisionKind::CombatCast, CHOICE_AREA,
                           CombatRecordRules::AreaBitsWord(press.held, press.freeBit), press.refuses ? 1.0f : 0.0f,
                           alternatives, press.spell);
    }
    for (std::uint8_t i = 0; i < press.areaUnitCount; ++i)
    {
        Press::AreaUnit const& unit = press.areaUnits[i];
        WorldLogFormat::Alternatives alternatives;
        alternatives.Add({"unit", KeyNumber(unit.unit)});
        alternatives.Add({"in", static_cast<float>(unit.in)});
        alternatives.Add({"victim", static_cast<float>(unit.victim)});
        alternatives.Add({"reach", unit.reach});
        alternatives.Add({"radius", press.searchRadius});
        WorldLog::Decision(state.key, DecisionKind::CombatCast, CHOICE_AREA_UNIT,
                           EngineRules::Word(static_cast<EngineRules::Refusal>(unit.refusal)), unit.dist, alternatives,
                           press.spell);
    }
    if (press.heldUnit)
        HeldPressRow(state.key, press.spell, press.heldUnit, press.held, press.freeBit, press.usesTime, press.ordered,
                     press.refused, press.engine);
}

void AttackTrace(PlayerbotAI* botAI, Unit* unit)
{
    if (!Any() || !botAI || !botAI->combatRecord || !botAI->combatRecord->tracked || !unit ||
        !CombatTarget::BreakableControl(botAI, unit))
        return;
    bool held = false;
    bool freeBit = false;
    AttackersValue::StoredBits(botAI, held, freeBit);
    HeldPressRow(botAI->combatRecord->key, 0, KeyOf(unit), held, freeBit,
                 botAI->GetAiObjectContext()->GetValue<bool>("uses time")->Get(), CombatTarget::Ordered(botAI, unit),
                 CombatTarget::RefusedForControl(botAI, unit), static_cast<uint8>(botAI->GetState()));
}

void WaitUnitRow(PlayerbotAI* botAI, Unit* unit, char const* refusal, float distance)
{
    if (!Any() || !botAI || !botAI->combatRecord || !botAI->combatRecord->tracked || !unit)
        return;
    WorldLogFormat::Alternatives alternatives;
    alternatives.Add({"unit", KeyNumber(KeyOf(unit))});
    alternatives.Add({"held", unit->IsAlive() && CombatTarget::BreakableControl(botAI, unit) ? 1.0f : 0.0f});
    alternatives.Add({"victim", static_cast<float>(VictimOf(botAI->GetBot(), unit->GetVictim()))});
    WorldLog::Decision(botAI->combatRecord->key, DecisionKind::Engine, CHOICE_WAIT_UNIT, refusal, distance,
                       alternatives, unit->IsPlayer() ? 0 : unit->GetEntry());
}

void WaitBotRow(PlayerbotAI* botAI)
{
    Player* const bot = botAI ? botAI->GetBot() : nullptr;
    if (!Any() || !bot || !botAI->combatRecord || !botAI->combatRecord->tracked)
        return;
    bool held = false;
    bool freeBit = false;
    AttackersValue::StoredBits(botAI, held, freeBit);
    auto const heldOne = [botAI](Unit* unit)
    { return unit && unit->IsAlive() && CombatTarget::BreakableControl(botAI, unit) ? 1.0f : 0.0f; };
    Spell const* const repeat = bot->GetCurrentSpell(CURRENT_AUTOREPEAT_SPELL);
    Unit* const repeatTarget = repeat ? ObjectAccessor::GetUnit(*bot, repeat->m_targets.GetUnitTargetGUID()) : nullptr;
    WorldLogFormat::Alternatives alternatives;
    alternatives.Add({"target", heldOne(botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get())});
    alternatives.Add({"swing", heldOne(bot->GetVictim())});
    alternatives.Add({"repeat", heldOne(repeatTarget)});
    alternatives.Add({"spell", repeat ? static_cast<float>(repeat->GetSpellInfo()->Id) : 0.0f});
    bool const usesTime = botAI->GetAiObjectContext()->GetValue<bool>("uses time")->Get();
    WorldLog::Decision(botAI->combatRecord->key, DecisionKind::Engine, CHOICE_WAIT_BOT,
                       CombatRecordRules::AreaBitsWord(held, freeBit), usesTime ? 1.0f : 0.0f, alternatives, 0);
}

void NoteDecision(PlayerbotAI* botAI)
{
    if (botAI && botAI->combatRecord && botAI->combatRecord->tracked)
        botAI->combatRecord->decision.store(DECIDED | getMSTime(), std::memory_order_relaxed);
}

OwnUpdate::OwnUpdate(Unit const* bot) : previous(std::exchange(ownUpdate, bot)) {}

OwnUpdate::~OwnUpdate() { ownUpdate = previous; }

bool CanStop(Unit const* caster, SpellInfo const* info)
{
    return CombatRecordRules::CanStop(info->IsChanneled(), info->InterruptFlags, info->ChannelInterruptFlags,
                                      info->PreventionType,
                                      caster->m_spellImmune[IMMUNITY_MECHANIC].count(MECHANIC_INTERRUPT) != 0);
}

bool CastStoppable(Unit const* unit)
{
    if (!unit)
        return false;
    for (CurrentSpellTypes const type : {CURRENT_GENERIC_SPELL, CURRENT_CHANNELED_SPELL})
    {
        Spell const* const spell = unit->GetCurrentSpell(type);
        if (!spell)
            continue;
        // the interrupt effect stops a cast in its cast time or a running channel (SpellEffects.cpp)
        bool const running = spell->getState() == SPELL_STATE_CASTING ||
                             (spell->getState() == SPELL_STATE_PREPARING && spell->GetCastTime() > 0);
        if (running && CanStop(unit, spell->GetSpellInfo()))
            return true;
    }
    return false;
}

bool BigCooldown(SpellInfo const* info)
{
    if (!info || !CombatTally::BigByRecovery(info->RecoveryTime, info->CategoryRecoveryTime))
        return false;
    return !info->IsPassive() && info->CanBeUsedInCombat() && !info->HasAttribute(SPELL_ATTR0_IS_TRADESKILL) &&
           !info->HasEffect(SPELL_EFFECT_TRADE_SKILL) && !info->HasEffect(SPELL_EFFECT_CREATE_ITEM) &&
           !info->HasEffect(SPELL_EFFECT_CREATE_ITEM_2) && !info->HasEffect(SPELL_EFFECT_TELEPORT_UNITS);
}

bool BigCooldownReady(Player* bot)
{
    uint8 const spec = bot->GetActiveSpec();
    for (auto const& [id, spell] : bot->GetSpellMap())
    {
        if (spell->State == PLAYERSPELL_REMOVED || !spell->Active || !spell->IsInSpec(spec))
            continue;
        if (BigCooldown(sSpellMgr->GetSpellInfo(id)) && !bot->HasSpellCooldown(id))
            return true;
    }
    return false;
}

std::uint32_t RankOf(Unit const* unit)
{
    Creature const* const creature = unit ? unit->ToCreature() : nullptr;
    return creature ? static_cast<std::uint32_t>(Awareness::RankOf(creature->GetCreatureTemplate())) : 0;
}
}  // namespace CombatRecord

void AddSC_combat_record()
{
    new CombatRecordUnitScript();
    new CombatRecordSpellScript();
}
