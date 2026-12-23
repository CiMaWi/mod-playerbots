/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GenericTriggers.h"

#include <string>

#include "ArenaInterrupt.h"
#include "Awareness.h"
#include "BotTactics.h"
#include "CharmInfo.h"
#include "CombatTallyState.h"
#include "CombatTarget.h"
#include "Corpse.h"
#include "CreatureAI.h"
#include "DefensiveTacticStrategy.h"
#include "GenericBuffUtils.h"
#include "GroupClaimsBot.h"
#include "ItemUsable.h"
#include "ItemVisitors.h"
#include "LastSpellCastValue.h"
#include "NewRpgTriggers.h"
#include "ObjectGuid.h"
#include "PartyMemberWithoutItemValue.h"
#include "PetRules.h"
#include "PetsAction.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PositionValue.h"
#include "QuestGroupBoard.h"
#include "SharedDefines.h"
#include "TargetValue.h"
#include "TemporarySummon.h"
#include "TestConstraints.h"
#include "ThreatManager.h"
#include "Timer.h"
#include "Upkeep.h"

bool LowManaTrigger::IsActive()
{
    return AI_VALUE2(bool, "has mana", "self target") &&
           AI_VALUE2(uint8, "mana", "self target") < sPlayerbotAIConfig.LowMana;
}

bool MediumManaTrigger::IsActive()
{
    return AI_VALUE2(bool, "has mana", "self target") &&
           AI_VALUE2(uint8, "mana", "self target") < sPlayerbotAIConfig.MediumMana;
}

bool LowEnergyTrigger::IsActive()
{
    return AI_VALUE2(uint8, "energy", "self target") < threshold;
}

bool NoPetTrigger::IsActive()
{
    return bot->GetMinionGUID().IsEmpty() && !AI_VALUE(Unit*, "pet target") && !bot->GetGuardianPet() &&
           !bot->GetFirstControlled() && !AI_VALUE2(bool, "mounted", "self target");
}

// Covers controllable guardians as well as real pets, unlike the "pet target" value.
bool HasPetTrigger::IsActive()
{
    return bot->GetGuardianPet() && !AI_VALUE2(bool, "mounted", "self target");
}

bool PetAttackTrigger::IsActive()
{
    Guardian* pet = bot->GetGuardianPet();
    CharmInfo* charmInfo = pet ? pet->GetCharmInfo() : nullptr;
    if (!charmInfo || !pet->IsAlive())
        return false;

    Unit* target = AI_VALUE(Unit*, "current target");
    if (!target)
        return false;

    PetRules::OrderFacts facts;
    facts.botAttacksTarget = bot->GetVictim() == target && target->IsAlive();
    facts.petOnTarget = pet->GetVictim() == target;
    facts.passive = pet->GetReactState() == REACT_PASSIVE;
    facts.stay = charmInfo->HasCommandState(COMMAND_STAY);
    facts.returning = charmInfo->IsReturning();
    facts.commandFollow = charmInfo->IsCommandFollow();
    facts.channelling = pet->GetCurrentSpell(CURRENT_CHANNELED_SPELL) != nullptr;
    facts.dungeonOutOfCombat = bot->GetMap()->IsDungeon() && bot->GetGroup() && !target->IsInCombat();
    // The unit's own state first: the control reading (an aura, then the group's claims) only when it decides
    if (!PetRules::Orders(facts))
        return false;

    facts.targetHeld = CombatTarget::BreakableControl(botAI, target);
    return PetRules::Orders(facts);
}

bool PetAutocastTrigger::IsActive()
{
    return bot->GetGuardianPet() && PetAutocastInputs(botAI) != AI_VALUE(uint8, "pet autocast inputs");
}

bool HighManaTrigger::IsActive()
{
    return AI_VALUE2(bool, "has mana", "self target") &&
           AI_VALUE2(uint8, "mana", "self target") < sPlayerbotAIConfig.HighMana;
}

bool AlmostFullManaTrigger::IsActive()
{
    return AI_VALUE2(bool, "has mana", "self target") &&
           AI_VALUE2(uint8, "mana", "self target") > 85;
}

bool EnoughManaTrigger::IsActive()
{
    return AI_VALUE2(bool, "has mana", "self target") &&
           AI_VALUE2(uint8, "mana", "self target") > sPlayerbotAIConfig.HighMana;
}

