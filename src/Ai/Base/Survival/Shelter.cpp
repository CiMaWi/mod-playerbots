/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Shelter.h"

#include <algorithm>
#include <memory>

#include "Drinking.h"
#include "FleeAttackersAction.h"
#include "GenericSpellActions.h"
#include "ItemUsable.h"
#include "Live.h"
#include "PartyMemberValue.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "Regroup.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include "WorldLog.h"

namespace Survival
{
namespace
{
constexpr float MELEE_YARDS = 8.0f;
constexpr float SHOT_YARDS = 41.0f;
constexpr float KILL_PCT = 15.0f;    // a target this low falls before the bot is behind a corner
constexpr float MATE_YARDS = 40.0f;  // a mate farther off is no reason to come back
constexpr float WAY_ROUND = 1.3f;    // the way to a place is longer than the line to it
// No look for this long: the bot was out of combat, the state is an old one. The engine takes no look while the bot
// casts, so the gap is longer than any heal; a younger old state ends by its own rule
constexpr uint32 GAP_MS = ShelterRules::MOST_MS;

Shelter* StateOf(PlayerbotAI* botAI)
{
    ItemUse::BotUsable* const usable = botAI->botUsable.get();
    if (!usable)
        return nullptr;
    if (!usable->shelter)
        usable->shelter = std::make_shared<Shelter>();
    return usable->shelter.get();
}

void ReadEnemies(PlayerbotAI* botAI, ShelterRules::Facts& facts)
{
    Player* const bot = botAI->GetBot();
    facts.atPlace = true;
    facts.shooters = facts.melee = 0;
    char const* const list = bot->InArena() ? "fight enemies" : "nearest enemy players";
    for (ObjectGuid const guid : botAI->GetAiObjectContext()->GetValue<GuidVector>(list)->Get())
    {
        Unit* const unit = botAI->GetUnit(guid);
        Player* const enemy = unit ? unit->ToPlayer() : nullptr;
        if (!enemy || !enemy->IsAlive() || !enemy->IsInMap(bot) || !bot->IsWithinDistInMap(enemy, SHOT_YARDS))
            continue;
        bool const heals = PlayerbotAI::IsHeal(enemy);
        bool const sees = PartyMemberValue::CastSees(bot, enemy);
        // a healer who sees the bot does it no harm
        facts.atPlace = facts.atPlace && (heals || !sees);
        if (heals || Live::AimedAt(enemy) != bot)
            continue;
        if (!PlayerbotAI::IsRanged(enemy))
            facts.melee += bot->IsWithinDistInMap(enemy, MELEE_YARDS) ? 1 : 0;
        else if (sees)
            ++facts.shooters;
    }
}

float MateSeconds(PlayerbotAI* botAI)
{
    Player* const bot = botAI->GetBot();
    float least = LiveRules::NO_LOSS_SECONDS;
    if (!bot->GetGroup())
        return least;
    for (Player* const member : ReachRule::MembersInReach(bot))
        if (member && member != bot && member->IsAlive() && bot->IsWithinDistInMap(member, MATE_YARDS))
            if (Live::HealedReading const reading = Live::Of(botAI, member); reading.known)
                least = std::min(least, reading.liveS);
    return least;
}

// The healer who is left of its side in an arena
bool LastHealer(Player* bot)
{
    if (!bot->InArena() || !PlayerbotAI::IsHeal(bot) || !bot->GetGroup())
        return false;
    bool dead = false;
    for (GroupReference* ref = bot->GetGroup()->GetFirstMember(); ref; ref = ref->next())
        if (Player const* const member = ref->GetSource(); member && member != bot && ReachRule::InReach(bot, member))
        {
            if (member->IsAlive())
                return false;
            dead = true;
        }
    return dead;
}

void Read(PlayerbotAI* botAI, Shelter& shelter)
{
    Player* const bot = botAI->GetBot();
    ShelterRules::Facts& facts = shelter.facts;
    facts.nowMs = getMSTime();
    facts.healthPct = bot->GetHealthPct();
    facts.liveS = Live::Of(botAI, bot).liveS;
    facts.healer = PlayerbotAI::IsHeal(bot);
    facts.alone = LastHealer(bot);
    ItemUse::BotUsable const* const usable = botAI->botUsable.get();
    // food counts once the drinking rule has looked into the bags: without that rule nothing would make the bot eat
    facts.mends = facts.healer || HealerNear(bot) || (usable->drinking && usable->drinking->food);
    facts.mateSeconds = facts.healer ? MateSeconds(botAI) : LiveRules::NO_LOSS_SECONDS;
    facts.held = bot->HasUnitState(UNIT_STATE_CONTROLLED | UNIT_STATE_ROOT);
    Unit* const target = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
    facts.killInReach =
        target && target->IsPlayer() && target->IsAlive() && target->GetHealthPct() < KILL_PCT &&
        (PlayerbotAI::IsRanged(bot) ? PartyMemberValue::CastSees(bot, target) : bot->IsWithinMeleeRange(target));
    facts.leaves = Flees(botAI) || (usable->drinking && usable->drinking->state.Now() != DrinkRules::Phase::None);
    ReadEnemies(botAI, facts);
}

void SeekPlace(PlayerbotAI* botAI, Shelter& shelter)
{
    Player* const bot = botAI->GetBot();
    Hiding& hiding = shelter.hiding;
    Seek(botAI, hiding);
    // a place that no longer serves is asked for anew on the way
    shelter.facts.place = hiding.found || (hiding.asks && shelter.state.On());
    if (hiding.found)
        shelter.facts.walkSeconds =
            bot->GetExactDist2d(&hiding.place) * WAY_ROUND / std::max(bot->GetSpeed(MOVE_RUN), 1.0f);
}

void Row(Player* bot, Shelter const& shelter, bool begins)
{
    ShelterRules::Facts const& facts = shelter.facts;
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Survive, begins ? "shelter" : "shelter_end",
                       begins ? (facts.alone ? "alone" : "trouble") : ShelterRules::Word(shelter.state.LastEnd()),
                       facts.liveS, {{"health", facts.healthPct}, {"walk", facts.walkSeconds}}, 0);
}
}  // namespace

