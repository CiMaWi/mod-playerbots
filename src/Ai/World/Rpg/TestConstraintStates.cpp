/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "TestConstraintStates.h"

#include <string>
#include <type_traits>

#include "Awareness.h"
#include "BotKind.h"
#include "BotSkill.h"
#include "BotTravel.h"
#include "CombatRecord.h"
#include "EventLog.h"
#include "GoalInterface.h"
#include "ItemWorthRules.h"
#include "Log.h"
#include "NewRpgInternal.h"
#include "NewRpgStatusEnd.h"
#include "PlannerBotState.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "SpellAuras.h"
#include "TacticStrategies.h"
#include "TestConstraints.h"
#include "TestOrders.h"
#include "Timer.h"
#include "Tune.h"
#include "Without.h"
#include "WorldLog.h"

namespace
{
// nofight: immune to NPCs, no creature fights the unit (Unit::_IsValidAttackTarget); the flag ends its PvE combat
void SetNoFight(Unit* unit, bool on)
{
    if (!unit)
        return;
    if (unit->IsImmuneToNPC() != on)
        unit->SetImmuneToNPC(on);
    // A hit of the unit's own that lands after the flag (a spell in flight, a swing) begins a fight no creature can
    // answer and nothing ends: the unit would stay in combat, and an order with a trip waits for combat's end
    else if (on && unit->IsInCombat())
        unit->GetCombatManager().EndAllPvECombat();
}

void NoFight(Player& bot, bool on)
{
    SetNoFight(&bot, on);
    for (Unit* controlled : bot.m_Controlled)
        SetNoFight(controlled, on);
}

void ApplyNoFight(Player& bot)
{
    bool const first = !bot.IsImmuneToNPC();
    NoFight(bot, true);
    if (first)
        TravelOrders::DropOwnTarget(bot);
}
void UndoNoFight(Player& bot) { NoFight(bot, false); }
void ApplyNoDamage(Player& bot) { bot.SetCommandStatusOn(CHEAT_GOD); }
void UndoNoDamage(Player& bot) { bot.SetCommandStatusOff(CHEAT_GOD); }
// clientlog: the core's mark off; back as at a login (Playerbots.cpp OnPlayerLoadFromDB) when it is turned off
void ApplyClientLog(Player& bot) { bot.SetUnlimitedQuestLog(false); }
void UndoClientLog(Player& bot) { bot.SetUnlimitedQuestLog(BotKind::NoClientPlays(&bot)); }
// casttrace on: the combat record's hooks find the bot (a no-op once it is in the record's registry; KeepStates
// repeats it). Off: out of the registry, and the known abilities are written again once it is set again.
void ApplyCombatTrace(Player& bot) { CombatRecord::Track(&bot); }
void UndoCombatTrace(Player& bot)
{
    CombatRecord::Untrack(&bot);
    if (PlayerbotAI* botAI = GET_PLAYERBOT_AI(&bot))
        botAI->combatKnownTraced = false;
}
// slow: the snare renewed to its full length while no flight is under way, so a flight the case causes begins held;
// during a flight it runs out or a get-free tool ends it (awareness-2 AS12b)
void ApplySlow(Player& bot)
{
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(&bot);
    if (botAI && Awareness::Fleeing(botAI))
        return;
    if (Aura* aura = bot.GetAura(TestConstraints::SLOW_SPELL))
        aura->RefreshDuration();
    else
        bot.AddAura(TestConstraints::SLOW_SPELL, &bot);
}
void UndoSlow(Player& bot) { bot.RemoveAurasDueToSpell(TestConstraints::SLOW_SPELL); }
// tactics (CF.335): the strategies of the mask `after` go into the engines, those only `before` wanted leave; a row
// of a base scope stays in an engine of that context (TacticStrategies.h, the same rows AiFactory adds)
void SyncTacticStrategies(Player& bot, uint32 before, uint32 after)
{
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(&bot);
    if (!botAI)
        return;
    TacticContext const built = ClassifyTacticContext(bot.InArena(), bot.InBattleground(), false);
    for (TacticStrategyRow const& row : TACTIC_STRATEGY_ROWS)
    {
        BotState const state = row.Engine == TacticEngine::Combat ? BOT_STATE_COMBAT : BOT_STATE_NON_COMBAT;
        bool const was = TacticRowWanted(row, before, built);
        bool const is = TacticRowWanted(row, after, built);
        if (is && !botAI->HasStrategy(row.Strategy, state))
            botAI->ChangeStrategy(std::string("+") + row.Strategy, state);
        else if (was && !is && botAI->HasStrategy(row.Strategy, state))
            botAI->ChangeStrategy(std::string("-") + row.Strategy, state);
    }
}
// Kept at every update too: a strategy missing (an engine built again) is added, nothing else changes
void ApplyTactics(Player& bot)
{
    if (PlayerbotAI* botAI = GET_PLAYERBOT_AI(&bot))
        SyncTacticStrategies(bot, botAI->GetTacticMask(), botAI->GetTacticMask());
}
void UndoTactics(Player& bot)
{
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(&bot);
    if (!botAI)
        return;
    uint32 const before = botAI->GetTacticMask();
    botAI->SetTacticMask(0);
    botAI->testTune.reset();
    botAI->testWithout.reset();
    SyncTacticStrategies(bot, before, 0);
}

// The rows with an apply and undo (TestConstraints::APPLIED); the other rows only set a bit their reader checks
constexpr TestConstraints::StateOps<Player> STATE_OPS[] = {
    {TestConstraints::NOFIGHT, ApplyNoFight, UndoNoFight},
    {TestConstraints::NODAMAGE, ApplyNoDamage, UndoNoDamage},
    {TestConstraints::CASTTRACE, ApplyCombatTrace, UndoCombatTrace},
    {TestConstraints::CLIENTLOG, ApplyClientLog, UndoClientLog},
    {TestConstraints::SLOW, ApplySlow, UndoSlow},
    {TestConstraints::TACTICS, ApplyTactics, UndoTactics},
};
static_assert(TestConstraints::Covered(STATE_OPS) == TestConstraints::APPLIED, "every applied row has apply and undo");
static_assert(std::is_same_v<decltype(PlayerbotAI::testConstraints), TestConstraints::Set> &&
                  std::is_same_v<decltype(TravelOrder::on), TestConstraints::Set> &&
                  std::is_same_v<decltype(TravelOrder::off), TestConstraints::Set>,
              "a constraint set is stored as TestConstraints::Set");
}  // namespace