// An unmet gate is the fight tally's waiting evidence (CombatTally::PowerGate, in the gate's points); the answer is
// unchanged
bool RageAvailable::IsActive()
{
    if (AI_VALUE2(uint8, "rage", "self target") >= amount)
        return true;
    if (bot->getPowerType() == POWER_RAGE)
        botAI->powerGate.Note(CombatTally::Resource::Rage, static_cast<uint32>(amount), getMSTime());
    return false;
}

bool EnergyAvailable::IsActive()
{
    if (AI_VALUE2(uint8, "energy", "self target") >= amount)
        return true;
    if (bot->getPowerType() == POWER_ENERGY)
        botAI->powerGate.Note(CombatTally::Resource::Energy, static_cast<uint32>(amount), getMSTime());
    return false;
}

bool ComboPointsAvailableTrigger::IsActive() { return AI_VALUE2(uint8, "combo", "current target") >= amount; }

bool ComboPointsNotFullTrigger::IsActive() { return AI_VALUE2(uint8, "combo", "current target") < amount; }

bool TargetWithComboPointsLowerHealTrigger::IsActive()
{
    Unit* target = AI_VALUE(Unit*, "current target");
    if (!target || !target->IsAlive() || !target->IsInWorld())
        return false;

    return ComboPointsAvailableTrigger::IsActive() &&
           (target->GetHealth() / AI_VALUE(float, "estimated group dps")) <= lifeTime;
}

bool LoseAggroTrigger::IsActive()
{
    Unit* target = AI_VALUE(Unit*, "current target");
    if (target && target->IsPlayer())
        return false;  // players have no threat: taunts only waste the cooldown
    return !AI_VALUE2(bool, "has aggro", "current target");
}

bool HasAggroTrigger::IsActive() { return AI_VALUE2(bool, "has aggro", "current target"); }

bool BuffTrigger::IsActive()
{
    Unit* target = GetTarget();
    if (!target)
        return false;

    Aura* aura = botAI->GetAura(spell, target, checkIsOwner, checkDuration);
    return ai::buff::BuffBelowRefreshTarget(botAI, aura, beforeDuration);
}

Value<Unit*>* BuffOnPartyTrigger::GetTargetValue()
{
    return context->GetValue<Unit*>(
        "party member without aura", ai::buff::MakeAuraQualifierForBuff(spell));
}

bool BuffOnPartyTrigger::IsActive()
{
    Unit* target = GetTarget();
    if (ai::buff::ShouldDeferPartyBuffEvaluationForRecentLogin(bot, target, spell))
        return false;

    return BuffTrigger::IsActive();
}

bool ProtectPartyMemberTrigger::IsActive() { return AI_VALUE(Unit*, "party member to protect"); }

Value<Unit*>* DebuffOnAttackerTrigger::GetTargetValue()
{
    return context->GetValue<Unit*>("attacker without aura", spell);
}

Value<Unit*>* DebuffOnMeleeAttackerTrigger::GetTargetValue()
{
    return context->GetValue<Unit*>("melee attacker without aura", spell);
}

bool NoAttackersTrigger::IsActive()
{
    return !AI_VALUE(Unit*, "current target") && AI_VALUE(uint8, "my attacker count") > 0;
}

bool InvalidTargetTrigger::IsActive() { return AI_VALUE2(bool, "invalid target", "current target"); }

bool NoTargetTrigger::IsActive() { return !AI_VALUE(Unit*, "current target"); }

bool MyAttackerCountTrigger::IsActive()
{
    return AI_VALUE2(bool, "combat", "self target") && AI_VALUE(uint8, "my attacker count") >= amount;
}

bool AoeTrigger::IsActive()
{
    Unit* current_target = AI_VALUE(Unit*, "current target");
    if (!current_target)
        return false;

    return HasEnoughAoeTargets(botAI, current_target->GetPosition(), range, static_cast<uint32>(amount));
}

