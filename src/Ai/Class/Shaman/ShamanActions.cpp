/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ShamanActions.h"

#include <list>

#include "Action.h"
#include "AreaRules.h"
#include "AttackersValue.h"
#include "CellImpl.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "ShamanTriggers.h"
#include "TotemsShamanStrategy.h"

// Only the bot's own standing totem makes the drop useless. An aura of the totem's name says nothing about it: a
// glyph's buff (Totem of Wrath, 63283) outlasts the totem, and a race passive carries a resistance totem's name
bool CastTotemAction::isUseful() { return CastSpellAction::isUseful() && !AI_VALUE2(bool, "has totem", name); }

// The burst comes from the fire totem: it needs a live one with an enemy of the fight beside it (KC.67)
bool CastFireNovaAction::isUseful()
{
    Creature* const fireTotem = bot->GetMap()->GetCreature(bot->m_SummonSlot[SUMMON_SLOT_TOTEM_FIRE]);
    if (!fireTotem || !fireTotem->IsAlive() || !CastSpellAction::isUseful())
        return false;

    for (ObjectGuid const guid : AI_VALUE(GuidVector, "attackers"))
        if (Unit* const enemy = botAI->GetUnit(guid);
            enemy && enemy->IsAlive() && enemy->GetDistance(fireTotem) <= AreaRules::DEFAULT_RADIUS)
            return true;

    return false;
}

bool CastCleansingTotemAction::isUseful()
{
    return CastTotemAction::isUseful() && !AI_VALUE2(bool, "has totem", "mana tide totem");
}

// Alone it draws the enemies off the bot; with its glyph it shields the bot, which helps against players in a group too
bool CastStoneclawTotemAction::isUseful() { return !bot->GetGroup() || StoneclawShieldTrigger::Shields(bot); }

bool CastThunderstormAction::isUseful()
{
    if (!CastSpellAction::isUseful())
        return false;

    if (!IsBlocked(bot, SPELL_GLYPH_OF_THUNDERSTORM))
        return true;

    uint32 const spellId = AI_VALUE2(uint32, "spell id", spell);
    if (!spellId || bot->GetSpellHistory()->HasCooldown(spellId))
        return false;

    // With nothing in the 10 yard blast there is nothing to knock away, and the spell still gives its mana back.
    constexpr float blastRadius = 10.0f;
    std::list<Unit*> units;
    Acore::AnyUnfriendlyUnitInObjectRangeCheck check(bot, bot, blastRadius);
    Acore::UnitListSearcher<Acore::AnyUnfriendlyUnitInObjectRangeCheck> searcher(bot, units, check);
    Cell::VisitObjects(bot, searcher, blastRadius);
    for (Unit* unit : units)
    {
        if (AttackersValue::IsPossibleTarget(unit, bot, blastRadius))
            return false;
    }
    return true;
}

// Lava Burst wants Flame Shock on the target (LifeRules::LavaBurstUseful)
bool CastLavaBurstAction::isUseful()
{
    Unit* target = GetTarget();
    if (!target)
        return false;

    static const uint32 FLAME_SHOCK_SPELL_IDS[] =
        {8050, 8052, 8053, 10447, 10448, 29228, 25457, 49232, 49233};

    ObjectGuid botGuid = bot->GetGUID();
    for (uint32 spellId : FLAME_SHOCK_SPELL_IDS)
    {
        if (target->HasAura(spellId, botGuid))
            return true;
    }

    uint32 const shockId = AI_VALUE2(uint32, "spell id", "flame shock");
    bool const cooling = !shockId || bot->GetSpellHistory()->HasCooldown(shockId);
    bool const worth = LivesForLastingSpell(botAI, target, "flame shock", LifeRules::LASTING_SPELL_SECONDS);
    return LifeRules::LavaBurstUseful(false, target->IsPlayer(), cooling, worth);
}

// Logic for making a guardian (spirit wolf) use a spell (spirit walk)
// There is no existing code for guardians casting spells in the AC/Playerbots repo.
bool CastSpiritWalkAction::Execute(Event /*event*/)
{
    constexpr uint32 SPIRIT_WOLF = 29264;
    constexpr uint32 SPIRIT_WALK_SPELL = 58875;

    for (Unit* unit : bot->m_Controlled)
    {
        if (unit->GetEntry() == SPIRIT_WOLF && unit->HasSpell(SPIRIT_WALK_SPELL))
        {
            unit->CastSpell(unit, SPIRIT_WALK_SPELL, false);
            return true;
        }
    }

    return false;
}

// Set Strategy Assigned Totems (Actions) - First, it checks
// the highest-rank spell the bot knows for each totem type,
// then adds it to the Call of the Elements bar.
bool SetTotemAction::Execute(Event /*event*/)
{
    uint32 totemSpell = 0;
    for (size_t i = 0; i < totemSpellIdsCount; ++i)
    {
        if (bot->HasSpell(totemSpellIds[i]))
        {
            totemSpell = totemSpellIds[i];
            break;
        }
    }

    if (!totemSpell)
        return false;

    if (ActionButton const* button = bot->GetActionButton(actionButtonId);
        button && button->GetType() == ACTION_BUTTON_SPELL &&
        button->GetAction() == totemSpell)
    {
        return false;
    }

    bot->addActionButton(actionButtonId, totemSpell, ACTION_BUTTON_SPELL);
    return true;
}
