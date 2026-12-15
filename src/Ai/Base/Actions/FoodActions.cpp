/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "FoodActions.h"
#include "Engine.h"
#include "Event.h"
#include "EventLog.h"
#include "GroupProvisions.h"
#include "ItemBuffRules.h"
#include "NewRpgAction.h"
#include "Playerbots.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "Steering.h"
#include "Upkeep.h"
#include "UpkeepRules.h"
#include "WorldLog.h"
#include <algorithm>

namespace
{
constexpr uint32 BG_WS_SPELL_WARSONG_FLAG = 23333;
constexpr uint32 BG_WS_SPELL_SILVERWING_FLAG = 23335;
constexpr uint32 BG_EY_NETHERSTORM_FLAG_SPELL = 34976;

// Graccu's Mince Meat Fruitcake: 5% health and mana per second for 20s. Mana regen is continuous,
// but health regen is applied in 2s lumps of 10%, timed by the server's update loop, not the aura.
constexpr uint32 SPELL_GRACCUS_MINCE_MEAT_FRUITCAKE = 25990;
constexpr uint32 RECOVERY_MAX_MS = 20 * IN_MILLISECONDS;
constexpr uint32 REGEN_TICK_MS = 2 * IN_MILLISECONDS;

bool IsFullMana(Player* bot)
{
    return bot->GetPower(POWER_MANA) >= bot->GetMaxPower(POWER_MANA);
}

// Rounded up since partial ticks provide no regen value.
uint32 RecoveryTicks(uint32 current, uint32 max)
{
    if (!max || current >= max)
        return 0;

    uint32 const missing = max - current;
    uint32 const ticksPerPool = RECOVERY_MAX_MS / REGEN_TICK_MS;
    return (missing * ticksPerPool + max - 1) / max;
}

// Larger gap of the two pools, plus a tick because the next health regen tick can be up to 2s away.
// Capped at the aura's max duration, so the bot never sits longer than a player could.
uint32 FoodCheatRecoveryDurationMs(Player* bot)
{
    uint32 ticks = RecoveryTicks(bot->GetHealth(), bot->GetMaxHealth());

    if (uint32 const maxMana = bot->GetMaxPower(POWER_MANA))
        ticks = std::max(ticks, RecoveryTicks(bot->GetPower(POWER_MANA), maxMana));

    return std::min((ticks + 1) * REGEN_TICK_MS, RECOVERY_MAX_MS);
}

uint32 StartFoodCheatRecovery(Player* bot)
{
    EventLog::Honesty(bot, EventLog::HonestyKind::Food, "food_cheat");
    bot->ClearUnitState(UNIT_STATE_CHASE);
    bot->ClearUnitState(UNIT_STATE_FOLLOW);

    if (bot->isMoving() && !Steering::Refuses(bot))
        bot->StopMoving();

    bot->SetStandState(UNIT_STAND_STATE_SIT);
    bot->CastStop();

    uint32 const durationMs = FoodCheatRecoveryDurationMs(bot);
    bot->AddAura(SPELL_GRACCUS_MINCE_MEAT_FRUITCAKE, bot);
    return durationMs;
}

bool IsDisallowedFoodState(PlayerbotAI* botAI, Player* bot)
{
    if (bot->HasUnitState(UNIT_STATE_LOST_CONTROL))
        return true;

    // a timed item use (a bandage's channel) runs to its end: sitting down to eat would stop it (item use WI4)
    if (botAI->GetWork() & BotWork::ItemTimed)
        return true;

    // a transport leg's crossing waits for no meal: sitting holds the bot's checks up to 27 s (PA91)
    if (TravelHoldsUpkeep(botAI))
        return true;

    if (bot->getClass() == CLASS_DRUID)
    {
        ShapeshiftForm form = bot->GetShapeshiftForm();
        return form == FORM_TRAVEL || form == FORM_AQUA || form == FORM_FLIGHT || form == FORM_FLIGHT_EPIC ||
               form == FORM_BEAR || form == FORM_DIREBEAR || form == FORM_CAT;
    }

    return bot->getClass() == CLASS_PRIEST && bot->GetShapeshiftForm() == FORM_SPIRITOFREDEMPTION;
}
// A meal is an aura the bot keeps while it sits (food: health, drink: mana; a feast has both)
bool SeatedAura(Player* bot, AuraType type)
{
    for (AuraEffect const* effect : bot->GetAuraEffectsByType(type))
        if (effect->GetSpellInfo()->AuraInterruptFlags & AURA_INTERRUPT_FLAG_NOT_SEATED)
            return true;
    return false;
}

bool Eating(Player* bot) { return SeatedAura(bot, SPELL_AURA_MOD_REGEN) || SeatedAura(bot, SPELL_AURA_OBS_MOD_HEALTH); }

bool Drinking(Player* bot)
{
    return SeatedAura(bot, SPELL_AURA_MOD_POWER_REGEN) || SeatedAura(bot, SPELL_AURA_OBS_MOD_POWER);
}

// The rest's step: a piece started or a sitting second. A started piece would hold the AI for its own guess
// (UseItemAction); the rest looks again at once, so the other half starts beside it and the meal, not the guess, ends
// the sitting
constexpr uint32 REST_STEP_MS = 1 * IN_MILLISECONDS;

// Without a refused attempt for this long, the next one is another rest
constexpr uint32 NO_MEAL_REST_GAP_MS = 30 * IN_MILLISECONDS;

// A grouped bot that should eat or drink and has nothing to (NQ27, NQ.8): one row a rest. A sitting bot may be
// finishing its last piece
void NoteNoMeal(Player* bot, uint32& lastMs, char const* reason, float percent)
{
    if (!Provisions::Grouped(bot) || bot->IsSitState())
        return;

    uint32 const now = getMSTime();
    bool const newRest = !lastMs || getMSTimeDiff(lastMs, now) > NO_MEAL_REST_GAP_MS;
    lastMs = now;
    if (newRest)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "rest", reason, percent);
}