// The mage's conjure triggers (UpkeepNeeds::ConjureWanted): its own stock first (a bot with the food cheat eats and
// drinks without items), then a stack for a bot member that is short (NQ28). With no free bag slot the conjured item
// has no room, so the trigger stays quiet instead of a futile cast every interval.
static bool ConjureActive(PlayerbotAI* botAI, Planner::UpkeepStock kind)
{
    uint32 const stacks = static_cast<uint32>(Handout::Stacks(botAI, kind).size());
    bool const freeSlot = botAI->GetBot()->GetFreeInventorySpace() > 0;
    bool const cheat = Upkeep::FoodCheat(botAI);
    // The group is asked only where the answer hangs on it
    bool const own = UpkeepNeeds::ConjureWanted(stacks, freeSlot, cheat, false);
    return own || (UpkeepNeeds::ConjureWanted(stacks, freeSlot, cheat, true) && Handout::Next(botAI, kind));
}

bool NoFoodTrigger::IsActive() { return ConjureActive(botAI, Planner::UpkeepStock::Food); }

bool NoDrinkTrigger::IsActive() { return ConjureActive(botAI, Planner::UpkeepStock::Water); }

bool TargetInSightTrigger::IsActive() { return AI_VALUE(Unit*, "grind target"); }

bool DebuffTrigger::IsActive()
{
    Unit* target = GetTarget();
    if (!target || !target->IsAlive() || !target->IsInWorld())
        return false;

    return BuffTrigger::IsActive() &&
           (target->GetHealth() / AI_VALUE(float, "estimated group dps")) >= needLifeTime;
}

bool DebuffOnBossTrigger::IsActive()
{
    if (!DebuffTrigger::IsActive())
        return false;

    Creature* creature = GetTarget()->ToCreature();
    return creature && (creature->IsDungeonBoss() || creature->isWorldBoss());
}

bool SpellTrigger::IsActive() { return GetTarget(); }

bool SpellCanBeCastTrigger::IsActive()
{
    Unit* target = GetTarget();
    return target && botAI->CanCastSpell(spell, target);
}

bool SpellNoCooldownTrigger::IsActive()
{
    uint32 spellId = AI_VALUE2(uint32, "spell id", name);
    if (!spellId)
        return false;

    return !bot->GetSpellHistory()->HasCooldown(spellId);
}

bool SpellCooldownTrigger::IsActive()
{
    uint32 spellId = AI_VALUE2(uint32, "spell id", name);
    if (!spellId)
        return false;

    return bot->GetSpellHistory()->HasCooldown(spellId);
}

RandomTrigger::RandomTrigger(PlayerbotAI* botAI, std::string const name, int32 probability)
    : Trigger(botAI, name), probability(probability), lastCheck(getMSTime()) {}

bool RandomTrigger::IsActive()
{
    if (getMSTime() - lastCheck < sPlayerbotAIConfig.RepeatDelay)
        return false;

    lastCheck = getMSTime();
    int32 k = (int32)(probability / sPlayerbotAIConfig.RandomChangeMultiplier);
    if (k < 1)
        k = 1;

    return (rand() % k) == 0;
}

bool OftenTrigger::IsActive()
{
    return TestConstraints::OftenFires(botAI->testConstraints) || RandomTrigger::IsActive();
}

bool AndTrigger::IsActive() { return ls && rs && ls->IsActive() && rs->IsActive(); }

std::string const& AndTrigger::getName()
{
    nameCache = ls->getName();
    nameCache = nameCache + " and ";
    nameCache = nameCache + rs->getName();
    return nameCache;
}

bool TwoTriggers::IsActive()
{
    if (name1.empty() || name2.empty())
        return false;

    Trigger* trigger1 = botAI->GetAiObjectContext()->GetTrigger(name1);
    Trigger* trigger2 = botAI->GetAiObjectContext()->GetTrigger(name2);

    if (!trigger1 || !trigger2)
        return false;

    return trigger1->IsActive() && trigger2->IsActive();
}

std::string const& TwoTriggers::getName()
{
    nameCache = name1 + " and " + name2;
    return nameCache;
}

bool BoostTrigger::IsActive()
{
    if (!BuffTrigger::IsActive())
        return false;

    // Rapid Fire's and Killing Machine's trigger (the other boost triggers went with CF17e, CF.219); the same rule as
    // the big Damage rows and the item offer (ItemUse::BurstsNow, CF.203): a big spell asks the big cooldown rule, a
    // short one is used freely
    if (!spellId)
        spellId = AI_VALUE2(uint32, "spell id", spell);
    return ItemUse::BurstsNow(botAI, AI_VALUE(Unit*, "current target"), spellId);
}

