/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "SpecRowTrigger.h"

#include <algorithm>
#include <array>
#include <span>
#include <utility>

#include "AiObjectContext.h"
#include "AoeValues.h"
#include "AreaRules.h"
#include "AttackerRowRules.h"
#include "AttackersValue.h"
#include "Awareness.h"
#include "CcTargetValue.h"
#include "CombatRecord.h"
#include "CombatTally.h"
#include "CombatTarget.h"
#include "ControlRules.h"
#include "CureTriggers.h"
#include "DBCStores.h"
#include "DefensiveRules.h"
#include "FreeRules.h"
#include "GenericBuffUtils.h"
#include "GenericSpellActions.h"
#include "GenericTriggers.h"
#include "GroupClaimsBot.h"
#include "ItemUsable.h"
#include "Log.h"
#include "PartyMemberToDispel.h"
#include "PartyMemberToHeal.h"
#include "Pet.h"
#include "PetRowRules.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "SharedDefines.h"
#include "SpecTableStrategy.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Strategy.h"
#include "TargetValue.h"
#include "TestConstraints.h"
#include "ThreatStrategy.h"
#include "Timer.h"
#include "Value.h"
#include "World.h"
#include "WorldLog.h"

// SpecTable.h is pure; its dispel types are the core's
static_assert(static_cast<uint32>(spec::DispelType::Magic) == DISPEL_MAGIC);
static_assert(static_cast<uint32>(spec::DispelType::Curse) == DISPEL_CURSE);
static_assert(static_cast<uint32>(spec::DispelType::Disease) == DISPEL_DISEASE);
static_assert(static_cast<uint32>(spec::DispelType::Poison) == DISPEL_POISON);
static_assert(static_cast<uint32>(spec::DispelType::Enrage) == DISPEL_ENRAGE);
// its mechanics the core's
static_assert(static_cast<uint32>(spec::Mechanic::Charm) == MECHANIC_CHARM);
static_assert(static_cast<uint32>(spec::Mechanic::Disoriented) == MECHANIC_DISORIENTED);
static_assert(static_cast<uint32>(spec::Mechanic::Fear) == MECHANIC_FEAR);
static_assert(static_cast<uint32>(spec::Mechanic::Root) == MECHANIC_ROOT);
static_assert(static_cast<uint32>(spec::Mechanic::Sleep) == MECHANIC_SLEEP);
static_assert(static_cast<uint32>(spec::Mechanic::Snare) == MECHANIC_SNARE);
static_assert(static_cast<uint32>(spec::Mechanic::Stun) == MECHANIC_STUN);
static_assert(static_cast<uint32>(spec::Mechanic::Freeze) == MECHANIC_FREEZE);
static_assert(static_cast<uint32>(spec::Mechanic::Knockout) == MECHANIC_KNOCKOUT);
static_assert(static_cast<uint32>(spec::Mechanic::Polymorph) == MECHANIC_POLYMORPH);
static_assert(static_cast<uint32>(spec::Mechanic::Banish) == MECHANIC_BANISH);
static_assert(static_cast<uint32>(spec::Mechanic::Shackle) == MECHANIC_SHACKLE);
static_assert(static_cast<uint32>(spec::Mechanic::Turn) == MECHANIC_TURN);
static_assert(static_cast<uint32>(spec::Mechanic::Horror) == MECHANIC_HORROR);
static_assert(static_cast<uint32>(spec::Mechanic::Daze) == MECHANIC_DAZE);
static_assert(static_cast<uint32>(spec::Mechanic::Sapped) == MECHANIC_SAPPED);
static_assert(spec::LOSS_OF_CONTROL_AND_MOVEMENT == IMMUNE_TO_MOVEMENT_IMPAIRMENT_AND_LOSS_CONTROL_MASK);
// and its resources the fight tally's
static_assert(static_cast<uint8>(spec::Resource::Mana) == static_cast<uint8>(CombatTally::Resource::Mana));
static_assert(static_cast<uint8>(spec::Resource::Rage) == static_cast<uint8>(CombatTally::Resource::Rage));
static_assert(static_cast<uint8>(spec::Resource::Energy) == static_cast<uint8>(CombatTally::Resource::Energy));
static_assert(static_cast<uint8>(spec::Resource::Runes) == static_cast<uint8>(CombatTally::Resource::Runes));
static_assert(static_cast<uint8>(spec::Resource::RunicPower) == static_cast<uint8>(CombatTally::Resource::RunicPower));
static_assert(static_cast<uint8>(spec::Resource::Reagent) == static_cast<uint8>(CombatTally::Resource::Reagent));
static_assert(static_cast<uint8>(spec::Resource::Ammo) == static_cast<uint8>(CombatTally::Resource::Ammo));

namespace
{

// The bot's active power: rage, energy and runic power in points, mana in percent (INTERFACE §4)
uint32 PowerOf(Player* bot)
{
    Powers const power = bot->getPowerType();
    return CombatTally::PowerPoints(static_cast<CombatTally::PowerKind>(power), bot->GetPower(power),
                                    bot->GetMaxPower(power));
}

char const* HealthWord(spec::HealthTier tier)
{
    switch (tier)
    {
        case spec::HealthTier::Critical:
            return "critical health";
        case spec::HealthTier::Low:
            return "low health";
        case spec::HealthTier::Medium:
            return "medium health";
        default:
            return "almost full health";
    }
}

// The tier lines the health triggers read
float TierLinePct(spec::HealthTier tier)
{
    switch (tier)
    {
        case spec::HealthTier::Critical:
            return static_cast<float>(sPlayerbotAIConfig.CriticalHealth);
        case spec::HealthTier::Low:
            return static_cast<float>(sPlayerbotAIConfig.LowHealth);
        case spec::HealthTier::Medium:
            return static_cast<float>(sPlayerbotAIConfig.MediumHealth);
        default:
            return static_cast<float>(sPlayerbotAIConfig.AlmostFullHealth);
    }
}

// The Builder's rule (CF.78, INTERFACE §3.1): live unless every resource its spell builds is full. The gains are read
// from the spell data when the bot's id for the spell changes (a new rank), never per tick: an "add combo points"
// effect, Mangle (Cat)'s point (the core's own case, Spell::EffectWeaponDmg), an energize effect and the runic power a
// rune cost gives. A spell that builds nothing the rule reads is always live
class BuilderNotFullTrigger : public Trigger
{
public:
    BuilderNotFullTrigger(PlayerbotAI* botAI, std::string const& spell) : Trigger(botAI, "builder not full")
    {
        AiObjectContext* const context = botAI->GetAiObjectContext();
        spellId = context->GetValue<uint32>("spell id", spell);
        combo = context->GetValue<uint8>("combo", "current target");
    }