// Awareness AT2a: RestToFullAction::Meal hands its caller to the eat and drink actions through the event's source
constexpr char const* REST_MEAL = "rest meal";
constexpr char const* RECOVER_MEAL = "recover meal";

ItemUse::Caller MealCaller(Event& event, ItemUse::Caller own)
{
    std::string const source = event.GetSource();
    if (source == REST_MEAL)
        return ItemUse::Caller::Rest;
    return source == RECOVER_MEAL ? ItemUse::Caller::Recover : own;
}
} // end anonymous namespace

bool DrinkAction::Execute(Event event)
{
    if (IsDisallowedFoodState(botAI, bot))
        return false;

    if (Upkeep::FoodCheat(botAI))
    {
        SetDuration(StartFoodCheatRecovery(bot));
        return true;
    }

    caller = MealCaller(event, _ownCaller);
    return UseItemAction::Execute(event);
}

bool DrinkAction::isUseful()
{
    if (!bot->GetMaxPower(POWER_MANA)) // no mana pool to refill
        return false;

    return !IsFullMana(bot) || (Upkeep::FoodCheat(botAI) && !bot->IsFullHealth());
}

bool DrinkAction::isPossible()
{
    if (bot->IsInCombat() || bot->IsMounted() || IsDisallowedFoodState(botAI, bot))
        return false;

    if (bot->HasAura(BG_WS_SPELL_WARSONG_FLAG) || bot->HasAura(BG_WS_SPELL_SILVERWING_FLAG) ||
        bot->HasAura(BG_EY_NETHERSTORM_FLAG_SPELL))
    {
        return false;
    }

    if (Upkeep::FoodCheat(botAI) || UseItemAction::isPossible())
        return true;

    if (bot->GetMaxPower(POWER_MANA) && bot->GetPowerPct(POWER_MANA) < sPlayerbotAIConfig.MediumMana)
        NoteNoMeal(bot, _noMealMs, "no_water", bot->GetPowerPct(POWER_MANA));

    return false;
}

bool RestToFullAction::Meal(PlayerbotAI* botAI, Player* bot, Event event, ItemUse::Caller caller)
{
    Event const meal(caller == ItemUse::Caller::Recover ? RECOVER_MEAL : REST_MEAL, event.getParam(), event.getOwner());
    bool const needHealth = !bot->IsFullHealth();
    bool const needMana = bot->GetMaxPower(POWER_MANA) && !IsFullMana(bot);
    bool const eating = Eating(bot);
    bool const drinking = Drinking(bot);
    bool const started = (needMana && !drinking && botAI->DoSpecificAction("drink", meal, true)) ||
                         (needHealth && !eating && botAI->DoSpecificAction("eat", meal, true));
    return started || Upkeep::MealHolds(needHealth, needMana, eating, drinking);
}

bool RestToFullAction::MealRuns(Player* bot)
{
    return Upkeep::MealHolds(!bot->IsFullHealth(), bot->GetMaxPower(POWER_MANA) && !IsFullMana(bot), Eating(bot),
                             Drinking(bot));
}

bool RestToFullAction::CastKeepsMeal(Player* bot, SpellInfo const* spellInfo, Unit* target)
{
    if (!bot->IsSitState())
        return false;

    bool const healsOther = spellInfo && target && target != bot &&
                            (spellInfo->HasEffect(SPELL_EFFECT_HEAL) || spellInfo->HasAura(SPELL_AURA_PERIODIC_HEAL));
    return Upkeep::CastKeepsMeal(true, MealRuns(bot), bot->IsInCombat(), healsOther,
                                 healsOther ? target->GetHealthPct() : 100.0f,
                                 static_cast<float>(sPlayerbotAIConfig.CriticalHealth));
}

