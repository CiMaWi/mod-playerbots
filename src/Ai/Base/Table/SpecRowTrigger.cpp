/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "SpecRowTrigger.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <set>
#include <span>
#include <unordered_map>
#include <utility>

#include "AiObjectContext.h"
#include "AnswerRules.h"
#include "AoeValues.h"
#include "AreaRules.h"
#include "AttackerRowRules.h"
#include "AttackersValue.h"
#include "Awareness.h"
#include "BotSkill.h"
#include "BotTactics.h"
#include "CastAtMeRowRules.h"
#include "CastSource.h"
#include "CcTargetValue.h"
#include "CombatRecord.h"
#include "CombatTally.h"
#include "CombatTarget.h"
#include "CombatTrace.h"
#include "ControlRules.h"
#include "CureTriggers.h"
#include "DBCStores.h"
#include "DefensiveRules.h"
#include "EnemyPicture.h"
#include "ExclusiveRowRules.h"
#include "FreeRules.h"
#include "GenericBuffUtils.h"
#include "GenericSpellActions.h"
#include "GenericTriggers.h"
#include "GroupClaimsBot.h"
#include "ItemUsable.h"
#include "LifeRules.h"
#include "Live.h"
#include "Log.h"
#include "MemberRowRules.h"
#include "OverlookRowRules.h"
#include "PartyMemberToDispel.h"
#include "PartyMemberToHeal.h"
#include "Pet.h"
#include "PetRowRules.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "RelieveRowRules.h"
#include "ResolveRules.h"
#include "SharedDefines.h"
#include "SkillChoice.h"
#include "SpecTableStrategy.h"
#include "Spell.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Strategy.h"
#include "SurvivalPick.h"
#include "TankTargetValue.h"
#include "TargetValue.h"
#include "TestConstraints.h"
#include "ThreatStrategy.h"
#include "Timer.h"
#include "TrinketStrategy.h"
#include "Tune.h"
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
// the cast-at-me atom's stop auras and magic schools the core's (KC.25)
static_assert(static_cast<uint32>(CastAtMeRowRules::StopAura::ReflectSpells) == SPELL_AURA_REFLECT_SPELLS);
static_assert(static_cast<uint32>(CastAtMeRowRules::StopAura::SchoolAbsorb) == SPELL_AURA_SCHOOL_ABSORB);
static_assert(static_cast<uint32>(CastAtMeRowRules::StopAura::ReflectSpellsSchool) == SPELL_AURA_REFLECT_SPELLS_SCHOOL);
static_assert(CastAtMeRowRules::MAGIC_SCHOOLS == SPELL_SCHOOL_MASK_MAGIC);
// TankTargetRules.h is pure too; its effect numbers are the core's
static_assert(TankTargetRules::EFFECT_APPLY_AURA == SPELL_EFFECT_APPLY_AURA);
static_assert(TankTargetRules::EFFECT_ATTACK_ME == SPELL_EFFECT_ATTACK_ME);
static_assert(TankTargetRules::AURA_MOD_TAUNT == SPELL_AURA_MOD_TAUNT);

