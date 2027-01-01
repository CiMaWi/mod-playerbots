/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Engine.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>

#include "Action.h"
#include "AttackAction.h"
#include "Awareness.h"
#include "BotEvents.h"
#include "BotSkill.h"
#include "BotStepRows.h"
#include "BotTravel.h"
#include "ByteBuffer.h"
#include "CandidateRules.h"
#include "CastSource.h"
#include "ClockFinds.h"
#include "CombatNames.h"
#include "CombatRecord.h"
#include "CombatStepRows.h"
#include "CombatTally.h"
#include "CombatTrace.h"
#include "EncounterGate.h"
#include "Event.h"
#include "EventLog.h"
#include "GenericSpellActions.h"
#include "GenericTriggers.h"
#include "InstanceStrategies.h"
#include "Map.h"
#include "MoveSpline.h"
#include "MovementActions.h"
#include "PerfMonitor.h"
#include "Playerbots.h"
#include "Queue.h"
#include "SpecRowTrigger.h"
#include "SpecTable.h"
#include "StallLog.h"
#include "Steering.h"
#include "StepStamp.h"
#include "Strategy.h"
#include "TestConstraints.h"
#include "TestProbe.h"
#include "Timer.h"
#include "Without.h"
#include "WorldLogBotState.h"

// A spec table's bands sit on the engine's constants (SpecTable.h cannot include Strategy.h)
static_assert(spec::BandInfo(spec::Band::Survive).floor == static_cast<uint32>(ACTION_EMERGENCY * 100));
static_assert(spec::BandInfo(spec::Band::Dispel).floor == static_cast<uint32>(ACTION_DISPEL * 100));
static_assert(spec::BandInfo(spec::Band::Interrupt).floor == static_cast<uint32>(ACTION_INTERRUPT * 100));
static_assert(spec::BandInfo(spec::Band::Move).floor == static_cast<uint32>((ACTION_MOVE + 5) * 100));
static_assert(spec::BandInfo(spec::Band::Heal).floor == static_cast<uint32>(ACTION_CRITICAL_HEAL * 100));
static_assert(spec::BandInfo(spec::Band::Rotation).floor == static_cast<uint32>((ACTION_DEFAULT + 1) * 100));
static_assert(spec::BandInfo(spec::Band::Filler).floor == static_cast<uint32>(ACTION_DEFAULT * 100));

namespace
{
// The bot's current value of a power gate's resource in the gate's points (CombatTally::PowerGate): mana and health
// in percent, rage and runic power in points; runes 0, their note's evidence is recency alone
uint32 GatePoints(Player* bot, CombatTally::Resource resource)
{
    if (resource == CombatTally::Resource::Health)
        return CombatTally::Percent(bot->GetHealth(), bot->GetMaxHealth());
    if (resource == CombatTally::Resource::Runes)
        return 0;
    Powers const power = static_cast<Powers>(resource);
    return CombatTally::PowerPoints(static_cast<CombatTally::PowerKind>(resource), bot->GetPower(power),
                                    bot->GetMaxPower(power));
}

// A power gate of any resource unmet within its window and that resource still below its amount
bool GateUnmet(Player* bot, CombatTally::PowerGate const& gate, uint32 now)
{
    uint32 recent = gate.Recent(now);
    for (uint8 i = 0; recent; ++i, recent >>= 1)
    {
        auto const resource = static_cast<CombatTally::Resource>(i);
        if ((recent & 1) && gate.Unmet(resource, now, GatePoints(bot, resource)))
            return true;
    }
    return false;
}

// The candidate's cast test starts with no refusal (the fight tally and combat_offengine read it after isPossible);
// always true
bool ClearRefusal(PlayerbotAI* botAI, bool watched)
{
    if (watched)
        botAI->castRefusal = CombatTally::CastRefusal::None;
    return true;
}

// PA58a trace (debug log, G183): a held trip on a walk leg whose follower has not acted for 20 s, at most once per
// 10 s; the tick's line names the action it ran instead and the follower's own fate in it
HeldTrip* FollowerIdleTrip(PlayerbotAI* botAI)
{
    HeldTrip* const held = botAI->GetTravel().Trip();
    if (!held || !sLog->ShouldLog("playerbots", LOG_LEVEL_DEBUG))
        return nullptr;
    TravelLegs::Trip& trip = held->trip;
    uint32 const now = getMSTime();
    if (!trip.lastActMs || trip.legIdx >= trip.legs.size() ||
        trip.legs[trip.legIdx].type != TravelRoute::LegType::Walk || getMSTimeDiff(trip.lastActMs, now) < 20000 ||
        (trip.idleTraceMs && getMSTimeDiff(trip.idleTraceMs, now) < 10000))
        return nullptr;
    trip.idleTraceMs = now;
    return held;
}
}  // namespace

Engine::Engine(PlayerbotAI* botAI, AiObjectContext* factory, BotState state)
    : PlayerbotAIAware(botAI), pace(botAI), aiObjectContext(factory), state(state)
{
    lastRelevance = 0.0f;
    testMode = false;
}

bool ActionExecutionListeners::Before(Action* action, Event event)
{
    bool result = true;
    for (std::list<ActionExecutionListener*>::iterator i = listeners.begin(); i != listeners.end(); i++)
    {
        result &= (*i)->Before(action, event);
    }

    return result;
}

void ActionExecutionListeners::After(Action* action, bool executed, Event event)
{
    for (std::list<ActionExecutionListener*>::iterator i = listeners.begin(); i != listeners.end(); i++)
    {
        (*i)->After(action, executed, event);
    }
}

bool ActionExecutionListeners::OverrideResult(Action* action, bool executed, Event event)
{
    bool result = executed;
    for (std::list<ActionExecutionListener*>::iterator i = listeners.begin(); i != listeners.end(); i++)
    {
        result = (*i)->OverrideResult(action, result, event);
    }

    return result;
}

bool ActionExecutionListeners::AllowExecution(Action* action, Event event)
{
    bool result = true;
    for (std::list<ActionExecutionListener*>::iterator i = listeners.begin(); i != listeners.end(); i++)
    {
        result &= (*i)->AllowExecution(action, event);
    }

    return result;
}

ActionExecutionListeners::~ActionExecutionListeners()
{
    for (std::list<ActionExecutionListener*>::iterator i = listeners.begin(); i != listeners.end(); i++)
    {
        delete *i;
    }

    listeners.clear();
}

Engine::~Engine(void)
{
    Reset();

    // for (std::map<std::string, Strategy*>::iterator i = strategies.begin(); i != strategies.end(); i++)
    // {
    //     Strategy* strategy = i->second;
    //     if (strategy)
    //     {
    //         delete strategy;
    //     }
    // }

    strategies.clear();
}

void Engine::Reset()
{
    ActionNode* action = nullptr;

    while ((action = queue.Pop()) != nullptr)
    {
        queue.FreeNode(action);
    }

    for (auto const& [id, node] : nodeTemplates)
        delete node;

    nodeTemplates.clear();
    triggerHandlers.clear();
    defaultLists.clear();
    defaultsKept = false;
    triggerLists.Clear();

    for (TriggerNode* trigger : triggers)
    {
        delete trigger;
    }

    triggers.clear();

    for (Multiplier* multiplier : multipliers)
    {
        delete multiplier;
    }

    multipliers.clear();

    actionNodeFactories.creators.clear();
}