bool HealerShouldAttackTrigger::IsActive()
{
    if (botAI->GetNearGroupMemberCount(sPlayerbotAIConfig.SightDistance) <= 1)
        return true;

    if (AI_VALUE2(uint8, "health", "party member to heal") < sPlayerbotAIConfig.AlmostFullHealth)
        return false;

    if (bot->GetAura(33891)) // Tree of Life
    {
        LastSpellCast& lastSpell = botAI->GetAiObjectContext()->GetValue<LastSpellCast&>("last spell cast")->Get();
        if (lastSpell.timer + 5 > GetEpochTime().count())
            return false;
    }

    int manaThreshold;
    int balance = AI_VALUE(uint8, "balance");
    if (balance <= 50)
        manaThreshold = 85;
    else if (balance <= 100)
        manaThreshold = sPlayerbotAIConfig.HighMana;
    else
        manaThreshold = sPlayerbotAIConfig.MediumMana;

    if (AI_VALUE2(bool, "has mana", "self target") && AI_VALUE2(uint8, "mana", "self target") < manaThreshold)
        return false;

    return true;
}

bool ItemCountTrigger::IsActive() { return AI_VALUE2(uint32, "item count", item) < uint32(count); }

namespace
{
// 13e-decide (Playerbots.Tactics.Interrupt.SeeCancelLag): the kicker still sees the bar of a cast that just ended (its
// reaction to the end has not passed, ArenaInterrupt::SeesEndedBar), so a kick it committed goes on the ended bar (a
// fake's cancel baits it, the kick is spent)

// The bar ended by an interrupt the bot saw land: its own press at the cast, or the enemy's mark of one (the cast's
// school locked out, silenced, stunned, feared or polymorphed; anyone's kick, stun or silence)
bool InterruptEndedBarInterrupted(Unit* target, InterruptCastSlot const& slot)
{
    if (slot.PressedMs != 0 || target->HasUnitFlag(UNIT_FLAG_SILENCED) || target->HasUnitState(UNIT_STATE_CONTROLLED))
        return true;

    Player const* const player = target->ToPlayer();
    return player && player->GetSpellHistory()->HasCooldown(slot.SpellId);
}

// IsInterruptableSpellCasting's check of the bot's own spell (known, the target not immune to its interrupt) without
// the live bar
bool InterruptSpellUsable(PlayerbotAI* botAI, Unit* target, std::string const& spell)
{
    uint32 const spellId = botAI->GetAiObjectContext()->GetValue<uint32>("spell id", spell)->Get();
    SpellInfo const* const info = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
    if (!info)
        return false;

    if ((info->InterruptFlags & SPELL_INTERRUPT_FLAG_INTERRUPT) &&
        info->PreventionType == SPELL_PREVENTION_TYPE_SILENCE)
        return true;

    for (uint8 i = EFFECT_0; i <= EFFECT_2; ++i)
    {
        if (info->Effects[i].Effect == SPELL_EFFECT_INTERRUPT_CAST && !target->IsImmunedToSpellEffect(info, i))
            return true;

        if (info->Effects[i].Effect == SPELL_EFFECT_APPLY_AURA &&
            info->Effects[i].ApplyAuraName == SPELL_AURA_MOD_SILENCE)
            return true;
    }

    return false;
}

bool InterruptSeesEndedBar(PlayerbotAI* botAI, Unit* target, std::string const& spell)
{
    if (!sPlayerbotAIConfig.TacticInterrupt.SeeCancelLag || !target || !target->IsInWorld() || !target->IsAlive() ||
        target->IsNonMeleeSpellCast(true))
        return false;

    InterruptBotState& state = botAI->GetTactics().GetInterruptState();
    InterruptCastSlot* const slot = state.Latest(target->GetGUID().GetCounter());
    uint32 const nowMs = getMSTime();
    if (!slot ||
        !ArenaInterrupt::SeesEndedBar(nowMs, slot->SeenMs, slot->StartMs, slot->CastMs, slot->Decision.CommitMs,
                                      slot->SeeLagMs, slot->Decision.Kick, InterruptEndedBarInterrupted(target, *slot),
                                      slot->ActiveAtMs) ||
        !InterruptSpellUsable(botAI, target, spell))
        return false;

    if (slot->ActiveAtMs == 0)
    {
        slot->ActiveAtMs = nowMs;
        ++state.Kicks;
    }

    LOG_TRACE("playerbots.reaction",
              "interrupt ended bar skill {} enemy {} spell {} elapsed {} cast {} commit {} lag {} gone {} at {}",
              botAI->GetPvpSkill(), slot->Guid, slot->SpellId, nowMs - slot->StartMs, slot->CastMs,
              slot->Decision.CommitMs, slot->SeeLagMs, nowMs - slot->SeenMs, nowMs);
    return true;
}
}  // namespace

