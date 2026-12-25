/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ThreatStrategy.h"

#include <algorithm>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "BotTactics.h"
#include "CombatRecord.h"
#include "GenericSpellActions.h"
#include "Group.h"
#include "Map.h"
#include "PerfMonitor.h"
#include "Playerbots.h"
#include "SpecTableStrategy.h"
#include "ThreatManager.h"
#include "ThreatRules.h"
#include "ThreatValues.h"
#include "Timer.h"
#include "WorldLog.h"

// What the threat hold keeps per bot (CF.229, CF.231): an action's class, resolved once per action and engine, one
// state per enemy of the pass and the pass's Shed and Redirect verdicts (CF.257). Made per combat engine build by the
// strategy; touched by the bot's own update only, and by the multiplier's destructor
struct ThreatHolds
{
    // The holds that stop an action: its current target's (a row striking one enemy), any attacker's (Aoe, Renewal on
    // Attacker); neither: free
    using ActionClass = ThreatRules::ActionHold;

    struct Enemy
    {
        ObjectGuid guid;
        uint32 entry = 0;
        ThreatRules::State state;
        uint32 seenMs = 0;  // the pass that last refreshed it: an end without a pass is dated there
        uint8 percent = 0;  // the share it last read, for its rows
        bool refreshed = false;
        bool held = false;
    };

    uint32 botKey = 0;
    SpecTableStrategy* table = nullptr;  // the engine's, found once: the engine rebuilds its multipliers with it
    bool tableKnown = false;
    std::unordered_map<Action*, ActionClass> classes;
    std::vector<Enemy> enemies;
    std::vector<Player*> tanks;  // the able tanks, filled and emptied within one pass
    uint32 tickMs = 0;
    bool ticked = false;
    bool selfTank = false;
    bool passDone = false;
    bool targetHeld = false;
    bool anyHeld = false;
    bool opening = false;             // CF.262: a Pull was seen; open until the Redirect row's spell cools or EndAll
    ThreatShift shed;                 // the pass's first enemy with a shed, the current target first (CF.254)
    ThreatShift redirect;             // the current target's redirect (CF.255)
    PerformanceData* perf = nullptr;  // the pmon `threat` row, for a pass a row's trigger runs

    void Note(ThreatRules::Verdict const& verdict, uint8 percent, uint32 noticeMs, uint32 entry) const;
    void EndAll();
};

