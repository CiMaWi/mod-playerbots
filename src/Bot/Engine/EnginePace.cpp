/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "EnginePace.h"

#include <algorithm>
#include <limits>
#include <string>
#include <vector>

#include "BotSkill.h"
#include "GenericSpellActions.h"
#include "ItemFightActions.h"
#include "ItemUsable.h"
#include "MovementActions.h"
#include "NameIds.h"
#include "PetCast.h"
#include "Playerbots.h"
#include "SpellHistory.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include "UseItemAction.h"

EnginePass EnginePace::Begin(bool reaction, bool minimal)
{
    if (minimal || !botAI->PaceRuns())
        return EnginePass();

    BotSkill& skill = botAI->GetBotSkill();
    // Before the combat flag the opener is pressed: known to the pace, but never held
    return EnginePass(skill.GetPace(), skill.GetHesitation(), reaction ? 1 : 0, botAI->BusyMs(),
                      botAI->GetBot()->IsInCombat(), !reaction, getMSTime());
}

EnginePace::Button const& EnginePace::ButtonOf(Action* action)
{
    auto const it = buttons.find(action);
    if (it != buttons.end())
        return it->second;

    Button button;
    if (CastSpellAction* const cast = dynamic_cast<CastSpellAction*>(action))
    {
        std::string const spell = cast->getSpell();
        if (spell != "auto shot" && !dynamic_cast<CastShootAction*>(action))
        {
            button.Press = true;
            button.SpellId = botAI->GetAiObjectContext()->GetValue<uint32>("spell id", spell);
        }
    }
    else if (UseItemAction* const item = dynamic_cast<UseItemAction*>(action);
             item && item->UsedBy() == ItemUse::Caller::Fight)
    {
        button.Press = true;
        button.Item = item;
        button.Id = Pace::ItemButton(NameIds::Of(item->ItemName()));
    }
    else if (dynamic_cast<UseItemFightAction*>(action))
    {
        button.Press = true;
        button.Offer = true;
    }
    else if (action->getName() == "strike totem" || action->getName() == "search hidden")
        button.Press = true;  // it casts what fits, on the global cooldown

    return buttons.emplace(action, button).first->second;
}

PacePass::Row EnginePace::RowOf(Action* action, float rank, uint8 marks)
{
    Button const& button = ButtonOf(action);
    PacePass::Row row;
    row.Rank = rank;
    row.Marks = marks;
    row.Dated = botAI->GetBotSkill().Reactions().Answers();
    // A tactic's own cast or trinket is no spell action; what it answers has a date
    row.Press = button.Press || (row.Dated && !dynamic_cast<MovementAction*>(action));
    row.Id = button.SpellId ? Pace::SpellButton(button.SpellId->Get()) : button.Id;
    if (button.Offer)
        if (ItemUse::UsableEntry const* const entry = ItemUse::OfferedEntry(botAI, ItemUse::FightOffer(botAI)))
            row.Id = Pace::ItemButton(entry->item.entry);

    if (row.Press && botAI->GetBotSkill().GetPace().Opening)
        row.Global = OnGlobal(button, row.Id);

    return row;
}

bool EnginePace::Goes(EnginePass& pass, PacePass::Row const& row, Action* action)
{
    Player* const bot = botAI->GetBot();
    auto const load = [this, bot]
    {
        SkillReaction::Load now;
        now.Enemies =
            static_cast<uint8>(std::min<std::size_t>(bot->getAttackers().size(), std::numeric_limits<uint8>::max()));
        now.HealthPct = static_cast<uint8>(std::min(bot->GetHealthPct(), 100.0f));
        now.LostControl = bot->HasUnitState(UNIT_STATE_LOST_CONTROL);
        now.OpenEvents =
            static_cast<uint8>(SkillReaction::OpenEvents(botAI->GetBotSkill().Reactions().GetRing(), getMSTime()));
        return now;
    };
    return pass.Goes(row, load, [&] { return CooldownOver(ButtonOf(action), row.Id); });
}

Pace::GoingOut EnginePace::GoesOut(PacePass::Row const& row) const
{
    return Pace::GoingOut(&botAI->GetBotSkill().GetPace(), PacePass::Counts(row) ? row.Id : 0);
}

void EnginePace::Went(PacePass::Row const& row)
{
    if (PacePass::Counts(row))
        Pace::Press(botAI->GetBotSkill().GetPace(), row.Id, row.Rank, getMSTime(), row.Global);
}

bool EnginePace::OnGlobal(Button const& button, uint32 id) const
{
    // No item of a fight begins a global cooldown (Spell.dbc), nor does a pet's spell begin the bot's
    if (!button.SpellId)
        return false;

    SpellInfo const* const info = sSpellMgr->GetSpellInfo(id);
    return info && info->StartRecoveryCategory != 0 && !PetCasts(botAI->GetBot(), id);
}

bool EnginePace::CooldownOver(Button const& button, uint32 id) const
{
    Player* const bot = botAI->GetBot();
    if (button.SpellId)
    {
        // A pet's spell cools down on the pet
        Unit const* const caster = PetCasts(bot, id) ? static_cast<Unit const*>(bot->GetPet()) : bot;
        return !caster->GetSpellHistory()->HasCooldown(id);
    }

    // The offer names only what is ready
    if (!button.Item)
        return true;

    std::vector<Item*> const items =
        botAI->GetAiObjectContext()->GetValue<std::vector<Item*>>("inventory items", button.Item->ItemName())->Get();
    if (items.empty())
        return false;

    ItemTemplate const* const proto = items.front()->GetTemplate();
    for (_Spell const& use : proto->Spells)
        if (use.SpellId > 0 && use.SpellTrigger == ITEM_SPELLTRIGGER_ON_USE &&
            bot->GetSpellHistory()->HasCooldown(static_cast<uint32>(use.SpellId), proto->ItemId))
            return false;

    return true;
}
