/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "DruidTriggers.h"
#include "DynamicObject.h"
#include "Player.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "SpellMgr.h"
#include "TargetValue.h"

bool MarkOfTheWildTrigger::IsActive()
{
    return BuffTrigger::IsActive() && !botAI->HasAura("gift of the wild", GetTarget());
}

bool ThornsTrigger::IsActive() { return BuffTrigger::IsActive() && !botAI->HasAura("thorns", GetTarget()); }

bool TreeFormTrigger::IsActive()
{
    return !bot->HasAura(SPELL_TREE_OF_LIFE);
}

// KC.220: a grouped druid that knows Tree of Life heals in the form and does no healer damage (each damage spell would
// leave the form and the next heal retake it)
bool HealerShouldAttackAndNotBlanketingTrigger::IsActive()
{
    if (bot->GetGroup() && bot->HasSpell(SPELL_TREE_OF_LIFE))
        return false;

    return HealerShouldAttackTrigger::IsActive();
}

bool CatGatesOpenSoonTrigger::IsActive()
{
    return GatesOpenSoonTrigger::IsActive() && botAI->HasStrategy("cat", BOT_STATE_COMBAT);
}

bool AquaticFormTrigger::IsActive()
{
    return !bot->IsInCombat() && !botAI->HasAura("aquatic form", bot) &&
           bot->GetLiquidData().Status == LIQUID_MAP_UNDER_WATER;
}

namespace
{
constexpr uint32 SPELL_ECLIPSE_SOLAR = 48517;
constexpr uint32 SPELL_ECLIPSE_LUNAR = 48518;
// the talent's three ranks (Spell.dbc: proc chance 33, 66, 100)
constexpr uint32 SPELL_ECLIPSE_RANKS[] = {48516, 48521, 48525};
}  // namespace

bool EclipseTurnTrigger::IsActive()
{
    Value<uint32>* const last = context->GetValue<uint32>("last eclipse");
    if (bot->HasAura(SPELL_ECLIPSE_LUNAR))
        last->Set(SPELL_ECLIPSE_LUNAR);
    else if (bot->HasAura(SPELL_ECLIPSE_SOLAR))
        last->Set(SPELL_ECLIPSE_SOLAR);

    bool const afterLunar = last->Get() == SPELL_ECLIPSE_LUNAR;
    if (starfireTurn)
        return afterLunar;

    if (afterLunar)
        return false;

    for (uint32 const rank : SPELL_ECLIPSE_RANKS)
        if (bot->HasAura(rank))
            return true;

    return false;
}

std::vector<InnervateRules::Healer> InnervateHealers(PlayerbotAI* botAI, std::vector<Player*>& players,
                                                     float spellRange)
{
    Player* const bot = botAI->GetBot();
    std::vector<InnervateRules::Healer> healers;
    if (!bot->GetGroup())
        return healers;

    for (Player* player : ReachRule::MembersInReach(bot))
    {
        if (!player || player == bot || player->IsGameMaster() || !PlayerbotAI::IsHeal(player))
            continue;

        players.push_back(player);
        bool const inReach =
            spellRange <= 0.0f || (bot->IsWithinCombatRange(player, spellRange) && bot->IsWithinLOSInMap(player));
        healers.push_back(
            {player->GetPowerPct(POWER_MANA), player->IsAlive(), inReach, botAI->HasAura("innervate", player)});
    }
    return healers;
}

Unit* InnervateTargetValue::Calculate()
{
    SpellInfo const* const spell = sSpellMgr->GetSpellInfo(AI_VALUE2(uint32, "spell id", "innervate"));
    if (!spell)
        return nullptr;

    std::vector<Player*> players;
    std::vector<InnervateRules::Healer> const healers = InnervateHealers(botAI, players, spell->GetMaxRange(true, bot));
    ShapeshiftForm const form = bot->GetShapeshiftForm();
    bool const feral = form == FORM_CAT || form == FORM_BEAR || form == FORM_DIREBEAR;
    float const line = static_cast<float>(sPlayerbotAIConfig.MediumMana);
    int const pick = InnervateRules::Receiver(healers, bot->GetPowerPct(POWER_MANA), botAI->HasAura("innervate", bot),
                                              line, feral ? static_cast<float>(sPlayerbotAIConfig.LowMana) : line);
    if (pick == InnervateRules::NOBODY)
        return nullptr;
    return pick == InnervateRules::SELF ? static_cast<Unit*>(bot) : players[pick];
}