namespace
{
std::string_view ReasonWord(ThreatRules::Reason reason)
{
    switch (reason)
    {
        case ThreatRules::Reason::None:
            return "none";
        case ThreatRules::Reason::Melee:
            return "melee";
        case ThreatRules::Reason::Ranged:
            return "ranged";
        case ThreatRules::Reason::NoThreat:
            return "no_threat";
        case ThreatRules::Reason::Release:
            return "release";
        case ThreatRules::Reason::Stall:
            return "stall";
        case ThreatRules::Reason::Tank:
            return "tank";
        case ThreatRules::Reason::Tenth:
            return "tenth";
        case ThreatRules::Reason::Creature:
            return "creature";
        case ThreatRules::Reason::Gone:
            return "gone";
    }
    return "none";
}

// Once per action and engine: getName() builds a string
ThreatHolds::ActionClass ClassOf(PlayerbotAI* botAI, ThreatHolds& holds, Action* action)
{
    auto const known = holds.classes.find(action);
    if (known != holds.classes.end())
        return known->second;

    if (!holds.tableKnown)
    {
        holds.tableKnown = true;
        holds.table = SpecTableStrategy::Of(botAI);
    }
    ThreatHolds::ActionClass actionClass;
    if (holds.table)
        actionClass = ThreatRules::ByThreat(ThreatRules::Classify(holds.table->Table(), action->getName()),
                                            action->getThreatType() == Action::ActionThreatType::Aoe);
    holds.classes.emplace(action, actionClass);
    return actionClass;
}

// The able tanks of the bot's group (CF.231), filled for one pass and emptied at its end
void FindTanks(Player* bot, Group* group, ThreatHolds& holds)
{
    holds.tanks.clear();
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        if (Player* const member = ref->GetSource(); ThreatAbleTank(bot, member))
            holds.tanks.push_back(member);
}

// One enemy's facts (CF.231): the threat lookups only for a creature with an able tank; its share in percent
ThreatRules::Facts FactsOf(Player* bot, ThreatHolds const& holds, Unit* unit, uint8& percent)
{
    ThreatRules::Facts facts;
    facts.creature = !unit->IsPlayer() && !unit->IsControlledByPlayer();
    percent = 0;
    if (!facts.creature || holds.tanks.empty())
        return facts;

    ThreatManager& threat = unit->GetThreatMgr();
    for (Player* const tank : holds.tanks)
        facts.tankThreat = std::max(facts.tankThreat, threat.GetThreat(tank));
    facts.tankAble = true;
    facts.botThreat = threat.GetThreat(bot);
    facts.targetInCombat = unit->IsInCombat();
    facts.fleeing = ThreatFleeing(unit);
    facts.ranged = !unit->IsWithinMeleeRange(bot);
    facts.enemyHealthPct = unit->GetHealthPct();
    percent = ThreatRules::Percent(facts.botThreat, facts.tankThreat, true, facts.targetInCombat, facts.fleeing);
    return facts;
}

// The current target's Redirect verdict (CF.255); CF.262: a Pull opens the opening, which keeps it a Pull until the
// row's spell cools (CloseOpening) or the state ends (EndAll)
void ReadRedirect(ThreatHolds& holds, ThreatRules::Facts facts, uint8 percent, uint32 entry)
{
    facts.opening = holds.opening;
    ThreatRules::Shift const shift = ThreatRules::RedirectOf(facts);
    if (shift == ThreatRules::Shift::Pull)
        holds.opening = true;
    holds.redirect = ThreatShift{shift, percent, entry};
}

// Whether the bot has reacted to the line (Reaction.h): one event per enemy and line, one for all enemies of a pull
// that wait for the tank's first threat. noticeMs: what its reaction takes in all
bool Reacted(BotReactions& reactions, ObjectGuid enemy, ThreatRules::Mode line, uint32 sinceMs, uint32 now,
             uint32& noticeMs)
{
    // Apart from the numbers of ReactionAnswer, the other Ids of a Danger event
    constexpr uint32 FirstLineId = 100;
    bool const pull = line == ThreatRules::Mode::Wait;
    SkillReaction::Key const key{SkillReaction::Kind::Danger, pull ? 0 : enemy.GetRawValue(),
                                 FirstLineId + static_cast<uint32>(line), sinceMs};
    if (!pull)
        reactions.Anew(key);

    SkillReaction::Event& event = reactions.Open(key, now);
    reactions.Add(event, SkillReaction::Additions(), now);
    noticeMs = event.DueMs - event.AtMs;
    return reactions.Passes(event, now);
}

// One enemy's facts and verdict, once per pass (CF.231). CF.244: a traced bot writes the look as combat_sample
// `threat` when the share is at or over the enemy's release line or the enemy is held. CF.257: the same facts give the
// Shed verdict (the first enemy's is kept) and, for the current target (isTarget), the Redirect verdict
ThreatHolds::Enemy& Refresh(PlayerbotAI* botAI, ThreatHolds& holds, Unit* unit, uint32 now, bool full, bool traced,
                            bool isTarget)
{
    Player* const bot = botAI->GetBot();
    ObjectGuid const guid = unit->GetGUID();
    auto found = std::find_if(holds.enemies.begin(), holds.enemies.end(),
                              [guid](ThreatHolds::Enemy const& enemy) { return enemy.guid == guid; });
    if (found == holds.enemies.end())
    {
        holds.enemies.emplace_back();
        found = std::prev(holds.enemies.end());
        found->guid = guid;
        found->entry = unit->GetEntry();
    }
    ThreatHolds::Enemy& enemy = *found;
    if (enemy.refreshed)
        return enemy;
    enemy.refreshed = true;
    enemy.seenMs = now;

    ThreatRules::Facts facts = FactsOf(bot, holds, unit, enemy.percent);
    facts.nowMs = now;
    if (facts.tankAble)
    {
        if (holds.shed.shift == ThreatRules::Shift::None)
        {
            ThreatRules::Shift const shed = ThreatRules::ShedOf(facts, unit->GetVictim() == bot);
            if (shed != ThreatRules::Shift::None)
                holds.shed = ThreatShift{shed, enemy.percent, enemy.entry};
        }
        if (isTarget)
            ReadRedirect(holds, facts, enemy.percent, enemy.entry);
    }
    uint32 noticeMs = 0;
    ThreatRules::Verdict const verdict = ThreatRules::Hold(
        facts, enemy.state, [&](ThreatRules::Mode line, uint32 sinceMs)
        { return full || Reacted(botAI->GetBotSkill().Reactions(), guid, line, sinceMs, now, noticeMs); });
    enemy.held = verdict.held;
    holds.Note(verdict, enemy.percent, noticeMs, enemy.entry);
    if (traced && (verdict.held || enemy.percent >= ThreatRules::ReleaseLine(facts.ranged)))
        WorldLog::Decision(holds.botKey, WorldLogFormat::DecisionKind::CombatSample, "threat",
                           verdict.held ? "held" : "free", enemy.percent,
                           {{"line", static_cast<float>(ThreatRules::HoldLine(facts.ranged))},
                            {"gap", static_cast<float>(verdict.gapMs)},
                            {"credit", static_cast<float>(verdict.creditMs)}},
                           enemy.entry);
    return enemy;
}

// CF.231's pass, once per tick: the able tanks once, then the current target and the attackers; an entry the pass did
// not refresh ends `gone`, and every entry ends when the bot is out of combat. CF.262: out of combat the approach is
// the bot's opening: the current target's Redirect verdict only (no hold, no shed, no row)
void Pass(PlayerbotAI* botAI, ThreatHolds& holds, uint32 now)
{
    Player* const bot = botAI->GetBot();
    Group* const group = bot->GetGroup();
    if (!group)
    {
        holds.EndAll();
        return;
    }

    AiObjectContext* const context = botAI->GetAiObjectContext();
    Unit* const target = context->GetValue<Unit*>("current target")->Get();
    bool const targetLive = target && target->IsAlive() && target->IsInWorld();
    if (!bot->IsInCombat())
    {
        holds.EndAll();
        if (!targetLive)
            return;
        FindTanks(bot, group, holds);
        uint8 percent = 0;
        ThreatRules::Facts const facts = FactsOf(bot, holds, target, percent);
        holds.tanks.clear();
        if (facts.tankAble)
            ReadRedirect(holds, facts, percent, target->GetEntry());
        return;
    }

    FindTanks(bot, group, holds);

    bool const full = botAI->GetBotSkill().Full();
    // casttrace only (CF.244): one relaxed load while no bot is traced
    bool const traced = CombatRecord::Any() && botAI->combatRecord;

    for (ThreatHolds::Enemy& enemy : holds.enemies)
        enemy.refreshed = false;
    holds.targetHeld = false;
    holds.anyHeld = false;
    holds.shed = ThreatShift{};
    holds.redirect = ThreatShift{};

    if (targetLive)
        holds.targetHeld = Refresh(botAI, holds, target, now, full, traced, true).held;
    for (ObjectGuid const guid : context->GetValue<GuidVector>("attackers")->Get())
    {
        Unit* const unit = botAI->GetUnit(guid);
        if (!unit || !unit->IsAlive())
            continue;
        if (Refresh(botAI, holds, unit, now, full, traced, false).held)
            holds.anyHeld = true;
    }
    holds.tanks.clear();

    for (size_t i = 0; i < holds.enemies.size();)
    {
        ThreatHolds::Enemy& enemy = holds.enemies[i];
        if (enemy.refreshed)
        {
            ++i;
            continue;
        }
        holds.Note(ThreatRules::End(enemy.state, enemy.seenMs, ThreatRules::Reason::Gone), enemy.percent, 0,
                   enemy.entry);
        enemy = holds.enemies.back();
        holds.enemies.pop_back();
    }
}

// CF.233's tick latch and self-tank exit: the bot's role is read once per tick; a tank ends every hold
bool Latch(Player* bot, ThreatHolds& holds, uint32 now)
{
    if (!holds.ticked || holds.tickMs != now)
    {
        holds.ticked = true;
        holds.tickMs = now;
        holds.selfTank = PlayerbotAI::IsTank(bot);
        holds.passDone = false;
    }
    if (holds.selfTank)
    {
        holds.EndAll();
        return false;
    }
    return true;
}

PerformanceData* PassPerf(ThreatHolds& holds)
{
    if (!PerfMonitor::IsEnabled())
        return nullptr;
    if (!holds.perf)
        holds.perf = sPerfMonitor.acquire(PERF_MON_MULTIPLIER, "threat");
    return holds.perf;
}
}  // namespace