void Engine::Init()
{
    Reset();
    ++buildCount;

    uint32 typeMask = 0;
    targetExcluders.clear();
    for (std::map<std::string, Strategy*>::iterator i = strategies.begin(); i != strategies.end(); i++)
    {
        Strategy* strategy = i->second;
        typeMask |= strategy->GetType();
        strategy->builtFor = state;
        std::size_t const firstMultiplier = multipliers.size();
        std::size_t const firstTrigger = triggers.size();
        strategy->InitMultipliers(multipliers);
        strategy->InitTriggers(triggers);
        bool excludes = strategy->HasTargetExclusions();
        if (std::optional<uint32> const map = InstanceStrategies::MapOf(i->first))
        {
            botAI->TakeEncounterKnowledge();
            EncounterGate::Gate const gate = botAI->EncounterGateOf(*strategy, *map);
            EncounterGate::DropHeld(multipliers, firstMultiplier, EncounterGate::Kind::Multiplier, gate);
            EncounterGate::DropHeld(triggers, firstTrigger, EncounterGate::Kind::Trigger, gate);
            excludes = excludes && gate.InstallsAny(EncounterGate::Kind::Exclusion);
        }
        if (excludes)
            targetExcluders.push_back(strategy);
        for (auto& iter : strategy->actionNodeFactories.creators)
        {
            actionNodeFactories.creators[iter.first] = iter.second;
        }
    }
    strategyTypeMask.store(typeMask, std::memory_order_relaxed);

    if (testMode)
    {
        if (FILE* file = fopen("test.log", "w"))
        {
            fprintf(file, "\n");
            fclose(file);
        }
    }
}

namespace
{
// Logic cost LG3: what one engine step paid for plumbing, as count rows (the count is the row's time field): the
// value lookups, the actions pushed and the triggers checked. Deltas of the thread's tally, so a step run inside a
// step (ExecuteAction) leaves the outer count whole; nothing is recorded with the monitor off
class StepCountRows
{
public:
    StepCountRows()
        : _reads(BotStepRows::tally.valueReads),
          _handleHits(BotStepRows::tally.valueHandleHits),
          _pushes(BotStepRows::tally.pushes),
          _triggers(BotStepRows::tally.triggers)
    {
    }

    ~StepCountRows()
    {
        if (!PerfMonitor::IsEnabled())
            return;
        Note(0, "Engine value reads", BotStepRows::tally.valueReads - _reads);
        Note(1, "Engine pushes", BotStepRows::tally.pushes - _pushes);
        Note(2, "Engine triggers checked", BotStepRows::tally.triggers - _triggers);
        Note(3, "Engine value reads by handle", BotStepRows::tally.valueHandleHits - _handleHits);
    }

    StepCountRows(StepCountRows const&) = delete;
    StepCountRows& operator=(StepCountRows const&) = delete;

private:
    static void Note(uint32 index, char const* name, uint32 count)
    {
        static std::atomic<PerformanceData*> rows[4] = {};
        PerformanceData* data = rows[index].load(std::memory_order_relaxed);
        if (!data)
        {
            data = sPerfMonitor.acquire(PERF_MON_TOTAL, name);
            rows[index].store(data, std::memory_order_relaxed);
        }
        if (data)
            data->Record(count);
    }

    uint32 _reads;
    uint32 _handleHits;
    uint32 _pushes;
    uint32 _triggers;
};

// The two halves of the engine's push (LG3's timed rows), kept after the first use
PerformanceData* PushPartRow(bool triggers)
{
    static std::atomic<PerformanceData*> rows[2] = {};
    std::atomic<PerformanceData*>& slot = rows[triggers ? 0 : 1];
    PerformanceData* data = slot.load(std::memory_order_relaxed);
    if (!data)
    {
        data = sPerfMonitor.acquire(PERF_MON_TOTAL, triggers ? "Engine push: triggers" : "Engine push: defaults");
        slot.store(data, std::memory_order_relaxed);
    }
    return data;
}

// The loop's two questions to a candidate, timed in a combat step (CombatStepRows.h)
bool AskUseful(Action* action)
{
    PerfMonitorScope const scope(CombatStepRows::UsefulRow());
    return action->isUseful();
}

bool AskPossible(Action* action)
{
    PerfMonitorScope const scope(CombatStepRows::PossibleRow());
    return action->isPossible();
}

// Logic cost LI19: adds the engine step's time to the thread's tally, for the `Scheduler step:` row of its check
class EngineTime
{
public:
    EngineTime() : _on(PerfMonitor::IsEnabled())
    {
        if (_on)
            _started = std::chrono::steady_clock::now();
    }
    ~EngineTime()
    {
        if (_on)
            BotStepRows::tally.engineNs += static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - _started)
                    .count());
    }
    EngineTime(EngineTime const&) = delete;
    EngineTime& operator=(EngineTime const&) = delete;

private:
    bool const _on;
    std::chrono::steady_clock::time_point _started;
};
}  // namespace