bool InterruptSpellTrigger::IsActive()
{
    if (!SpellTrigger::IsActive())
        return false;

    Unit* const target = GetTarget();
    // CF.129: with the Interrupt tactic on here, its own path (G5b): due at the target's cast the tool stops and no
    // other bot of the group has claimed (CF.125 (1), I-FP9), once the bot's decision on the cast says so
    // (ArenaInterrupt.h)
    if (botAI->TacticEnabledHere(TacticId::Interrupt))
    {
        uint32 const toolId = context->GetValue<uint32>("spell id", getName())->Get();
        if (!target || !GroupClaims::StopsUnclaimed(botAI, toolId, target))
            return InterruptSeesEndedBar(botAI, target, getName());
        return botAI->GetTactics().DecideInterrupt(target);
    }

    // CF.125 (4): due when the tool's one pick is the bot's target (the EnemyHealer row takes another unit)
    return target && context->GetValue<Unit*>("interrupt pick", getName())->Get() == target;
}

bool DeflectSpellTrigger::IsActive()
{
    Unit* target = GetTarget();
    if (!target || !target->IsNonMeleeSpellCast(true) || target->GetTarget() != bot->GetGUID())
        return false;

    uint32 spellid = context->GetValue<uint32>("spell id", spell)->Get();
    if (!spellid)
        return false;

    SpellInfo const* deflectSpell = sSpellMgr->GetSpellInfo(spellid);
    if (!deflectSpell)
        return false;

    // warrior deflects all
    if (spell == "spell reflection")
        return true;

    // human priest feedback
    if (spell == "feedback")
        return true;

    SpellSchoolMask deflectSchool = SpellSchoolMask(deflectSpell->Effects[EFFECT_0].MiscValue);
    SpellSchoolMask attackSchool = SPELL_SCHOOL_MASK_NONE;

    if (Spell* spell = target->GetCurrentSpell(CURRENT_GENERIC_SPELL))
    {
        if (SpellInfo const* tarSpellInfo = spell->GetSpellInfo())
        {
            attackSchool = tarSpellInfo->GetSchoolMask();
            if (deflectSchool == attackSchool)
                return true;
        }
    }

    return false;
}

bool AttackerCountTrigger::IsActive() { return AI_VALUE(uint8, "attacker count") >= amount; }

bool HasAuraTrigger::IsActive() { return botAI->HasAura(getName(), GetTarget(), false, false, -1, true); }

bool FearSleepSapTrigger::IsActive()
{
    return bot->HasAuraType(SPELL_AURA_MOD_FEAR) ||
           bot->HasAuraWithMechanic(1 << MECHANIC_SLEEP) ||
           bot->HasAuraWithMechanic(1 << MECHANIC_SAPPED);
}

bool PoisonDiseaseBleedTrigger::IsActive()
{
    return botAI->HasAuraToDispel(bot, DISPEL_POISON) ||
           botAI->HasAuraToDispel(bot, DISPEL_DISEASE) ||
           bot->HasAuraWithMechanic(1 << MECHANIC_BLEED);
}

bool HasAuraStackTrigger::IsActive()
{
    return botAI->GetAura(getName(), GetTarget(), false, true, stack);
}

bool TimerTrigger::IsActive()
{
    time_t now = GetEpochTime().count();

    if (now != lastCheck)
    {
        lastCheck = now;
        return true;
    }

    return false;
}

bool TimerBGTrigger::IsActive()
{
    time_t now = GetEpochTime().count();

    if (now - lastCheck >= 60)
    {
        lastCheck = now;
        return true;
    }

    return false;
}

bool HasNoAuraTrigger::IsActive() { return !botAI->HasAura(getName(), GetTarget()); }