namespace
{

// KC.25: the schools a rank of the row's spell stops, from its aura effects
uint32 StoppedSchoolsOf(uint32 spellId)
{
    SpellInfo const* const info = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
    if (!info)
        return 0;
    std::array<CastAtMeRowRules::Effect, 3> effects{};
    for (uint8 i = 0; i < effects.size(); ++i)
        if (info->Effects[i].Effect == SPELL_EFFECT_APPLY_AURA)
            effects[i] = {static_cast<uint32_t>(info->Effects[i].ApplyAuraName), info->Effects[i].MiscValue};
    return CastAtMeRowRules::StoppedSchools(effects);
}

// KC.25: the unit's current generic spell, prepared or on its way, as the cast-at-me atom reads it
CastAtMeRowRules::Cast CastOf(Unit* caster, Player* bot)
{
    CastAtMeRowRules::Cast facts;
    Spell* const cast = caster->GetCurrentSpell(CURRENT_GENERIC_SPELL);
    SpellInfo const* const info = cast ? cast->GetSpellInfo() : nullptr;
    if (!info)
        return facts;
    facts.casting = cast->getState() == SPELL_STATE_PREPARING || cast->getState() == SPELL_STATE_DELAYED;
    facts.atBot = cast->m_targets.GetUnitTargetGUID() == bot->GetGUID();
    facts.schools = static_cast<uint32_t>(info->GetSchoolMask());
    return facts;
}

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

static_assert(static_cast<uint8>(ExclusiveRowRules::StackRule::Default) == SPELL_GROUP_STACK_RULE_DEFAULT);
static_assert(static_cast<uint8>(ExclusiveRowRules::StackRule::Exclusive) == SPELL_GROUP_STACK_RULE_EXCLUSIVE);
static_assert(static_cast<uint8>(ExclusiveRowRules::StackRule::ExclusiveFromSameCaster) ==
              SPELL_GROUP_STACK_RULE_EXCLUSIVE_FROM_SAME_CASTER);
static_assert(static_cast<uint8>(ExclusiveRowRules::StackRule::ExclusiveSameEffect) ==
              SPELL_GROUP_STACK_RULE_EXCLUSIVE_SAME_EFFECT);
static_assert(static_cast<uint8>(ExclusiveRowRules::StackRule::ExclusiveHighest) ==
              SPELL_GROUP_STACK_RULE_EXCLUSIVE_HIGHEST);

// KC.21: the scope the core gives a spell's specific (SpellInfo::IsAuraExclusiveBySpecific(PerCaster)With)
ExclusiveRowRules::Scope ScopeOf(SpellInfo const* info)
{
    if (!info || info->GetSpellSpecific() == SPELL_SPECIFIC_NORMAL)
        return ExclusiveRowRules::Scope::None;
    if (info->IsAuraExclusiveBySpecificPerCasterWith(info))
        return ExclusiveRowRules::Scope::PerCaster;
    return info->IsAuraExclusiveBySpecificWith(info) ? ExclusiveRowRules::Scope::PerTarget
                                                     : ExclusiveRowRules::Scope::None;
}

// KC.21: the first ranks the core keeps exclusive (a spell_group or a specific with a scope), by lowercased name. Built
// once on first use (a thread-safe static) and read only at Resolve, so a row finds an effect the bot does not know
// (`improved scorch`, a family member it has not learned)
std::unordered_map<std::string, std::vector<uint32>> const& ExclusiveSpellsByName()
{
    static std::unordered_map<std::string, std::vector<uint32>> const index = []()
    {
        std::unordered_map<std::string, std::vector<uint32>> built;
        for (uint32 id = 1; id < sSpellMgr->GetSpellInfoStoreSize(); ++id)
        {
            SpellInfo const* const info = sSpellMgr->GetSpellInfo(id);
            if (!info || !info->SpellName[0] || !*info->SpellName[0] || info->GetFirstRankSpell() != info)
                continue;
            SpellSpellGroupMapBounds const groups = sSpellMgr->GetSpellSpellGroupMapBounds(id);
            if (groups.first == groups.second && ScopeOf(info) == ExclusiveRowRules::Scope::None)
                continue;
            std::string name(info->SpellName[0]);
            std::transform(name.begin(), name.end(), name.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            built[name].push_back(id);
        }
        return built;
    }();
    return index;
}

// KC.21: a row effect's facts: the chain the bot knows under the name, else the lowest first rank of the name
ExclusiveRowRules::SpellFacts FactsOf(AiObjectContext* context, std::string const& name)
{
    ExclusiveRowRules::SpellFacts facts;
    std::unordered_map<std::string, std::vector<uint32>> const& index = ExclusiveSpellsByName();
    auto const found = name.empty() ? index.end() : index.find(name);
    if (found == index.end())
        return facts;
    uint32 const known = context->GetValue<uint32>("spell id", name)->Get();
    uint32 const knownFirst = known ? sSpellMgr->GetFirstSpellInChain(known) : 0;
    facts.firstRank = found->second.front();
    for (uint32 const id : found->second)
        if (id == knownFirst)
            facts.firstRank = id;
    SpellInfo const* const info = sSpellMgr->GetSpellInfo(facts.firstRank);
    facts.specific = static_cast<uint32>(info->GetSpellSpecific());
    facts.scope = ScopeOf(info);
    return facts;
}

// KC.21 (b): the spells an effect shares a spell_group with a stack rule with, by first rank, nested groups included
// (GetSpellSpellGroupMapBounds lists a spell's outer groups too; the set is built here, never in a tick)
std::vector<ExclusiveRowRules::Sibling> SiblingsOf(uint32 firstRank)
{
    std::vector<ExclusiveRowRules::Sibling> siblings;
    if (!firstRank)
        return siblings;
    SpellSpellGroupMapBounds const groups = sSpellMgr->GetSpellSpellGroupMapBounds(firstRank);
    for (auto group = groups.first; group != groups.second; ++group)
    {
        SpellGroupStackRule const rule = sSpellMgr->GetSpellGroupStackRule(group->second);
        if (rule == SPELL_GROUP_STACK_RULE_DEFAULT || rule >= SPELL_GROUP_STACK_RULE_MAX)
            continue;
        std::set<uint32> spells;
        sSpellMgr->GetSetOfSpellsInSpellGroup(group->second, spells);
        for (uint32 const spell : spells)
            if (uint32 const first = sSpellMgr->GetFirstSpellInChain(spell); first != firstRank)
                siblings.push_back({first, static_cast<ExclusiveRowRules::StackRule>(rule)});
    }
    return siblings;
}

static_assert(static_cast<uint32>(MemberRowRules::PeriodicAura::PeriodicDamage) == SPELL_AURA_PERIODIC_DAMAGE);
static_assert(static_cast<uint32>(MemberRowRules::PeriodicAura::PeriodicHeal) == SPELL_AURA_PERIODIC_HEAL);
static_assert(static_cast<uint32>(MemberRowRules::PeriodicAura::ObsModHealth) == SPELL_AURA_OBS_MOD_HEALTH);
static_assert(static_cast<uint32>(MemberRowRules::PeriodicAura::ObsModPower) == SPELL_AURA_OBS_MOD_POWER);
static_assert(static_cast<uint32>(MemberRowRules::PeriodicAura::PeriodicTriggerSpell) ==
              SPELL_AURA_PERIODIC_TRIGGER_SPELL);
static_assert(static_cast<uint32>(MemberRowRules::PeriodicAura::PeriodicEnergize) == SPELL_AURA_PERIODIC_ENERGIZE);
static_assert(static_cast<uint32>(MemberRowRules::PeriodicAura::PeriodicLeech) == SPELL_AURA_PERIODIC_LEECH);
static_assert(static_cast<uint32>(MemberRowRules::PeriodicAura::PowerBurn) == SPELL_AURA_POWER_BURN);
static_assert(static_cast<uint32>(MemberRowRules::PeriodicAura::PeriodicManaLeech) == SPELL_AURA_PERIODIC_MANA_LEECH);
static_assert(static_cast<uint32>(MemberRowRules::PeriodicAura::PeriodicDummy) == SPELL_AURA_PERIODIC_DUMMY);
static_assert(static_cast<uint32>(MemberRowRules::PeriodicAura::PeriodicTriggerSpellWithValue) ==
              SPELL_AURA_PERIODIC_TRIGGER_SPELL_WITH_VALUE);

// KC.22: a spell's facts for the stack answer and the single-target clause, read when the bot's rank changes (the
// spell_group bounds are a map lookup; no set is built)
MemberRowRules::StackFacts StackFactsOf(uint32 id)
{
    MemberRowRules::StackFacts facts;
    SpellInfo const* const info = id ? sSpellMgr->GetSpellInfo(id) : nullptr;
    if (!info)
        return facts;
    facts.channeled = info->IsChanneled();
    facts.dotStacking = info->HasAttribute(SPELL_ATTR3_DOT_STACKING_RULE);
    facts.paladinAura = info->GetSpellSpecific() == SPELL_SPECIFIC_AURA;
    facts.perTarget = ScopeOf(info) == ExclusiveRowRules::Scope::PerTarget;
    facts.singleTarget = info->IsSingleTarget();
    for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        facts.effects[i] = {static_cast<uint32>(info->Effects[i].ApplyAuraName), info->Effects[i].IsTargetingArea()};
    SpellSpellGroupMapBounds const groups = sSpellMgr->GetSpellSpellGroupMapBounds(info->GetFirstRankSpell()->Id);
    for (auto group = groups.first; group != groups.second && !facts.exclusiveGroup; ++group)
    {
        SpellGroupStackRule const rule = sSpellMgr->GetSpellGroupStackRule(group->second);
        facts.exclusiveGroup =
            rule == SPELL_GROUP_STACK_RULE_EXCLUSIVE || rule == SPELL_GROUP_STACK_RULE_EXCLUSIVE_HIGHEST;
    }
    return facts;
}

// The effect a row's rule counts: its `.Effect`, else the spell its action casts
std::string RowEffectOf(AiObjectContext* context, spec::Row const& row)
{
    std::string cast;
    if (CastSpellAction* const action = dynamic_cast<CastSpellAction*>(context->GetAction(std::string(row.action))))
        cast = action->getSpell();
    return std::string(AttackerRowRules::RowEffect(row.effect, cast, row.action));
}

// The Renewal rule (CF.79, I-C4): due when the row's effect is missing on its subject, below the row's stack target or
// with at most the lead of the row's spell left (spec::RenewalDue). Party reads the member the old trigger picked, Pet
// the bot's pet (KC.19), Attacker the unit its action's own target value names, set at Resolve (KC.20, ActOn); the
// target's life time stays the action's (CF.18). KC.21 (b): a missing effect the unit's other effects exclude is not
// due. KC.22: Tank reads its action's own target value (the main tank, or against players the ward) and counts the
// bot's own effect where the spell stacks from two casters;
// a Party row of a single-target effect is due only while the bot's own is on no unit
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
        else if (subject == spec::Subject::Tank)
            unit = context->GetValue<Unit*>("main tank");
        else if (subject != spec::Subject::Self && subject != spec::Subject::Pet && subject != spec::Subject::Attacker)
            unit = context->GetValue<Unit*>("current target");
        // KC.22: a Tank row's count and a Party row's single-target clause read the effect's spell once per rank
        if (subject == spec::Subject::Tank || subject == spec::Subject::Party)
            stackSpell = context->GetValue<uint32>("spell id", effect);
    }

