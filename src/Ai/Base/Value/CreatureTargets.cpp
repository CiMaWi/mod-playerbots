/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "CreatureTargets.h"

#include <algorithm>

#include "CreatureHealers.h"
#include "Group.h"
#include "GroupIntentsBot.h"
#include "PlayerTargetPick.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "Steering.h"
#include "TankTargetValue.h"
#include "TargetRules.h"
#include "ThreatValues.h"
#include "Timer.h"

namespace
{
constexpr float REACH_MARGIN_YD = 5.0f;  // an enemy so far beyond the bot's range still counts as in its reach
constexpr uint8 SKULL_ICON = 7;

static_assert(CreatureTargetRules::PersonFights::DWELL_MS == TargetPick::HUMAN_DWELL_MS &&
              CreatureTargetRules::PersonFights::GAP_MS == TargetPick::HUMAN_GAP_MS);

// Notes the creature that member fights now if it is a person. The bot's notes then, else nullptr
CreatureTargetRules::PersonFights const* NotePerson(PlayerbotAI* botAI, Player* member, uint32 nowMs)
{
    if (!IsPersonPlayer(member))
        return nullptr;
    Unit* const creature = GroupIntents::CreatureFoughtBy(botAI->GetBot(), member);
    if (!creature)
        return nullptr;
    CreatureTargetRules::PersonFights& fights =
        botAI->GetAiObjectContext()->GetValue<CreatureTargetRules::PersonFights&>("person fights")->Get();
    fights.Note(creature->GetGUID().GetRawValue(), nowMs);
    return &fights;
}

// Calls see for each living mate the bot may read
template <class See>
void EachMate(Player* bot, See const& see)
{
    Group* const group = bot->GetGroup();
    if (!group)
        return;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* const member = ref->GetSource();
        if (member != bot && ReachRule::InReach(bot, member) && member->IsAlive())
            see(member);
    }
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
    nowMs = getMSTime();
    SeeTank(bot);
    EachMate(bot,
             [this](Player* member)
             {
                 SeeTank(member);
                 if (CreatureTargetRules::PersonFights const* fights = NotePerson(this->botAI, member, nowMs))
                     personFights = fights;
             });
}

// Kept when it counts but for the fight, which Read asks enemy by enemy
void CreatureTargetReader::SeeTank(Player* member)
{
    if (tankCount == tanks.size())
        return;
    CreatureTargetRules::Tank tank;
    tank.alive = member->IsAlive();
    tank.inCombat = member->IsInCombat();
    tank.yards = member->GetExactDist(botAI->GetBot());
    tank.sameFight = true;
    if (!CreatureTargetRules::TankCounts(tank) || !PlayerbotAI::IsTank(member))
        return;
    tanks[tankCount++] = {member, tank};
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

    for (std::size_t i = 0; i < tankCount && !tankInReach; ++i)
    {
        tanks[i].tank.sameFight = tanks[i].player->GetCombatManager().IsInCombatWith(enemy);
        tankInReach = CreatureTargetRules::TankCounts(tanks[i].tank);
    }

    CreatureTargetRules::Facts facts;
    facts.guid = guid.GetRawValue();
    facts.canAct = strikes || (!Held() && !Steering::CannotReach(botAI, guid));
    facts.ordered =
        (skull && guid == skull) || std::find(prioritized.begin(), prioritized.end(), guid) != prioritized.end();
    facts.dying = EstimatedLifeSeconds(life, enemy) <= TargetRules::FINISH_CREATURE_S;
    facts.fleeing = RunsByItself(enemy);
    facts.inReach = distance < range + REACH_MARGIN_YD;
    facts.humanMs = personFights ? personFights->For(facts.guid, nowMs) : 0;
    facts.victim = VictimOf(enemy);
    facts.healsPerS = tankCount ? CreatureHealPerSecond(enemy->GetEntry()) : 0.0f;
    facts.groupDps = life.groupDps;
    facts.dps = WeaponDps(enemy);
    facts.health = static_cast<float>(enemy->GetHealth());
    return facts;
}

Unit* PickCreatureTarget(PlayerbotAI* botAI, std::vector<Unit*> const& enemies)
{
    if (enemies.empty())
        return nullptr;
    // The usual fight has one enemy: nothing to compare. A person's time on it counts from here, so that a second one
    // that joins does not draw the bots off it
    if (enemies.size() == 1)
    {
        uint32 const nowMs = getMSTime();
        EachMate(botAI->GetBot(), [botAI, nowMs](Player* member) { NotePerson(botAI, member, nowMs); });
        return enemies.front();
    }

    CreatureTargetReader reader(botAI);
    std::vector<CreatureTargetRules::Facts> facts;
    facts.reserve(enemies.size());
    for (Unit* const enemy : enemies)
        facts.push_back(reader.Read(enemy));
    Unit* const present = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
    return enemies[CreatureTargetRules::Pick(facts, present ? present->GetGUID().GetRawValue() : 0,
                                             reader.TankInReach())];
}