bool Engine::DoNextAction(Unit* /*unit*/, uint32 /*depth*/, bool minimal)
{
    // A stall scope keeps the row: a slow tick names its longest action, trigger or value (StallLog.h)
    StallScope const tickScope("Engine tick",
                               PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "Engine tick") : nullptr,
                               botAI->GetBot());
    EngineTime const engineTime;
    // Logic cost LH11: the step of a bot on a dungeon or raid map, a part of `Engine tick`. A stall scope, as it holds
    // other rows: as an operation it would name every stall in it
    std::optional<StallScope> dungeonScope;
    Map const* const botMap = botAI->GetBot()->FindMap();
    if (PerfMonitor::IsEnabled() && botMap && botMap->IsDungeon())
        dungeonScope.emplace("Engine tick", sPerfMonitor.acquire(PERF_MON_TOTAL, "Engine tick: dungeon"),
                             botAI->GetBot());
    CombatStepRows::Step combatStep(state == BOT_STATE_COMBAT);
    StepCountRows const stepCounts;
    LogAction("--- AI Tick ---");

    if (TestProbe::On(botAI->testConstraints))
        TestProbe::Pass(botAI);

    if (sPlayerbotAIConfig.LogValuesPerTick)
        LogValues();

    bool actionExecuted = false;
    ActionBasket* basket = nullptr;
    time_t currentTime = GetEpochTime().count();

    if (!minimal)
        botAI->forceRebuff.RollBuffPendingCycle();

    // The triggers' unmet power gates are this tick's (the fight tally's waiting evidence)
    botAI->powerGate.NewTick();
    if (state == BOT_STATE_COMBAT)
        botAI->GetBotSkill().BeginPass();

    // Logic cost LG6: the step stamp is open from here to the step's end (StepStamp.h); a step-kept value read by the
    // triggers, the actions' tests and the multipliers computes once between two actions
    StepStamp::Step const stepStamp(botAI);

    // Update triggers and push default actions
    {
        PerfMonitorScope scope(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "Engine push")
                                                        : nullptr);
        {
            PerfMonitorScope const triggersScope(PerfMonitor::IsEnabled() ? PushPartRow(true) : nullptr);
            ProcessTriggers(minimal);
        }
        {
            PerfMonitorScope const defaultsScope(PerfMonitor::IsEnabled() ? PushPartRow(false) : nullptr);
            PushDefaultActions();
        }
    }

    uint32 iterations = 0;
    uint32 iterationsPerTick = queue.Size() * (minimal ? 2 : sPlayerbotAIConfig.IterationsPerTick);

    // The fight tally (an open fight) and the casttrace detail watch only the combat engine's ticks
    bool const casttrace = TestConstraints::CombatTraced(botAI->testConstraints);
    bool const watched = (botAI->fightTally.IsOpen() || casttrace) && botAI->GetState() == BOT_STATE_COMBAT &&
                         this == botAI->GetCurrentEngine();
    bool const tallied = watched && botAI->fightTally.IsOpen();
    bool const traced = watched && casttrace;
    // casttrace: combat_offengine, the current engine's tick of an open fight outside the combat engine (CF.31); read
    // before the actions run, so the action that starts the combat engine keeps its ran row
    bool const offTraced = casttrace && botAI->fightTally.IsOpen() && botAI->GetState() != BOT_STATE_COMBAT &&
                           this == botAI->GetCurrentEngine();
    // casttrace: a cast of the non-combat engine with no fight open (KC.69)
    bool const restTraced = casttrace && !botAI->fightTally.IsOpen() && botAI->GetState() == BOT_STATE_NON_COMBAT &&
                            this == botAI->GetCurrentEngine();
    // the cast test's refusal and the prepare result, read by either
    bool const castRead = watched || offTraced;
    bool noPower = false;
    bool otherFailed = false;
    bool sightFailed = false;
    bool executedCast = false;
    bool executedMove = false;
    std::optional<CombatTrace::Rejects> rejects;
    if (traced)
    {
        rejects.emplace();
        CombatTrace::AddPowerGate(botAI, *rejects);
    }
    HeldTrip* const idleTrip = FollowerIdleTrip(botAI);
    std::string idleAction = "none";
    float idleRelevance = 0.0f;
    char const* followerFate = "not reached";

    // FP2 (CF13c, CF13g): a row a permission switched on (reach, place, back) stays on while that action's multipliers
    // allow it; a veto (an encounter's, the skill layer's delay) switches it off at this check, as it would refuse the
    // action itself
    if (botAI->GetState() == BOT_STATE_COMBAT && this == botAI->GetCurrentEngine())
    {
        static constexpr std::array<char const*, 4> rowNames{"danger", "reach", "place", "back"};
        for (std::size_t row = 0; row < permitted.size(); ++row)
        {
            Steering::FightRow const fightRow = static_cast<Steering::FightRow>(row);
            if (!permitted[row] || !Steering::FightRowOn(botAI, fightRow))
            {
                permittedBy[row] = nullptr;
                continue;
            }
            bool vetoed = false;
            for (Multiplier* multiplier : multipliers)
                if (multiplier->GetValue(permitted[row]) <= 0.0f)
                {
                    LogAction("Multiplier %s switched the %s row of %s off", multiplier->getName().c_str(),
                              rowNames[row], permitted[row]->getName().c_str());
                    Steering::FightAllow(botAI, fightRow, false);
                    Steering::FightRowVetoed(botAI, fightRow, multiplier);
                    permittedBy[row] = nullptr;
                    vetoed = true;
                    break;
                }
            // CF.120: a reach an extra role's node or "chosen not begun" granted lasts while that node is due; then
            // reach and anchor return to the role's (the row stays on)
            if (!vetoed && fightRow == Steering::FightRow::Reach && permittedBy[row] && !permittedBy[row]->IsActive())
            {
                SpecRoleTrigger const* const node = dynamic_cast<SpecRoleTrigger const*>(permittedBy[row]);
                Steering::FightRoleReach(botAI, node ? static_cast<std::uint32_t>(node->Index()) : 0u);
                permittedBy[row] = nullptr;
            }
        }
    }
    // FP2: a permission ran this pass; later movement actions are skipped (casts and attacks still run)
    bool permissionRan = false;
    // The pace of a fight (PacePass.h): a cast or item that is not due steps back for the rows below it
    EnginePass pass = state == BOT_STATE_COMBAT ? pace.Begin(false, minimal) : EnginePass();

    while (true)
    {
        basket = ++iterations <= iterationsPerTick ? queue.Peek() : nullptr;
        if (!basket)
        {
            // No press in the whole pass: the first one that stepped back goes after all
            if (!QueueHeld(pass))
                break;

            iterationsPerTick = iterations + sPlayerbotAIConfig.IterationsPerTick;
            continue;
        }

        float relevance = basket->getRelevance();  // for reference
        bool skipPrerequisites = basket->isSkipPrerequisites();

        if (minimal && (relevance < 100))
            continue;

        float const rank = relevance;
        float const kept = basket->getKept();
        uint32 const created = basket->getCreated();
        uint8 const marks = basket->getMarks();
        Event event = basket->getEvent();
        CastSourceScope const castSource(botAI, event);
        ActionNode* actionNode = queue.Pop();  // NOTE: Pop() deletes basket
        Action* action = InitializeAction(actionNode);

        if (!action)
        {
            LogAction("A:%s - UNKNOWN", actionNode->getName().c_str());
            if (rejects)
                rejects->Add(botAI, nullptr, actionNode->getName(), CombatTrace::RejectReason::Unknown, relevance);
            if (offTraced)
                CombatTrace::OffEngineRejected(botAI, nullptr, actionNode->getName(),
                                               CombatTrace::RejectReason::Unknown, relevance);
        }
        else if (permissionRan && CombatTally::IsMove(action) && !dynamic_cast<AttackAction*>(action))
        {
            // FP2: the layer moves the bot after a permission; a follow or formation step lower in the list cannot win
            LogAction("A:%s - SKIPPED (a permission ran)", action->getName().c_str());
            if (rejects)
                rejects->Add(botAI, action, action->getName(), CombatTrace::RejectReason::Vetoed, relevance,
                             "fight permission", 0.0f);
        }
        else if (Without::LeavesAction(botAI, *actionNode))
        {
            // VT17: a test's side plays without this action; its alternatives stand in as for an impossible one, so
            // only where the action was useful
            LogAction("A:%s - LEFT OUT", action->getName().c_str());
            if (AskUseful(action))
                MultiplyAndPush(actionNode->getAlternatives(), relevance + 0.003f, false, event, "alt");
        }
        else
        {
            bool const follower = idleTrip && action->getName() == "new rpg travel";
            Multiplier* vetoing = nullptr;
            float vetoValue = 0.0f;
            PacePass::Row row;
            // The questions in their order (CandidateRules::Try), with what this loop does at each
            auto const useful = [&] { return ClearRefusal(botAI, castRead) && AskUseful(action); };
            auto const weigh = [&]
            {
                botAI->GetBotSkill().Reactions().NoteAnswer(false);
                // Apply multipliers early to avoid unnecessary iterations
                for (Multiplier* multiplier : multipliers)
                {
                    float value;
                    {
                        PerfMonitorScope scope(multiplier->GetPerfData());
                        value = multiplier->GetValue(action);
                    }

                    relevance *= value;
                    action->setRelevance(relevance);

                    if (relevance <= 0)
                    {
                        if (value <= 0)
                            multiplier->NoteBlock();

                        vetoing = multiplier;
                        vetoValue = value;

                        LogAction("Multiplier %s made action %s useless", multiplier->getName().c_str(),
                                  action->getName().c_str());
                        break;
                    }
                }
                return relevance;
            };
            auto const held = [&]
            {
                if (!pass.On())
                    return false;

                row = pace.RowOf(action, rank, marks);
                if (pace.Goes(pass, row, action))
                    return false;

                LogAction("A:%s - HELD", action->getName().c_str());
                if (rejects)
                    rejects->Add(botAI, action, action->getName(), CombatTrace::RejectReason::Vetoed, relevance,
                                 "hesitation", 0.0f);
                // No alternative: the bot still means this button
                if (pass.Keeps() && AskPossible(action))
                    pass.Keep(row.Id, {actionNode, event, rank, skipPrerequisites, marks});
                else
                    queue.FreeNode(actionNode);
                return true;
            };
            auto const possible = [&]
            {
                // The "Veto test" row (CF.198, N7): what isPossible costs when a multiplier has taken the relevance
                // to 0; it is still called first and every time
                PerfMonitorOperation* const vetoPmo = relevance <= 0 && PerfMonitor::IsEnabled()
                                                          ? sPerfMonitor.start(PERF_MON_TOTAL, "Veto test", nullptr)
                                                          : nullptr;
                bool const answer = AskPossible(action);
                if (vetoPmo)
                    vetoPmo->finish();
                return answer;
            };
            auto const deferred = [&]
            {
                MovementAction* const move = pass.HasKept() ? dynamic_cast<MovementAction*>(action) : nullptr;
                if (!pass.GoesBefore(row, move && move->MayGrant()))
                    return false;

                // It would end the pass without a press: a button that stepped back goes first
                LogAction("A:%s - AFTER THE HELD ONE", action->getName().c_str());
                QueueHeld(pass, rank);
                queue.PutBack(actionNode, rank, kept, created, skipPrerequisites, event, marks);
                iterationsPerTick += 2;
                return true;
            };
            auto const prerequisites = [&]
            {
                if (skipPrerequisites)
                    return false;

                LogAction("A:%s - PREREQ", action->getName().c_str());
                if (!MultiplyAndPush(actionNode->getPrerequisites(), relevance + 0.002f, false, event, "prereq",
                                     PacePass::MARK_PREREQUISITE))
                    return false;

                PushAgain(actionNode, relevance + 0.001f, event, marks, actionNode->row);
                return true;
            };

            CandidateRules::Outcome const outcome =
                CandidateRules::Try(relevance, useful, weigh, held, possible, deferred, prerequisites);
            if (outcome == CandidateRules::Outcome::Held || outcome == CandidateRules::Outcome::Deferred ||
                outcome == CandidateRules::Outcome::Prerequisites)
                continue;  // the node is kept, queued again or freed

            if (outcome == CandidateRules::Outcome::Ready)
            {
                PerfMonitorOperation* pmo =
                    PerfMonitor::IsEnabled()
                        ? sPerfMonitor.start(PERF_MON_ACTION, action->getName(), &aiObjectContext->performanceStack,
                                             action->perfRow, action->perfRowParent)
                        : nullptr;
                // An action that casts nothing leaves no stale prepare result for the no-power test below
                if (castRead)
                {
                    botAI->ClearPrepareResult();
                    CombatRecord::NoteCastWait(botAI, nullptr);
                }
                lastTried = action->getName();
                {
                    Pace::GoingOut const goingOut = pass.GoesOut(row);
                    actionExecuted = ListenAndExecute(action, event);
                }
                if (pmo)
                    pmo->finish();

                if (actionExecuted)
                {
                    LogAction("A:%s - OK", action->getName().c_str());
                    botAI->NoteExecuted(action);
                    pass.Went(row);
                    if (idleTrip)
                    {
                        idleAction = action->getName();
                        idleRelevance = relevance;
                        if (follower)
                            followerFate = "executed";
                    }
                    if (watched)
                    {
                        executedCast = CombatTally::IsCast(action);
                        executedMove = !executedCast && CombatTally::IsMove(action);
                    }
                    if (traced)
                        CombatTrace::Executed(botAI, action, relevance, actionNode->row);
                    if (offTraced)
                        CombatTrace::OffEngineRan(botAI, action, relevance);
                    if (restTraced && CombatTally::IsCast(action))
                        CombatTrace::OffEngineRest(botAI, action, relevance);
                    MultiplyAndPush(actionNode->getContinuers(), relevance, false, event, "cont");
                    lastRelevance = relevance;
                    queue.FreeNode(actionNode);  // Safe memory management
                    // FP2 (CF13c, CF13g): a permission only switched its row on; the pass goes on, so a cast or an
                    // attack can run this tick (the tally keeps the move unless one does)
                    if (MovementAction const* move = dynamic_cast<MovementAction const*>(action);
                        move && move->Granted())
                    {
                        permissionRan = true;
                        std::size_t const grantedRow = static_cast<std::size_t>(move->GrantedRow());
                        permitted[grantedRow] = action;
                        // CF.120: an extra role's node ("spec role") or "chosen not begun" granted it: the engine
                        // ends its reach with the node
                        std::string const source = event.GetSource();
                        permittedBy[grantedRow] =
                            source.starts_with(spec::ROLE_TRIGGER) || source == ChosenNotBegunTrigger::NAME
                                ? aiObjectContext->GetTrigger(source)
                                : nullptr;
                        continue;
                    }
                    // The layer gave no permission after all and the action moved the bot itself: a button that stepped
                    // back still goes
                    if (!row.Press && QueueHeld(pass))
                    {
                        permissionRan = true;
                        iterationsPerTick += 2;
                        continue;
                    }
                    combatStep.Pressed(rank);
                    break;
                }
                else
                {
                    LogAction("A:%s - FAILED", action->getName().c_str());
                    if (follower)
                        followerFate = "failed";
                    // The cast gate (CanCastSpell, CF.77) refuses a cast the bot cannot pay; a no_power here is a
                    // breach of its invariant I-C1, kept as the witness
                    bool const failedNoPower = castRead && CombatTally::IsCast(action) &&
                                               botAI->LastPrepareResult() == static_cast<int32>(SPELL_FAILED_NO_POWER);
                    noPower |= failedNoPower;
                    // The probe passes a spell the bot's form forbids, for a prerequisite to shift out (INTERFACE
                    // 15.4); refused at the cast, it is impossible in the form and says nothing about power (CF.54)
                    bool const failedForm =
                        castRead && botAI->LastPrepareResult() == static_cast<int32>(SPELL_FAILED_NOT_SHAPESHIFT);
                    // Only a failed cast voids the power evidence: moves and loot rolls fail routinely (CF.26)
                    otherFailed |= watched && !failedNoPower && !failedForm && CombatTally::IsCast(action);
                    CombatTrace::RejectReason const failed =
                        failedNoPower ? CombatTrace::RejectReason::NoPower : CombatTrace::RejectReason::Failed;
                    float causeValue = 1.0f;
                    std::string const cause =
                        rejects || offTraced ? CombatTrace::FailedCause(botAI, causeValue) : std::string();
                    if (rejects)
                        rejects->Add(botAI, action, action->getName(), failed, relevance, cause, causeValue);
                    if (offTraced)
                        CombatTrace::OffEngineRejected(botAI, action, action->getName(), failed, relevance, cause,
                                                       causeValue);
                    MultiplyAndPush(actionNode->getAlternatives(), relevance + 0.003f, false, event, "alt");
                }
            }
            else if (outcome == CandidateRules::Outcome::Impossible)
            {
                LogAction("A:%s - IMPOSSIBLE", action->getName().c_str());
                if (follower)
                    followerFate = vetoing ? "vetoed" : "impossible";
                // The candidate's cast test (CanCastSpell) says why it was impossible
                CombatTally::CastRefusal const refusal = castRead ? botAI->castRefusal : CombatTally::CastRefusal::None;
                sightFailed |= watched && refusal == CombatTally::CastRefusal::Sight;
                CombatTrace::RejectReason const impossible =
                    vetoing ? CombatTrace::RejectReason::Vetoed : CombatTrace::ReasonOf(refusal);
                if (rejects)
                    rejects->Add(botAI, action, action->getName(), impossible, relevance,
                                 vetoing ? vetoing->getName() : std::string(), vetoValue);
                if (offTraced)
                    CombatTrace::OffEngineRejected(botAI, action, action->getName(), impossible, relevance,
                                                   vetoing ? vetoing->getName() : std::string(), vetoValue);
                MultiplyAndPush(actionNode->getAlternatives(), relevance + 0.003f, false, event, "alt");
            }
            else
            {
                LogAction("A:%s - USELESS", action->getName().c_str());
                if (follower)
                    followerFate = "useless";
                lastRelevance = relevance;
                if (rejects)
                    rejects->Add(botAI, action, action->getName(), CombatTrace::RejectReason::Useless, relevance);
                if (offTraced)
                    CombatTrace::OffEngineRejected(botAI, action, action->getName(), CombatTrace::RejectReason::Useless,
                                                   relevance);
            }
        }

        queue.FreeNode(actionNode);  // Always free after processing the action node
    }
    actionExecuted |= permissionRan;
    while (std::optional<HeldRow> const held = pass.Take(false))
        queue.FreeNode(held->Node);

    if (GetEpochTime().count() - currentTime > 1)
    {
        LogAction("Execution time exceeded 1 second");
    }

    if (!actionExecuted)
        LogAction("no actions executed");

    if (idleTrip)
    {
        Player* const bot = botAI->GetBot();
        TravelLegs::Trip const& trip = idleTrip->trip;
        LOG_DEBUG(
            "playerbots",
            "[Route] {} follower idle {} s on walk leg {}/{}: the tick ran {} ({:.2f}), the follower {}; can move "
            "{}, combat {}, loot {}, overdue {}, route waiting {}, descending {}, off first {}, in flight {}, "
            "flying {}, mounted {}, transport {}, generator {}, moving {}, spline finalized {}",
            bot->GetName(), getMSTimeDiff(trip.lastActMs, getMSTime()) / IN_MILLISECONDS, trip.legIdx + 1,
            trip.legs.size(), idleAction, idleRelevance, followerFate, botAI->CanMove(), bot->IsInCombat(),
            botAI->GetTravel().HasLootInteraction(), static_cast<int>(idleTrip->progress.Reason()),
            idleTrip->route.waiting, trip.descending, trip.offFirst.sinceMs != 0, bot->IsInFlight(), bot->IsFlying(),
            bot->IsMounted(), bot->GetTransport() != nullptr,
            static_cast<int>(bot->GetMotionMaster()->GetCurrentMovementGeneratorType()), bot->isMoving(),
            bot->movespline->Finalized());
    }

    if (watched)
    {
        Player* const bot = botAI->GetBot();
        uint32 const now = getMSTime();
        CombatTally::Share share;
        bool swinging = false;
        {
            PerfMonitorScope scope(
                PerfMonitor::IsEnabled() && tallied ? sPerfMonitor.acquire(PERF_MON_TOTAL, "Combat tally") : nullptr);
            // The sort of MEASURES §2.2 from the tick's flags; the one distance only where the rule needs it
            CombatTally::TickFacts facts;
            facts.dead = !bot->IsAlive();
            facts.lostControl = bot->HasUnitState(UNIT_STATE_LOST_CONTROL);
            facts.silenced = bot->HasUnitFlag(UNIT_FLAG_SILENCED) || bot->HasUnitFlag(UNIT_FLAG_PACIFIED);
            facts.executed = actionExecuted;
            facts.executedMove = executedMove;
            facts.layerMoves =
                ((Awareness::Fleeing(botAI) || Steering::FleesPlayers(botAI)) && !bot->movespline->Finalized()) ||
                Steering::FightMoves(botAI);
            facts.casting = bot->IsNonMeleeSpellCast(false, false, true);
            facts.globalCooldown = botAI->forceRebuff.IsOnGlobalCooldown();
            facts.sightFailed = sightFailed;
            facts.noPowerFailed = noPower;
            facts.otherFailed = otherFailed;
            Powers const powerType = bot->getPowerType();
            CombatTally::PowerKind const powerKind = static_cast<CombatTally::PowerKind>(powerType);
            uint32 const power = bot->GetPower(powerType);
            uint32 const maxPower = bot->GetMaxPower(powerType);
            Unit* target = nullptr;
            if (CombatTally::NeedsReach(facts))
            {
                facts.gateUnmet = GateUnmet(bot, botAI->powerGate, now);
                target = bot->GetVictim();
                if (!target)
                    target = bot->GetSelectedUnit();
                facts.hasTarget = target && target != bot && target->IsAlive();
                facts.targetInReach =
                    facts.hasTarget &&
                    (botAI->fightTally.Ranged() ? bot->GetDistance(target) <= sPlayerbotAIConfig.SpellDistance
                                                : bot->IsWithinMeleeRange(target));
            }
            share = CombatTally::Classify(facts);
            // MEASURES §2.2, 5 (CF.80): an idle tick is "idle, swinging" while the automatic attack runs at the target
            // (the swing with the target its victim, or the auto-repeat spell at it); the Fight row keeps their sum
            if (share == CombatTally::Share::Idle && facts.hasTarget)
                swinging = (bot->GetVictim() == target && bot->HasUnitState(UNIT_STATE_MELEE_ATTACKING)) ||
                           CastSpellAction::AutoRepeatsAt(bot, target);
            if (tallied)
            {
                CombatManager const& combat = bot->GetCombatManager();
                uint32 const enemies =
                    static_cast<uint32>(combat.GetPvECombatRefs().size() + combat.GetPvPCombatRefs().size());
                CombatTally::TickReading reading;
                reading.healthPct = static_cast<uint32>(bot->GetHealthPct());
                reading.powerPct = CombatTally::Percent(power, maxPower);
                reading.atCap = CombatTally::AtCap(powerKind, power, maxPower);
                // FightActs (CFD1): the idle time swinging, the highest rank of the victims
                reading.swinging = swinging;
                reading.rank = CombatRecord::RankOf(bot->GetVictim());
                // the 50-minute split is the bot's update's (CombatTally::OnUpdate, CF.32)
                botAI->fightTally.Tick(now, share, enemies, executedCast, reading);
            }
        }

        if (traced)
        {
            PerfMonitorScope scope(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "Combat trace")
                                                            : nullptr);
            CombatTrace::Table(botAI, !botAI->combatKnownTraced);
            if (!botAI->combatKnownTraced)
                CombatTrace::Known(botAI);
            if (share == CombatTally::Share::Idle || share == CombatTally::Share::Waiting ||
                share == CombatTally::Share::Reach)
                CombatTrace::Rejected(botAI, *rejects, CombatTrace::REJECTS_PER_TICK, now, swinging);
            else if (share == CombatTally::Share::Controlled)
                // CF.199: a held bot's refusals are written as an idle tick's, except `impossible` (the core's
                // refusal under control)
                CombatTrace::Rejected(
                    botAI, *rejects,
                    actionExecuted ? CombatTrace::REJECTS_BEFORE_ACTION : CombatTrace::REJECTS_PER_TICK, now, false,
                    true);
            else if (actionExecuted)
                CombatTrace::Rejected(botAI, *rejects, CombatTrace::REJECTS_BEFORE_ACTION, now);
        }
        // casttrace: the tick's share for the sample rows (PlayerbotAI::UpdateAI writes them)
        if (traced)
            CombatRecord::OnTick(botAI, share, swinging);
    }

    // Idle hands find what the bot overlooks (Overlook.h); who waits for its power is not idle, for a while
    if (botAI->GetBotSkill().HasUnseen() && pass.Idle() &&
        (pass.IdleFor(Overlook::WAITS_MS) || !GateUnmet(botAI->GetBot(), botAI->powerGate, getMSTime())))
        botAI->GetBotSkill().NoticeUnseen();

    queue.RemoveExpired();

    return actionExecuted;
}