    // An Attacker row's unit (KC.20): the row action's own target value; without one the row is never due. A Tank row's
    // too (VR15): against players its protection goes to the member they go for
    void ActOn(Value<Unit*>* value) { unit = value; }

    bool IsBuffTrigger() override
    {
        return subject == spec::Subject::Self || subject == spec::Subject::Party || subject == spec::Subject::Pet ||
               subject == spec::Subject::Tank;
    }
    bool IsDebuffTrigger() override { return !IsBuffTrigger(); }

    // KC.21: the effect's facts, its spell_group siblings, the first ranks of the table's Renewal effects on the same
    // unit (the bot's own of these is a switch, never a blocker) and its spell id value (the amounts' rank), set at
    // Resolve; without a first rank nothing excludes the row
    void Exclude(ExclusiveRowRules::SpellFacts const& spellFacts, std::vector<ExclusiveRowRules::Sibling> siblingList,
                 std::vector<uint32> chainList, Value<uint32>* effectSpellId)
    {
        facts = spellFacts;
        siblings = std::move(siblingList);
        chains = std::move(chainList);
        effectId = effectSpellId;
    }

    // The unit the rule reads, alive and in the world; nullptr none. Reads the stack facts first (KC.22), so a family
    // member asked before its own check counts its effect right
    Unit* On() const
    {
        if (stackSpell)
            ReadStack();
        Unit* const on = subject == spec::Subject::Pet    ? bot->GetPet()
                         : unit                           ? unit->Get()
                         : subject == spec::Subject::Self ? bot
                                                          : nullptr;
        return on && on->IsAlive() && on->IsInWorld() ? on : nullptr;
    }

    // The effect as the rule counts it: the bot's own on a mine subject, anyone's otherwise
    Aura* Counted(Unit* on) const { return botAI->GetAura(effect, on, mine, false); }

    // KC.21 (a): another source's effect is on the unit and none of the bot's own (a row that counts anyone's)
    bool ProvidedByOther(Unit* on) const
    {
        if (mine)
            return false;
        Aura* const any = botAI->GetAura(effect, on, false, false);
        return any && any->GetCasterGUID() != bot->GetGUID() && !botAI->GetAura(effect, on, true, false);
    }

    // KC.21 (b): one pass over the unit's applied auras; the row's amounts are read only when a same-effect or highest
    // sibling is there (CalcValue with the bot's spell mods, at the stack target)
    bool Blocked(Unit* on) const
    {
        if (!facts.firstRank || (siblings.empty() && facts.scope == ExclusiveRowRules::Scope::None))
            return false;
        ObjectGuid const own = bot->GetGUID();
        bool amountsRead = false;
        ExclusiveRowRules::Amounts amounts{};
        for (auto const& [id, application] : on->GetAppliedAuras())
        {
            Aura const* const aura = application->GetBase();
            SpellInfo const* const info = aura->GetSpellInfo();
            if (info->IsPassive())
                continue;
            ExclusiveRowRules::Present const present{info->GetFirstRankSpell()->Id,
                                                     static_cast<uint32>(info->GetSpellSpecific()),
                                                     aura->GetCasterGUID() == own};
            ExclusiveRowRules::Block const block = ExclusiveRowRules::BlockedBy(facts, siblings.data(), siblings.size(),
                                                                                chains.data(), chains.size(), present);
            if (block == ExclusiveRowRules::Block::Yes)
                return true;
            if (block != ExclusiveRowRules::Block::IfCovered)
                continue;
            if (!amountsRead)
            {
                amounts = RowAmounts(on);
                amountsRead = true;
            }
            ExclusiveRowRules::Amounts theirs{};
            for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
                if (AuraEffect const* const effectOf = aura->GetEffect(i))
                    theirs[i] = {static_cast<uint32>(effectOf->GetAuraType()), effectOf->GetAmount()};
            if (ExclusiveRowRules::Covered(amounts, theirs))
                return true;
        }
        return false;
    }

    bool IsActive() override
    {
        Unit* const on = On();
        if (!on)
            return false;
        if (!MemberRowRules::SingleCastFree(subject, singleTarget, singleTarget && OwnSingleCastOut()))
            return false;
        if (subject == spec::Subject::Party && ai::buff::ShouldDeferPartyBuffEvaluationForRecentLogin(bot, on, effect))
            return false;

        spec::EffectState state;
        if (Aura* const aura = Counted(on))
        {
            state.present = true;
            state.stacks = aura->GetStackAmount();
            state.leftMs = aura->GetMaxDuration() > 0 ? aura->GetDuration() : -1;
        }
        else if (Blocked(on))
            return false;
        // the lead is read only where it decides: the effect at its stack target, with a duration
        uint32 const leadMs = !state.present || state.stacks < stackTarget || state.leftMs < 0
                                  ? 0
                                  : ai::buff::RenewalLeadMs(bot, spellId->Get());
        if (subject == spec::Subject::Pet)
            return PetRowRules::RenewalDue(true, state, stackTarget, leadMs);  // the pet is out here
        return spec::RenewalDue(state, stackTarget, leadMs);
    }

private:
    // KC.22: whose effect a Tank row counts and whether the effect is single-target, read when the bot's rank of the
    // effect changes (one value read per check)
    void ReadStack() const
    {
        uint32 const id = stackSpell->Get();
        if (id == stackId)
            return;
        stackId = id;
        MemberRowRules::StackFacts const facts = StackFactsOf(id);
        mine = MemberRowRules::CountsOwn(subject, facts);
        singleTarget = facts.singleTarget;
        stackFirst = id ? sSpellMgr->GetFirstSpellInChain(id) : 0;
    }

