/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "HoldOffAction.h"

#include <algorithm>
#include <limits>
#include <vector>

#include "BotSkill.h"
#include "CombatManager.h"
#include "EnemyPicture.h"
#include "Event.h"
#include "HinderPress.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "ReachRule.h"
#include "SkillChoice.h"
#include "SpellAuraEffects.h"
#include "SplitMix64.h"
#include "Steering.h"
#include "TacticGate.h"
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

// How much longer a root, or a slow that another put on him, holds him; 0: free
uint32 HeldMs(Player const* foe)
{
    uint32 left = 0;
    for (AuraType const type : {SPELL_AURA_MOD_DECREASE_SPEED, SPELL_AURA_MOD_ROOT})
        for (AuraEffect const* effect : foe->GetAuraEffectsByType(type))
        {
            if (type == SPELL_AURA_MOD_DECREASE_SPEED &&
                (effect->GetAmount() >= 0 || effect->GetCasterGUID() == foe->GetGUID()))
                continue;
            if (effect->GetBase()->IsPermanent())
                return std::numeric_limits<uint32>::max();
            left = std::max(left, static_cast<uint32>(std::max(0, effect->GetBase()->GetDuration())));
        }
    return left;
}

// The nearest enemy player who fights at hand, has `victim` (the bot or a mate) selected, stands at it and is free to
// strike. The bot goes by nobody it does not see. `freeOnly`: of those whom no slow or root holds for much longer
Player* AtHand(Player* bot, Player* victim, bool freeOnly = false)
{
    Player* nearest = nullptr;
    for (auto const& [guid, reference] : victim->GetCombatManager().GetPvPCombatRefs())
    {
        Unit* const other = reference->GetOther(victim);
        Player* const foe = other ? other->ToPlayer() : nullptr;
        if (!foe || !foe->IsAlive() || foe->GetMap() != bot->GetMap() || foe->GetTarget() != victim->GetGUID() ||
            foe->HasUnitState(UNIT_STATE_CONTROLLED) || !FightsAtHand(foe) ||
            victim->GetDistance(foe) > HinderRules::AT_HAND_YARDS || !bot->CanSeeOrDetect(foe) ||
            (freeOnly && !HinderRules::SlowDue({.heldMs = HeldMs(foe)})))
            continue;
        if (!nearest || victim->GetExactDistSq(foe) < victim->GetExactDistSq(nearest))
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

// Whether the bot thinks of the one who is on a mate: one draw for each stretch of that enemy, by its Teamwork [E].
// One on itself it never forgets
bool ThinksOfMate(PlayerbotAI* botAI, Player* bot, Player* foe)
{
    constexpr std::uint8_t AT_SKILL_1 = 40;
    constexpr std::uint8_t AT_SKILL_99 = 98;
    constexpr char const* KEY = "slows who is on a mate";
    constexpr uint32 THOUGHT_MS = 10000;
    BotSkill const& skill = botAI->GetBotSkill();
    std::uint8_t const chance = SkillUseChance(AT_SKILL_1, AT_SKILL_99, skill.GetAttribute(BotAttribute::Teamwork),
                                               sPlayerbotAIConfig.SkillGate.CurveExponent);
    uint64 const thought = static_cast<uint64>(foe->GetGUID().GetCounter()) << 32 | getMSTime() / THOUGHT_MS;
    return SkillAnswer(skill.Full(), true, chance, bot->GetGUID().GetCounter(), ChoiceKey(KEY), SplitMix64(thought));
}

// Whom the slow is for: the free attacker at hand of the first victim in HinderRules::SlowRank's order
Player* ToSlow(PlayerbotAI* botAI, Player* bot)
{
    if (Player* const own = AtHand(bot, bot, true); own && PlayerbotAI::IsRanged(bot, true))
        return own;
    if (!Tune::Value(botAI, Tune::Key::SlowMate, true))
        return nullptr;
    Player* found = nullptr;
    int best = HinderRules::NONE;
    for (Player* const mate : ReachRule::MembersInReach(bot))
    {
        if (mate == bot || !mate->IsAlive())
            continue;
        Player* const foe = AtHand(bot, mate, true);
        if (!foe)
            continue;
        // The roles are asked only now: few ticks get here
        int const rank = HinderRules::SlowRank(
            PlayerbotAI::IsHeal(bot, true), PlayerbotAI::IsRanged(bot, true),
            {.heals = PlayerbotAI::IsHeal(mate, true), .ranged = PlayerbotAI::IsRanged(mate, true)});
        if (rank != HinderRules::NONE && (!found || rank < best))
        {
            found = foe;
            best = rank;
        }
    }
    return found && ThinksOfMate(botAI, bot, found) ? found : nullptr;
}

// What speaks against a press now: a healer's patient or the bot's own target (HinderRules::SlowDue)
HinderRules::SlowFacts Urgency(PlayerbotAI* botAI, Player* bot)
{
    HinderRules::SlowFacts facts;
    facts.sincePressMs = WorldPvp::SinceHeldOff(botAI, getMSTime());
    if (PlayerbotAI::IsHeal(bot, true))
        for (Player const* member : ReachRule::MembersInReach(bot))
            if (member->IsAlive())
                facts.patientPct = std::min(facts.patientPct, member->GetHealthPct());
    Unit const* const target = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
    if (target && target->IsPlayer() && target->IsAlive())
        facts.targetPct = target->GetHealthPct();
    return facts;
}

// The press was made: the fight may step back, the clock starts, and the world log's row
void Held(PlayerbotAI* botAI, Player* bot, Player* foe, HinderRules::Hold hold, char const* choice)
{
    // A press for a mate answers nothing on the bot itself
    bool const own = foe->GetTarget() == bot->GetGUID();
    // Who shoots needs room for it whatever holds or slows him: from here on the fight may step back at once, not only
    // when he stands at arm's length again. Hunters opened on at level 80 won 23 % instead of 17 % (3,200 fights,
    // 2026-12-23); a caster casts beside him as well, the step gained mages and warlocks nothing
    if (own && HinderRules::PursuerOf(bot->getClass(), false, false) == HinderRules::Pursuer::Shooter)
        Steering::FightAllow(botAI, Steering::FightRow::Back, true);
    uint32 const nowMs = getMSTime();
    if (WorldLog::Active())
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::FightAnswer, choice, HinderRules::Word(hold),
                           static_cast<float>(WorldPvp::SinceOpened(botAI, nowMs)),
                           {{"class", static_cast<float>(foe->getClass())},
                            {"levels", static_cast<float>(foe->GetLevel()) - static_cast<float>(bot->GetLevel())}},
                           foe->GetGUID().GetCounter());
    WorldPvp::NoteHeldOff(botAI, nowMs);
    if (own)
        WorldPvp::NoteAnswered(botAI);
}
}  // namespace