    bool IsActive() override
    {
        uint32 const id = spellId->Get();
        if (id != readId)
        {
            readId = id;
            ReadGains(id);
        }
        Powers const power = bot->getPowerType();
        spec::BuilderGains const gains{comboGain, power == gainPower ? powerGain : 0};
        return !spec::BuilderHeld(gains, gains.combo ? combo->Get() : 0, bot->GetPower(power), bot->GetMaxPower(power));
    }

private:
    void ReadGains(uint32 id)
    {
        comboGain = 0;
        powerGain = 0;
        gainPower = MAX_POWERS;
        SpellInfo const* const info = id ? sSpellMgr->GetSpellInfo(id) : nullptr;
        if (!info)
            return;

        for (SpellEffectInfo const& effect : info->Effects)
            if (effect.Effect == SPELL_EFFECT_ADD_COMBO_POINTS)
                comboGain += static_cast<uint32>(std::max(effect.CalcValue(bot), 0));
            else if (effect.Effect == SPELL_EFFECT_ENERGIZE && effect.MiscValue >= 0 &&
                     effect.MiscValue < static_cast<int32>(MAX_POWERS))
                AddPower(static_cast<Powers>(effect.MiscValue), effect.CalcValue(bot));
        if (info->SpellFamilyName == SPELLFAMILY_DRUID && (info->SpellFamilyFlags[1] & 0x400))
            ++comboGain;
        if (SpellRuneCostEntry const* const runes = sSpellRuneCostStore.LookupEntry(info->RuneCostID))
            AddPower(POWER_RUNIC_POWER,
                     static_cast<int32>(runes->runePowerGain * sWorld->getRate(RATE_POWER_RUNICPOWER_INCOME)));
    }

    // One power per spell: a gain of a second power is not read
    void AddPower(Powers power, int32 amount)
    {
        if (amount <= 0 || (gainPower != MAX_POWERS && gainPower != power))
            return;
        gainPower = power;
        powerGain += static_cast<uint32>(amount);
    }

    Value<uint32>* spellId = nullptr;
    Value<uint8>* combo = nullptr;
    uint32 readId = 0;
    uint32 comboGain = 0;
    uint32 powerGain = 0;
    Powers gainPower = MAX_POWERS;
};

// The Renewal rule (CF.79, I-C4): due when the row's effect is missing on its subject, below the row's stack target or
// with at most the lead of the row's spell left (spec::RenewalDue). Party reads the member the old trigger picked, Pet
// the bot's pet (KC.19), Attacker the unit its action's own target value names, set at Resolve (KC.20, ActOn); the
// target's life time stays the action's (CF.18)
class RenewalTrigger : public Trigger
{
public:
    RenewalTrigger(PlayerbotAI* botAI, std::string const& effect, std::string const& cast, spec::Subject subject,
                   uint32 stackTarget)
        : Trigger(botAI, "renewal"),
          effect(effect),
          subject(subject),
          stackTarget(stackTarget),
          mine(spec::CountsOwnOnly(subject))
    {
        AiObjectContext* const context = botAI->GetAiObjectContext();
        spellId = context->GetValue<uint32>("spell id", cast.empty() ? effect : cast);
        if (subject == spec::Subject::Party)
            unit = context->GetValue<Unit*>("party member without aura", ai::buff::MakeAuraQualifierForBuff(effect));
        else if (subject != spec::Subject::Self && subject != spec::Subject::Pet && subject != spec::Subject::Attacker)
            unit = context->GetValue<Unit*>("current target");
    }

    // An Attacker row's unit (KC.20): the row action's own target value; without one the row is never due
    void ActOn(Value<Unit*>* value) { unit = value; }

    bool IsBuffTrigger() override
    {
        return subject == spec::Subject::Self || subject == spec::Subject::Party || subject == spec::Subject::Pet;
    }
    bool IsDebuffTrigger() override { return !IsBuffTrigger(); }

    bool IsActive() override
    {
        Unit* const on = subject == spec::Subject::Pet    ? bot->GetPet()
                         : unit                           ? unit->Get()
                         : subject == spec::Subject::Self ? bot
                                                          : nullptr;
        if (!on || !on->IsAlive() || !on->IsInWorld())
            return false;
        if (subject == spec::Subject::Party && ai::buff::ShouldDeferPartyBuffEvaluationForRecentLogin(bot, on, effect))
            return false;

        spec::EffectState state;
        if (Aura* const aura = botAI->GetAura(effect, on, mine, false))
        {
            state.present = true;
            state.stacks = aura->GetStackAmount();
            state.leftMs = aura->GetMaxDuration() > 0 ? aura->GetDuration() : -1;
        }
        // the lead is read only where it decides: the effect at its stack target, with a duration
        uint32 const leadMs = !state.present || state.stacks < stackTarget || state.leftMs < 0
                                  ? 0
                                  : ai::buff::RenewalLeadMs(bot, spellId->Get());
        if (subject == spec::Subject::Pet)
            return PetRowRules::RenewalDue(true, state, stackTarget, leadMs);  // the pet is out here
        return spec::RenewalDue(state, stackTarget, leadMs);
    }

private:
    std::string effect;
    spec::Subject subject;
    uint32 stackTarget;
    bool mine;
    Value<uint32>* spellId = nullptr;
    Value<Unit*>* unit = nullptr;
};

// The pet rule (KC.19, PetRowRules.h). Summon: the old `no pet` trigger's facts, at its 5 s interval
class PetSummonTrigger : public Trigger
{
public:
    PetSummonTrigger(PlayerbotAI* botAI) : Trigger(botAI, "pet summon", PetRowRules::SUMMON_CHECK_MS)
    {
        mounted = botAI->GetAiObjectContext()->GetValue<bool>("mounted", "self target");
    }

    bool IsActive() override
    {
        PetRowRules::SummonFacts facts;
        facts.anyPet =
            !bot->GetMinionGUID().IsEmpty() || bot->GetPet() || bot->GetGuardianPet() || bot->GetFirstControlled();
        facts.mounted = !facts.anyPet && mounted->Get();
        return PetRowRules::SummonDue(facts);
    }

private:
    Value<bool>* mounted = nullptr;
};

// Order: once per new pet for this row (each row keeps its own memory); the pet's guid, else the controllable
// guardian's, as the old `new pet` trigger read it
class PetOrderTrigger : public Trigger
{
public:
    PetOrderTrigger(PlayerbotAI* botAI) : Trigger(botAI, "pet order") {}

