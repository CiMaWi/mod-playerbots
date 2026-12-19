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
#include "Playerbots.h"
#include "SpecTableStrategy.h"
#include "ThreatManager.h"
#include "ThreatRules.h"
#include "ThreatValues.h"
#include "Timer.h"
#include "WorldLog.h"

// What the threat hold keeps per bot (CF.229, CF.231): an action's class, resolved once per action and engine, and one
// state per enemy of the pass. Touched by the bot's own update only, and by the destructor
struct ThreatHolds
{
    // The holds that stop an action: its current target's (a row striking one enemy), any attacker's (Aoe, Renewal on
    // Attacker); neither: free
    struct ActionClass
    {
        bool byTarget = false;
        bool byAnyEnemy = false;
    };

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
    {
        spec::TableView const& table = holds.table->Table();
        std::string const name = action->getName();
        bool named = false;
        bool everyRowHolds = true;
        bool oneEnemy = false;
        bool anyEnemy = false;
        for (size_t i = 0; i < table.count; ++i)
        {
            spec::Row const& row = table.rows[i];
            if (row.action != name)
                continue;
            named = true;
            everyRowHolds = everyRowHolds && ThreatRules::Holds(row.kind, row.subject, row.use);
            if (ThreatRules::AnyEnemy(row.kind, row.subject))
                anyEnemy = true;
            else
                oneEnemy = true;
        }
        if (ThreatRules::Held(named, everyRowHolds, dynamic_cast<CastHealingSpellAction*>(action) != nullptr))
        {
            actionClass.byTarget = oneEnemy;
            actionClass.byAnyEnemy = anyEnemy;
        }
    }
    holds.classes.emplace(action, actionClass);
    return actionClass;
}

// One enemy's facts and verdict, once per pass (CF.231); the threat lookups only for a creature with an able tank.
// CF.244: a traced bot writes the look as combat_sample `threat` when the share is at or over the enemy's release line
// or the enemy is held
ThreatHolds::Enemy& Refresh(Player* bot, ThreatHolds& holds, Unit* unit, uint32 now, uint32 noticeMs, bool traced)
{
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

    ThreatRules::Facts facts;
    facts.creature = !unit->IsPlayer() && !unit->IsControlledByPlayer();
    facts.nowMs = now;
    facts.noticeMs = noticeMs;
    enemy.percent = 0;
    if (facts.creature && !holds.tanks.empty())
    {
        ThreatManager& threat = unit->GetThreatMgr();
        for (Player* const tank : holds.tanks)
            facts.tankThreat = std::max(facts.tankThreat, threat.GetThreat(tank));
        facts.tankAble = true;
        facts.botThreat = threat.GetThreat(bot);
        facts.targetInCombat = unit->IsInCombat();
        facts.fleeing = ThreatFleeing(unit);
        facts.ranged = !unit->IsWithinMeleeRange(bot);
        facts.enemyHealthPct = unit->GetHealthPct();
        enemy.percent =
            ThreatRules::Percent(facts.botThreat, facts.tankThreat, true, facts.targetInCombat, facts.fleeing);
    }
    ThreatRules::Verdict const verdict = ThreatRules::Hold(facts, enemy.state);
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
// not refresh ends `gone`, and every entry ends when the bot is out of combat
void Pass(PlayerbotAI* botAI, ThreatHolds& holds, uint32 now)
{
    Player* const bot = botAI->GetBot();
    Group* const group = bot->GetGroup();
    if (!group || !bot->IsInCombat())
    {
        holds.EndAll();
        return;
    }

    holds.tanks.clear();
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        if (Player* const member = ref->GetSource(); ThreatAbleTank(bot, member))
            holds.tanks.push_back(member);

    BotTactics& tactics = botAI->GetTactics();
    uint32 const noticeMs = tactics.HasFullSkillAbility() ? 0 : tactics.GetSkillNoticeDelayMs();
    // casttrace only (CF.244): one relaxed load while no bot is traced
    bool const traced = CombatRecord::Any() && botAI->combatRecord;

    for (ThreatHolds::Enemy& enemy : holds.enemies)
        enemy.refreshed = false;
    holds.targetHeld = false;
    holds.anyHeld = false;

    AiObjectContext* const context = botAI->GetAiObjectContext();
    Unit* const target = context->GetValue<Unit*>("current target")->Get();
    if (target && target->IsAlive() && target->IsInWorld())
        holds.targetHeld = Refresh(bot, holds, target, now, noticeMs, traced).held;
    for (ObjectGuid const guid : context->GetValue<GuidVector>("attackers")->Get())
    {
        Unit* const unit = botAI->GetUnit(guid);
        if (!unit || !unit->IsAlive())
            continue;
        if (Refresh(bot, holds, unit, now, noticeMs, traced).held)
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
}

ThreatMultiplier::ThreatMultiplier(PlayerbotAI* botAI)
    : Multiplier(botAI, "threat"), _holds(std::make_unique<ThreatHolds>())
{
    if (bot)
        _holds->botKey = bot->GetGUID().GetCounter();
}

// The combat engine is rebuilt at each fight's start and dropped at logout: what the last fight left open ends `gone`
ThreatMultiplier::~ThreatMultiplier() { _holds->EndAll(); }

// CF.233's exits, cheapest first: no group, a free action, the bot a tank, `neglect threat` (its read resets it), then
// the pass once per tick, started by the tick's first held action. No group walk per action
float ThreatMultiplier::GetValue(Action* action)
{
    if (!action)
        return 1.0f;

    ThreatHolds& holds = *_holds;
    if (!AI_VALUE(bool, "group"))
    {
        holds.EndAll();
        return 1.0f;
    }

    ThreatHolds::ActionClass const actionClass = ClassOf(botAI, holds, action);
    if (!actionClass.byTarget && !actionClass.byAnyEnemy)
        return 1.0f;

    uint32 const now = getMSTime();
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
        return 1.0f;
    }

    if (AI_VALUE(bool, "neglect threat"))
        return 1.0f;

    if (!holds.passDone)
    {
        holds.passDone = true;
        Pass(botAI, holds, now);
    }

    bool const held = (actionClass.byTarget && holds.targetHeld) || (actionClass.byAnyEnemy && holds.anyHeld);
    return held ? 0.0f : 1.0f;
}

void ThreatStrategy::InitMultipliers(std::vector<Multiplier*>& multipliers)
{
    multipliers.push_back(new ThreatMultiplier(botAI));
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
