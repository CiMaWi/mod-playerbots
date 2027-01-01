/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// AX7d1: the bot's promise to hold a neighbour before it fights its target (HoldFirstRules.h). AY7: the pet that stays
// out of a pull until the creature has come out (PullPetRules.h)

#include <algorithm>

#include "AiObjectContext.h"
#include "Awareness.h"
#include "AwarenessInternal.h"
#include "ChooseTargetActions.h"
#include "CombatTarget.h"
#include "Creature.h"
#include "CreatureAI.h"
#include "Event.h"
#include "HoldFirstRules.h"
#include "LastSpellCastValue.h"
#include "ObjectAccessor.h"
#include "PetRules.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PullPetRules.h"
#include "SpellHistory.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Steering.h"
#include "Timer.h"
#include "WorldLog.h"

namespace Awareness
{
namespace
{
using HoldFirstRules::State;

// Tuning value: how long a target is left whose hold was refused. Only so long that the pick under way does not take it
// again at once: the mark also refuses it as an attacker, and the next pick judges it anew
constexpr std::uint32_t REFUSED_LEAVE_MS = 10000;

// The aura may still be on its way when the spell's cooldown runs (a missile)
bool HasCastAt(PlayerbotAI* botAI, HoldFirstRules::Promise const& promise)
{
    LastSpellCast const& last = botAI->GetAiObjectContext()->GetValue<LastSpellCast&>("last spell cast")->Get();
    return last.id == promise.spell && last.target.GetRawValue() == promise.held;
}

// `targetStands`: the bot lives and fights, or is about to fight, the promise's target, alive
State StateWith(PlayerbotAI* botAI, HoldFirstRules::Promise const& promise, bool targetStands)
{
    Player* const bot = botAI->GetBot();
    HoldFirstRules::Facts facts;
    facts.targetStands = targetStands;
    facts.fights = bot->IsInCombat();
    facts.ageMs = getMSTimeDiff(promise.sinceMs, getMSTime());
    // What decides alone is not read further
    if (!facts.targetStands || (facts.fights && promise.kept))
        return HoldFirstRules::StateOf(promise, facts);

    Unit* const held = ObjectAccessor::GetUnit(*bot, ObjectGuid(promise.held));
    facts.heldStands = held && held->IsAlive();
    if (facts.heldStands)
    {
        facts.holdOn = held->HasAura(promise.spell, bot->GetGUID());
        // In the fight only the hold itself is asked for
        if (facts.fights)
            return HoldFirstRules::StateOf(promise, facts);
        facts.heldTaken = held->IsInCombat() || (!facts.holdOn && CombatTarget::ReadControl(held).present);
        SpellInfo const* const info = sSpellMgr->GetSpellInfo(promise.spell);
        facts.castable = info && ((!bot->GetSpellHistory()->HasCooldown(promise.spell) && StateLetsCast(bot, info)) ||
                                  HasCastAt(botAI, promise));
    }
    return HoldFirstRules::StateOf(promise, facts);
}

State StateNow(PlayerbotAI* botAI, HoldFirstRules::Promise const& promise)
{
    Unit* const target = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
    return StateWith(
        botAI, promise,
        botAI->GetBot()->IsAlive() && target && target->IsAlive() && target->GetGUID().GetRawValue() == promise.target);
}

// The core sends an idle pet at whatever the bot casts at (PetAI::OwnerAttacked), so at the held one or at a pulled
// creature too. The pet's own stop, which also ends its running cast; the next order to the target is then due again
void CallPetsOff(PlayerbotAI* botAI, std::uint64_t held)
{
    for (Unit* const unit : botAI->GetBot()->m_Controlled)
    {
        Creature* const pet = unit ? unit->ToCreature() : nullptr;
        Unit const* const victim = pet && pet->IsAlive() ? pet->GetVictim() : nullptr;
        if (!victim || victim->GetGUID().GetRawValue() != held || !pet->AI())
            continue;
        pet->AI()->PetStopAttack();
        botAI->GetAiObjectContext()->GetValue<PetRules::SentOrder>("pet attack order")->Reset();
    }
}

void WriteState(PlayerbotAI* botAI, HoldFirstRules::Promise const& promise, State state)
{
    Player* const bot = botAI->GetBot();
    ObjectGuid const guid(promise.held);
    Unit const* const held = ObjectAccessor::GetUnit(*bot, guid);
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Target, "hold", HoldFirstRules::Word(state),
                       held ? bot->GetDistance(held) : 0.0f, {{"spell", static_cast<float>(promise.spell)}},
                       guid.GetEntry());
}

PullPetRules::Place PlaceOf(Unit const* unit)
{
    return {unit->GetPositionX(), unit->GetPositionY(), unit->GetPositionZ()};
}

// Whether the pull whose fight the pet stays out of still runs: the bot alone with a creature that is up
bool PullStands(Player const* bot, Store const& store, Creature const* target)
{
    if (!bot->IsInWorld() || !bot->IsAlive() || !target || !target->IsAlive() || target->IsInEvadeMode() ||
        (store.pullPetFights && !target->IsInCombat()))
        return false;
    return std::none_of(bot->getAttackers().begin(), bot->getAttackers().end(),
                        [&](Unit const* unit) { return unit && unit != target && unit->IsAlive(); });
}

void PullPetRow(Player* bot, Store const& store, char const* word, Unit const* pet, Unit const* target)
{
    std::uint32_t const waited = store.pullPetSinceMs ? getMSTimeDiff(store.pullPetSinceMs, getMSTime()) : 0;
    WorldLog::Decision(
        bot, WorldLogFormat::DecisionKind::Target, "pull_pet", word, static_cast<float>(waited) / 1000.0f,
        {{"bot", target ? bot->GetDistance(target) : 0.0f}, {"pet", target && pet ? pet->GetDistance(target) : 0.0f}},
        ObjectGuid(store.pullPetTarget).GetEntry());
}
}  // namespace

