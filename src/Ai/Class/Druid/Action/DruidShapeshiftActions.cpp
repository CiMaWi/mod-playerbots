/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "DruidShapeshiftActions.h"
#include "Playerbots.h"
#include "SpellInfo.h"
#include "SpellMgr.h"

std::vector<NextAction> druid::LeaveFormFor(PlayerbotAI* botAI, std::string const& spell)
{
    ShapeshiftForm const form = botAI->GetBot()->GetShapeshiftForm();
    if (form == FORM_NONE)
        return {};

    uint32 const spellId = botAI->GetAiObjectContext()->GetValue<uint32>("spell id", spell)->Get();
    SpellInfo const* const info = sSpellMgr->GetSpellInfo(spellId);
    if (!info || info->CheckShapeshift(form) == SPELL_CAST_OK)
        return {};

    if (form == FORM_TREE)
        return {NextAction("cancel tree form")};

    return {NextAction("caster form")};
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

bool CastCasterFormAction::Execute(Event /*event*/)
{
    botAI->RemoveShapeshift();
    return true;
}

bool CastCasterFormAction::isUseful()
{
    return botAI->HasAnyAuraOf(GetTarget(), "dire bear form", "bear form", "cat form", "travel form", "aquatic form",
                               "flight form", "swift flight form", "moonkin form", nullptr) &&
           AI_VALUE2(uint8, "mana", "self target") > sPlayerbotAIConfig.MediumHealth;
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
