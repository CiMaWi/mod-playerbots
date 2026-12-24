/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "CreatureTargets.h"

#include <algorithm>

#include "CreatureHealers.h"
#include "Group.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "SpellAuraDefines.h"
#include "Steering.h"
#include "TankTargetValue.h"
#include "TargetRules.h"
#include "ThreatValues.h"

namespace
{
constexpr float REACH_MARGIN_YD = 5.0f;  // an enemy so far beyond the bot's range still counts as in its reach
constexpr uint8 SKULL_ICON = 7;

bool LivingTankInReach(Player* bot)
{
    if (bot->IsAlive() && PlayerbotAI::IsTank(bot))
        return true;
    Group* const group = bot->GetGroup();
    if (!group)
        return false;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* const member = ref->GetSource();
        if (member != bot && ReachRule::InReach(bot, member) && member->IsAlive() &&
            member->GetExactDist(bot) <= sPlayerbotAIConfig.SightDistance && PlayerbotAI::IsTank(member))
            return true;
    }
    return false;
}

// Its own weapon damage a second; spells are not counted
float WeaponDps(Unit* enemy)
{
    float const hit = (enemy->GetFloatValue(UNIT_FIELD_MINDAMAGE) + enemy->GetFloatValue(UNIT_FIELD_MAXDAMAGE)) / 2.0f;
    return hit * IN_MILLISECONDS / std::max<float>(1.0f, enemy->GetAttackTime(BASE_ATTACK));
}
}  // namespace

CreatureTargetReader::CreatureTargetReader(PlayerbotAI* botAI) : botAI(botAI), life(ReadLife(botAI))
{
    Player* const bot = botAI->GetBot();
    prioritized = botAI->GetAiObjectContext()->GetValue<GuidVector>("prioritized targets")->Get();
    if (Group const* group = bot->GetGroup())
        skull = group->GetTargetIcon(SKULL_ICON);
    ranged = PlayerbotAI::IsRanged(bot);
    tankInReach = LivingTankInReach(bot);
}

// Whether the bot keeps its place, so that an enemy out of its reach stays there
bool CreatureTargetReader::Held()
{
    if (!heldRead)
    {
        heldRead = true;
        held = botAI->GetBot()->HasUnitState(UNIT_STATE_ROOT) || botAI->HasStrategy("stay", botAI->GetState());
    }
    return held;
}

TankTargetRules::Victim CreatureTargetReader::VictimOf(Unit* enemy)
{
    // Not the threat list's victim: each reading of it asks sight and may choose a new one, too dear for every tick
    Unit* const unit = enemy->GetVictim();
    for (std::size_t i = 0; i < victimCount; ++i)
        if (victims[i].unit == unit)
            return victims[i].victim;

    Player* const bot = botAI->GetBot();
    TankTargetRules::Victim victim = VictimClass(bot, unit);
    // The group sees a bot that is no tank as any other member
    if (victim == TankTargetRules::Victim::Me && !PlayerbotAI::IsTank(bot))
        victim = PlayerbotAI::IsHeal(bot) ? TankTargetRules::Victim::Healer : TankTargetRules::Victim::Member;
    if (victimCount < victims.size())
        victims[victimCount++] = {unit, victim};
    return victim;
}

CreatureTargetRules::Facts CreatureTargetReader::Read(Unit* enemy)
{
    Player* const bot = botAI->GetBot();
    ObjectGuid const guid = enemy->GetGUID();
    float const distance = bot->GetDistance(enemy);
    float const range = ranged ? sPlayerbotAIConfig.SpellDistance : sPlayerbotAIConfig.MeleeDistance;
    bool const strikes = ranged ? distance <= range : bot->IsWithinMeleeRange(enemy);

    CreatureTargetRules::Facts facts;
    facts.guid = guid.GetRawValue();
    facts.canAct = strikes || (!Held() && !Steering::CannotReach(botAI, guid));
    facts.ordered =
        (skull && guid == skull) || std::find(prioritized.begin(), prioritized.end(), guid) != prioritized.end();
    facts.dying = EstimatedLifeSeconds(life, enemy) <= TargetRules::FINISH_CREATURE_S;
    // A feared one runs too, but it is held: the damage would end the fear
    facts.fleeing = ThreatFleeing(enemy) && !enemy->HasAuraType(SPELL_AURA_MOD_FEAR);
    facts.inReach = distance < range + REACH_MARGIN_YD;
    facts.victim = VictimOf(enemy);
    facts.healsPerS = tankInReach ? CreatureHealPerSecond(enemy->GetEntry()) : 0.0f;
    facts.groupDps = life.groupDps;
    facts.dps = WeaponDps(enemy);
    facts.health = static_cast<float>(enemy->GetHealth());
    return facts;
}

Unit* PickCreatureTarget(PlayerbotAI* botAI, std::vector<Unit*> const& enemies)
{
    // The usual fight has one enemy: nothing to compare
    if (enemies.size() < 2)
        return enemies.empty() ? nullptr : enemies.front();

    CreatureTargetReader reader(botAI);
    std::vector<CreatureTargetRules::Facts> facts;
    facts.reserve(enemies.size());
    for (Unit* const enemy : enemies)
        facts.push_back(reader.Read(enemy));
    Unit* const present = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
    return enemies[CreatureTargetRules::Pick(facts, present ? present->GetGUID().GetRawValue() : 0,
                                             reader.TankInReach())];
}