    bool IsActive() override
    {
        ObjectGuid guid;
        if (Pet* const pet = bot->GetPet())
            guid = pet->GetGUID();
        else if (Guardian* const guardian = bot->GetGuardianPet())
            guid = guardian->GetGUID();
        return PetRowRules::OrderDue(memory, guid.GetRawValue());
    }

private:
    PetRowRules::OrderMemory memory;
};

// Heal of scope Pet: the bot's pet below the row's tier line while it lives and the bot is not mounted
class PetHealTrigger : public Trigger
{
public:
    PetHealTrigger(PlayerbotAI* botAI, spec::HealthTier rowTier) : Trigger(botAI, "pet heal"), tier(rowTier)
    {
        mounted = botAI->GetAiObjectContext()->GetValue<bool>("mounted", "self target");
    }

    bool IsActive() override
    {
        PetRowRules::HealFacts facts;
        facts.linePct = TierLinePct(tier);
        Pet* const pet = bot->GetPet();
        if (pet && pet->IsAlive())
        {
            facts.petAlive = true;
            facts.healthPct = pet->GetHealthPct();
            facts.mounted = mounted->Get();
        }
        return PetRowRules::HealDue(facts);
    }

private:
    spec::HealthTier tier;
    Value<bool>* mounted = nullptr;
};

// A Taunt row (CF.125): the target left the bot, and no taunt of another bot of the group is seen on it (never missed)
class TauntTrigger : public LoseAggroTrigger
{
public:
    TauntTrigger(PlayerbotAI* botAI) : LoseAggroTrigger(botAI) {}

    bool IsActive() override
    {
        if (!LoseAggroTrigger::IsActive())
            return false;
        Unit* const target = context->GetValue<Unit*>("current target")->Get();
        if (!target)
            return true;
        GroupClaims::Key const key = GroupClaims::UnitKey(GroupClaims::Kind::Taunt, target->GetGUID().GetRawValue());
        return !GroupClaims::SeenKey(botAI, key);
    }
};

AreaRules::Point PointOf(WorldObject const* object)
{
    return {object->GetPositionX(), object->GetPositionY(), object->GetPositionZ()};
}

// An Aoe row's rule (CF14a, CF.126, I-FP10): the fight's enemies in the spell's own shape at the row's centre, at least
// the row's count (less the strategies' area exclusions), with no unit under a control damage breaks while the fight
// has a free enemy and no creature outside the fight in the shape (AreaRules). One pass over `attackers` per check;
// the shape read once per spell id; the bystanders (`area bystanders`: the creatures of `possible targets`, at most
// once a second per bot, shared by every area row, CF.130) read only for a check the count and the control veto pass
class AreaRowTrigger : public Trigger
{
public:
    AreaRowTrigger(PlayerbotAI* botAI, std::string const& spell, spec::Centre centre, uint32 count)
        : Trigger(botAI, "area row"), centre(centre), count(count)
    {
        AiObjectContext* const context = botAI->GetAiObjectContext();
        spellId = context->GetValue<uint32>("spell id", spell);
        attackers = context->GetValue<GuidVector>("attackers");
        currentTarget = context->GetValue<Unit*>("current target");
        bystanders = context->GetValue<GuidVector>("area bystanders");
    }

    bool IsActive() override
    {
        uint32 const id = spellId->Get();
        if (!id)
            return false;
        if (id != shapeId)
        {
            shapeId = id;
            shape = AreaShapeOf(bot, sSpellMgr->GetSpellInfo(id));
            ground = centre == spec::Centre::Ground
                         ? botAI->GetAiObjectContext()->GetValue<ObjectGuid>("area ground", static_cast<int32>(id))
                         : nullptr;
            LOG_DEBUG("playerbots", "Area shape: {} spell {} centre {} kind {} radius {:.1f} arc {:.0f} chain {}",
                      bot->GetName(), id, static_cast<uint32>(centre), static_cast<uint32>(shape.kind), shape.radius,
                      shape.arc * 180.0f / AreaRules::PI, shape.chainTargets);
        }
        if (!AreaRules::CanReach(shape, count))
            return false;

        AreaRules::Area area;
        if (!PlaceArea(area))
            return false;

        GuidVector const& enemies = attackers->RefGet();
        bool const excluding = botAI->HasTargetExclusions();
        if (excluding)
            exclusions = GatherStrategyTargetExclusions(botAI, TargetValueExclusionType::Aoe);
        AreaRules::Tally tally;
        for (ObjectGuid const guid : enemies)
        {
            Unit* const unit = botAI->GetUnit(guid);
            if (!unit || !unit->IsAlive())
                continue;
            bool const in = AreaRules::Contains(area, PointOf(unit), unit->GetObjectSize(), unit->GetBoundaryRadius());
            AreaRules::AddEnemy(tally, in, in && excluding && exclusions.count(guid),
                                in && CombatTarget::BreakableControl(botAI, unit));
        }
        if (!AreaRules::Enough(shape, tally, count))
            return false;
        bool const freeEnemy = tally.controlled && AttackersValue::FreeEnemy(botAI);
        if (AreaRules::BreaksControl(tally, freeEnemy))
            return false;

        for (ObjectGuid const guid : bystanders->RefGet())
        {
            if (std::find(enemies.begin(), enemies.end(), guid) != enemies.end())
                continue;
            Unit* const unit = botAI->GetUnit(guid);
            if (!unit || !unit->IsAlive() || unit->IsCritter())
                continue;
            AreaRules::AddBystander(
                tally, AreaRules::Contains(area, PointOf(unit), unit->GetObjectSize(), unit->GetBoundaryRadius()));
            if (tally.idle)
                break;
        }
        return AreaRules::Live(shape, tally, count, freeEnemy);
    }

private:
    // The row's centre (Self the bot, Target its target, Ground the ground place, Totem its fire totem, Pet its pet);
    // a cone from the bot toward its target
    bool PlaceArea(AreaRules::Area& area)
    {
        AreaRules::Point const self = PointOf(bot);
        AreaRules::Point target;
        AreaRules::Point other;
        AreaRules::Centres at;
        at.self = &self;
        Unit* const victim = currentTarget->Get();
        if (victim)
        {
            target = PointOf(victim);
            at.target = &target;
        }
        Unit* unit = nullptr;
        if (centre == spec::Centre::Ground)
            unit = ground ? botAI->GetUnit(ground->Get()) : nullptr;
        else if (centre == spec::Centre::Totem)
            unit = botAI->GetUnit(bot->m_SummonSlot[SUMMON_SLOT_TOTEM_FIRE]);
        else if (centre == spec::Centre::Pet)
            unit = bot->GetGuardianPet();
        if (unit)
        {
            other = PointOf(unit);
            at.ground = centre == spec::Centre::Ground ? &other : nullptr;
            at.totem = centre == spec::Centre::Totem ? &other : nullptr;
            at.pet = centre == spec::Centre::Pet ? &other : nullptr;
        }
        float const facing = victim ? bot->GetAngle(victim) : bot->GetOrientation();
        return AreaRules::Place(shape, centre, at, facing, area);
    }