bool RestToFullAction::Execute(Event event)
{
    bool const needHealth = !bot->IsFullHealth();
    bool const needMana = bot->GetMaxPower(POWER_MANA) && !IsFullMana(bot);
    // a meal is needed only when one runs or the bot has a piece for it: with nothing to eat or drink the rest gives
    // the tick up as before, so a walk goes on
    bool const needMeal = (needHealth && (Eating(bot) || AI_VALUE2(uint32, "item count", "food") > 0)) ||
                          (needMana && (Drinking(bot) || AI_VALUE2(uint32, "item count", "drink") > 0)) ||
                          ((needHealth || needMana) && Upkeep::FoodCheat(botAI));
    // recover's meal has none of these holds: its stay is itself a layer entry
    if (Upkeep::RestStepOf(needMeal, bot->isMoving(), Steering::Active(botAI), AI_VALUE(bool, "has available loot"),
                           bot->IsInCombat()) != Upkeep::RestStep::Hold &&
        !Meal(botAI, bot, event, ItemUse::Caller::Rest))
        return false;

    SetDuration(REST_STEP_MS);
    return true;
}

// The combat flag is no refusal: it lingers after a kill, and the rest holds its tick through it (RestStepOf)
bool RestToFullAction::isPossible() { return !bot->IsMounted() && !IsDisallowedFoodState(botAI, bot); }

void RestToFullAction::NoteCut(PlayerbotAI* botAI, Player* bot, AuraApplication const* aurApp, AuraRemoveMode mode)
{
    // a logout takes every aura with it
    if (!bot->IsInWorld() || bot->GetSession()->PlayerLogout())
        return;
    SpellInfo const* spell = aurApp->GetBase()->GetSpellInfo();
    if (mode == AURA_REMOVE_BY_EXPIRE || mode == AURA_REMOVE_BY_DEATH ||
        !(spell->AuraInterruptFlags & AURA_INTERRUPT_FLAG_NOT_SEATED))
        return;
    bool const restoresHealth = spell->HasAura(SPELL_AURA_MOD_REGEN) || spell->HasAura(SPELL_AURA_OBS_MOD_HEALTH);
    bool const restoresMana = spell->HasAura(SPELL_AURA_MOD_POWER_REGEN) || spell->HasAura(SPELL_AURA_OBS_MOD_POWER);
    if (!restoresHealth && !restoresMana)
        return;
    // a meal that did its job is no break: what this aura restores is full, as the full-bar rule stands it (PT8: a
    // food's end at full health is no cut while the mana is short, a drink's at full mana while the health is)
    if (ItemUse::MealStandsUp(restoresHealth, bot->IsFullHealth(), restoresMana,
                              !bot->GetMaxPower(POWER_MANA) || IsFullMana(bot), false))
        return;

    Engine* const engine = botAI->GetCurrentEngine();
    std::string const action = engine && !engine->GetLastTried().empty() ? engine->GetLastTried() : "-";
    char const* const word = mode == AURA_REMOVE_BY_CANCEL        ? "cancel"
                             : mode == AURA_REMOVE_BY_ENEMY_SPELL ? "dispel"
                                                                  : "default";
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "meal_cut", word, bot->GetHealthPct(),
                       {{bot->IsSitState() ? "sit" : "stand", static_cast<float>(bot->getStandState())},
                        {"moving", bot->isMoving() ? 1.0f : 0.0f},
                        {"layer", Steering::Active(botAI) ? 1.0f : 0.0f},
                        {"motion", static_cast<float>(bot->GetMotionMaster()->GetCurrentMovementGeneratorType())},
                        {action, 0.0f}});
}

bool EatAction::Execute(Event event)
{
    if (IsDisallowedFoodState(botAI, bot))
        return false;

    if (Upkeep::FoodCheat(botAI))
    {
        SetDuration(StartFoodCheatRecovery(bot));
        return true;
    }

    caller = MealCaller(event, ItemUse::Caller::Upkeep);
    return UseItemAction::Execute(event);
}

bool EatAction::isUseful()
{
    return !bot->IsFullHealth() || (Upkeep::FoodCheat(botAI) && !IsFullMana(bot));
}

bool EatAction::isPossible()
{
    if (bot->IsInCombat() || bot->IsMounted() || IsDisallowedFoodState(botAI, bot))
        return false;

    if (bot->HasAura(BG_WS_SPELL_WARSONG_FLAG) || bot->HasAura(BG_WS_SPELL_SILVERWING_FLAG) ||
        bot->HasAura(BG_EY_NETHERSTORM_FLAG_SPELL))
    {
        return false;
    }

    if (Upkeep::FoodCheat(botAI) || UseItemAction::isPossible())
        return true;

    if (bot->GetHealthPct() < sPlayerbotAIConfig.LowHealth)
        NoteNoMeal(bot, _noMealMs, "no_food", bot->GetHealthPct());

    return false;
}
