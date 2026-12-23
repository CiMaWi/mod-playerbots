/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Drinking.h"

#include <algorithm>
#include <memory>

#include "ArenaDrink.h"
#include "Battleground.h"
#include "GenericSpellActions.h"
#include "ItemUsable.h"
#include "Live.h"
#include "PartyMemberValue.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "Regroup.h"
#include "SpellAuraEffects.h"
#include "SpellInfo.h"
#include "Steering.h"
#include "Timer.h"
#include "Upkeep.h"
#include "UseItemAction.h"
#include "WorldLog.h"

namespace Survival
{
namespace
{
constexpr uint32 READ_MS = 200;        // the enemies are looked at this often
constexpr uint32 NO_DRINK_MS = 10000;  // the bags are asked again after this
constexpr uint32 HIT_MS = 1000;
constexpr uint32 STEP_MS = 200;  // the look of a waiting or seated bot
constexpr float MELEE_YARDS = 8.0f;
constexpr float CORNER_SECONDS = 1.5f;  // the way round what hides the bot
constexpr float BUSY_YARDS = 20.0f;     // an enemy busy with another comes along only from this near ...
constexpr float BUSY_SECONDS = 4.0f;    // ... and lets go of him first
constexpr float NOBODY_SECONDS = 60.0f;

Drinking* StateOf(PlayerbotAI* botAI)
{
    ItemUse::BotUsable* const usable = botAI->botUsable.get();
    if (!usable)
        return nullptr;
    if (!usable->drinking)
        usable->drinking = std::make_shared<Drinking>();
    return usable->drinking.get();
}

bool Seated(Player* bot)
{
    if (!bot->IsSitState())
        return false;
    if (bot->HasAura(DRINK_CHEAT_AURA))
        return true;
    for (AuraType const type : {SPELL_AURA_MOD_POWER_REGEN, SPELL_AURA_OBS_MOD_POWER})
        for (AuraEffect const* effect : bot->GetAuraEffectsByType(type))
            if (effect->GetSpellInfo()->AuraInterruptFlags & AURA_INTERRUPT_FLAG_NOT_SEATED)
                return true;
    return false;
}

// The enemies the bot knows of: who sees it, who is on it, and how soon the first is there
void ReadEnemies(PlayerbotAI* botAI, DrinkRules::Facts& facts)
{
    Player* const bot = botAI->GetBot();
    facts.atPlace = true;
    facts.enemyOn = bot->HasUnitState(UNIT_STATE_LOST_CONTROL);  // the freeing tools must not wait for the plan
    facts.enemySeconds = NOBODY_SECONDS;
    char const* const list = bot->InArena() ? "fight enemies" : "nearest enemy players";
    for (ObjectGuid const guid : botAI->GetAiObjectContext()->GetValue<GuidVector>(list)->Get())
    {
        Unit* const unit = botAI->GetUnit(guid);
        Player* const enemy = unit ? unit->ToPlayer() : nullptr;
        if (!enemy || !enemy->IsAlive() || !enemy->IsInMap(bot))
            continue;
        bool const sees = PartyMemberValue::CastSees(bot, enemy);
        facts.atPlace = facts.atPlace && !sees;
        if (enemy->HasUnitState(UNIT_STATE_CONTROLLED))
            continue;
        bool const ranged = PlayerbotAI::IsRanged(enemy);
        float const yards = bot->GetExactDist(enemy);
        bool const aims = Live::AimedAt(enemy) == bot;
        // the drink ends when he comes after all, which costs seconds; waiting until all are far away costs the drink
        if (!aims && !sees && (PlayerbotAI::IsHeal(enemy) || yards > BUSY_YARDS))
            continue;
        facts.enemyOn = facts.enemyOn || (aims && yards < MELEE_YARDS);
        // behind the corner a shooter has to come round it, from as far as he stands
        float const way = std::max(yards - (ranged ? 0.0f : MELEE_YARDS), 0.0f);
        float const seconds =
            way / std::max(enemy->GetSpeed(MOVE_RUN), 1.0f) + CORNER_SECONDS + (aims ? 0.0f : BUSY_SECONDS);
        facts.enemySeconds = std::min(facts.enemySeconds, seconds);
    }
}

// In a big team a mate far away is no reason
float MateSeconds(PlayerbotAI* botAI)
{
    Player* const bot = botAI->GetBot();
    float least = LiveRules::NO_LOSS_SECONDS;
    if (!bot->GetGroup())
        return least;
    for (Player* const member : ReachRule::MembersInReach(bot))
        if (member && member != bot && member->IsAlive() &&
            (bot->InArena() || bot->IsWithinDistInMap(member, DRINK_PARTNER_YARDS)))
            if (Live::Reading const reading = Live::Of(botAI, member); reading.known)
                least = std::min(least, reading.liveS);
    return least;
}

bool HasDrink(PlayerbotAI* botAI, Drinking& drinking, uint32 nowMs)
{
    if (drinking.noDrinkUntil && static_cast<int32>(drinking.noDrinkUntil - nowMs) > 0)
        return false;
    drinking.noDrinkUntil = 0;
    if (Upkeep::FoodCheat(botAI) || botAI->GetAiObjectContext()->GetValue<uint32>("item count", "drink")->Get() > 0)
        return true;
    drinking.noDrinkUntil = std::max<uint32>(nowMs + NO_DRINK_MS, 1);
    return false;
}

// In a match, or in a fight with players; the forms and spirits that cannot drink are the action's test. Outside a
// match the fight's end is what a running plan waits for, so it goes on without one
bool CouldDrink(Player* bot, bool running)
{
    if (!bot->IsAlive() || !bot->GetMaxPower(POWER_MANA) || bot->IsMounted())
        return false;
    if (Battleground const* const bg = bot->GetBattleground())
        return bg->GetStatus() == STATUS_IN_PROGRESS;
    return running || Live::FightsPlayers(bot);
}

// The plan just ended: the row, and the bot is as before it
void AfterEnd(Player* bot, Drinking& drinking)
{
    drinking.found = false;
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Survive, "drink_end",
                       DrinkRules::Word(drinking.state.LastEnd()), drinking.facts.mateSeconds,
                       {{"mana", drinking.facts.manaPct}, {"paid", drinking.state.Paid() ? 1.0f : 0.0f}}, 0);
    if (!bot->IsAlive() || !bot->IsSitState())
        return;
    bot->SetStandState(UNIT_STAND_STATE_STAND);
    bot->RemoveAurasDueToSpell(DRINK_CHEAT_AURA);  // a real drink goes with the seat
}
}  // namespace