ActionNode* Engine::CreateActionNode(std::string const& name)
{
    ActionNode* node = actionNodeFactories.GetContextObject(name, botAI);
    if (node)
        return node;

    return new ActionNode(name,
                          /*P*/ {},
                          /*A*/ {},
                          /*C*/ {});
}

ActionNode const& Engine::NodeTemplate(NextAction& next)
{
    uint32 const id = next.getId();
    auto const found = nodeTemplates.find(id);
    if (found != nodeTemplates.end())
        return *found->second;

    // The factory's node, which the push made anew at every push before LG12b: the creators read no bot state, so the
    // node of a name stays the same until the creators change (Init, which clears the templates). The ids of the node
    // and of its own lists are looked up once here; its copies and their merged lists carry them
    ActionNode* node = CreateActionNode(next.getName());
    node->getId();
    for (NextAction const& listed : node->ownPrerequisites())
        listed.getId();
    for (NextAction const& listed : node->ownAlternatives())
        listed.getId();
    for (NextAction const& listed : node->ownContinuers())
        listed.getId();
    nodeTemplates.emplace(id, node);
    return *node;
}

bool Engine::QueueHeld(EnginePass& pass, float above)
{
    std::optional<HeldRow> const held = pass.Take();
    if (!held)
        return false;

    // Fresh: what does not go now does not stay
    queue.Push(held->Node, std::max(held->Rank, above + 0.001f), held->SkipPrerequisites, held->What, true,
               held->Marks);
    return true;
}

