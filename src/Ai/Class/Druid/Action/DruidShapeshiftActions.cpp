/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "DruidShapeshiftActions.h"

#include "Awareness.h"
#include "NaturalTurn.h"
#include "PartyMemberToHeal.h"
#include "Playerbots.h"
#include "PvpTriggers.h"
#include "ReshiftRules.h"
#include "Spell.h"
#include "SpellAuraEffects.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Steering.h"

namespace
{
// The spell when the bot's form forbids it, else null (no form, an unknown spell, or the game's own test passes)
SpellInfo const* ForbiddenInForm(PlayerbotAI* botAI, std::string const& spell)
{
    ShapeshiftForm const form = botAI->GetBot()->GetShapeshiftForm();
    if (form == FORM_NONE)
        return nullptr;

    uint32 const spellId = botAI->GetAiObjectContext()->GetValue<uint32>("spell id", spell)->Get();
    SpellInfo const* const info = sSpellMgr->GetSpellInfo(spellId);
    if (!info || info->CheckShapeshift(form) == SPELL_CAST_OK)
        return nullptr;

    return info;
}

// Whether the spell's cast at the target (null: the bot itself) would be refused now, out of the form. First what
// PlayerbotAI::CastSpell lets wait: the bot walks, walks first or its stance waits and a move breaks the cast, or it
// turns to the target first (only a standing bot under the natural facing turns, else it snaps round and casts). Then
// the core's own test without the form: CanCastSpell cannot tell, since the core answers "wrong form" before it reads
// the range. A heal its patient does not need is refused too: the bot would stop it as it starts (CF.269)
bool CastRefused(PlayerbotAI* botAI, SpellInfo const* info, Unit* target)
{
    Player* const bot = botAI->GetBot();
    if ((bot->isMoving() || Steering::FightWalkFirst(botAI) || Steering::StandWaits(botAI, info)) &&
        Steering::MoveBreaks(info, info->CalcCastTime(bot)))
        return true;

    if (target && target != bot && (info->FacingCasterFlags & SPELL_FACING_FLAG_INFRONT) &&
        !bot->HasInArc(CAST_ANGLE_IN_FRONT, target) && !bot->isMoving() && NaturalFacingHere(botAI, getMSTime()))
        return true;

    // The power is the cast gate's question (CanCastSpell has asked it); CheckPower would use up a buff's charge
    std::unique_ptr<Spell> const spell = std::make_unique<Spell>(
        bot, info, TriggerCastFlags(TRIGGERED_IGNORE_SHAPESHIFT | TRIGGERED_IGNORE_POWER_AND_REAGENT_COST));
    spell->m_targets.SetUnitTarget(target ? target : bot);
    switch (spell->CheckCast(true))
    {
        case SPELL_CAST_OK:
        // CastSpell stands up and turns by itself
        case SPELL_FAILED_NOT_STANDING:
        case SPELL_FAILED_NOT_INFRONT:
        case SPELL_FAILED_UNIT_NOT_INFRONT:
            break;
        default:
            return true;
    }
    Unit* const patient = PartyMemberToHeal::WatchedPatient(spell.get());
    return patient && PartyMemberToHeal::HealNotNeeded(botAI, spell.get(), patient);
}
}  // namespace

std::vector<NextAction> druid::LeaveFormFor(PlayerbotAI* botAI, std::string const& spell, Unit* target)
{
    SpellInfo const* const info = ForbiddenInForm(botAI, spell);
    if (!info || CastRefused(botAI, info, target))
        return {};

    if (botAI->GetBot()->GetShapeshiftForm() == FORM_TREE)
        return {NextAction("cancel tree form")};

    return {NextAction("caster form")};
}

bool druid::CoversFormReturn(PlayerbotAI* botAI, std::string const& spell)
{
    SpellInfo const* const info = ForbiddenInForm(botAI, spell);
    if (!info)
        return true;

    Player* const bot = botAI->GetBot();
    Unit::AuraEffectList const& forms = bot->GetAuraEffectsByType(SPELL_AURA_MOD_SHAPESHIFT);
    SpellInfo const* const form = forms.empty() ? nullptr : forms.front()->GetSpellInfo();
    int32 const formCost = form ? std::max(0, form->CalcPowerCost(bot, form->GetSchoolMask())) : 0;
    int32 const cost = std::max(0, info->CalcPowerCost(bot, info->GetSchoolMask())) + formCost;
    return static_cast<int32>(bot->GetPower(POWER_MANA)) >= cost;
}