bool Sheltering(PlayerbotAI* botAI)
{
    ItemUse::BotUsable const* const usable = botAI->botUsable.get();
    return usable && usable->shelter && usable->shelter->state.On();
}

bool ShelterTrigger::IsActive()
{
    Shelter* const shelter = StateOf(botAI);
    if (!shelter)
        return false;
    if (shelter->state.On() && getMSTimeDiff(shelter->facts.nowMs, getMSTime()) > GAP_MS)
    {
        shelter->state.Leave(getMSTime());
        Row(bot, *shelter, false);
        *shelter = Shelter();
    }
    bool const before = shelter->state.On();
    if (!bot->IsAlive() || !Live::FightsPlayers(bot))
    {
        shelter->state.Leave(getMSTime());
        shelter->hiding.found = false;
        if (before)
            Row(bot, *shelter, false);
        return false;
    }
    // the gates in the order of their cost; a running state ends by its own rule
    if (!before &&
        (bot->GetHealthPct() >= ShelterRules::TROUBLE_PCT || shelter->state.Refused(getMSTime()) ||
         Live::Of(botAI, bot).liveS >= ShelterRules::TROUBLE_SECONDS) &&
        (bot->GetHealthPct() >= ShelterRules::ALONE_PCT || !LastHealer(bot)))
    {
        shelter->hiding.found = false;  // a place found now would be stale at the next trouble
        return false;
    }
    Read(botAI, *shelter);
    if (before ? !shelter->facts.atPlace : ShelterRules::Wants(shelter->facts))
        SeekPlace(botAI, *shelter);
    else if (!before)
        shelter->hiding.found = false;  // as above: not wanted now
    bool const now = shelter->state.Step(shelter->facts);
    if (before != now)
        Row(bot, *shelter, now);
    return now && !shelter->facts.atPlace && shelter->hiding.found;
}

bool ShelterAction::isUseful()
{
    Shelter const* const shelter = StateOf(botAI);
    return shelter && shelter->state.On() && shelter->hiding.found && !shelter->facts.atPlace;
}

bool ShelterAction::Execute(Event /*event*/)
{
    Shelter const* const shelter = StateOf(botAI);
    if (!shelter)
        return false;
    if (Spell* const cast = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        cast && cast->getState() == SPELL_STATE_PREPARING)
        bot->InterruptNonMeleeSpells(false);
    return MoveTo(bot->GetMapId(), shelter->hiding.place.GetPositionX(), shelter->hiding.place.GetPositionY(),
                  shelter->hiding.place.GetPositionZ(), false, false, false, false, MovementPriority::MOVEMENT_COMBAT);
}

float ShelterMultiplier::GetValue(Action* action)
{
    ItemUse::BotUsable const* const usable = botAI->botUsable.get();
    if (!action || !usable || !usable->shelter || !usable->shelter->state.On() || dynamic_cast<ShelterAction*>(action))
        return 1.0f;
    // a flight that begins takes the bot: the next look ends the shelter
    if (dynamic_cast<MovementAction*>(action))
        return dynamic_cast<FleeAttackersAction*>(action) ? 1.0f : 0.0f;
    if (usable->shelter->facts.atPlace)
        return 1.0f;
    CastSpellAction* const cast = dynamic_cast<CastSpellAction*>(action);
    if (!cast)
        return 1.0f;
    SpellInfo const* const info = sSpellMgr->GetSpellInfo(AI_VALUE2(uint32, "spell id", cast->getSpell()));
    return info && (info->IsChanneled() || info->CalcCastTime(bot) > 0) ? 0.0f : 1.0f;
}

// Below the defensives and the freeing tools (90 and more), above every heal and attack: a tool goes first, and a walk
// under way lets the instants behind it run
void ShelterStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    triggers.push_back(new TriggerNode("shelter", {NextAction("shelter", ACTION_EMERGENCY - 1)}));
}

void ShelterStrategy::InitMultipliers(std::vector<Multiplier*>& multipliers)
{
    multipliers.push_back(new ShelterMultiplier(botAI));
}
}  // namespace Survival