// The threat_hold row (CF.234, world-log.md): an end before a start (a wait ends as the tank's threat arrives and the
// hold starts in one pass); nothing formatted while the world log is off
void ThreatHolds::Note(ThreatRules::Verdict const& verdict, uint8 percent, uint32 noticeMs, uint32 entry) const
{
    if ((!verdict.ended && !verdict.started) || !WorldLog::Active())
        return;

    if (verdict.ended)
        WorldLog::Decision(botKey, WorldLogFormat::DecisionKind::ThreatHold, "end", ReasonWord(verdict.endReason),
                           percent, {{"seconds", static_cast<float>(verdict.heldMs / 1000)}}, entry);
    if (verdict.started)
        WorldLog::Decision(botKey, WorldLogFormat::DecisionKind::ThreatHold,
                           verdict.startedMode == ThreatRules::Mode::Wait ? "wait" : "hold",
                           ReasonWord(verdict.startReason), percent, {{"notice", static_cast<float>(noticeMs)}}, entry);
}

void ThreatHolds::EndAll()
{
    for (Enemy& enemy : enemies)
        Note(ThreatRules::End(enemy.state, enemy.seenMs, ThreatRules::Reason::Gone), enemy.percent, 0, enemy.entry);
    enemies.clear();
    targetHeld = false;
    anyHeld = false;
    opening = false;
    shed = ThreatShift{};
    redirect = ThreatShift{};
}

