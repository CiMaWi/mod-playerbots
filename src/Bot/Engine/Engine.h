/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ENGINE_H
#define PLAYERBOTS_ENGINE_H

#include <array>
#include <atomic>
#include <map>
#include <unordered_map>
#include <vector>

#include "EnginePace.h"
#include "Multiplier.h"
#include "PlayerbotAIAware.h"
#include "Queue.h"
#include "Strategy.h"
#include "Trigger.h"
#include "TriggerPass.h"

class Action;
class ActionNode;
class AiObjectContext;
class Event;
class NextAction;
class PlayerbotAI;

enum ActionResult
{
    ACTION_RESULT_UNKNOWN,
    ACTION_RESULT_OK,
    ACTION_RESULT_IMPOSSIBLE,
    ACTION_RESULT_USELESS,
    ACTION_RESULT_FAILED
};

class ActionExecutionListener
{
public:
    virtual ~ActionExecutionListener(){};

    virtual bool Before(Action* action, Event event) = 0;
    virtual bool AllowExecution(Action* action, Event event) = 0;
    virtual void After(Action* action, bool executed, Event event) = 0;
    virtual bool OverrideResult(Action* action, bool executed, Event event) = 0;
};

class ActionExecutionListeners : public ActionExecutionListener
{
public:
    virtual ~ActionExecutionListeners();

    bool Before(Action* action, Event event) override;
    bool AllowExecution(Action* action, Event event) override;
    void After(Action* action, bool executed, Event event) override;
    bool OverrideResult(Action* action, bool executed, Event event) override;

    void Add(ActionExecutionListener* listener) { listeners.push_back(listener); }

    void Remove(ActionExecutionListener* listener) { listeners.remove(listener); }

private:
    std::list<ActionExecutionListener*> listeners;
};

class Engine : public PlayerbotAIAware
{
public:
    Engine(PlayerbotAI* botAI, AiObjectContext* factory, BotState state);

    virtual void Init();
    void addStrategy(std::string const name, bool init = true);
    void addStrategies(std::string first, ...);
    void addStrategiesNoInit(std::string first, ...);
    bool removeStrategy(std::string const name, bool init = true);
    bool HasStrategy(std::string const name);
    Strategy* GetStrategy(std::string const name);
    // init false: the caller adds the new strategies and calls Init, so other threads never see the engine without a
    // role (HasStrategyType)
    void removeAllStrategies(bool init = true);
    void toggleStrategy(std::string const name);
    std::string const ListStrategies();
    std::vector<std::string> GetStrategies();
    bool ContainsStrategy(StrategyType type);
    void ChangeStrategy(std::string const names);
    std::string const GetLastAction() { return lastAction; }
    // The action last tried, the one running while it runs (written for every bot, unlike the log above)
    std::string const& GetLastTried() const { return lastTried; }

    virtual bool DoNextAction(Unit*, uint32 depth = 0, bool minimal = false);
    ActionResult ExecuteAction(std::string const name, Event event = Event(), std::string const qualifier = "");

    void AddActionExecutionListener(ActionExecutionListener* listener) { actionExecutionListeners.Add(listener); }

    void removeActionExecutionListener(ActionExecutionListener* listener) { actionExecutionListeners.Remove(listener); }
    bool HasStrategyType(StrategyType type) { return strategyTypeMask.load(std::memory_order_relaxed) & type; }
    // The strategies whose target exclusions the bot plays with, as of the last Init
    std::vector<Strategy*> const& GetExcludingStrategies() const { return excludingStrategies; }
    std::vector<TriggerNode*> const& GetTriggers() const { return triggers; }
    std::vector<Multiplier*> const& GetMultipliers() const { return multipliers; }
    // Counts Init calls: a change means the strategies' InitTriggers ran again
    uint32 GetBuildCount() const { return buildCount; }
    // An action pushed again after its prerequisites waits in the queue (Form rows wait, INTERFACE 15.4)
    bool HasAgainQueued() const { return queue.HasAgainQueued(); }
    virtual ~Engine(void);

    bool testMode;

private:
    std::string const ResolveStrategyName(std::string const name);
    void PushDefaultActions();
    ActionNode* CreateActionNode(std::string const& name);
    // Logic cost LG12b: the node a push of this name copies (the factory's node, made at the first push after a build)
    ActionNode const& NodeTemplate(NextAction& next);
    // Logic cost LG12b: the handlers of the trigger node at `index`, kept from the first pass after a build
    std::vector<NextAction> const& TriggerHandlers(std::size_t index);

    void LogValues();

    ActionExecutionListeners actionExecutionListeners;

protected:
    void LogAction(char const* format, ...);
    bool MultiplyAndPush(std::vector<NextAction> const& actions, float forceRelevance, bool skipPrerequisites,
                         Event const& event, char const* pushType, uint8 marks = PacePass::MARK_NONE);
    void Reset();
    void ProcessTriggers(bool minimal) { ProcessTriggers(triggers, triggerLists, minimal); }
    // One list of trigger nodes with the walks kept for it (the reaction engine also asks its cast reactions, CF.81)
    void ProcessTriggers(std::vector<TriggerNode*>& nodes, TriggerPass::Lists& lists, bool minimal);
    void PushAgain(ActionNode* actionNode, float relevance, Event event, uint8 marks);
    virtual Action* InitializeAction(ActionNode* actionNode);
    virtual bool ListenAndExecute(Action* action, Event event);

    // Queues the first row that stepped back in this pass again, to be asked next; false without one. above: the
    // relevance it has to outrank
    bool QueueHeld(EnginePass& pass, float above = 0.0f);

    Queue queue;
    EnginePace pace;
    std::vector<TriggerNode*> triggers;
    std::vector<Multiplier*> multipliers;
    AiObjectContext* aiObjectContext;
    BotState const state;
    std::map<std::string, Strategy*> strategies;
    float lastRelevance;
    std::string lastAction;
    std::string lastTried;
    // The types of the strategies as of the last Init, set once there: group members on other threads read it
    // (PlayerbotAI::IsTank), also while this bot builds its engine again
    std::atomic<uint32> strategyTypeMask{0};
    std::vector<Strategy*> excludingStrategies;
    uint32 buildCount = 0;
    // FP2 (CF13c, CF13g): per row of the fight source (Steering::FightRow), the permission that last switched it on;
    // its multipliers are asked at every check while the row is on (the action lives in the AI's context)
    std::array<Action*, 4> permitted{};
    // CF.120: per row, the extra role's node ("spec role") whose trigger granted it; null for any other source
    std::array<Trigger*, 4> permittedBy{};
    NamedObjectFactoryList<ActionNode> actionNodeFactories;
    // Logic cost LG12b: kept per build (Reset clears them): node templates by the pushed name's id, the trigger nodes'
    // handler lists (by index in `triggers`) and the strategies' default lists (in the order of `strategies`; a change
    // of the strategies clears them too)
    std::unordered_map<uint32, ActionNode*> nodeTemplates;
    std::vector<std::vector<NextAction>> triggerHandlers;
    std::vector<std::vector<NextAction>> defaultLists;
    bool defaultsKept = false;
    // Logic cost LG14: the walks of `triggers` (Reset clears them) and the triggers fired in a pass (reused)
    TriggerPass::Lists triggerLists;
    TriggerPass::Fired<Trigger*, Event> firedTriggers;
};

#endif