bool TankAssistTrigger::IsActive()
{
    // Groups and guilds WS18e: a mate's fight is the quest look's here (QuestGroupAssist::LookOwns)
    if (QuestGroupAssist::LookOwns(botAI) || !AI_VALUE(uint8, "attacker count"))
        return false;

    Unit* currentTarget = AI_VALUE(Unit*, "current target");
    if (!currentTarget)
        return true;

    Unit* tankTarget = AI_VALUE(Unit*, "tank target");
    if (!tankTarget || currentTarget == tankTarget)
        return false;

    // Among enemy players the pick has weighed the change already (PvP targets VG3): the aggro below is for creatures
    if (tankTarget->IsPlayer() && botAI->TacticEnabledHere(TacticId::TargetRule))
        return true;

    return AI_VALUE2(bool, "has aggro", "current target");
}

bool IsBehindTargetTrigger::IsActive()
{
    Unit* target = AI_VALUE(Unit*, "current target");
    return target && AI_VALUE2(bool, "behind", "current target");
}

bool IsNotBehindTargetTrigger::IsActive()
{
    if (botAI->HasStrategy("stay", botAI->GetState()))
        return false;

    Unit* target = AI_VALUE(Unit*, "current target");
    return target && !AI_VALUE2(bool, "behind", "current target");
}

bool IsNotFacingTargetTrigger::IsActive()
{
    if (botAI->HasStrategy("stay", botAI->GetState()))
        return false;

    return !AI_VALUE2(bool, "facing", "current target");
}

bool HasCcTargetTrigger::IsActive()
{
    // CF.139 (6): while the bot holds a unit with the tool, no pick runs; else due when the hold's pick (the mark
    // first, ControlRules in `cc target`) has a unit
    if (AI_VALUE2(Unit*, "current cc target", getName()))
        return false;

    return AI_VALUE2(Unit*, "cc target", getName()) != nullptr;
}

bool NoMovementTrigger::IsActive() { return !AI_VALUE2(bool, "moving", "self target"); }

bool NoPossibleTargetsTrigger::IsActive()
{
    GuidVector targets = AI_VALUE(GuidVector, "possible targets");
    return !targets.size();
}

bool PossibleAddsTrigger::IsActive()
{
    return AI_VALUE(bool, "possible adds") && !AI_VALUE(ObjectGuid, "pull target");
}

bool NotDpsTargetActiveTrigger::IsActive()
{
    // Groups and guilds WS18e: a mate's fight is the quest look's here (QuestGroupAssist::LookOwns)
    if (QuestGroupAssist::LookOwns(botAI))
        return false;
    // The player the bot fights, a flag's carrier too, is a candidate of "dps target" itself (PvP targets VG3)
    Unit* target = AI_VALUE(Unit*, "current target");
    if (target && target->IsAlive() && !botAI->TacticEnabledHere(TacticId::TargetRule) &&
        target == AI_VALUE(Unit*, "enemy player target"))
        return false;
    Unit* dps = AI_VALUE(Unit*, "dps target");
    return dps && target != dps;
}

bool NotDpsAoeTargetActiveTrigger::IsActive()
{
    Unit* dps = AI_VALUE(Unit*, "dps aoe target");
    Unit* target = AI_VALUE(Unit*, "current target");
    Unit* enemy = AI_VALUE(Unit*, "enemy player target");

    if (target && target == enemy && target->IsAlive())
        return false;
    // In the open world the creatures around a fight with a player do not draw the bot off it (open-world fights VW7);
    // "dps target" weighs that change
    if (target && target->IsPlayer() && target->IsAlive() && !bot->GetMap()->Instanceable())
        return false;

    return dps && target != dps;
}

bool IsSwimmingTrigger::IsActive() { return AI_VALUE2(bool, "swimming", "self target"); }

bool HasItemForSpellTrigger::IsActive()
{
    std::string const spell = getName();
    uint32 spellId = AI_VALUE2(uint32, "spell id", spell);
    return spellId && AI_VALUE2(Item*, "item for spell", spellId);
}

bool TargetChangedTrigger::IsActive()
{
    Unit* oldTarget = context->GetValue<Unit*>("old target")->Get();
    Unit* target = context->GetValue<Unit*>("current target")->Get();
    return target && oldTarget != target;
}

Value<Unit*>* InterruptEnemyHealerTrigger::GetTargetValue()
{
    return context->GetValue<Unit*>("enemy healer target", spell);
}

