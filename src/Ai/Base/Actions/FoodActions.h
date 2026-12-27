/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_FOODACTIONS_H
#define PLAYERBOTS_FOODACTIONS_H

#include <string_view>

#include "Define.h"
#include "SpellAuraDefines.h"
#include "UseItemAction.h"

class AuraApplication;
class SpellInfo;
class Unit;

class PlayerbotAI;

class DrinkAction : public UseItemAction
{
public:
    DrinkAction(PlayerbotAI* botAI) : UseItemAction(botAI, "drink", false, "", ItemUse::Caller::Upkeep) {}

    bool Execute(Event event) override;
    bool isUseful() override;
    bool isPossible() override;

private:
    uint32 _noMealMs{0};  // the last refusal for want of a drink (NQ27's rest row)
};

class EatAction : public UseItemAction
{
public:
    // "food" is the inventory category; the action and chat command are named "eat".
    EatAction(PlayerbotAI* botAI) : UseItemAction(botAI, "eat", false, "food", ItemUse::Caller::Upkeep) {}

    bool Execute(Event event) override;
    bool isUseful() override;
    bool isPossible() override;

private:
    uint32 _noMealMs{0};  // the last refusal for want of food (NQ27's rest row)
};

// NQ31 (NQ.19): a hurt bot eats and drinks to full before its order goes on, as it loots first. It starts the half
// of the meal still missing (a drink first, as the base AI ordered them; both run together), then sits while a meal
// of a pool it still fills runs. A bot with nothing to eat or drink goes on and regains as the game gives; one that
// heals first (HealFirst) sits until its health is back
class RestToFullAction : public Action
{
public:
    RestToFullAction(PlayerbotAI* botAI) : Action(botAI, "rest to full") {}

    bool Execute(Event event) override;
    bool isPossible() override;

    // CN24h (CN.65): the bot heals to full health before its order goes on, whatever its health is now and with no food
    // too. A food-cheat bot has no rest to full (UseFoodStrategy): nothing is asked of it
    static void HealFirst(PlayerbotAI* botAI, Player* bot);
    static bool HealsFirst(PlayerbotAI* botAI, Player* bot);
    // No order of its own to go back to: it is dead, follows a person or is in a battleground
    static bool HealFirstOver(PlayerbotAI* botAI, Player* bot);
    // At a death: the dead engine polls no rest, so the trigger could not end it itself
    static void EndHealFirst(PlayerbotAI* botAI);

    // AX3: the meal that keeps the bot off its mount (MountRules::MealDue)
    static bool MealKeepsFeet(PlayerbotAI* botAI, Player* bot);
    // AX18: a rest runs, the rest to full or awareness's `recover`
    static bool Rests(PlayerbotAI* botAI);
    // A drink runs or the bags hold one (a food cheat's conjured one is not counted)
    static bool CanDrink(PlayerbotAI* botAI, Player* bot);
    // A meal runs or the bot has a piece for what it lacks (a food cheat needs none)
    static bool NeedMeal(PlayerbotAI* botAI, Player* bot);

    // NQ31, AS15 (AS.57): the rest's meal step, one for the rest to full and awareness's `recover`: the class's mana
    // tool before a drink (KE5a), a drink when mana is short and none runs, else food when health is short and none
    // runs; true while a meal started or runs. AT2a: `caller` is who eats (Rest or Recover), the word of the uses' rows
    static bool Meal(PlayerbotAI* botAI, Player* bot, Event event, ItemUse::Caller caller);

    // AT8 (awareness-3): a food or drink aura runs and its pool is still short, so the bot is to stay seated
    static bool MealRuns(Player* bot);

    // PT8: a meal-seated bot out of combat starts no cast that can wait (Upkeep::CastKeepsMeal): the cast's usefulness
    // and PlayerbotAI::CastSpell ask it before the stand, the master's calm tick with no spell. A heal (direct or over
    // time) of another unit below Playerbots.CriticalHealth still stands the bot
    static bool CastKeepsMeal(Player* bot, SpellInfo const* spellInfo = nullptr, Unit* target = nullptr);

    // AT8 (awareness-3): one `upkeep meal_cut` row when a meal's aura goes before its end with a pool still to fill
    static void NoteCut(PlayerbotAI* botAI, Player* bot, AuraApplication const* aurApp, AuraRemoveMode mode);

    // PW21 (planner-4), a trace: one `upkeep rest_hold` row when a rest's exit with no row of its own changes its
    // cause (`cause` + `detail`, e.g. "check:" + "busy"); at most a few rows a rest, the rest's end or a 30 s gap
    // starts a new one (the state is the bot's rest trigger's, RestToFullTrigger::HoldTrace). It changes no decision
    static void NoteHold(PlayerbotAI* botAI, Player* bot, std::string_view cause, std::string_view detail = {});
};

#endif