void TravelOrders::DropOwnTarget(Player& bot)
{
    PlayerbotAI* botAI = PlayerbotsMgr::instance().GetPlayerbotAI(&bot);
    if (!botAI || !botAI->GetAiObjectContext())
        return;

    AiObjectContext* context = botAI->GetAiObjectContext();
    context->GetValue<Unit*>("old target")->Set(nullptr);
    context->GetValue<Unit*>("current target")->Set(nullptr);
    context->GetValue<GuidVector>("prioritized targets")->Reset();
    context->GetValue<ObjectGuid>("pull target")->Set(ObjectGuid::Empty);
    // a hunter's Auto Shot outlives its target, and the core's IsNonMeleeSpellCast(false) counts it: the bot would
    // loot, use and equip nothing for the rest of the session
    bot.InterruptSpell(CURRENT_AUTOREPEAT_SPELL);
    bot.AttackStop();
    botAI->ChangeEngine(BOT_STATE_NON_COMBAT);
}

// A test's constraint change: the state rows applied or undone, one Constraint row whose amount is the ms from the
// command to the take (also on an idle bot). A hold row turning on ends the current status unless a trip comes with
// it, so the bot stands idle; the idle gate then keeps it there. The planner's next snapshot sees the hearth bit; the
// errand row turning off forgets the needs' spoken levels (TestConstraints::FreesErrands), so a level spoken while the
// hold refused the errand speaks again at the released bot's next look
void TravelOrders::ApplyConstraints(PlayerbotAI* botAI, Player* bot, TravelOrder const& order, bool tripFollows)
{
    TestConstraints::Set const before = botAI->testConstraints;
    bool const hadTune = botAI->testTune != nullptr;
    TestConstraints::Set const after = TestConstraints::Next(before, order.on, order.off);
    botAI->testConstraints = after;
    botAI->SetWork(BotWork::Constraints, (after & TestConstraints::STATES) != 0);
    // A test's constraints are part of the situation a plan answers: a job out from before the change and an unused
    // plan in hand are not used (a state version as PlannerHook counts them), and the next job goes out at once
    ++botAI->planner.stateVersion;
    botAI->planner.AskPlan(Planner::ASK_OTHER, Planner::Asker::Test);
    if (TestConstraints::FreesErrands(before, after))
        WorldTravel::ForgetSpokenLevels(
            botAI->GetAiObjectContext()->GetValue<WorldTravel::SlotMeasure>("slot measure")->RefGet());
    // A release ends the planner goals the bot holds (GoalApply::Release); the snapshot due above gives its first goal.
    // A status that runs on (a route order on a held bot) is not the goal's: the hold ended the goal's own
    if (TestConstraints::Releases(before, after) && botAI->planner.goals)
    {
        Planner::GoalApply::BotGoals& goals = *botAI->planner.goals;
        Planner::Goals::GoalKind const kind = goals.slot.Query().kind;
        uint32 const target = goals.slot.Query().target;
        if (Planner::GoalApply::Release(goals))
            LOG_INFO("playerbots", "[Route] {} goal {}:{} ended by the release", bot->GetName(),
                     Planner::Goals::KindWord(kind), target);
    }
    // tactics (CF.335): the order's set is the mask before the row's apply reads it; a new set while the row stays on
    // swaps the strategies here. The order's settings replace the bot's (Tune.h); the undo drops them
    if (order.on & TestConstraints::TACTICS)
    {
        uint32 const was = botAI->GetTacticMask();
        botAI->SetTacticMask(order.tactics);
        botAI->testTune = order.tune;
        if (order.without || botAI->testWithout)
            LOG_INFO("playerbots", "[Route] {} without: {}", bot->GetName(),
                     order.without ? order.without->text : "none");
        botAI->testWithout = order.without;
        if (before & TestConstraints::TACTICS)
            SyncTacticStrategies(*bot, was, order.tactics);
    }
    TestConstraints::ChangeStates(STATE_OPS, *bot, before, after);
    if ((order.on | order.off) & TestConstraints::TACTICS)
        botAI->GetBotSkill().ReadOverlooks();
    // What the bot reads now, when the order gave or took settings
    if ((order.on | order.off) & TestConstraints::TACTICS && (hadTune || botAI->testTune))
        LOG_INFO("playerbots", "[Route] {} tune: {}", bot->GetName(), Tune::Describe(botAI));
    std::string const set = TestConstraints::Format(after);
    uint32 const latencyMs = GetMSTimeDiffToNow(order.postedMs);
    LOG_INFO("playerbots", "[Route] {} constraints: {} (taken after {} ms)", bot->GetName(), set, latencyMs);
    EventLog::Emit(bot, EventLog::EventType::Constraint, set.c_str(), 0, latencyMs);
    // Planner PN54 (diagnosis): what a release freed, the status the bot holds, whether the weighted pick gave it, and
    // the planner's job (out, due); the idle passes that follow write "[Probe] <bot> idle" (NewRpgStatus.cpp)
    if (TestConstraints::Set const freed = before & ~after)
        LOG_INFO("playerbots", "[Route] {} released {}: status {} picked {} job {} due {}", bot->GetName(),
                 TestConstraints::Format(freed), static_cast<uint32>(botAI->rpgInfo.GetStatus()),
                 botAI->rpgInfo.picked ? 1 : 0, botAI->planner.pending ? 1 : 0, botAI->planner.snapshotDue ? 1 : 0);
    // The planner row released while the bot holds a status the weighted pick gave it under the hold: that status
    // ends, so the planner's first goal follows the release. A risen sick bot picks its rest in the check it rises
    // in, before a test's release can reach it, and the rest would keep the planner out for minutes
    if ((before & ~after & TestConstraints::PLANNER) && !tripFollows && botAI->rpgInfo.picked)
        RpgStatus::End(botAI, StatusEnd::Outcome::Ordered, {.word = "release"});
    if (!TestConstraints::EndsStatus(before, after) || tripFollows)
        return;
    // An ordered end: a trip writes its abort rows with the source abort:held (the status core's trip arm)
    RpgStatus::End(botAI, StatusEnd::Outcome::Ordered, {.word = "hold", .source = "abort:held"});
    if (botAI->planner.goals)
        Planner::GoalApply::HoldOnlyQuest(*botAI->planner.goals);
}

void TravelOrders::KeepConstraints(Player* bot, TestConstraints::Set constraints)
{
    TestConstraints::KeepStates(STATE_OPS, *bot, constraints);
}

void TravelOrders::FlushWalk(PlayerbotAI* botAI)
{
    if (TestConstraints::FlushesWalks(botAI->testConstraints))
        botAI->GetTravel().FlushMeshMoves(getMSTime());
}