bool AttackerAtHandTrigger::IsActive()
{
    bool const arena = bot->InArena();
    return bot->GetCombatManager().HasPvPCombat() &&
           Tune::Value(botAI, Tune::Key::HoldOff, arena || !bot->InBattleground()) &&
           WorldPvp::SinceHeldOff(botAI, getMSTime()) >= HinderRules::AGAIN_MS && AtHand(bot, bot) &&
           PlayerbotAI::IsRanged(bot, true) &&
           // In arenas it wins where nobody heals and gains nothing beside healers (positioning's and matchups' trials)
           (!arena || Tune::Value(botAI, Tune::Key::HoldOff, !SomebodyHeals(botAI, bot)));
}

bool HoldOffAction::Execute(Event /*event*/)
{
    Player* const foe = AtHand(bot, bot);
    HinderRules::Hold hold;
    if (!foe || Hinder::PressAt(botAI, foe, true, true, hold) != Hinder::Press::Pressed)
        return false;
    Held(botAI, bot, foe, hold, WorldPvp::OpenedOn(botAI) == OpenedOnRules::Phase::Opened ? "break" : "hold");
    return true;
}

bool AttackerUnslowedTrigger::IsActive()
{
    // Cheapest first: this runs every tick
    if (!bot->GetCombatManager().HasPvPCombat() || !bot->InArena() || !Tune::Value(botAI, Tune::Key::HoldOff, true) ||
        WorldPvp::SinceHeldOff(botAI, getMSTime()) < HinderRules::SLOW_GUARD_MS || !ToSlow(botAI, bot))
        return false;
    // Without a healer in the match "attacker at hand" has every tool
    return SomebodyHeals(botAI, bot) && HinderRules::SlowDue(Urgency(botAI, bot));
}

bool HoldOffSlowAction::Execute(Event /*event*/)
{
    Player* const foe = ToSlow(botAI, bot);
    HinderRules::Hold hold;
    if (!foe || Hinder::PressAt(botAI, foe, true, true, hold, true) != Hinder::Press::Pressed)
        return false;
    Held(botAI, bot, foe, hold, foe->GetTarget() == bot->GetGUID() ? "slow" : "peel");
    return true;
}