void PromiseHold(PlayerbotAI* botAI, std::uint64_t targetGuid)
{
    if (!botAI || !botAI->awareness)
        return;
    Store& store = *botAI->awareness;
    Player* const bot = botAI->GetBot();
    // The attack makes this unit, which it found alive, the current target only after this call
    bool const stands = store.promise && store.promise.target == targetGuid &&
                        HoldFirstRules::Stands(StateWith(botAI, store.promise, bot->IsAlive()));
    HoldFirstRules::Promise const made =
        HoldFirstRules::Made(store.promise, store.answeredHold, targetGuid, bot->IsInCombat(), stands, getMSTime());
    if (made.target != store.promise.target || made.held != store.promise.held || made.spell != store.promise.spell)
        store.promiseWritten = false;
    store.promise = made;
    store.answeredHold = HoldFirstRules::Promise{};
}

bool HoldPending(PlayerbotAI* botAI)
{
    Store const* const store = botAI ? botAI->awareness.get() : nullptr;
    return store && store->promise && StateNow(botAI, store->promise) == State::Pending;
}

bool HoldBars(PlayerbotAI* botAI, std::uint32_t spell, Unit const* target)
{
    // Asked on every cast test and swing: without a promise it costs this read alone
    Store const* const store = botAI ? botAI->awareness.get() : nullptr;
    if (!store || !store->promise)
        return false;
    Player* const bot = botAI->GetBot();
    Unit const* const at = target != bot ? target : nullptr;
    SpellInfo const* const info = spell ? sSpellMgr->GetSpellInfo(spell) : nullptr;
    // Aimed at no unit but the bot, only an area that does harm begins a fight
    bool const harms = at ? bot->IsValidAttackTarget(at) : info && !info->IsPositive() && info->IsAffectingArea();
    return harms && HoldFirstRules::Bars(store->promise, StateNow(botAI, store->promise), spell,
                                         at ? at->GetGUID().GetRawValue() : 0, harms);
}

FirstHold HoldToCome(PlayerbotAI* botAI)
{
    FirstHold hold;
    if (!HoldPending(botAI))
        return hold;
    Player* const bot = botAI->GetBot();
    HoldFirstRules::Promise const& promise = botAI->awareness->promise;
    SpellInfo const* const info = sSpellMgr->GetSpellInfo(promise.spell);
    hold.unit = info ? ObjectAccessor::GetUnit(*bot, ObjectGuid(promise.held)) : nullptr;
    if (!hold.unit)
        return hold;
    hold.reach = info->GetMaxRange(false, bot);
    hold.within = bot->IsWithinCombatRange(hold.unit, hold.reach) && Steering::Sees(botAI, hold.unit);
    return hold;
}

void HoldFoundNoWay(PlayerbotAI* botAI)
{
    if (botAI && botAI->awareness)
        botAI->awareness->promise.noWay = true;
}

Unit* PromisedTarget(PlayerbotAI* botAI)
{
    Store const* const store = botAI ? botAI->awareness.get() : nullptr;
    if (!store || !store->promise || !HoldFirstRules::Stands(StateNow(botAI, store->promise)))
        return nullptr;
    return ObjectAccessor::GetUnit(*botAI->GetBot(), ObjectGuid(store->promise.target));
}