    spec::Centre centre;
    uint32 count;
    Value<uint32>* spellId = nullptr;
    Value<GuidVector>* attackers = nullptr;
    Value<Unit*>* currentTarget = nullptr;
    Value<GuidVector>* bystanders = nullptr;
    Value<ObjectGuid>* ground = nullptr;
    uint32 shapeId = 0;
    AreaRules::Shape shape;
    GuidSet exclusions;
};

// A Recover row of a resource other than mana (CF.78, I-C3): due within 2 s of a cast gate refusal for it
class GateRefusedTrigger : public Trigger
{
public:
    GateRefusedTrigger(PlayerbotAI* botAI, spec::Resource resource)
        : Trigger(botAI, "gate refused"), resource(static_cast<CombatTally::Resource>(resource))
    {
    }

    bool IsActive() override
    {
        return botAI->powerGate.RefusedWithin(resource, getMSTime(), CombatTally::GATE_WINDOW_MS);
    }

private:
    CombatTally::Resource resource;
};

// The defensive rule (CF.189, DefensiveRules.h): a Defensive row without Instead or a self-heal (a Heal row of scope
// Self) is due by its tier or by the time the bot has left; a big row waits while another big one runs
class DefensiveRowTrigger : public Trigger
{
public:
    DefensiveRowTrigger(PlayerbotAI* botAI, spec::HealthTier rowTier) : Trigger(botAI, "defensive row"), tier(rowTier)
    {
    }

    // From SpecRowTrigger::Resolve, which sees the whole table: this row's size and the other big rows' spells
    void Hold(bool isBig, std::vector<uint32> others)
    {
        big = isBig;
        otherBig = std::move(others);
    }

    bool IsActive() override
    {
        ItemUse::FightDanger const& fight = ItemUse::GetFightDanger(botAI);
        DefensiveRules::Facts facts;
        facts.healthPct = bot->GetHealthPct();
        facts.linePct = TierLinePct(tier);
        facts.tier = tier;
        facts.danger = fight.danger;
        facts.liveS = fight.liveS;
        facts.fightS = fight.fightS;
        return DefensiveRules::Due(facts, big, [this]() { return OtherBigRuns(); });
    }

private:
    bool OtherBigRuns() const
    {
        for (uint32 const spellId : otherBig)
            if (bot->HasAura(spellId))
                return true;
        return false;
    }

    spec::HealthTier tier;
    bool big = false;
    std::vector<uint32> otherBig;
};

// The big cooldown rule (CF.203, CooldownRules.h): a Damage row without Instead whose spell cools 2 minutes or more
// (CombatRecord::BigCooldown) is due when ItemUse::BurstsNow allows the burst on the current target
class CooldownRowTrigger : public Trigger
{
public:
    CooldownRowTrigger(PlayerbotAI* botAI) : Trigger(botAI, "cooldown row") {}

    // From SpecRowTrigger::Resolve, once the row's spell is known to be big
    void Hold(uint32 id)
    {
        spellId = id;
        currentTarget = context->GetValue<Unit*>("current target");
    }

    bool IsActive() override { return ItemUse::BurstsNow(botAI, currentTarget->Get(), spellId); }

private:
    uint32 spellId = 0;
    Value<Unit*>* currentTarget = nullptr;
};

// CF.189, CF.196: a big Defensive spell, by the spell's data: a long cooldown and an aura effect on the bot, that is a
// unit aura aimed at no area and at no enemy (Intimidating Shout's auras land on the enemies round the caster, so it is
// not big). A script's aura (Last Stand's health aura) cannot be seen in the data: it stays not big, and class combat
// judges whether it runs beside Shield Wall (INTERFACE 15.39)
bool BigSpell(uint32 spellId)
{
    SpellInfo const* const info = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
    if (!info)
        return false;
    bool onBot = false;
    for (SpellEffectInfo const& effect : info->GetEffects())
        if (effect.IsUnitOwnedAuraEffect() && !effect.IsTargetingArea() &&
            effect.TargetA.GetCheckType() != TARGET_CHECK_ENEMY)
        {
            onBot = true;
            break;
        }
    return DefensiveRules::IsBig(std::max(info->RecoveryTime, info->CategoryRecoveryTime), onBot);
}

// The Shed and Redirect rules (CF.254, CF.255, CF.257): due while the threat hold's pass, which the `threat`
// multiplier shares, finds the row's shift and the row's spell is ready; a spell that cools is no look, and for a
// Redirect row it closes the opening (CF.262: the spell's own cooldown, its cast; a global cooldown is none). The state
// is found again at each combat engine build (the strategy makes it anew there); no `threat` strategy, never due. At
// the rising edge of due the `threat_shift` row (CF.258): one per attempt
class ThreatShiftTrigger : public Trigger
{
public:
    ThreatShiftTrigger(PlayerbotAI* botAI, std::string const& rowSpell, bool redirectRow)
        : Trigger(botAI, redirectRow ? "redirect row" : "shed row"), spell(rowSpell), redirect(redirectRow)
    {
    }