bool Engine::MultiplyAndPush(std::vector<NextAction> const& actions, float forceRelevance, bool skipPrerequisites,
                             Event const& event, char const* pushType, uint8 marks)
{
    bool pushed = false;

    for (NextAction const& listed : actions)
    {
        // NextAction's getters are not const (Action.h keeps them); they only read
        NextAction& nextAction = const_cast<NextAction&>(listed);
        // Logic cost LG12b: a pooled copy of the name's node template; the event is copied only into a basket that
        // is added (Queue::Push)
        ActionNode* action = queue.NewNode(NodeTemplate(nextAction));
        action->row = nextAction.getRow();

        // Every push initializes the action, a merged one too (SetReaction and ResetDuration on the shared action)
        this->InitializeAction(action);

        float k = nextAction.getRelevance();

        if (forceRelevance > 0.0f)
        {
            k = forceRelevance;
        }

        if (k > 0)
        {
            this->LogAction("PUSH:%s - %f (%s)", action->getName().c_str(), k, pushType);
            // Only a push at the node's own relevance can be fresh; prerequisite, alternative, continuer and
            // "again" pushes stay persistent
            queue.Push(action, k, skipPrerequisites, event, forceRelevance <= 0.0f && nextAction.isFresh(), marks);
            pushed = true;
            ++BotStepRows::tally.pushes;

            continue;
        }

        queue.FreeNode(action);
    }

    return pushed;
}