    // The bot's own effect of the row's chain is on some unit: the bot's single-cast auras (a handful)
    bool OwnSingleCastOut() const
    {
        for (Aura const* const aura : bot->GetSingleCastAuras())
            if (aura->GetSpellInfo()->GetFirstRankSpell()->Id == stackFirst)
                return true;
        return false;
    }

    // The row's amounts: the bot's rank of the effect's chain where it knows one, else the first rank
    ExclusiveRowRules::Amounts RowAmounts(Unit* on) const
    {
        ExclusiveRowRules::Amounts amounts{};
        uint32 id = effectId ? effectId->Get() : 0;
        if (!id || sSpellMgr->GetFirstSpellInChain(id) != facts.firstRank)
            id = facts.firstRank;
        SpellInfo const* const info = sSpellMgr->GetSpellInfo(id);
        if (!info)
            return amounts;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
            if (info->Effects[i].IsAura())
                amounts[i] = {static_cast<uint32>(info->Effects[i].ApplyAuraName),
                              bot->CalculateSpellDamage(on, info, i) * static_cast<int32>(stackTarget)};
        return amounts;
    }

    std::string effect;
    spec::Subject subject;
    uint32 stackTarget;
    mutable bool mine;
    Value<uint32>* spellId = nullptr;
    Value<Unit*>* unit = nullptr;
    // KC.22: the effect's spell id value (Tank and Party rows), the rank last read, its first rank, single-target
    Value<uint32>* stackSpell = nullptr;
    mutable uint32 stackId = 0;
    mutable uint32 stackFirst = 0;
    mutable bool singleTarget = false;
    ExclusiveRowRules::SpellFacts facts;
    std::vector<ExclusiveRowRules::Sibling> siblings;
    std::vector<uint32> chains;
    Value<uint32>* effectId = nullptr;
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
    TauntTrigger(PlayerbotAI* botAI, std::string const& spell) : LoseAggroTrigger(botAI)
    {
        spellId = botAI->GetAiObjectContext()->GetValue<uint32>("spell id", spell);
    }

    bool IsActive() override
    {
        if (!LoseAggroTrigger::IsActive())
            return false;
        Unit* const target = context->GetValue<Unit*>("current target")->Get();
        if (!target)
            return true;
        // A spell that only taunts needs somebody to take the enemy off (class combat KE3b)
        Unit* const victim =
            target->CanHaveThreatList() ? target->GetThreatMgr().GetCurrentVictim() : target->GetVictim();
        if (!victim && OnlyTaunts(spellId->Get()))
            return false;
        GroupClaims::Key const key = GroupClaims::UnitKey(GroupClaims::Kind::Taunt, target->GetGUID().GetRawValue());
        return !GroupClaims::SeenKey(botAI, key);
    }

private:
    static bool OnlyTaunts(uint32 id)
    {
        SpellInfo const* const info = sSpellMgr->GetSpellInfo(id);
        if (!info)
            return false;
        std::array<TankTargetRules::SpellEffect, MAX_SPELL_EFFECTS> effects;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
            effects[i] = {info->Effects[i].Effect, static_cast<uint32>(info->Effects[i].ApplyAuraName)};
        return TankTargetRules::OnlyTaunts(id, effects);
    }

    Value<uint32>* spellId;
};

AreaRules::Point PointOf(WorldObject const* object)
{
    return {object->GetPositionX(), object->GetPositionY(), object->GetPositionZ()};
}

// An Aoe row's rule (CF14a, CF.126, I-FP10): the fight's enemies in the spell's own shape at the row's centre, at least
// the row's count (less the strategies' area exclusions), with no unit under a control damage breaks while the fight
// has a free enemy in the shape (AreaRules); idle creatures are the cast gate's (KD.7). One pass over `attackers` per
// check; the shape read once per spell id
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
        groupDps = context->GetValue<float>("estimated group dps");
    }

    bool IsActive() override
    {
        uint32 const id = spellId->Get();
        if (!id || !Due(id))
            return false;
        // The action reads it instead of asking its present target (CastSpellAction::AreaCounted)
        if (asksNoTarget)
            counted->Set(getMSTime());
        return true;
    }