bool DrinkTrigger::IsActive()
{
    Drinking* const drinking = StateOf(botAI);
    if (!drinking)
        return false;

    uint32 const nowMs = std::max<uint32>(getMSTime(), 1);
    DrinkRules::Facts& facts = drinking->facts;
    bool const running = drinking->state.Now() != DrinkRules::Phase::None;
    // a plan left open would hold the bot for ever (DrinkMultiplier)
    if (!CouldDrink(bot, running) || (running && Flees(botAI)))
    {
        if (running)
        {
            drinking->state.Leave(nowMs);
            AfterEnd(bot, *drinking);
        }
        return false;
    }
    facts.nowMs = nowMs;
    facts.manaPct = bot->GetPowerPct(POWER_MANA);
    facts.healer = PlayerbotAI::IsHeal(bot);
    // the gates in the order of their cost; a running plan ends by its own rule
    if (!running && (facts.manaPct >= (facts.healer ? DrinkRules::HEALER_PCT : DrinkRules::OTHER_PCT) ||
                     drinking->state.Refused(nowMs) || !HasDrink(botAI, *drinking, nowMs) || Flees(botAI)))
    {
        drinking->found = false;  // a place found now would be stale at the next plan
        return false;
    }

    facts.arena = bot->InArena();
    facts.drink = true;
    facts.inCombat = bot->IsInCombat();
    facts.seated = Seated(bot);
    if (!drinking->readMs || nowMs - drinking->readMs >= READ_MS)
    {
        drinking->readMs = nowMs;
        ReadEnemies(botAI, facts);
        ItemUse::BotUsable const* const usable = botAI->botUsable.get();
        facts.enemyOn = facts.enemyOn || (facts.enemySeconds < 2.0f && usable->loss.HitSince(nowMs - HIT_MS));
        facts.mateSeconds = MateSeconds(botAI);
        facts.ownSeconds = Live::Of(botAI, bot).liveS;
    }

    // a place is asked for only by a bot that would go: the question costs sight rays. Who drinks sits on when it is
    // seen: only one who comes ends it
    if (facts.atPlace || facts.seated)
        facts.place = true;
    else if (bot->HasUnitState(UNIT_STATE_ROOT))
        facts.place = drinking->found = false;
    // a bot itself in trouble begins no plan, and the question is its shelter's then (Shelter.cpp): asked by both in
    // turn, one of them may never get the answer
    else if (running || (facts.mateSeconds > DrinkRules::PARTNER_SECONDS &&
                         facts.ownSeconds > DrinkRules::PARTNER_SECONDS && !facts.enemyOn))
    {
        Position place;
        Steering::Asked const asked = Steering::HiddenPlace(botAI, place);
        if (asked != Steering::Asked::Pending)
        {
            drinking->found = asked == Steering::Asked::Found;
            drinking->place = place;
        }
        facts.place =
            drinking->found || (asked == Steering::Asked::Pending && drinking->state.Now() == DrinkRules::Phase::Clear);
    }
    else
        facts.place = drinking->found = false;

    DrinkRules::Phase const before = drinking->state.Now();
    DrinkRules::Phase const now = drinking->state.Step(facts);
    if (before == DrinkRules::Phase::None && now != before)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Survive, "drink", facts.atPlace ? "here" : "walk",
                           facts.mateSeconds, {{"mana", facts.manaPct}, {"enemy", facts.enemySeconds}}, 0);
    else if (before != now && now == DrinkRules::Phase::None)
        AfterEnd(bot, *drinking);
    return now != DrinkRules::Phase::None;
}