std::uint64_t PromisedHold(PlayerbotAI* botAI, std::uint32_t spell)
{
    Store const* const store = botAI ? botAI->awareness.get() : nullptr;
    if (!store || !store->promise || store->promise.spell != spell ||
        !HoldFirstRules::Stands(StateNow(botAI, store->promise)))
        return 0;
    return store->promise.held;
}

void StepPromise(PlayerbotAI* botAI)
{
    Store* const store = botAI ? botAI->awareness.get() : nullptr;
    if (!store || !store->promise)
        return;
    Player* const bot = botAI->GetBot();
    if (!bot || !bot->IsInWorld())
        return;

    HoldFirstRules::Promise const promise = store->promise;
    State const state = StateNow(botAI, promise);
    if (!store->promiseWritten || store->promiseState != state)
        WriteState(botAI, promise, state);
    store->promiseWritten = true;
    store->promiseState = state;
    if (HoldFirstRules::Stands(state))
    {
        store->promise = HoldFirstRules::Stepped(promise, state, bot->IsInCombat());
        CallPetsOff(botAI, promise.held);
        // LI27h: nothing tells the bot of a change in what the promise needs
        constexpr std::uint32_t PROMISE_LOOK_MS = 1500;
        botAI->LookAt(BotEvents::Due::Promise, PROMISE_LOOK_MS);
        return;
    }

    store->promise = HoldFirstRules::Promise{};
    if (state != State::Refused || JudgePlain(botAI, promise.target).take)
        return;
    // Without the hold the fight is none the bot takes
    if (Unit* const target = ObjectAccessor::GetUnit(*bot, ObjectGuid(promise.target)))
    {
        // Without a way, or with a hold that stayed to come for its whole clock, the next pick from here would promise
        // the same again: left until the bot or the target has moved
        if (promise.noWay || getMSTimeDiff(promise.sinceMs, getMSTime()) >= HoldFirstRules::PROMISE_MS)
            CombatTarget::LeaveUnreached(botAI, target, "hold");
        else
            CombatTarget::LeaveAlone(botAI, target, REFUSED_LEAVE_MS);
    }
    DropTargetAction drop(botAI);
    drop.Execute(Event());
}

void BeginPullPet(PlayerbotAI* botAI, std::uint64_t targetGuid)
{
    Store& store = OwnStore(botAI);
    store.pullPetTarget = targetGuid;
    store.pullPetFights = false;
    store.pullPetSinceMs = 0;
}

void EndPullPet(PlayerbotAI* botAI, bool fights)
{
    Store* const store = botAI ? botAI->awareness.get() : nullptr;
    if (!store)
        return;
    store->pullPetFights = fights;
    if (!fights)
        store->pullPetTarget = 0;
}

bool PullPetWaits(PlayerbotAI* botAI, std::uint64_t targetGuid)
{
    Store* const store = botAI ? botAI->awareness.get() : nullptr;
    if (!store || !store->pullPetTarget || store->pullPetTarget != targetGuid)
        return false;
    Player* const bot = botAI->GetBot();
    Unit const* const pet = bot->GetGuardianPet();
    Creature const* const target = ObjectAccessor::GetCreature(*bot, ObjectGuid(targetGuid));
    if (pet && PullStands(bot, *store, target))
    {
        Picture const& picture = Look(botAI);
        if (PullPetRules::Waits(picture, AwarenessRules::SlotOf(picture, targetGuid), PlaceOf(bot), PlaceOf(pet),
                                PlaceOf(target)))
        {
            if (!store->pullPetSinceMs)
            {
                PullPetRow(bot, *store, "waits", pet, target);
                store->pullPetSinceMs = std::max<std::uint32_t>(getMSTime(), 1);
            }
            return true;
        }
    }
    if (store->pullPetSinceMs)
        PullPetRow(bot, *store, "goes", pet, target);
    store->pullPetTarget = 0;
    return false;
}

void StepPullPet(PlayerbotAI* botAI)
{
    Store const* const store = botAI ? botAI->awareness.get() : nullptr;
    if (!store || !store->pullPetTarget)
        return;
    std::uint64_t const target = store->pullPetTarget;
    Player const* const bot = botAI->GetBot();
    if (!bot || !bot->IsInWorld())
        return;
    // Before the core or the bot sends it there is nothing to judge
    bool const sent = std::any_of(bot->m_Controlled.begin(), bot->m_Controlled.end(),
                                  [&](Unit const* unit)
                                  {
                                      Unit const* const victim = unit ? unit->GetVictim() : nullptr;
                                      return victim && victim->GetGUID().GetRawValue() == target;
                                  });
    if ((sent || store->pullPetSinceMs) && PullPetWaits(botAI, target) && sent)
        CallPetsOff(botAI, target);
}
}  // namespace Awareness