private:
    bool Due(uint32 id)
    {
        if (id != shapeId)
        {
            shapeId = id;
            SpellInfo const* const info = sSpellMgr->GetSpellInfo(id);
            shape = AreaShapeOf(bot, info);
            taunt = info && info->HasAura(SPELL_AURA_MOD_TAUNT);
            asksNoTarget = info && AreaRules::RowAsksNoTarget(centre == spec::Centre::Self, shape.kind,
                                                              info->HasEffect(SPELL_EFFECT_APPLY_AURA),
                                                              info->RecoveryTime || info->CategoryRecoveryTime);
            counted = asksNoTarget ? static_cast<ManualSetValue<uint32>*>(botAI->GetAiObjectContext()->GetValue<uint32>(
                                         "area counted", static_cast<int32>(id)))
                                   : nullptr;
            channelS = info && info->IsChanneled() && info->GetDuration() > 0
                           ? static_cast<float>(info->GetDuration()) / IN_MILLISECONDS
                           : 0.0f;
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
        exclusions = GatherStrategyTargetExclusions(botAI, TargetValueExclusionType::Aoe);
        AreaRules::Tally tally;
        // A channel's pack (class-combat-3 KE1b): the counted enemies' health, and whether a player is among them
        float packHealth = 0.0f;
        bool player = false;
        for (ObjectGuid const guid : enemies)
        {
            Unit* const unit = botAI->GetUnit(guid);
            if (!unit || !unit->IsAlive())
                continue;
            bool const in = AreaRules::Contains(area, PointOf(unit), unit->GetObjectSize(), unit->GetBoundaryRadius());
            // A taunt's row counts the lost enemies alone (class combat KE3b)
            TankTargetRules::Victim const victim =
                in && taunt ? TankVictimOf(bot, unit) : TankTargetRules::Victim::None;
            bool const excluded = in && (exclusions.count(guid) || TankTargetRules::Uncounted(taunt, victim));
            AreaRules::AddEnemy(tally, in, excluded, in && CombatTarget::BreakableControl(botAI, unit));
            if (channelS > 0.0f && in && !excluded)
            {
                packHealth += static_cast<float>(unit->GetHealth());
                player = player || unit->IsCharmedOwnedByPlayerOrPlayer();
            }
        }
        if (!AreaRules::Live(shape, tally, count, tally.controlled && AttackersValue::FreeEnemy(botAI)))
            return false;
        return channelS <= 0.0f || LifeRules::ChannelWorth(packHealth, groupDps->Get(), channelS, player);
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
    Value<ObjectGuid>* ground = nullptr;
    Value<float>* groupDps = nullptr;
    uint32 shapeId = 0;
    AreaRules::Shape shape;
    float channelS = 0.0f;  // the spell's channel time, 0 for no channel
    bool taunt = false;     // the spell has a taunt aura
    // The action then asks its present target nothing (RowAsksNoTarget): the row notes when it counted
    bool asksNoTarget = false;
    ManualSetValue<uint32>* counted = nullptr;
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

    // Another Defensive or self-heal row of the table with its tool and spell (VR3)
    struct Sibling
    {
        SpecRowTrigger* row = nullptr;
        AnswerRules::Tool tool;
        uint32 spellId = 0;
    };

    // From SpecRowTrigger::Resolve, which sees the whole table: this row's size and the other big rows' spells; its
    // tool, its own spell and the rows of an earlier step of answers (VR3)
    void Hold(bool isBig, std::vector<uint32> others, AnswerRules::Tool const& rowTool, uint32 rowSpell,
              std::vector<Sibling> before)
    {
        spellId = rowSpell;
        big = isBig;
        otherBig = std::move(others);
        tool = rowTool;
        earlier = std::move(before);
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
        if (Live::FightsPlayers(bot))
            return DueAgainstPlayers(facts, fight.burstS);
        return DefensiveRules::Due(facts, big, [this]() { return OtherBigRuns(); });
    }

private:
    // PvP survival (VR3): the tool must fit the damage; a strong protection of anybody's counts as another big one that
    // runs; early in a match a big one waits for the critical tier or a burst that kills as fast; and a row gives way
    // to an earlier step's (a hold, a short cooldown) that is due, enough and not held back. A small one also answers
    // a burst the enemy shows (pvp-2 VZ10)
    bool DueAgainstPlayers(DefensiveRules::Facts facts, float burstS)
    {
        // a test's careful side answers earlier (Tune.h def.hp)
        float const early = Tune::Value(botAI, Tune::Key::DefHp, 0.0f);
        facts.linePct = std::max(facts.linePct, early);
        if (AnswerRules::SAVE_ON && early == 0.0f && burstS > DefensiveRules::TierSeconds(spec::HealthTier::Critical) &&
            Survival::Saves(bot, tool))
        {
            facts.tier = spec::HealthTier::Critical;
            facts.linePct = TierLinePct(facts.tier);
        }
        EnemyPicture::ShownBurst* const burst = OpenBurst();
        facts.lesser = tool.lesser;
        facts.shownBurst = burst != nullptr;
        DefensiveRules::Reason const reason = DefensiveRules::Reached(facts);
        if (reason == DefensiveRules::Reason::None)
            return false;
        float physicalShare = Survival::PhysicalShare(botAI, bot);
        // a burst not yet felt: what its owner hurts with
        if (reason == DefensiveRules::Reason::Shown && burst->hurts == EnemyPictureRules::PHYSICAL)
            physicalShare = 1.0f;
        else if (reason == DefensiveRules::Reason::Shown && burst->hurts == EnemyPictureRules::MAGIC)
            physicalShare = 0.0f;
        if (!AnswerRules::Fits(tool, physicalShare))
            return false;
        if (!DefensiveRules::Due(
                facts, big, [this, physicalShare]()
                { return OtherBigRuns() || Survival::Protected(bot, physicalShare) >= AnswerRules::STRONG_SHARE; }))
            return false;
        auto const take = [this, reason, burst]()
        {
            if (reason == DefensiveRules::Reason::Shown)
                burst->answeredBy = spellId;
            return true;
        };
        if (!AnswerRules::ORDER_ON)
            return take();
        for (Sibling const& other : earlier)
            if (Survival::Ready(bot, other.spellId) &&
                AnswerRules::Enough(Survival::LiveAfter(botAI, other.spellId, other.tool, physicalShare),
                                    AnswerRules::PUSH_SECONDS) &&
                !Survival::HeldBack(bot, other.spellId) && other.row->Live())
                return false;
        return take();
    }

    // pvp-2 VZ10: the burst an enemy shows on the bot, when it is open to this row's small tool, the tool can be
    // pressed and the bot thinks of it: one draw for each shown burst, by its Foresight [E]. Arenas only
    EnemyPicture::ShownBurst* OpenBurst()
    {
        constexpr uint8 AT_SKILL_1 = 40;
        constexpr uint8 AT_SKILL_99 = 98;
        constexpr char const* KEY = "answers a shown burst";
        if (!tool.lesser || !spellId || !bot->InArena() || !Tune::Value(botAI, Tune::Key::DefSees, true))
            return nullptr;
        EnemyPicture::ShownBurst& burst = EnemyPicture::BurstOn(botAI);
        if (!burst.enemy || !DefensiveRules::AnswersShown(burst.answeredBy, spellId))
            return nullptr;
        BotSkill const& skill = botAI->GetBotSkill();
        uint8 const chance = SkillUseChance(AT_SKILL_1, AT_SKILL_99, skill.GetAttribute(BotAttribute::Foresight),
                                            sPlayerbotAIConfig.SkillGate.CurveExponent);
        if (!SkillAnswer(skill.Full(), true, chance, bot->GetGUID().GetCounter(), ChoiceKey(KEY),
                         SplitMix64(burst.enemy.GetRawValue() ^ (static_cast<uint64>(burst.atMs) << 24))) ||
            !Survival::Ready(bot, spellId) || Survival::HeldBack(bot, spellId))
            return nullptr;
        return &burst;
    }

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
    AnswerRules::Tool tool;
    uint32 spellId = 0;
    std::vector<Sibling> earlier;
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
        bool const cools = id && bot->GetSpellHistory()->HasCooldown(id);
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

// KC.24, VR6: a Heal row of scope Protect is due while the protect pick names a unit for its tool, the one its action
// casts on
class ProtectRowTrigger : public Trigger
{
public:
    ProtectRowTrigger(PlayerbotAI* botAI, std::string const& spell)
        : Trigger(botAI, "protect row"),
          mate(botAI->GetAiObjectContext()->GetValue<Unit*>("party member to protect", spell))
    {
    }

    bool IsActive() override { return mate->Get() != nullptr; }

private:
    Value<Unit*>* mate;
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
    // spell: the tool's, whose cooldown tells what it costs to spend (VR5)
    FreeRowTrigger(PlayerbotAI* botAI, uint64 rowFrees, bool rowAwayOnly, std::string const& spell)
        : Trigger(botAI, "free row"),
          frees(rowFrees),
          awayOnly(rowAwayOnly),
          spellId(botAI->GetAiObjectContext()->GetValue<uint32>("spell id", spell))
    {
    }

    bool IsActive() override
    {
        // O(1) first: the aura lists are walked only while the bot is held
        bool const held = bot->HasUnitState(UNIT_STATE_CONTROLLED) || bot->HasAuraType(SPELL_AURA_MOD_ROOT) ||
                          bot->HasAuraType(SPELL_AURA_MOD_DECREASE_SPEED);
        if (Live::FightsPlayers(bot))
        {
            if (!held && !bot->HasAuraType(SPELL_AURA_MOD_SILENCE) && !bot->HasAuraType(SPELL_AURA_MOD_PACIFY) &&
                !bot->HasAuraType(SPELL_AURA_MOD_PACIFY_SILENCE))
                return false;
            uint32 const id = spellId->Get();
            // no spell of the bot's: the PvP trinket, which has to be worn and ready
            bool const ready =
                id ? !bot->GetSpellHistory()->HasCooldown(id) : CcTrinketReady(bot, botAI->GetTactics().GetCcState());
            return ready && Survival::BreaksFree(botAI, frees, id ? CooldownOf(id) : TRINKET_COOLDOWN_MS, awayOnly);
        }
        if (awayOnly || !held || !spellId->Get())
            return false;  // the worn PvP trinket is for players only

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
    static constexpr uint32 TRINKET_COOLDOWN_MS = 120000;

    static uint32 CooldownOf(uint32 id)
    {
        SpellInfo const* const info = sSpellMgr->GetSpellInfo(id);
        return info ? std::max(info->RecoveryTime, info->CategoryRecoveryTime) : 0;
    }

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
    bool awayOnly;
    Value<uint32>* spellId;
};
}  // namespace

namespace KindRule
{
std::unique_ptr<Trigger> Area(PlayerbotAI* botAI, std::string const& spell, spec::Centre centre, uint32 count)
{
    return std::make_unique<AreaRowTrigger>(botAI, spell, centre, count);
}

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
            owned(new TauntTrigger(botAI, spell));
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
                owned(new FreeRowTrigger(botAI, row.frees, row.awayOnly, spell));  // the freeing rule (CF.191)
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
            else if (row.scope == spec::HealScope::Protect)
                rule.owned.reset(new ProtectRowTrigger(botAI, spell));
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
            // the hold (CF.162): due while its pick, `cc target` for the row's spell, has a unit; the relieve use
            // (KC.23): due while `relieve target` for the row's spell has a unit
            if (RelieveRowRules::RuleOf(row) == RelieveRowRules::ControlRule::RelieveTarget)
                owned(new RelieveTargetTrigger(botAI, spell));
            else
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
    strategy = found;
    row = &found->Table().rows[index];
    considers = OverlookRowRules::OfRow(*row);
    AiObjectContext* const context = botAI->GetAiObjectContext();

    Action* const action = context->GetAction(std::string(row->action));
    rowAction = action;
    std::string castSpell;
    if (CastSpellAction* const cast = dynamic_cast<CastSpellAction*>(action))
        castSpell = cast->getSpell();
    considersSpell = considers != Overlook::Kind::None && !castSpell.empty()
                         ? context->GetValue<uint32>("spell id", castSpell)
                         : nullptr;
    std::string const spell(AttackerRowRules::RowEffect(row->effect, castSpell, row->action));
    rule = KindRule::Make(botAI, *row, spell, castSpell);
    // KC.20: an Attacker row's unit is its action's own target value, read once here (the value caches per tick)
    if (RenewalTrigger* const renewal = dynamic_cast<RenewalTrigger*>(rule.owned.get());
        renewal && action && row->subject == spec::Subject::Attacker)
        renewal->ActOn(AttackerRowRules::UnitValue(
            action->GetTargetValue(), [&]() { return context->GetValue<Unit*>("attacker without aura", spell); }));
    if (RenewalTrigger* const renewal = dynamic_cast<RenewalTrigger*>(rule.owned.get());
        renewal && row->subject == spec::Subject::Tank && dynamic_cast<BuffOnMainTankAction*>(action))
        renewal->ActOn(action->GetTargetValue());
    // KC.21: the effect's exclusive facts and siblings, the table's Renewal effects on the same unit and the row's
    // family among them (the earlier members asked through their own row objects, as the relieve rows are)
    familyBefore.clear();
    familySize = 0;
    renewalRule = nullptr;
    eligibleKnown = false;
    if (RenewalTrigger* const renewal = dynamic_cast<RenewalTrigger*>(rule.owned.get());
        renewal && ExclusiveRowRules::Applies(*row))
    {
        ExclusiveRowRules::SpellFacts const facts = FactsOf(context, spell);
        std::vector<uint32> chains;
        for (size_t i = 0; i < found->Table().count; ++i)
        {
            spec::Row const& other = found->Table().rows[i];
            if (other.kind != spec::Kind::Renewal || !ExclusiveRowRules::SameUnit(row->subject, other.subject))
                continue;
            ExclusiveRowRules::SpellFacts const otherFacts =
                i == index ? facts : FactsOf(context, RowEffectOf(context, other));
            if (otherFacts.firstRank)
                chains.push_back(otherFacts.firstRank);
            if (!ExclusiveRowRules::SameFamily(*row, facts, other, otherFacts))
                continue;
            ++familySize;
            std::string const name = std::string(spec::ROW_TRIGGER) + "::" + spec::RowQualifier(strategyName, i);
            if (SpecRowTrigger* const member =
                    i < index ? dynamic_cast<SpecRowTrigger*>(context->GetTrigger(name)) : nullptr)
                familyBefore.push_back(member);
        }
        renewal->Exclude(facts, SiblingsOf(facts.firstRank), std::move(chains),
                         facts.firstRank ? context->GetValue<uint32>("spell id", spell) : nullptr);
        renewalRule = renewal;
    }
    // CF.318: a relieve row's tool that is also an Interrupt row's spell of this table is kept for a caster's cast
    RelieveTargetTrigger* const relieve = dynamic_cast<RelieveTargetTrigger*>(rule.owned.get());
    if (RelieveTargetValue* const pick =
            relieve ? dynamic_cast<RelieveTargetValue*>(relieve->GetTargetValue()) : nullptr)
    {
        uint32 const ownId = castSpell.empty() ? 0 : context->GetValue<uint32>("spell id", castSpell)->Get();
        pick->KeepForCasts(RelieveRowRules::KeptForCasts(found->Table().rows, found->Table().count, ownId,
                                                         [context](spec::Row const& other)
                                                         { return SpellIdOf(context, other.action); }));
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
        // VR3: the rows of an earlier step, asked through their own row object; big is the row's here too
        bool const big = row->kind == spec::Kind::Defensive && BigSpell(ownId);
        AnswerRules::Tool tool = Survival::ToolOf(ownId);
        tool.big = tool.big || big;
        std::vector<DefensiveRowTrigger::Sibling> earlier;
        for (size_t i = 0; i < found->Table().count; ++i)
        {
            spec::Row const& other = found->Table().rows[i];
            if (i == index || !other.instead.empty() ||
                (other.kind != spec::Kind::Defensive &&
                 !(other.kind == spec::Kind::Heal && other.scope == spec::HealScope::Self)))
                continue;
            uint32 const id = SpellIdOf(context, other.action);
            AnswerRules::Tool otherTool = Survival::ToolOf(id);
            otherTool.big = otherTool.big || (other.kind == spec::Kind::Defensive && BigSpell(id));
            if (!id || id == ownId || AnswerRules::StepOf(otherTool) >= AnswerRules::StepOf(tool))
                continue;
            std::string const name = std::string(spec::ROW_TRIGGER) + "::" + spec::RowQualifier(strategyName, i);
            if (SpecRowTrigger* const sibling = dynamic_cast<SpecRowTrigger*>(context->GetTrigger(name)))
                earlier.push_back({sibling, otherTool, id});
        }
        defensive->Hold(big, std::move(others), tool, ownId, std::move(earlier));
    }
    if (CooldownRowTrigger* const cooldown = dynamic_cast<CooldownRowTrigger*>(rule.owned.get()))
    {
        uint32 const ownId = castSpell.empty() ? 0 : context->GetValue<uint32>("spell id", castSpell)->Get();
        // CF.203: big by the measure's test; a short spell keeps no rule and is used when ready
        auto const big = [](uint32 id) { return CombatRecord::BigCooldown(sSpellMgr->GetSpellInfo(id)); };
        if (ResolveRules::KeepsCooldown(ownId, big))
            cooldown->Hold(ownId);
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
        // The table's relieve rows (CF.153, KC.23), asked through their own row object
        for (size_t i = 0; i < found->Table().count; ++i)
        {
            if (!RelieveRowRules::IsRelieveRow(found->Table().rows[i]))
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

    castAtMeSpell = nullptr;
    castAtMeId = 0;
    castAtMeSchools = 0;
    for (uint8 t = 0; t < row->whenCount; ++t)
    {
        spec::Term const& term = row->when[t];
        // KC.25: the stop schools follow the rank the bot knows
        if (term.atom == spec::Atom::CastAtMe && !castSpell.empty())
            castAtMeSpell = context->GetValue<uint32>("spell id", castSpell);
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
    if (overlooked && rowAction)
        botAI->GetBotSkill().NoteUnseen(considers, rowAction);

    if (!(live || overlooked) || !TestConstraints::CombatTraced(botAI->testConstraints))
        return live;

    if (live)
        strategy->CountLive(index);
    else
    {
        strategy->CountOverlooked(index);
        CombatTrace::Overlooked(botAI, std::string(row->action), getMSTime());
    }
    return live;
}

bool SpecRowTrigger::Resolved()
{
    uint32 const build = botAI->GetCombatEngineBuild();
    auto const standing = [this]() -> uint32
    {
        if (!strategy)
            return 0;
        strategy->StandingAt(index, getMSTime());  // refreshes when due
        return strategy->StandingVersion();
    };
    if (ResolveRules::Due(seen, build, standing))
    {
        Resolve();
        seen = {build, standing(), true};
    }
    return strategy != nullptr;
}

bool SpecRowTrigger::Due(uint32 now)
{
    // a control's rule asks the cast test at its pick (CcTargetValue)
    CastSourceScope const castSource(botAI, displayName);
    return spec::IsLive(
        *row, strategy->StandingAt(index, now), [this, now]() { return RuleHolds(now); },
        [this, now](spec::Term const& term) { return TermHolds(term, now); });
}

bool SpecRowTrigger::Overlooks(bool due)
{
    if (considers == Overlook::Kind::None)
        return false;

    BotSkill& skill = botAI->GetBotSkill();
    // A rule can hold while the spell cools: nothing has come up then. Read only where the answer is used
    bool const up = due && skill.CanOverlook(considers) &&
                    !(considersSpell && bot->GetSpellHistory()->HasCooldown(considersSpell->Get()));
    return skill.Overlooks(considers, occasion, up, row->action, static_cast<uint32>(index));
}

bool SpecRowTrigger::Live()
{
    overlooked = false;
    if (!Resolved())
        return false;

    bool const due = Due(getMSTime());
    overlooked = Overlooks(due) && due;
    return due && !overlooked;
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
    // KC.21 (a): only the family's choice can be due
    if (due && familySize && !FamilyTurn(now))
        return false;
    // A heal's yield (CF.153) and a dispel's (CF.278), asked only once the row is due
    // CF.290: another bot's claim is read in every check, after the cached answer and before the yields
    return due && !(claimRead && claimRead->Claimed()) &&
           (gate != spec::Gate::HealYield || spec::GateOpen(gate, false, false, HealYields())) && !DispelYields();
}

// KC.21 (a): an earlier member that is eligible takes the turn; in a family of two or more an effect another source
// provides passes it on. The row's own standing and terms are Live's, its own block its renewal rule's
bool SpecRowTrigger::FamilyTurn(uint32 now)
{
    if (!ExclusiveRowRules::IsChoice(familyBefore.size(),
                                     [this, now](size_t i) { return familyBefore[i]->FamilyEligible(now); }))
        return false;
    RenewalTrigger* const renewal = static_cast<RenewalTrigger*>(renewalRule);
    Unit* const on = renewal->On();
    return on && !ExclusiveRowRules::PassesOn(familySize, renewal->ProvidedByOther(on));
}

// KC.21 (a): a member asks nothing of other members, so the asking ends; the answer holds for one time stamp (a family
// of n rows asks at most n - 1 members per row and stamp)
// It keeps its turn while the bot overlooks it: its family is of one kind (selftest overlook), so no other member is
// seen either
bool SpecRowTrigger::FamilyEligible(uint32 now)
{
    if (!Resolved() || !renewalRule)
        return false;
    if (eligibleKnown && eligibleAt == now)
        return eligible;
    RenewalTrigger* const renewal = static_cast<RenewalTrigger*>(renewalRule);
    ExclusiveRowRules::Member member;
    member.standing = strategy->StandingAt(index, now) == spec::Standing::Known;
    member.termsHold = member.standing;
    for (uint8 t = 0; member.termsHold && t < row->whenCount; ++t)
        member.termsHold = TermHolds(row->when[t], now);
    Unit* const on = member.termsHold ? renewal->On() : nullptr;
    if (on)
    {
        member.blocked = !renewal->Counted(on) && renewal->Blocked(on);
        member.providedByOther = renewal->ProvidedByOther(on);
    }
    eligible = on && ExclusiveRowRules::Eligible(member, familySize);
    eligibleAt = now;
    eligibleKnown = true;
    return eligible;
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
// table is live in this update and the patient can wait (CF.270: the pick's effective tier), or the bot heals itself
// and a live stun holds its own attacker (OwnStunFirst). The relieve rows are asked last, only when the answer turns on
// them, through Live (no trace count); their pick is one per update, so asking again is free
bool SpecRowTrigger::HealYields()
{
    if (relieveRows.empty() || !healSpellId || !patient)
        return false;
    SpellInfo const* const info = sSpellMgr->GetSpellInfo(healSpellId->Get());
    if (!info)
        return false;
    bool const longHeal = ControlRules::IsLongHeal(info->CalcCastTime(bot), info->IsChanneled());
    if (!longHeal)
        return false;
    patient->Get();
    bool const canWait = HealRules::CanWait(patient->Facts());
    bool const selfHeal = row->scope == spec::HealScope::Self;
    bool const aboveCritical = bot->GetHealthPct() > static_cast<float>(sPlayerbotAIConfig.CriticalHealth);
    // Without the own stun only a patient who can wait keeps the relieve rows in question
    if (!canWait && !ControlRules::OwnStunFirst(bot->GetLevel(), selfHeal, true, aboveCritical))
        return false;
    for (SpecRowTrigger* const relieve : relieveRows)
    {
        if (!relieve->Live())
            continue;
        bool const ownStun =
            ControlRules::OwnStunFirst(bot->GetLevel(), selfHeal, relieve->StunsAtBot(), aboveCritical);
        if (ControlRules::HealYields(longHeal, true, canWait, ownStun))
            return true;
    }
    return false;
}

// The row is a relieve row whose pick is a stun at an attacker of the bot
bool SpecRowTrigger::StunsAtBot()
{
    RelieveTargetTrigger* const relieve = dynamic_cast<RelieveTargetTrigger*>(rule.owned.get());
    RelieveTargetValue* const pick = relieve ? dynamic_cast<RelieveTargetValue*>(relieve->GetTargetValue()) : nullptr;
    if (!pick)
        return false;
    pick->Get();
    return pick->StunsAtBot();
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
        case spec::Atom::Unattacked:
            return spec::AttackerTermHolds(term, attackers->Get());
        case spec::Atom::TargetUnheld:
        {
            Unit* const target = currentTarget->Get();
            return spec::UnheldTermHolds(target != nullptr, target && target->isFrozen(),
                                         target && target->HasRootAura());
        }
        case spec::Atom::TargetIsPlayer:
        case spec::Atom::TargetIsCreature:
        case spec::Atom::TargetStyle:
        case spec::Atom::TargetReady:
        case spec::Atom::TargetSpent:
        case spec::Atom::TargetSheds:
        {
            Unit* const target = currentTarget->Get();
            return spec::PictureTermHolds(
                term, target != nullptr, target && target->IsPlayer(),
                [this, target]() { return EnemyPicture::StyleOf(botAI, target); },
                [this, target]() { return EnemyPicture::KindsOf(botAI, target); },
                [this, target]() { return EnemyPicture::Sheds(botAI, target); });
        }
        case spec::Atom::EnemyReady:
            return (EnemyPicture::Around(botAI).ready & term.number) != 0;
        case spec::Atom::NoEnemyReady:
        {
            EnemyPicture::Crowd const crowd = EnemyPicture::Around(botAI);
            return crowd.may != 0 && (crowd.ready & term.number) == 0;
        }
        case spec::Atom::FearableOnMe:
            return (EnemyPicture::Around(botAI).fearableOnMe & term.number) != 0;
        case spec::Atom::TargetToSnare:
            return EnemyPicture::ToSnare(botAI, currentTarget->Get());
        case spec::Atom::TargetToCatch:
            return EnemyPicture::ToCatch(botAI, currentTarget->Get());
        case spec::Atom::TargetToDrain:
            return EnemyPicture::ToDrain(botAI, currentTarget->Get());
        case spec::Atom::TargetToWeaken:
            return EnemyPicture::ToWeaken(botAI, currentTarget->Get());
        case spec::Atom::TargetCasts:
            return EnemyPicture::LivesByCasts(botAI, currentTarget->Get());
        case spec::Atom::Solo:
            return !bot->GetGroup();
        case spec::Atom::Grouped:
            return bot->GetGroup() != nullptr;
        case spec::Atom::CastAtMe:
        {
            Unit* const target = currentTarget->Get();
            if (!target || !castAtMeSpell)
                return false;
            if (uint32 const id = castAtMeSpell->Get(); id != castAtMeId)
            {
                castAtMeId = id;
                castAtMeSchools = StoppedSchoolsOf(id);
            }
            return CastAtMeRowRules::Holds(castAtMeSchools, CastOf(target, bot));
        }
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