bool FightDrinkAction::isUseful()
{
    Drinking const* const drinking = StateOf(botAI);
    return drinking && drinking->state.Now() != DrinkRules::Phase::None;
}

bool FightDrinkAction::Execute(Event /*event*/)
{
    Drinking* const drinking = StateOf(botAI);
    if (!drinking)
        return false;

    // out of sight before anything else, also when an enemy came round meanwhile; a walk would end a drink that runs
    if (!drinking->facts.atPlace && !drinking->facts.seated)
        return drinking->found &&
               MoveTo(bot->GetMapId(), drinking->place.GetPositionX(), drinking->place.GetPositionY(),
                      drinking->place.GetPositionZ(), false, false, false, false, MovementPriority::MOVEMENT_COMBAT);

    if (bot->isMoving())
    {
        bot->StopMoving();
        return true;
    }
    if (bot->GetVictim())
        bot->AttackStop();
    if (drinking->state.Now() == DrinkRules::Phase::Sit && !drinking->facts.seated)
    {
        Action* const drink = context->GetAction("drink");
        // refused: again at the next look, until the rule ends the plan (DrinkRules::SIT_MS)
        if (!drink || !drink->isPossible() || !drink->Execute(Event("fight drink")))
            return false;
        drinking->facts.seated = true;
    }
    SetDuration(STEP_MS);
    return true;
}

float DrinkMultiplier::GetValue(Action* action)
{
    ItemUse::BotUsable const* const usable = botAI->botUsable.get();
    if (!action || !usable || !usable->drinking || usable->drinking->state.Now() == DrinkRules::Phase::None)
        return 1.0f;
    if (dynamic_cast<FightDrinkAction*>(action))
        return 1.0f;
    return dynamic_cast<CastSpellAction*>(action) || dynamic_cast<MovementAction*>(action) ||
                   dynamic_cast<UseItemAction*>(action)
               ? 0.0f
               : 1.0f;
}

// Above every heal and attack: the rule has weighed them; an end by an enemy or a mate comes with the next look
void DrinkStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    triggers.push_back(new TriggerNode("fight drink", {NextAction("fight drink", ACTION_EMERGENCY - 2)}));
}

void DrinkStrategy::InitMultipliers(std::vector<Multiplier*>& multipliers)
{
    multipliers.push_back(new DrinkMultiplier(botAI));
}
}  // namespace Survival