void ThreatStrategy::CloseOpening(ThreatHolds& state) { state.opening = false; }

ThreatShift ThreatStrategy::Look(PlayerbotAI* botAI, ThreatHolds& state, uint32 now, bool redirect, bool fromRow)
{
    Player* const bot = botAI->GetBot();
    if (!bot->GetGroup())
    {
        state.EndAll();
        return ThreatShift{};
    }
    if (!Latch(bot, state, now))
        return ThreatShift{};
    if (!state.passDone)
    {
        state.passDone = true;
        if (fromRow)
        {
            PerfMonitorScope scope(PassPerf(state));
            Pass(botAI, state, now);
        }
        else
            Pass(botAI, state, now);
    }
    return redirect ? state.redirect : state.shed;
}

ThreatMultiplier::ThreatMultiplier(PlayerbotAI* botAI, std::shared_ptr<ThreatHolds> holds)
    : Multiplier(botAI, "threat"), _holds(std::move(holds))
{
}

// The combat engine is rebuilt at each fight's start and dropped at logout: what the last fight left open ends `gone`
ThreatMultiplier::~ThreatMultiplier() { _holds->EndAll(); }

// CF.233's exits, cheapest first: no group, a free action, the bot a tank, `neglect threat` (its read resets it), then
// the pass once per tick (Look, CF.257), started by the tick's first held action or a Shed or Redirect row's trigger.
// No group walk per action
float ThreatMultiplier::GetValue(Action* action)
{
    if (!action)
        return 1.0f;

    ThreatHolds& holds = *_holds;
    if (!bot->GetGroup())
    {
        holds.EndAll();
        return 1.0f;
    }

    ThreatHolds::ActionClass const actionClass = ClassOf(botAI, holds, action);
    if (!actionClass.byTarget && !actionClass.byAnyEnemy)
        return 1.0f;

    uint32 const now = getMSTime();
    if (!Latch(bot, holds, now))
        return 1.0f;

    if (AI_VALUE(bool, "neglect threat"))
        return 1.0f;

    ThreatStrategy::Look(botAI, holds, now, false, false);

    bool const held = (actionClass.byTarget && holds.targetHeld) || (actionClass.byAnyEnemy && holds.anyHeld);
    return held ? 0.0f : 1.0f;
}

// CF.257: a fresh state per engine build, as the multiplier had its own before
void ThreatStrategy::InitMultipliers(std::vector<Multiplier*>& multipliers)
{
    holds = std::make_shared<ThreatHolds>();
    if (Player* const bot = botAI->GetBot())
        holds->botKey = bot->GetGUID().GetCounter();
    multipliers.push_back(new ThreatMultiplier(botAI, holds));
}

float FocusMultiplier::GetValue(Action* action)
{
    if (!action)
    {
        return 1.0f;
    }
    if (action->getThreatType() == Action::ActionThreatType::Aoe && !dynamic_cast<CastHealingSpellAction*>(action))
    {
        return 0.0f;
    }
    if (dynamic_cast<CastDebuffSpellOnAttackerAction*>(action))
    {
        return 0.0f;
    }
    return 1.0f;
}

void FocusStrategy::InitMultipliers(std::vector<Multiplier*>& multipliers)
{
    multipliers.push_back(new FocusMultiplier(botAI));
}