ActionResult Engine::ExecuteAction(std::string const name, Event event, std::string const qualifier)
{
    bool result = false;

    ActionNode* actionNode = CreateActionNode(name);
    if (!actionNode)
        return ACTION_RESULT_UNKNOWN;

    Action* action = InitializeAction(actionNode);
    if (!action)
    {
        delete actionNode;
        return ACTION_RESULT_UNKNOWN;
    }

    if (!qualifier.empty())
    {
        if (Qualified* q = dynamic_cast<Qualified*>(action))
            q->Qualify(qualifier);
    }

    CastSourceScope const castSource(botAI, event);
    if (!action->isUseful())
    {
        delete actionNode;
        return ACTION_RESULT_USELESS;
    }

    if (!action->isPossible())
    {
        delete actionNode;
        return ACTION_RESULT_IMPOSSIBLE;
    }

    action->MakeVerbose();

    result = ListenAndExecute(action, event);
    MultiplyAndPush(action->getContinuers(), 0.0f, false, event, "default");

    delete actionNode;

    return result ? ACTION_RESULT_OK : ACTION_RESULT_FAILED;
}

void Engine::addStrategy(std::string const name, bool init)
{
    // One Init at the end: one per removed sibling would show other threads the bot without a role (HasStrategyType)
    removeStrategy(name, false);

    if (Strategy* strategy = aiObjectContext->GetStrategy(name))
    {
        std::set<std::string> siblings = aiObjectContext->GetSiblingStrategy(name);
        for (std::set<std::string>::iterator i = siblings.begin(); i != siblings.end(); i++)
            removeStrategy(*i, false);

        LogAction("S:+%s", strategy->getName().c_str());
        strategies[strategy->getName()] = strategy;
        defaultsKept = false;
    }
    else if (CombatNames::FirstUnknownStrategy(name))
        LOG_ERROR("playerbots", "Unknown strategy '{}': no such name is registered for this class (reported once)",
                  name);
    if (init)
        Init();
}

void Engine::addStrategies(std::string first, ...)
{
    addStrategy(first, false);

    va_list vl;
    va_start(vl, first);

    char const* cur;
    do
    {
        cur = va_arg(vl, char const*);
        if (cur)
            addStrategy(cur, false);
    } while (cur);

    Init();

    va_end(vl);
}

void Engine::addStrategiesNoInit(std::string first, ...)
{
    addStrategy(first, false);

    va_list vl;
    va_start(vl, first);

    char const* cur;
    do
    {
        cur = va_arg(vl, char const*);
        if (cur)
            addStrategy(cur, false);
    } while (cur);

    va_end(vl);
}

bool Engine::removeStrategy(std::string const name, bool init)
{
    std::map<std::string, Strategy*>::iterator i = strategies.find(name);
    if (i == strategies.end())
        return false;

    LogAction("S:-%s", name.c_str());
    strategies.erase(i);
    defaultsKept = false;
    if (init)
        Init();

    return true;
}

void Engine::removeAllStrategies(bool init)
{
    strategies.clear();
    defaultsKept = false;
    if (init)
        Init();
}

void Engine::toggleStrategy(std::string const name)
{
    if (!removeStrategy(name))
        addStrategy(name);
}

bool Engine::HasStrategy(std::string const name) { return strategies.find(name) != strategies.end(); }

Strategy* Engine::GetStrategy(std::string const name)
{
    std::map<std::string, Strategy*>::iterator i = strategies.find(name);
    return i != strategies.end() ? i->second : nullptr;
}

void Engine::ProcessTriggers(std::vector<TriggerNode*>& nodes, TriggerPass::Lists& lists, bool minimal)
{
    // Logic cost LG14: the pass is TriggerPass::Run (node order for checks, pushes and resets); these are its calls
    struct Ops
    {
        using TriggerType = Trigger*;
        using EventType = Event;

        Engine& engine;
        std::vector<TriggerNode*>& nodes;
        bool const minimal;
        uint32 const now;
        // LI27h: a buff the bot gave ended: a look for it that comes too early names its own time
        bool const buffEnded;

        std::size_t Count() const { return nodes.size(); }
        bool HasNode(std::size_t index) const { return nodes[index] != nullptr; }
        Trigger* TriggerOf(std::size_t index) const { return nodes[index]->getTrigger(); }
        bool IsChat(std::size_t index) const { return nodes[index]->IsChatCommand(); }
        static bool OverridesReset(Trigger* trigger) { return trigger->OverridesReset(); }
        static void Reset(Trigger* trigger) { trigger->Reset(); }

        Trigger* Resolve(std::size_t index) const
        {
            TriggerNode* node = nodes[index];
            Trigger* trigger = engine.aiObjectContext->GetTrigger(node->getName());
            node->setTrigger(trigger);
            return trigger;
        }

        bool Check(std::size_t index, Trigger* trigger, Event& event) const
        {
            if (!engine.testMode && !trigger->needCheck(now))
            {
                if (buffEnded && trigger->IsBuffTrigger() && !trigger->IsDebuffTrigger())
                    trigger->nextCheckWanted = true;
                if (trigger->nextCheckWanted)
                    engine.botAI->LookAt(BotEvents::Due::Buff, trigger->CheckLeftMs(now));
                return false;
            }

            if (minimal && nodes[index]->getFirstRelevance() < 100)
                return false;

            PerfMonitorOperation* pmo = PerfMonitor::IsEnabled()
                                            ? sPerfMonitor.start(PERF_MON_TRIGGER, trigger->getName(),
                                                                 &engine.aiObjectContext->performanceStack,
                                                                 trigger->perfRow, trigger->perfRowParent)
                                            : nullptr;
            ++BotStepRows::tally.triggers;
            {
                CombatStepRows::TableRow const row(nodes[index]->getFirstRelevance(), true);
                event = trigger->Check();
            }
            if (pmo)
                pmo->finish();

            trigger->nextCheckWanted = false;
            if (!event)
                return false;

            if (trigger->IsBuffTrigger() && !trigger->IsDebuffTrigger())
                engine.botAI->forceRebuff.NoteBuffProposed();
            // LI27h: another mate may need it too: the trigger's next check
            if (uint32 const left = trigger->ComesAgain() ? trigger->CheckLeftMs(now) : 0)
            {
                trigger->nextCheckWanted = true;
                engine.botAI->LookAt(BotEvents::Due::Buff, left);
            }

            engine.LogAction("T:%s", trigger->getName().c_str());
            return true;
        }

        void Push(std::size_t index, Event const& event) const
        {
            CombatStepRows::TableRow const row(nodes[index]->getFirstRelevance(), false);
            Trigger* const trigger = nodes[index]->getTrigger();
            uint8 const marks = trigger && trigger->IsCheckedSeldom() ? PacePass::MARK_SELDOM : PacePass::MARK_NONE;
            // Logic cost LG12b: the engine's own nodes push their kept handler lists; other lists (the reaction
            // engine's cast reactions) ask the node
            if (&nodes == &engine.triggers)
                engine.MultiplyAndPush(engine.TriggerHandlers(index), 0.0f, false, event, "trigger", marks);
            else
                engine.MultiplyAndPush(nodes[index]->getHandlers(), 0.0f, false, event, "trigger", marks);
        }
    };

    Ops ops{*this, nodes, minimal, getMSTime(),
            !botAI->GetBot()->IsInCombat() && (botAI->LastWokenBy() & (BotEvents::AuraOff | BotEvents::AuraGone)) != 0};
    // With no chat command pending every chat command trigger is unset: checking or resetting it is a no-op.
    TriggerPass::Run(ops, lists, firedTriggers, !aiObjectContext->HasPendingChatCommands());
}