bool CastBearFormAction::isUseful()
{
    return CastBuffSpellAction::isUseful() && !botAI->HasAura("dire bear form", GetTarget());
}

bool CastBearFormAction::isPossible()
{
    return CastBuffSpellAction::isPossible() && !botAI->HasAura("dire bear form", GetTarget());
}

std::vector<NextAction> CastBearFormAction::getPrerequisites()
{
    return NextAction::merge(druid::LeaveFormFor(botAI, spell), CastBuffSpellAction::getPrerequisites());
}

std::vector<NextAction> CastDireBearFormAction::getPrerequisites()
{
    return NextAction::merge(druid::LeaveFormFor(botAI, spell), CastBuffSpellAction::getPrerequisites());
}

std::vector<NextAction> CastCatFormAction::getPrerequisites()
{
    return NextAction::merge(druid::LeaveFormFor(botAI, spell), CastBuffSpellAction::getPrerequisites());
}

std::vector<NextAction> CastMoonkinFormAction::getPrerequisites()
{
    return NextAction::merge(druid::LeaveFormFor(botAI, spell), CastBuffSpellAction::getPrerequisites());
}

std::vector<NextAction> CastDireBearFormAction::getAlternatives()
{
    return NextAction::merge({NextAction("bear form")}, CastSpellAction::getAlternatives());
}

bool CastTravelFormAction::isUseful()
{
    bool firstmount = bot->GetLevel() >= 20;

    // useful if no mount or with wsg flag
    return !bot->IsMounted() && (!firstmount || (bot->HasAura(23333) || bot->HasAura(23335) || bot->HasAura(34976))) &&
           !botAI->HasAura("dash", bot);
}

// The form's aura by type: RemoveShapeshift reads each form's name through the spellbook and misses a form whose spell
// the bot no longer knows (Bear Form once Dire Bear Form is learned), which left a druid casting nothing in it
bool CastCasterFormAction::Execute(Event /*event*/)
{
    bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);
    return true;
}

bool CastCasterFormAction::isUseful()
{
    return botAI->HasAnyAuraOf(GetTarget(), "dire bear form", "bear form", "cat form", "travel form", "aquatic form",
                               "flight form", "swift flight form", "moonkin form", nullptr);
}

// The form leaves by its aura type, as the caster form does, and is cast at once: the new apply frees the bot
bool CastReshiftAction::Execute(Event /*event*/)
{
    bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);
    shiftedMs = std::max<uint32>(getMSTime(), 1);
    return botAI->CastSpell(spell, bot);
}

bool CastReshiftAction::isUseful()
{
    if (!bot->HasAura(formAura))
        return false;

    ReshiftRules::Facts facts;
    facts.melee = !PlayerbotAI::IsRanged(bot);
    if (facts.melee)
    {
        Unit* const target = AI_VALUE(Unit*, "current target");
        facts.targetInReach =
            target && bot->IsWithinCombatRange(target, sPlayerbotAIConfig.MeleeDistance + CONTACT_DISTANCE);
        facts.fleeing = Awareness::Moments(botAI).fleeing || PlayerHasFlag::Carries(bot);
    }
    facts.shifted = shiftedMs != 0;
    facts.sinceMs = facts.shifted ? getMSTimeDiff(shiftedMs, getMSTime()) : 0;
    if (!ReshiftRules::Worth(facts))
        return false;

    SpellInfo const* const info = sSpellMgr->GetSpellInfo(AI_VALUE2(uint32, "spell id", spell));
    return info && static_cast<int32>(bot->GetPower(POWER_MANA)) >=
                       std::max(0, info->CalcPowerCost(bot, info->GetSchoolMask()));
}

bool CastCancelDruidAction::Execute(Event /*event*/)
{
    botAI->RemoveAura(auraName);
    return true;
}

bool CastCancelDruidAction::isUseful() { return bot->HasAura(auraId); }

bool CastTreeFormAction::isUseful()
{
    constexpr uint32 SPELL_TREE_OF_LIFE = 33891;
    return GetTarget() && CastSpellAction::isUseful() && !bot->HasAura(SPELL_TREE_OF_LIFE);
}