    bool IsActive() override
    {
        uint32 const build = botAI->GetCombatEngineBuild();
        if (!found || build != foundBuild)
        {
            found = true;
            foundBuild = build;
            wasDue = false;  // a fight that ended while due must not hide the next fight's first attempt
            ThreatStrategy* const strategy =
                dynamic_cast<ThreatStrategy*>(botAI->GetStrategy("threat", BOT_STATE_COMBAT));
            holds = strategy ? strategy->Holds() : nullptr;
            spellId = context->GetValue<uint32>("spell id", spell);
        }
        uint32 const id = holds ? spellId->Get() : 0;
        bool const cools = id && bot->HasSpellCooldown(id);
        if (cools && redirect)
            ThreatStrategy::CloseOpening(*holds);
        ThreatShift const shift =
            id && !cools ? ThreatStrategy::Look(botAI, *holds, getMSTime(), redirect, true) : ThreatShift{};
        bool const due = shift.shift != ThreatRules::Shift::None;
        if (due && !wasDue)
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::ThreatShift, redirect ? "redirect" : "shed",
                               ShiftWord(shift.shift), shift.percent, {}, shift.entry);
        wasDue = due;
        return due;
    }

private:
    static std::string_view ShiftWord(ThreatRules::Shift shift)
    {
        switch (shift)
        {
            case ThreatRules::Shift::Victim:
                return "victim";
            case ThreatRules::Shift::Limit:
                return "limit";
            case ThreatRules::Shift::Pull:
                return "pull";
            case ThreatRules::Shift::Lead:
                return "lead";
            case ThreatRules::Shift::None:
                break;
        }
        return "none";
    }

    std::string spell;
    bool redirect;
    bool found = false;
    uint32 foundBuild = 0;
    std::shared_ptr<ThreatHolds> holds;
    Value<uint32>* spellId = nullptr;
    bool wasDue = false;
};

uint32 SpellIdOf(AiObjectContext* context, std::string_view action)
{
    CastSpellAction* const cast = dynamic_cast<CastSpellAction*>(context->GetAction(std::string(action)));
    return cast ? context->GetValue<uint32>("spell id", cast->getSpell())->Get() : 0;
}

// The freeing rule (CF.191, FreeRules.h): a Free row is due while a hold it frees lasts, is not ended by the next hit,
// and costs the bot something. A charm is not read: a charmed bot does not act
class FreeRowTrigger : public Trigger
{
public:
    FreeRowTrigger(PlayerbotAI* botAI, uint64 rowFrees) : Trigger(botAI, "free row"), frees(rowFrees) {}

    bool IsActive() override
    {
        // O(1) first: the aura lists are walked only while the bot is held
        if (!bot->HasUnitState(UNIT_STATE_CONTROLLED) && !bot->HasAuraType(SPELL_AURA_MOD_ROOT) &&
            !bot->HasAuraType(SPELL_AURA_MOD_DECREASE_SPEED))
            return false;

        std::array<FreeRules::Hold, MAX_HOLDS> holds;
        size_t count = 0;
        for (AuraType const type : HOLD_AURAS)
        {
            for (AuraEffect const* effect : bot->GetAuraEffectsByType(type))
            {
                if (count == holds.size())
                    break;
                SpellInfo const* const info = effect->GetSpellInfo();
                uint64 const mechanics = info->GetEffectMechanicMask(effect->GetEffIndex());
                if (!(mechanics & frees))
                    continue;
                holds[count++] =
                    FreeRules::Hold{mechanics, effect->GetBase()->GetDuration(), GroupClaims::BreaksByDamage(info)};
            }
        }
        return FreeRules::Due(std::span<FreeRules::Hold const>(holds.data(), count), frees,
                              !bot->getAttackers().empty(), [this]() { return ReadCosts(); });
    }

private:
    static constexpr size_t MAX_HOLDS = 8;
    static constexpr std::array<AuraType, 5> HOLD_AURAS = {SPELL_AURA_MOD_STUN, SPELL_AURA_MOD_FEAR,
                                                           SPELL_AURA_MOD_CONFUSE, SPELL_AURA_MOD_ROOT,
                                                           SPELL_AURA_MOD_DECREASE_SPEED};

    FreeRules::Costs ReadCosts()
    {
        FreeRules::Costs costs;
        costs.danger = ItemUse::GetFightDanger(botAI).danger;
        costs.fleeing = Awareness::Moments(botAI).fleeing;
        costs.heals = PlayerbotAI::IsHeal(bot);
        if (costs.heals)
        {
            // the heal rows' target value
            Unit* const patient = botAI->GetAiObjectContext()->GetValue<Unit*>("party member to heal")->Get();
            if (patient && patient != bot && patient->IsAlive())
                costs.patientPct = patient->GetHealthPct();
            costs.lowLinePct = static_cast<float>(sPlayerbotAIConfig.LowHealth);
        }
        costs.melee = !PlayerbotAI::IsRanged(bot);
        if (costs.melee)
        {
            // the reach "enemy out of melee" reads
            Unit* const target = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
            costs.targetInReach =
                !target || bot->IsWithinCombatRange(target, sPlayerbotAIConfig.MeleeDistance + CONTACT_DISTANCE);
        }
        return costs;
    }

    uint64 frees;
};
}  // namespace

