/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "FoodActions.h"
#include "Awareness.h"
#include "BotMotion.h"
#include "CheckMountStateAction.h"
#include "Engine.h"
#include "Event.h"
#include "EventLog.h"
#include "GenericSpellActions.h"
#include "GroupProvisions.h"
#include "HealthTriggers.h"
#include "HiddenMemory.h"
#include "ItemBuffRules.h"
#include "MountRules.h"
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
#include <array>
#include <charconv>
#include <string>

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

    if (bot->isMoving())
        BotMotion::Stop(GET_PLAYERBOT_AI(bot), *bot);

    bot->SetStandState(UNIT_STAND_STATE_SIT);
    bot->CastStop();

    uint32 const durationMs = FoodCheatRecoveryDurationMs(bot);
    bot->AddAura(SPELL_GRACCUS_MINCE_MEAT_FRUITCAKE, bot);
    return durationMs;
}

// The state that stops a meal by its word (PW21's rows), or nullptr when none does
char const* DisallowedFoodWhy(PlayerbotAI* botAI, Player* bot)
{
    if (bot->HasUnitState(UNIT_STATE_LOST_CONTROL))
        return "lost_control";

    // a timed item use (a bandage's channel) runs to its end: sitting down to eat would stop it (item use WI4)
    if (botAI->GetWork() & BotWork::ItemTimed)
        return "timed_use";

    // a transport leg's crossing waits for no meal: sitting holds the bot's checks up to 27 s (PA91)
    if (TravelHoldsUpkeep(botAI))
        return "travel";

    // a hidden enemy player remembered near: no new meal; one that runs goes on
    HiddenRules::Memory const* const memory = HiddenMemory::Read(botAI);
    if (memory && HiddenRules::HoldsRest(*memory, bot->GetPositionX(), bot->GetPositionY()) &&
        !RestToFullAction::MealRuns(bot))
        return "hidden_enemy";

    if (bot->getClass() == CLASS_DRUID)
    {
        ShapeshiftForm form = bot->GetShapeshiftForm();
        return form == FORM_TRAVEL || form == FORM_AQUA || form == FORM_FLIGHT || form == FORM_FLIGHT_EPIC ||
                       form == FORM_BEAR || form == FORM_DIREBEAR || form == FORM_CAT
                   ? "form"
                   : nullptr;
    }

    return bot->getClass() == CLASS_PRIEST && bot->GetShapeshiftForm() == FORM_SPIRITOFREDEMPTION ? "form" : nullptr;
}

bool IsDisallowedFoodState(PlayerbotAI* botAI, Player* bot) { return DisallowedFoodWhy(botAI, bot) != nullptr; }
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

// The causes a rest writes at most
constexpr size_t REST_HOLD_ROWS = 16;

// PW21 (planner-4): the rest_hold trace's state is the bot's own rest trigger's (RestToFullTrigger::HoldTrace): no
// shared map, no lock, and the rest's end or the bot's logout clears it
RestToFullTrigger* RestTriggerOf(PlayerbotAI* botAI)
{
    return dynamic_cast<RestToFullTrigger*>(botAI->GetAiObjectContext()->GetTrigger("rest to full"));
}

RestToFullTrigger::HoldTrace* HoldTraceOf(PlayerbotAI* botAI)
{
    RestToFullTrigger* const trigger = RestTriggerOf(botAI);
    return trigger ? &trigger->Trace() : nullptr;
}

// Meal asks whether the drink's exits wrote a note
uint32 RestHoldNotes(PlayerbotAI* botAI)
{
    RestToFullTrigger::HoldTrace const* const trace = HoldTraceOf(botAI);
    return trace ? trace->notes : 0;
}