// A trigger node's handlers (TriggerNode::getHandlers: its own list, then its trigger's) are fixed: the node's list is
// set when it is made and no Trigger class overrides getHandlers (the base returns none). `triggers` changes only in
// Init, after Reset cleared the kept lists, so they are made again at the first pass after a build
std::vector<NextAction> const& Engine::TriggerHandlers(std::size_t index)
{
    if (triggerHandlers.size() != triggers.size())
    {
        triggerHandlers.clear();
        triggerHandlers.reserve(triggers.size());
        for (TriggerNode* node : triggers)
            triggerHandlers.push_back(node ? node->getHandlers() : std::vector<NextAction>());
    }

    return triggerHandlers[index];
}

void Engine::PushDefaultActions()
{
    // Logic cost LG12b: every getDefaultActions() returns a fixed list (each override returns literal actions), so the
    // lists are kept, in the order of `strategies`, from the first push after the strategies changed
    if (!defaultsKept)
    {
        defaultLists.clear();
        defaultLists.reserve(strategies.size());
        for (std::map<std::string, Strategy*>::iterator i = strategies.begin(); i != strategies.end(); i++)
            defaultLists.push_back(i->second->getDefaultActions());
        defaultsKept = true;
    }

    Event const emptyEvent;
    std::size_t index = 0;
    for (std::map<std::string, Strategy*>::iterator i = strategies.begin(); i != strategies.end(); i++, index++)
    {
        Strategy* strategy = i->second;
        // An empty list pushes nothing
        if (!defaultLists[index].empty())
            MultiplyAndPush(defaultLists[index], 0.0f, false, emptyEvent, "default");
    }
}

std::string const Engine::ListStrategies()
{
    std::string s = "Strategies: ";

    if (strategies.empty())
        return s;

    for (std::map<std::string, Strategy*>::iterator i = strategies.begin(); i != strategies.end(); i++)
    {
        s.append(i->first);
        s.append(", ");
    }

    return s.substr(0, s.length() - 2);
}

std::vector<std::string> Engine::GetStrategies()
{
    std::vector<std::string> result;
    for (std::map<std::string, Strategy*>::iterator i = strategies.begin(); i != strategies.end(); i++)
    {
        result.push_back(i->first);
    }

    return result;
}

void Engine::PushAgain(ActionNode* actionNode, float relevance, Event event, uint8 marks, int16 row)
{
    std::vector<NextAction> nextAction = {NextAction(actionNode->getName(), relevance, false, row)};

    MultiplyAndPush(nextAction, relevance, true, event, "again", marks);

    queue.FreeNode(actionNode);
}

bool Engine::ContainsStrategy(StrategyType type)
{
    for (std::map<std::string, Strategy*>::iterator i = strategies.begin(); i != strategies.end(); i++)
    {
        if (i->second->GetType() & type)
            return true;
    }
    return false;
}

Action* Engine::InitializeAction(ActionNode* actionNode)
{
    Action* action = actionNode->getAction();
    if (!action)
    {
        action = aiObjectContext->GetAction(actionNode->getName());
        actionNode->setAction(action);
    }

    if (action)
    {
        action->SetReaction(false);
        // Clear duration leftovers so ListenAndExecute doesn't re-apply a stale delay
        action->ResetDuration();
    }

    return action;
}

bool Engine::ListenAndExecute(Action* action, Event event)
{
    bool actionExecuted = false;

    if (action == nullptr)
    {
        LOG_ERROR("playerbots", "Action is nullptr");

        return actionExecuted;
    }

    // Logic cost LG6: the action and its listeners run with the step stamp closed, so they read every step-kept value
    // fresh; an open stamp reopens with a new serial when this returns
    StepStamp::Acting const stampClosed;

    // Only bots in a PvP test match count executed casts of the skill categories (the match record)
    ObjectGuid countTarget;
    bool const counting = botAI->IsPvpTestCounting();
    // The row of everything a counting bot executes (PerfMonitor on): the base the cost of the counting is read against
    PerfMonitorOperation* countingPmo = counting ? sPerfMonitor.start(PERF_MON_TOTAL, "Counted bot actions") : nullptr;
    uint8 const countCategory = counting ? botAI->BeginExecutedCount(action, countTarget) : 0;

    if (actionExecutionListeners.Before(action, event))
    {
        // Money and items that move inside the action carry its name in the world log's event rows
        EventLog::SourceScope const source(action);
        try
        {
            actionExecuted = actionExecutionListeners.AllowExecution(action, event) ? action->Execute(event) : true;
        }
        // A packet action reads a copy of a player's packet before the core does: a cut one fails the action only
        catch (ByteBufferException const&)
        {
            LOG_WARN("playerbots", "Action {} read past the end of packet with opcode {}", action->getName(),
                     event.getPacket().GetOpcode());
        }
    }

    if (botAI->HasStrategy("debug", BOT_STATE_NON_COMBAT))
    {
        std::ostringstream out;
        out << "do: ";
        out << action->getName();

        if (actionExecuted)
            out << " 1 (";
        else
            out << " 0 (";

        out << action->getRelevance() << ")";

        if (!event.GetSource().empty())
            out << " [" << event.GetSource() << "]";

        botAI->TellMasterNoFacing(out);
    }

    // LG16: the action that took the check's step = the first executed one (counter only, PerfMonitor on)
    if (actionExecuted && BotStepRows::tally.action.empty() && PerfMonitor::IsEnabled())
        BotStepRows::tally.action = action->getName();
    // LI27a: the first that did something, for the check's find
    bool const onlyWaited = std::exchange(BotStepRows::tally.onlyWaited, false);
    bool const sooner = std::exchange(BotStepRows::tally.sooner, false);
    if (actionExecuted && !onlyWaited && !ClockFinds::NoOpReason(action->getName()))
    {
        botAI->NoteActed();
        if (BotStepRows::tally.finding && sooner && PerfMonitor::IsEnabled())
            PerfMonitor::CountCall(sPerfMonitor.acquire(PERF_MON_TOTAL, "Clock sooner: " + action->getName()));
        else if (BotStepRows::tally.finding && BotStepRows::tally.findAction.empty() && !sooner)
        {
            BotStepRows::tally.findAction = action->getName();
            BotStepRows::tally.findOfHabit = ClockFinds::IsHabit(EventSourceAccess::Of(event));
        }
    }

    actionExecuted = actionExecutionListeners.OverrideResult(action, actionExecuted, event);
    actionExecutionListeners.After(action, actionExecuted, event);
    if (TestProbe::On(botAI->testConstraints))
        TestProbe::Act(botAI, action->getName(), actionExecuted);

    // The world log's recorder: what the non-combat and dead engines executed (the combat engine's casts would push
    // the useful entries out of the ring in seconds)
    if (WorldLog::Active() && this == botAI->GetCurrentEngine() && botAI->GetState() != BOT_STATE_COMBAT)
        WorldLog::NoteAction(botAI->GetBot(), botAI->worldLog, action, EventSourceAccess::Of(event), actionExecuted);

    if (countCategory && actionExecuted)
        botAI->EndExecutedCount(countCategory, countTarget);

    if (countingPmo)
        countingPmo->finish();

    if (actionExecuted && action->GetDuration() > 0)
        botAI->SetActionDuration(action);

    return actionExecuted;
}