namespace KindRule
{
Rule Make(PlayerbotAI* botAI, spec::Row const& row, std::string const& spell, std::string const& cast)
{
    Rule rule;
    if (!row.instead.empty())
    {
        rule.registered = std::string(row.instead);
        return rule;
    }

    auto const owned = [&](Trigger* trigger)
    {
        if (spell.empty())
        {
            delete trigger;
            rule.missing = true;
        }
        else
            rule.owned.reset(trigger);
    };
    uint32 const dispelType = static_cast<uint32>(row.dispelType);

    switch (row.kind)
    {
        case spec::Kind::Defensive:
            // the defensive rule (CF.189); a row that casts no spell has it too
            rule.owned.reset(new DefensiveRowTrigger(botAI, row.health));
            break;
        case spec::Kind::Dispel:
            // the bot itself is a member of the Party pick (CF.278 (1))
            if (row.dispelOn == spec::DispelOn::Party)
                owned(new PartyMemberNeedCureTrigger(botAI, spell, dispelType));
            else
                owned(new TargetAuraDispelTrigger(botAI, spell, dispelType));
            break;
        case spec::Kind::Taunt:
            owned(new TauntTrigger(botAI));
            break;
        case spec::Kind::Shed:
            owned(new ThreatShiftTrigger(botAI, spell, false));  // CF.254
            break;
        case spec::Kind::Redirect:
            owned(new ThreatShiftTrigger(botAI, spell, true));  // CF.255
            break;
        case spec::Kind::Interrupt:
            if (row.who == spec::Who::Target)
                owned(new InterruptSpellTrigger(botAI, spell));
            else
                owned(new InterruptEnemyHealerTrigger(botAI, spell));
            break;
        case spec::Kind::MoveTool:
            if (row.purpose == spec::Purpose::Free)
                owned(new FreeRowTrigger(botAI, row.frees));  // the freeing rule (CF.191)
            else
                rule.registered = row.purpose == spec::Purpose::Close ? "enemy out of melee" : "enemy is close";
            break;
        case spec::Kind::Heal:
            if (row.scope == spec::HealScope::Self)
                rule.owned.reset(new DefensiveRowTrigger(botAI, row.health));  // a self-heal (CF.189)
            else if (row.scope == spec::HealScope::Group)
                rule.registered = "group heal setting";
            else if (row.scope == spec::HealScope::GroupHard)
                rule.registered = "medium group heal setting";
            else if (row.scope == spec::HealScope::Pet)
                rule.owned.reset(new PetHealTrigger(botAI, row.health));  // KC.19
            else
                rule.registered = std::string("party member ") + HealthWord(row.health);
            break;
        case spec::Kind::Form:
            owned(new BuffTrigger(botAI, spell));
            break;
        case spec::Kind::Renewal:
            owned(new RenewalTrigger(botAI, spell, cast, row.subject, row.stacks));
            break;
        case spec::Kind::Proc:
            if (row.stacks > 1)
                owned(new HasAuraStackTrigger(botAI, spell, static_cast<int>(row.stacks)));
            else
                owned(new HasAuraTrigger(botAI, spell));
            break;
        case spec::Kind::Recover:
            // owned directly: a row that casts no spell (equipping ammunition) has this rule too
            if (row.resource != spec::Resource::None)
            {
                rule.owned.reset(new GateRefusedTrigger(botAI, row.resource));
                break;
            }
            rule.registered = row.mana == spec::ManaTier::Low      ? "low mana"
                              : row.mana == spec::ManaTier::Medium ? "medium mana"
                                                                   : "high mana";
            break;
        case spec::Kind::Aoe:
            // the area rule (CF14a, CF.126); light/medium/high aoe stay for the strategies that are no table
            owned(new AreaRowTrigger(botAI, spell, row.centre, row.count));
            break;
        case spec::Kind::Builder:
            if (!spell.empty())
                rule.owned.reset(new BuilderNotFullTrigger(botAI, spell));
            break;
        case spec::Kind::Control:
            // the hold (CF.162): due while its pick, `cc target` for the row's spell, has a unit
            owned(new HasCcTargetTrigger(botAI, spell));
            break;
        case spec::Kind::Cooldown:
            // a Damage row's big spell: the big cooldown rule (CF.203; Resolve drops it for a short spell); the other
            // uses have no rule in CF17b (CF.201)
            if (row.use == spec::CooldownUse::Damage)
                rule.owned.reset(new CooldownRowTrigger(botAI));
            break;
        case spec::Kind::Pet:
            // KC.19: owned directly, the actions that order a pet cast no spell of their own
            if (row.petUse == spec::PetUse::Summon)
                rule.owned.reset(new PetSummonTrigger(botAI));
            else if (row.petUse == spec::PetUse::Order)
                rule.owned.reset(new PetOrderTrigger(botAI));
            break;
        default:  // Spender (CF9's cast gate), Filler: no rule; Opener: its gate (spec::GateOf)
            break;
    }
    return rule;
}
}  // namespace KindRule

void SpecRowTrigger::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    std::string_view strategyView;
    parsed = spec::ParseRowQualifier(qualifier, strategyView, index);
    strategyName = parsed ? std::string(strategyView) : std::string();
    displayName = parsed ? spec::RowQualifier(strategyName, index) : std::string("spec row");
}