// The seated drink aura's spell (Drinking's aura), 0 none
uint32 DrinkSpell(Player* bot)
{
    for (AuraType const type : {SPELL_AURA_MOD_POWER_REGEN, SPELL_AURA_OBS_MOD_POWER})
        for (AuraEffect const* effect : bot->GetAuraEffectsByType(type))
            if (effect->GetSpellInfo()->AuraInterruptFlags & AURA_INTERRUPT_FLAG_NOT_SEATED)
                return effect->GetSpellInfo()->Id;
    return 0;
}

// Why `drink` was refused before its Execute wrote a row: DrinkAction::isPossible's own reasons, else its Execute
char const* DrinkRefusal(PlayerbotAI* botAI, Player* bot)
{
    if (bot->IsInCombat())
        return "combat";
    if (bot->IsMounted())
        return "mounted";
    if (char const* const why = DisallowedFoodWhy(botAI, bot))
        return why;
    if (bot->HasAura(BG_WS_SPELL_WARSONG_FLAG) || bot->HasAura(BG_WS_SPELL_SILVERWING_FLAG) ||
        bot->HasAura(BG_EY_NETHERSTORM_FLAG_SPELL))
        return "flag";
    if (!botAI->GetAiObjectContext()->GetValue<uint32>("item count", "drink")->Get())
        return "no_item";
    return "execute";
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

    caller = MealCaller(event, ItemUse::Caller::Upkeep);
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
    bool const rest = caller == ItemUse::Caller::Rest;
    // KE5a: the class's mana tool before a drink; a class without one has no such action
    if (auto* const tool = dynamic_cast<ManaToolAction*>(botAI->GetAiObjectContext()->GetAction("mana tool")))
    {
        bool const beforeDrink = needMana && !drinking;
        uint32 const missing = bot->GetMaxPower(POWER_MANA) - bot->GetPower(POWER_MANA);
        Upkeep::ManaToolStep const step =
            Upkeep::ManaToolStepOf(tool->Runs(), beforeDrink, Upkeep::FoodCheat(botAI),
                                   beforeDrink && tool->HealerFirst(), missing, tool->Ready() ? tool->Gain() : 0);
        // before the action is asked: its checks refuse a seated bot
        if (Upkeep::ManaToolStandsUp(step, bot->IsSitState(), eating || drinking))
            bot->SetStandState(UNIT_STAND_STATE_STAND);
        if (step == Upkeep::ManaToolStep::Hold ||
            (step == Upkeep::ManaToolStep::Use && botAI->DoSpecificAction("mana tool", meal, true)))
            return true;
    }
    bool drank = false;
    if (needMana && !drinking)
    {
        // PW21: a refusal whose exit wrote no rest_hold row of its own gets one here
        uint32 const notes = rest ? RestHoldNotes(botAI) : 0;
        drank = botAI->DoSpecificAction("drink", meal, true);
        if (rest && !drank && RestHoldNotes(botAI) == notes)
            NoteHold(botAI, bot, "drink_refused:", DrinkRefusal(botAI, bot));
    }
    else if (rest && needMana)
    {
        std::array<char, 12> id{};
        auto const end = std::to_chars(id.data(), id.data() + id.size(), DrinkSpell(bot)).ptr;
        NoteHold(botAI, bot, "drinking:", std::string_view(id.data(), static_cast<size_t>(end - id.data())));
    }
    bool const started = drank || (needHealth && !eating && botAI->DoSpecificAction("eat", meal, true));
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

void RestToFullAction::HealFirst(PlayerbotAI* botAI, Player* bot)
{
    RestToFullTrigger* const trigger = Upkeep::FoodCheat(botAI) ? nullptr : RestTriggerOf(botAI);
    if (!trigger)
        return;
    trigger->HealFirst();
    NoteHold(botAI, bot, "heal_first:", "asked");
}

bool RestToFullAction::HealsFirst(PlayerbotAI* botAI, Player* bot)
{
    RestToFullTrigger const* const trigger = RestTriggerOf(botAI);
    // The trigger's own flag waits for its next look, so a bot already full reads no
    return trigger && trigger->HealsFirst() &&
           Upkeep::HealFirstGoesOn(true, bot->GetHealthPct(), HealFirstOver(botAI, bot));
}

bool RestToFullAction::HealFirstOver(PlayerbotAI* botAI, Player* bot)
{
    return !bot->IsAlive() || botAI->HasGameClientMaster() || bot->InBattleground();
}

void RestToFullAction::EndHealFirst(PlayerbotAI* botAI)
{
    if (RestToFullTrigger* const trigger = RestTriggerOf(botAI))
        trigger->EndHealFirst();
}

bool RestToFullAction::Rests(PlayerbotAI* botAI)
{
    RestToFullTrigger const* const trigger = RestTriggerOf(botAI);
    AwarenessRules::RecoverFacts recover;
    return (trigger && trigger->Rests()) || (Awareness::RecoverFactsOf(botAI, recover) && recover.resting);
}

bool RestToFullAction::CanDrink(PlayerbotAI* botAI, Player* bot)
{
    return Drinking(bot) || botAI->GetAiObjectContext()->GetValue<uint32>("item count", "drink")->Get() > 0;
}

bool RestToFullAction::NeedMeal(PlayerbotAI* botAI, Player* bot)
{
    AiObjectContext* const context = botAI->GetAiObjectContext();
    bool const needHealth = !bot->IsFullHealth();
    bool const needMana = bot->GetMaxPower(POWER_MANA) && !IsFullMana(bot);
    return (needHealth && (Eating(bot) || context->GetValue<uint32>("item count", "food")->Get() > 0)) ||
           (needMana && CanDrink(botAI, bot)) || ((needHealth || needMana) && Upkeep::FoodCheat(botAI));
}

bool RestToFullAction::MealKeepsFeet(PlayerbotAI* botAI, Player* bot)
{
    // The trigger holds the rest back while the bot walks away from a player (WP68): it gets away on its mount
    if (Awareness::WalksFromPlayer(botAI))
        return false;
    MountRules::MealFacts facts;
    facts.healsFirst = HealsFirst(botAI, bot);
    RestToFullTrigger const* const trigger = RestTriggerOf(botAI);
    facts.rests = trigger && trigger->Rests();
    if (!facts.healsFirst && facts.rests)
    {
        facts.piece = NeedMeal(botAI, bot);
        // A form ridden as a mount is no block: the mount action takes it off
        char const* const state = DisallowedFoodWhy(botAI, bot);
        facts.blocked = state && !(std::string_view(state) == "form" && CheckMountStateAction::RidesForm(bot));
        Player* const master = botAI->GetMaster();
        if (botAI->HasGameClientMaster() && CheckMountStateAction::RidesWith(bot, botAI, master))
        {
            ShapeshiftForm const form = master->GetShapeshiftForm();
            facts.riderLeads =
                master->IsMounted() || form == FORM_TRAVEL || form == FORM_FLIGHT || form == FORM_FLIGHT_EPIC;
        }
    }
    return MountRules::MealDue(facts);
}

bool RestToFullAction::Execute(Event event)
{
    bool const healsFirst = HealsFirst(botAI, bot);
    if (bot->IsMounted())  // isPossible lets it through on the ground only, for a meal due; as RecoverAction
    {
        bot->RemoveAurasByType(SPELL_AURA_MOUNTED);
        SetDuration(REST_STEP_MS);
        return true;
    }
    if (healsFirst && DisallowedFoodWhy(botAI, bot))
        botAI->RemoveShapeshift();
    bool const waits = Upkeep::RestWaitsUnfed(healsFirst, bot->IsUnderWater());
    bool const needHealth = !bot->IsFullHealth();
    bool const needMana = bot->GetMaxPower(POWER_MANA) && !IsFullMana(bot);
    // a meal is needed only when one runs or the bot has a piece for it: with nothing to eat or drink the rest gives
    // the tick up as before, so a walk goes on
    bool const needMeal = NeedMeal(botAI, bot);
    // WP67a: a player the bot keeps away from came near: the steering layer leads it off first
    if (needMeal)
        Steering::GuardRest(botAI);
    // recover's meal has none of these holds: its stay is itself a layer entry
    bool const moving = bot->isMoving();
    bool const layer = Steering::Active(botAI);
    bool const loot = AI_VALUE(bool, "has available loot");
    bool const combat = bot->IsInCombat();
    if (Upkeep::RestStepOf(needMeal || waits, moving, layer, loot, combat) == Upkeep::RestStep::Hold)
        NoteHold(botAI, bot, "hold:", moving ? "moving" : (layer ? "layer" : (loot ? "loot" : "combat")));
    else if (!Meal(botAI, bot, event, ItemUse::Caller::Rest))
    {
        if (!waits)
            return false;
        NoteHold(botAI, bot, "heal_first:", "no_meal");
        if (bot->getStandState() == UNIT_STAND_STATE_STAND)
            bot->SetStandState(UNIT_STAND_STATE_SIT);
    }

    SetDuration(REST_STEP_MS);
    return true;
}

// The combat flag is no refusal: it lingers after a kill, and the rest holds its tick through it (RestStepOf)
bool RestToFullAction::isPossible()
{
    char const* const state = DisallowedFoodWhy(botAI, bot);
    char const* const why = bot->IsMounted() ? "mounted" : state;
    if (!why)
        return true;
    // CN24h: a mount on the ground and a druid's form are no reason to go back hurt (Execute takes them off). Under
    // water the form stays: `aquatic form` would take it again at once, and break the meal
    bool const form = state && std::string_view(state) == "form" && bot->getClass() == CLASS_DRUID;
    bool const inAir = bot->IsFlying() || CheckMountStateAction::FlyerInTheAir(bot);
    if ((!state || (form && !bot->IsUnderWater())) && !inAir && HealsFirst(botAI, bot))
        return true;
    // AX3: nor is a mount on the ground a reason to leave a meal
    if (bot->IsMounted() && !state && !inAir && MealKeepsFeet(botAI, bot))
        return true;
    NoteHold(botAI, bot, "disallowed:", why);
    return false;
}

void RestToFullAction::NoteHold(PlayerbotAI* botAI, Player* bot, std::string_view cause, std::string_view detail)
{
    RestToFullTrigger::HoldTrace* const seen = HoldTraceOf(botAI);
    if (!seen)
        return;
    uint32 const now = getMSTime();
    if (!seen->lastMs || getMSTimeDiff(seen->lastMs, now) > NO_MEAL_REST_GAP_MS)
    {
        seen->restMs = now;
        seen->causes.clear();
    }
    seen->lastMs = now;
    ++seen->notes;
    // one row per cause a rest
    for (std::string const& seenCause : seen->causes)
        if (seenCause.size() == cause.size() + detail.size() && seenCause.starts_with(cause) &&
            seenCause.ends_with(detail))
            return;
    if (seen->causes.size() >= REST_HOLD_ROWS)
        return;
    std::string word(cause);
    word.append(detail);
    seen->causes.push_back(word);
    uint32 const restMs = seen->restMs;

    Engine* const engine = botAI->GetCurrentEngine();
    std::string const action = engine && !engine->GetLastTried().empty() ? engine->GetLastTried() : "-";
    float const mana = bot->GetMaxPower(POWER_MANA) ? bot->GetPowerPct(POWER_MANA) : -1.0f;
    uint32 const drinks = botAI->GetAiObjectContext()->GetValue<uint32>("item count", "drink")->Get();
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "rest_hold", word, mana,
                       {{bot->IsSitState() ? "sit" : "stand", static_cast<float>(bot->getStandState())},
                        {"drinking", Drinking(bot) ? 1.0f : 0.0f},
                        {"food_n", static_cast<float>(drinks)},
                        {"held_s", static_cast<float>(getMSTimeDiff(restMs, now)) / IN_MILLISECONDS},
                        {action, 0.0f}});
}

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
