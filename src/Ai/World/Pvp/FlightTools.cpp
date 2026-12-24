/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "FlightTools.h"

#include <algorithm>
#include <cmath>

#include "AiObjectContext.h"
#include "CastSource.h"
#include "DruidShapeshiftActions.h"
#include "FlightToolRules.h"
#include "LeapLanding.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "SurvivalPick.h"

namespace FlightTools
{
namespace
{
using FlightToolRules::Runner;
using FlightToolRules::Tool;

// A leap goes where the bot looks: the pursuer must be behind it
constexpr float BEHIND_ARC = 1.2f * static_cast<float>(M_PI);

// What it rides or has turned into takes it away faster than a tool would; a flying bot could not cast one either
bool Carried(Player const* bot)
{
    switch (bot->GetShapeshiftForm())
    {
        case FORM_TRAVEL:
        case FORM_GHOSTWOLF:
        case FORM_FLIGHT:
        case FORM_FLIGHT_EPIC:
            return true;
        case FORM_AQUA:
            return bot->IsInWater();
        default:
            return bot->IsMounted();
    }
}

Runner RunnerOf(Player* bot, Unit const* pursuer)
{
    Runner runner;
    runner.playerClass = bot->getClass();
    runner.yards = pursuer ? bot->GetDistance(pursuer) : 0.0f;
    runner.moves = bot->isMoving() && pursuer && !bot->HasInArc(BEHIND_ARC, pursuer);
    runner.slowed = bot->HasAuraType(SPELL_AURA_MOD_DECREASE_SPEED) || bot->HasAuraType(SPELL_AURA_MOD_ROOT);
    int32 const gain = bot->GetMaxPositiveAuraModifier(
        SPELL_AURA_MOD_INCREASE_SPEED, [](AuraEffect const* effect) { return !effect->GetBase()->IsPassive(); });
    runner.faster = FlightToolRules::SpedUp(Carried(bot), bot->GetSpeedRate(MOVE_RUN), gain);
    runner.cat = bot->GetShapeshiftForm() == FORM_CAT;
    runner.underSky = bot->IsOutdoors();
    return runner;
}

// The tool's spell when the bot can press it on the run, else 0
uint32 ReadySpell(PlayerbotAI* botAI, Player* bot, Tool const& tool)
{
    uint32 const spell = botAI->GetAiObjectContext()->GetValue<uint32>("spell id", tool.spell)->Get();
    SpellInfo const* const info = spell ? sSpellMgr->GetSpellInfo(spell) : nullptr;
    // Some are instant by a talent only
    return info && !info->CalcCastTime(bot) && Survival::Ready(bot, spell) ? spell : 0;
}
}  // namespace

bool Ready(PlayerbotAI* botAI)
{
    Player* const bot = botAI->GetBot();
    Runner const runner = RunnerOf(bot, nullptr);
    return std::any_of(FlightToolRules::TOOLS.begin(), FlightToolRules::TOOLS.end(), [&](Tool const& tool)
                       { return FlightToolRules::Serves(tool, runner) && ReadySpell(botAI, bot, tool); });
}

Pressed Guard(PlayerbotAI* botAI)
{
    Player* const bot = botAI->GetBot();
    // One that hid would show itself again
    if (bot->HasUnitState(UNIT_STATE_CASTING) || bot->HasStealthAura())
        return {};
    Survival::Pick const pick = Survival::PickFor(botAI, Survival::Use::Flight);
    CastSourceScope const castSource(botAI, pick.source);
    Unit* const target = pick.spellId ? ObjectAccessor::GetUnit(*bot, pick.target) : nullptr;
    if (!target || !botAI->CanCastSpell(pick.spellId, target) || !botAI->CastSpell(pick.spellId, target))
        return {};
    return {pick.spellId, "guard", pick.reason};
}

Pressed Away(PlayerbotAI* botAI, Unit* pursuer)
{
    Player* const bot = botAI->GetBot();
    if (bot->HasUnitState(UNIT_STATE_CASTING))
        return {};
    CastSourceScope const castSource(botAI, ESCAPE_PRESS_SOURCE);  // every tool gets the bot away
    Runner const runner = RunnerOf(bot, pursuer);
    for (int next = FlightToolRules::Next(runner, 0); next != FlightToolRules::NONE;
         next = FlightToolRules::Next(runner, static_cast<std::size_t>(next) + 1))
    {
        Tool const& tool = FlightToolRules::TOOLS[next];
        uint32 const spell = ReadySpell(botAI, bot, tool);
        if (tool.way == FlightToolRules::Way::Leap && spell && !LeapLanding::Holds(bot, pursuer, spell))
            continue;
        if (!spell || !botAI->CanCastSpell(spell, bot))
            continue;
        // CanCastSpell lets a form that forbids the spell through; LeaveFormFor also asks what else would refuse it
        if (tool.way == FlightToolRules::Way::Shape && !druid::LeaveFormFor(botAI, tool.spell, bot).empty())
        {
            // A prowling cat would show itself
            if (bot->HasStealthAura())
                continue;
            bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);
        }
        if (botAI->CastSpell(spell, bot))
            return {spell, "away", FlightToolRules::Word(tool.way)};
    }
    return {};
}
}  // namespace FlightTools