// From the bot's combat engine, never the context: an alias is a second object under the same name (INTERFACE §6)
void SpecRowTrigger::Resolve()
{
    SpecTableStrategy* const found =
        parsed ? dynamic_cast<SpecTableStrategy*>(botAI->GetStrategy(strategyName, BOT_STATE_COMBAT)) : nullptr;
    if (!found || index >= found->Table().count)
    {
        strategy = nullptr;
        return;
    }
    if (found == strategy)
        return;

    strategy = found;
    row = &found->Table().rows[index];
    AiObjectContext* const context = botAI->GetAiObjectContext();

    Action* const action = context->GetAction(std::string(row->action));
    std::string castSpell;
    if (CastSpellAction* const cast = dynamic_cast<CastSpellAction*>(action))
        castSpell = cast->getSpell();
    std::string const spell(AttackerRowRules::RowEffect(row->effect, castSpell, row->action));
    rule = KindRule::Make(botAI, *row, spell, castSpell);
    // KC.20: an Attacker row's unit is its action's own target value, read once here (the value caches per tick)
    if (RenewalTrigger* const renewal = dynamic_cast<RenewalTrigger*>(rule.owned.get());
        renewal && action && row->subject == spec::Subject::Attacker)
        renewal->ActOn(AttackerRowRules::UnitValue(
            action->GetTargetValue(), [&]() { return context->GetValue<Unit*>("attacker without aura", spell); }));
    // CF.318: a relieve row's tool that is also an Interrupt row's spell of this table is kept for a caster's cast
    RelieveTargetTrigger* const relieve =
        row->instead.empty() ? nullptr
                             : dynamic_cast<RelieveTargetTrigger*>(context->GetTrigger(std::string(row->instead)));
    if (RelieveTargetValue* const pick =
            relieve ? dynamic_cast<RelieveTargetValue*>(relieve->GetTargetValue()) : nullptr)
    {
        uint32 const ownId = castSpell.empty() ? 0 : context->GetValue<uint32>("spell id", castSpell)->Get();
        bool interrupt = false;
        for (size_t i = 0; i < found->Table().count && !interrupt; ++i)
        {
            spec::Row const& other = found->Table().rows[i];
            interrupt = ownId && other.kind == spec::Kind::Interrupt && SpellIdOf(context, other.action) == ownId;
        }
        pick->KeepForCasts(interrupt);
    }
    if (DefensiveRowTrigger* const defensive = dynamic_cast<DefensiveRowTrigger*>(rule.owned.get()))
    {
        // CF.189: big is decided here, where the whole table is seen; a heal is never big
        uint32 const ownId = castSpell.empty() ? 0 : context->GetValue<uint32>("spell id", castSpell)->Get();
        std::vector<uint32> others;
        for (size_t i = 0; i < found->Table().count; ++i)
        {
            spec::Row const& other = found->Table().rows[i];
            if (i == index || other.kind != spec::Kind::Defensive)
                continue;
            uint32 const id = SpellIdOf(context, other.action);
            if (id != ownId && BigSpell(id) && std::find(others.begin(), others.end(), id) == others.end())
                others.push_back(id);
        }
        defensive->Hold(row->kind == spec::Kind::Defensive && BigSpell(ownId), std::move(others));
    }
    if (CooldownRowTrigger* const cooldown = dynamic_cast<CooldownRowTrigger*>(rule.owned.get()))
    {
        // CF.203: big by the measure's test; a short spell keeps no rule and is used when ready
        uint32 const id = castSpell.empty() ? 0 : context->GetValue<uint32>("spell id", castSpell)->Get();
        if (CombatRecord::BigCooldown(id ? sSpellMgr->GetSpellInfo(id) : nullptr))
            cooldown->Hold(id);
        else
            rule.owned.reset();
    }
    gate = spec::GateOf(*row);
    relieveRows.clear();
    healSpellId = nullptr;
    patient = nullptr;
    // A heal of the bot's pet yields to no relieve row: the yield weighs the party's patient (KC.19)
    if (gate == spec::Gate::HealYield && row->scope != spec::HealScope::Pet)
    {
        // The table's relieve rows (CF.153): rows whose trigger is relieve's, asked through their own row object
        for (size_t i = 0; i < found->Table().count; ++i)
        {
            spec::Row const& other = found->Table().rows[i];
            if (other.instead.empty() ||
                !dynamic_cast<RelieveTargetTrigger*>(context->GetTrigger(std::string(other.instead))))
                continue;
            std::string const name = std::string(spec::ROW_TRIGGER) + "::" + spec::RowQualifier(strategyName, i);
            if (SpecRowTrigger* const relieve = dynamic_cast<SpecRowTrigger*>(context->GetTrigger(name)))
                relieveRows.push_back(relieve);
        }
        if (!relieveRows.empty() && !castSpell.empty())
        {
            healSpellId = context->GetValue<uint32>("spell id", castSpell);
            patient = dynamic_cast<PartyMemberToHeal*>(context->GetValue<Unit*>("party member to heal"));
        }
    }
    dispelPick = nullptr;
    dispelSiblings.clear();
    if (PartyMemberNeedCureTrigger* const cure = dynamic_cast<PartyMemberNeedCureTrigger*>(rule.owned.get()))
    {
        // CF.278 (2): the table's other owned Party Dispel rows; CF.280 (2): its Free rows, for the bot's own slow
        dispelPick = dynamic_cast<PartyMemberToDispel*>(cure->GetTargetValue());
        std::vector<PartyMemberToDispel::FreeTool> tools;
        for (size_t i = 0; i < found->Table().count; ++i)
        {
            spec::Row const& other = found->Table().rows[i];
            if (other.kind == spec::Kind::MoveTool && other.purpose == spec::Purpose::Free && other.frees)
                if (CastSpellAction* const tool =
                        dynamic_cast<CastSpellAction*>(context->GetAction(std::string(other.action))))
                    tools.push_back({other.frees, context->GetValue<uint32>("spell id", tool->getSpell())});
            if (i == index || other.kind != spec::Kind::Dispel || other.dispelOn != spec::DispelOn::Party ||
                !other.instead.empty())
                continue;
            std::string const name = std::string(spec::ROW_TRIGGER) + "::" + spec::RowQualifier(strategyName, i);
            if (SpecRowTrigger* const sibling = dynamic_cast<SpecRowTrigger*>(context->GetTrigger(name)))
                dispelSiblings.push_back(sibling);
        }
        if (dispelPick)
            dispelPick->SetFreeTools(std::move(tools));
    }
    shared = rule.registered.empty() ? nullptr : context->GetTrigger(rule.registered);
    if (!rule.registered.empty() && !shared)
        rule.missing = true;
    sharedAnswer = shared ? strategy->AnswerFor(shared) : nullptr;
    ownedAnswer = false;
    claimRead = nullptr;
    if (row->kind == spec::Kind::Dispel)
    {
        claimRead = dynamic_cast<NeedCureTrigger*>(rule.owned.get());
        if (!claimRead)
            claimRead = dynamic_cast<NeedCureTrigger*>(shared);
    }

    for (uint8 t = 0; t < row->whenCount; ++t)
    {
        spec::Term const& term = row->when[t];
        termNames[t] = std::string(term.name);
        termTriggers[t] = term.atom == spec::Atom::Trigger ? context->GetTrigger(termNames[t]) : nullptr;
        termAnswers[t] = termTriggers[t] ? strategy->AnswerFor(termTriggers[t]) : nullptr;
    }
    currentTarget = context->GetValue<Unit*>("current target");
    combo = context->GetValue<uint8>("combo", "current target");
    attackers = context->GetValue<uint8>("my attacker count");
    displayName = spec::RowQualifier(strategyName, index) + " " + std::string(row->action);
}

bool SpecRowTrigger::IsActive()
{
    bool const live = Live();
    if (live && TestConstraints::CombatTraced(botAI->testConstraints))
        strategy->CountLive(index);
    return live;
}

bool SpecRowTrigger::Resolved()
{
    uint32 const build = botAI->GetCombatEngineBuild();
    if (!resolvedOnce || build != resolvedBuild)
    {
        resolvedOnce = true;
        resolvedBuild = build;
        Resolve();
    }
    return strategy != nullptr;
}

bool SpecRowTrigger::Live()
{
    if (!Resolved())
        return false;

    uint32 const now = getMSTime();
    return spec::IsLive(
        *row, strategy->StandingAt(index, now), [this, now]() { return RuleHolds(now); },
        [this, now](spec::Term const& term) { return TermHolds(term, now); });
}

// An owned instance keeps its own interval through needCheck; a registered trigger is never asked by needCheck here
// (it would move the object's lastCheckTime for its other users): the table's shared answer holds between intervals
bool SpecRowTrigger::RuleHolds(uint32 now)
{
    if (rule.missing)
        return false;
    // CF.259: `notaunt` keeps a Taunt row off, its own rule and an Instead alike
    if (row->kind == spec::Kind::Taunt && !TestConstraints::Taunts(botAI->testConstraints))
        return false;
    // The row's gate first, asked every call: a Form row waits while an action pushed again is queued, an Opener
    // without Instead is due only in stealth (INTERFACE §15.4, §15.11)
    if (!spec::GateOpen(gate, gate == spec::Gate::NoAgainQueued && botAI->CombatAgainQueued(),
                        gate == spec::Gate::Stealthed && bot->HasStealthAura()))
        return false;
    bool due = true;
    if (rule.owned)
    {
        if (rule.owned->needCheck(now))
            ownedAnswer = !!rule.owned->Check();
        due = ownedAnswer;
    }
    else if (shared)
        due = sharedAnswer->Read(now, shared->CheckIntervalMs(), [this]() { return !!shared->Check(); });
    // A heal's yield (CF.153) and a dispel's (CF.278), asked only once the row is due
    // CF.290: another bot's claim is read in every check, after the cached answer and before the yields
    return due && !(claimRead && claimRead->Claimed()) &&
           (gate != spec::Gate::HealYield || spec::GateOpen(gate, false, false, HealYields())) && !DispelYields();
}

