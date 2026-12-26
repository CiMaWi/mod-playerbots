/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "HoldOffAction.h"

#include <algorithm>
#include <vector>

#include "CombatManager.h"
#include "EnemyPicture.h"
#include "Event.h"
#include "HinderPress.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "ReachRule.h"
#include "Steering.h"
#include "Timer.h"
#include "Tune.h"
#include "WorldLog.h"
#include "WorldPvp.h"

namespace
{
bool FightsAtHand(Player const* player)
{
    return HinderRules::PursuerOf(player->getClass(), player->IsInFeralForm(),
                                  player->HasUnitState(UNIT_STATE_CASTING)) == HinderRules::Pursuer::Contact;
}

// The nearest enemy player who fights at hand, has the bot selected, stands at it and is free to strike. The bot goes
// by nobody it does not see
Player* AtHand(Player* bot)
{
    Player* nearest = nullptr;
    for (auto const& [guid, reference] : bot->GetCombatManager().GetPvPCombatRefs())
    {
        Unit* const other = reference->GetOther(bot);
        Player* const foe = other ? other->ToPlayer() : nullptr;
        if (!foe || !foe->IsAlive() || foe->GetMap() != bot->GetMap() || foe->GetTarget() != bot->GetGUID() ||
            foe->HasUnitState(UNIT_STATE_CONTROLLED) || !FightsAtHand(foe) ||
            bot->GetDistance(foe) > HinderRules::AT_HAND_YARDS || !bot->CanSeeOrDetect(foe))
            continue;
        if (!nearest || bot->GetExactDistSq(foe) < bot->GetExactDistSq(nearest))
            nearest = foe;
    }
    return nearest;
}

// Whether anybody in the match heals, as far as the bot knows: its own team by the group, the enemies by what it saw
bool SomebodyHeals(PlayerbotAI* botAI, Player* bot)
{
    std::vector<Player*> const team = ReachRule::MembersInReach(bot);
    return std::any_of(team.begin(), team.end(), [](Player* member) { return PlayerbotAI::IsHeal(member, true); }) ||
           EnemyPicture::HealerMet(botAI);
}
}  // namespace

bool AttackerAtHandTrigger::IsActive()
{
    bool const arena = bot->InArena();
    return bot->GetCombatManager().HasPvPCombat() &&
           Tune::Value(botAI, Tune::Key::HoldOff, arena || !bot->InBattleground()) &&
           WorldPvp::SinceHeldOff(botAI, getMSTime()) >= HinderRules::AGAIN_MS && AtHand(bot) &&
           PlayerbotAI::IsRanged(bot, true) &&
           // In arenas it wins where nobody heals and gains nothing beside healers (positioning's and matchups' trials)
           (!arena || Tune::Value(botAI, Tune::Key::HoldOff, !SomebodyHeals(botAI, bot)));
}

bool HoldOffAction::Execute(Event /*event*/)
{
    Player* const foe = AtHand(bot);
    HinderRules::Hold hold;
    if (!foe || Hinder::PressAt(botAI, foe, true, true, hold) != Hinder::Press::Pressed)
        return false;
    // Who shoots needs room for it whatever holds or slows him: from here on the fight may step back at once, not only
    // when he stands at arm's length again. Hunters opened on at level 80 won 23 % instead of 17 % (3,200 fights,
    // 2026-12-23); a caster casts beside him as well, the step gained mages and warlocks nothing
    if (HinderRules::PursuerOf(bot->getClass(), false, false) == HinderRules::Pursuer::Shooter)
        Steering::FightAllow(botAI, Steering::FightRow::Back, true);
    bool const first = WorldPvp::OpenedOn(botAI) == OpenedOnRules::Phase::Opened;
    uint32 const nowMs = getMSTime();
    if (WorldLog::Active())
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::FightAnswer, first ? "break" : "hold",
                           HinderRules::Word(hold), static_cast<float>(WorldPvp::SinceOpened(botAI, nowMs)),
                           {{"class", static_cast<float>(foe->getClass())},
                            {"levels", static_cast<float>(foe->GetLevel()) - static_cast<float>(bot->GetLevel())}},
                           foe->GetGUID().GetCounter());
    WorldPvp::NoteHeldOff(botAI, nowMs);
    WorldPvp::NoteAnswered(botAI);
    return true;
}