void Engine::LogAction(char const* format, ...)
{
    Player* bot = botAI->GetBot();
    if (sPlayerbotAIConfig.LogInGroupOnly && (!bot->GetGroup() || !botAI->HasGameClientMaster()) && !testMode)
        return;

    char buf[1024];

    va_list ap;
    va_start(ap, format);
    int const length = vsnprintf(buf, sizeof(buf), format, ap);
    va_end(ap);

    constexpr int maxHistorySize = 512;
    if (length >= 0 && length < maxHistorySize)
    {
        // Each entry starts with '|'. Remove only whole entries to make space.
        size_t const messageSize = static_cast<size_t>(length);
        size_t const newSize = lastAction.size() + 1 + messageSize;
        if (newSize > maxHistorySize)
            lastAction.erase(0, lastAction.find('|', newSize - maxHistorySize));

        lastAction += '|';
        size_t const start = lastAction.size();
        lastAction.append(buf, messageSize);
        // A custom action may contain the history delimiter. Keep the original text in the server log.
        std::replace(lastAction.data() + start, lastAction.data() + lastAction.size(), '|', '/');
    }

    if (testMode)
    {
        if (FILE* file = fopen("test.log", "a"))
        {
            fprintf(file, "'%s'", buf);
            fprintf(file, "\n");
            fclose(file);
        }
    }
    else
    {
        LOG_DEBUG("playerbots", "{} {}", bot->GetName().c_str(), buf);
    }
}

std::string const Engine::ResolveStrategyName(std::string const name)
{
    if (HasStrategy(name))
        return name;

    Strategy* strategy = aiObjectContext->GetStrategy(name);
    return strategy ? strategy->getName() : name;
}

void Engine::ChangeStrategy(std::string const names)
{
    std::vector<std::string> splitted = split(names, ',');
    for (std::vector<std::string>::iterator i = splitted.begin(); i != splitted.end(); i++)
    {
        char const* name = i->c_str();
        switch (name[0])
        {
            case '+':
                addStrategy(name + 1);
                break;
            case '-':
                removeStrategy(ResolveStrategyName(name + 1));
                break;
            case '~':
                toggleStrategy(ResolveStrategyName(name + 1));
                break;
            case '?':
                botAI->TellMaster(ListStrategies());
                break;
        }
    }
}

void Engine::LogValues()
{
    if (testMode)
        return;

    Player* bot = botAI->GetBot();
    if (sPlayerbotAIConfig.LogInGroupOnly && (!bot->GetGroup() || !botAI->HasGameClientMaster()))
        return;

    std::string const text = botAI->GetAiObjectContext()->FormatValues();
    LOG_DEBUG("playerbots", "Values for {}: {}", bot->GetName().c_str(), text.c_str());
}

// The test probe (TestProbe.h): counts per test-constrained bot under one lock, only test bots reach it
namespace
{
struct ProbeActs
{
    uint32 ok = 0;
    uint32 fail = 0;
};

struct ProbeBot
{
    uint32 lineMs = 0;
    uint32 updates = 0;
    uint32 internals = 0;
    uint32 passes = 0;
    std::unordered_map<std::string, ProbeActs> acts;
    // Planner PN54: the last idle line's word and time (kept across the 30 s window's reset)
    std::string idleWord;
    uint32 idleMs = 0;
};

constexpr uint32 PROBE_LINE_MS = 30 * IN_MILLISECONDS;
std::mutex probeLock;
std::unordered_map<uint64, ProbeBot> probeBots;

ProbeBot& ProbeOf(PlayerbotAI* botAI) { return probeBots[botAI->GetBot()->GetGUID().GetRawValue()]; }
}  // namespace

void TestProbe::Update(PlayerbotAI* botAI, uint32 delayMs)
{
    Player* bot = botAI->GetBot();
    if (!bot)
        return;

    std::string acts;
    ProbeBot counts;
    {
        std::lock_guard<std::mutex> lock(probeLock);
        ProbeBot& probe = ProbeOf(botAI);
        ++probe.updates;
        uint32 const nowMs = getMSTime();
        if (!probe.lineMs)
            probe.lineMs = nowMs;
        if (getMSTimeDiff(probe.lineMs, nowMs) < PROBE_LINE_MS)
            return;

        std::vector<std::pair<std::string, ProbeActs>> top(probe.acts.begin(), probe.acts.end());
        size_t const shown = std::min<size_t>(3, top.size());
        auto const busier = [](auto const& a, auto const& b)
        { return a.second.ok + a.second.fail > b.second.ok + b.second.fail; };
        std::partial_sort(top.begin(), top.begin() + shown, top.end(), busier);
        for (size_t i = 0; i < shown; ++i)
            acts += Acore::StringFormat(" {}:{}/{}", top[i].first, top[i].second.ok, top[i].second.fail);
        counts.updates = probe.updates;
        counts.internals = probe.internals;
        counts.passes = probe.passes;
        std::string idleWord = std::move(probe.idleWord);
        uint32 const idleMs = probe.idleMs;
        probe = ProbeBot();
        probe.lineMs = nowMs;
        probe.idleWord = std::move(idleWord);
        probe.idleMs = idleMs;
    }
    LOG_INFO("playerbots",
             "[Probe] {} upd {} int {} pass {} state {} combat {} rpg {} delay {} newrpg {} alive {} rows {} acts{}",
             bot->GetName(), counts.updates, counts.internals, counts.passes, static_cast<uint32>(botAI->GetState()),
             bot->IsInCombat() ? 1 : 0, static_cast<uint32>(botAI->rpgInfo.GetStatus()), delayMs,
             botAI->HasStrategy("new rpg", BOT_STATE_NON_COMBAT) ? 1 : 0, bot->IsAlive() ? 1 : 0,
             TestConstraints::Format(botAI->testConstraints), acts.empty() ? " none" : acts);
}

void TestProbe::Internal(PlayerbotAI* botAI)
{
    std::lock_guard<std::mutex> lock(probeLock);
    ++ProbeOf(botAI).internals;
}

void TestProbe::Pass(PlayerbotAI* botAI)
{
    std::lock_guard<std::mutex> lock(probeLock);
    ++ProbeOf(botAI).passes;
}

void TestProbe::Act(PlayerbotAI* botAI, std::string const& action, bool executed)
{
    std::lock_guard<std::mutex> lock(probeLock);
    ProbeActs& acts = ProbeOf(botAI).acts[action];
    ++(executed ? acts.ok : acts.fail);
}

void TestProbe::Idle(PlayerbotAI* botAI, std::string const& word)
{
    Player* bot = botAI->GetBot();
    if (!bot)
        return;

    uint32 const nowMs = getMSTime();
    {
        std::lock_guard<std::mutex> lock(probeLock);
        ProbeBot& probe = ProbeOf(botAI);
        if (probe.idleMs && word == probe.idleWord && getMSTimeDiff(probe.idleMs, nowMs) < PROBE_LINE_MS)
            return;
        probe.idleWord = word;
        probe.idleMs = std::max<uint32>(nowMs, 1);
    }
    LOG_INFO("playerbots", "[Probe] {} idle {}", bot->GetName(), word);
}