bool RandomBotUpdateTrigger::IsActive()
{
    return RandomTrigger::IsActive() && AI_VALUE(bool, "random bot update");
}

bool NoNonBotPlayersAroundTrigger::IsActive()
{
    return !botAI->HasPlayerNearby();
    /*if (!bot->InBattleground())
        return AI_VALUE(GuidVector, "nearest non bot players").empty();

    return false;
    */
}

bool NewPlayerNearbyTrigger::IsActive() { return AI_VALUE(ObjectGuid, "new player nearby"); }

bool CollisionTrigger::IsActive() { return AI_VALUE2(bool, "collision", "self target"); }

bool ReturnToStayPositionTrigger::IsActive()
{
    PositionInfo stayPosition = AI_VALUE(PositionMap&, "position")["stay"];
    if (stayPosition.isSet())
    {
        const float distance = bot->GetDistance(stayPosition.x, stayPosition.y, stayPosition.z);
        return distance > sPlayerbotAIConfig.FollowDistance;
    }

    return false;
}

bool GiveItemTrigger::IsActive() { return AI_VALUE(Unit*, value) != nullptr; }

Value<Unit*>* SnareTargetTrigger::GetTargetValue() { return context->GetValue<Unit*>("snare target", spell); }

Value<Unit*>* RelieveTargetTrigger::GetTargetValue() { return context->GetValue<Unit*>("relieve target", spell); }

bool RelieveTargetTrigger::IsActive() { return GetTargetValue()->Get() != nullptr; }

bool StayTimeTrigger::IsActive()
{
    time_t stayTime = AI_VALUE(time_t, "stay time");
    time_t now = GetEpochTime().count();
    return delay && stayTime && now > stayTime + 2 * delay / 1000;
}

bool IsMountedTrigger::IsActive() { return AI_VALUE2(bool, "mounted", "self target"); }

bool CorpseNearTrigger::IsActive()
{
    return bot->GetCorpse() && bot->GetCorpse()->IsWithinDistInMap(bot, CORPSE_RECLAIM_RADIUS, true);
}

bool RecoveringTrigger::IsActive()
{
    // NR3: a sick bot on the goal recover handed it over to on a clear point (Upkeep::SickErrandOpen; its errand,
    // its bind walk or its safe quest route, WorldTravel::SickGoalRuns) walks it; recover moves it no more
    AwarenessRules::RecoverFacts facts;
    return Awareness::RecoverFactsOf(botAI, facts) && AwarenessRules::Recovering(facts) &&
           !(facts.sick && WorldTravel::SickGoalRuns(botAI));
}

bool WayDangerTrigger::IsActive() { return Awareness::WayJudgeDue(botAI); }

bool LeavingTrigger::IsActive() { return Awareness::LeaveDue(botAI); }

bool IsFallingTrigger::IsActive() { return bot->HasUnitMovementFlag(MOVEMENTFLAG_FALLING); }

bool IsFallingFarTrigger::IsActive() { return bot->HasUnitMovementFlag(MOVEMENTFLAG_FALLING_FAR); }

bool HasAreaDebuffTrigger::IsActive() { return AI_VALUE2(bool, "has area debuff", "self target"); }

Value<Unit*>* BuffOnMainTankTrigger::GetTargetValue() { return context->GetValue<Unit*>("main tank", spell); }

bool AmmoCountTrigger::IsActive()
{
    if (bot->GetUInt32Value(PLAYER_AMMO_ID) != 0)
        return ItemCountTrigger::IsActive();  // Ammo already equipped

    if (botAI->FindAmmo())
        return true;  // Found ammo in inventory but not equipped

    return ItemCountTrigger::IsActive();
}

bool NewPetTrigger::IsActive()
{
    ObjectGuid currentPetGuid = ObjectGuid::Empty;

    if (Pet* pet = bot->GetPet())
        currentPetGuid = pet->GetGUID();
    else if (Guardian* guardian = bot->GetGuardianPet())
        currentPetGuid = guardian->GetGUID();

    if (currentPetGuid != lastPetGuid)
    {
        triggered = false;
        lastPetGuid = currentPetGuid;
    }

    if (currentPetGuid != ObjectGuid::Empty && !triggered)
    {
        triggered = true;
        return true;
    }

    return false;
}

bool ForceRebuffPendingTrigger::IsActive()
{
    return botAI->forceRebuff.IsPending();
}