// CF.278: the siblings' picks are cached values (a second); a sibling is asked whether it is live only when its pick
// ranks strictly before this row's, so the asking follows strictly better ranks and ends; the guard stops a pick that
// changes in between from asking back
bool SpecRowTrigger::DispelYields()
{
    if (!dispelPick || dispelSiblings.empty() || askingSiblings)
        return false;
    dispelPick->Get();
    DispelRules::Rank const own = dispelPick->PickRank();
    askingSiblings = true;
    bool yields = false;
    for (SpecRowTrigger* const sibling : dispelSiblings)
    {
        if (!sibling->Resolved() || !sibling->dispelPick)
            continue;
        sibling->dispelPick->Get();
        if (DispelRules::Before(sibling->dispelPick->PickRank(), own) && sibling->Live())
        {
            yields = true;
            break;
        }
    }
    askingSiblings = false;
    return yields;
}

// CF.153: a long heal (2 s or more as the bot casts it, or a channel) is not due while a relieve row of the bot's
// table is live in this update and the patient can wait (CF.270: the pick's effective tier). The relieve rows are asked
// last, only when the answer turns on them, through Live (no trace count); their pick is one per update, so asking
// again is free
bool SpecRowTrigger::HealYields()
{
    if (relieveRows.empty() || !healSpellId || !patient)
        return false;
    SpellInfo const* const info = sSpellMgr->GetSpellInfo(healSpellId->Get());
    if (!info)
        return false;
    bool const longHeal = ControlRules::IsLongHeal(info->CalcCastTime(bot), info->IsChanneled());
    patient->Get();
    if (!ControlRules::HealYields(longHeal, true, HealRules::CanWait(patient->Facts())))
        return false;
    for (SpecRowTrigger* const relieve : relieveRows)
        if (relieve->Live())
            return true;
    return false;
}

bool SpecRowTrigger::TermHolds(spec::Term const& term, uint32 now)
{
    size_t const t = static_cast<size_t>(&term - row->when.data());
    switch (term.atom)
    {
        case spec::Atom::HealthBelow:
            return bot->GetHealthPct() < static_cast<float>(term.number);
        case spec::Atom::TargetHealthBelow:
        {
            Unit* const target = currentTarget->Get();
            return target && target->GetHealthPct() < static_cast<float>(term.number);
        }
        case spec::Atom::PowerAtLeast:
        {
            if (PowerOf(bot) >= term.number)
                return true;
            // The fight tally's waiting evidence (CombatTally::PowerGate); the row's own answer is unchanged
            botAI->powerGate.Note(static_cast<CombatTally::Resource>(bot->getPowerType()), term.number, now,
                                  static_cast<uint16>(index));
            return false;
        }
        case spec::Atom::PowerBelow:
            return PowerOf(bot) < term.number;
        case spec::Atom::Combo:
            return combo->Get() >= term.number;
        case spec::Atom::Has:
            // A stack count asks what HasAuraStackTrigger asks: a timed aura of the name with that many stacks, so a
            // passive talent of the same name (Maelstrom Weapon) is passed over; without one any aura (INTERFACE §4)
            if (term.number <= 1)
                return botAI->HasAura(termNames[t], bot);
            return botAI->GetAura(termNames[t], bot, false, true, static_cast<int>(term.number)) != nullptr;
        case spec::Atom::Lacks:
            return !botAI->HasAura(termNames[t], bot);
        case spec::Atom::TargetHas:
        case spec::Atom::TargetLacks:
        {
            Unit* const target = currentTarget->Get();
            if (!target)
                return false;
            bool const has = botAI->HasAura(termNames[t], target, false, term.owner == spec::Owner::Mine);
            return term.atom == spec::Atom::TargetHas ? has : !has;
        }
        case spec::Atom::Attackers:
            return attackers->Get() >= term.number;
        case spec::Atom::Solo:
            return !bot->GetGroup();
        case spec::Atom::Grouped:
            return bot->GetGroup() != nullptr;
        case spec::Atom::Trigger:
        {
            Trigger* const trigger = termTriggers[t];
            return trigger &&
                   termAnswers[t]->Read(now, trigger->CheckIntervalMs(), [trigger]() { return !!trigger->Check(); });
        }
        default:
            return false;
    }
}

void SpecRoleTrigger::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    std::string_view strategyView;
    parsed = spec::ParseRowQualifier(qualifier, strategyView, index);
    strategyName = parsed ? std::string(strategyView) : std::string();
    displayName = parsed ? std::string(spec::ROLE_TRIGGER) + "::" + spec::RowQualifier(strategyName, index)
                         : std::string(spec::ROLE_TRIGGER);
}

// Not per tick: once per engine build (the strategy, its role nodes, the option's state, the role's trigger)
void SpecRoleTrigger::Resolve()
{
    inner = nullptr;
    SpecTableStrategy* const found =
        parsed ? dynamic_cast<SpecTableStrategy*>(botAI->GetStrategy(strategyName, BOT_STATE_COMBAT)) : nullptr;
    if (!found)
        return;

    std::vector<spec::RoleNodeEntry> const nodes = spec::RoleNodes(found->Table());
    if (index >= nodes.size())
        return;

    entry = nodes[index];
    optionOn = !entry.option.empty() && botAI->HasStrategy(std::string(entry.option), BOT_STATE_COMBAT);
    inner = botAI->GetAiObjectContext()->GetTrigger(RoleNodeTrigger(found->Table(), entry.node, entry.trigger));
}

bool SpecRoleTrigger::IsActive()
{
    uint32 const build = botAI->GetCombatEngineBuild();
    if (!resolvedOnce || build != resolvedBuild)
    {
        resolvedOnce = true;
        resolvedBuild = build;
        Resolve();
    }
    return inner && spec::RoleNodeDue(entry, optionOn) && inner->IsActive();
}
