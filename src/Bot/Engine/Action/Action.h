/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ACTION_H
#define PLAYERBOTS_ACTION_H

#include "AiObject.h"
#include "Event.h"
#include "NameIds.h"
#include "ReactionAnswerTypes.h"
#include "Value.h"

class PlayerbotAI;
class Unit;
struct PerformanceData;

class NextAction
{
public:
    // fresh: a push that counts only for the tick it was pushed in (Queue::RemoveExpired): a spec table row's and an
    // RPG status's step
    // row: the spec table row that pushes it (its place in the table), -1 for every other push
    NextAction(std::string const name, float relevance = 0.0f, bool fresh = false, int16 row = -1)
        : relevance(relevance), name(name), fresh(fresh), row(row)  // name after relevance - whipowill
    {
    }

    std::string const& getName() { return name; }
    // Logic cost LG12a: the name's process-wide id (NameIds), looked up at the first call on this copy
    uint32 getId() const
    {
        if (!id)
            id = NameIds::Of(name);
        return id;
    }
    float getRelevance() { return relevance; }
    bool isFresh() const { return fresh; }
    int16 getRow() const { return row; }

    static std::vector<NextAction> merge(std::vector<NextAction> const& what, std::vector<NextAction> const& with)
    {
        std::vector<NextAction> result = {};

        for (NextAction const& action : what)
        {
            result.push_back(action);
        }

        for (NextAction const& action : with)
        {
            result.push_back(action);
        }

        return result;
    };

private:
    float relevance;
    std::string name;
    bool fresh;
    int16 row;
    mutable uint32 id = 0;
};

class Action : public AiNamedObject
{
public:
    enum class ActionThreatType
    {
        None = 0,
        Single = 1,
        Aoe = 2
    };

    Action(PlayerbotAI* botAI, std::string const name = "action")
        : AiNamedObject(botAI, name), verbose(false) {}  // verbose after ainamedobject - whipowill
    virtual ~Action(void) {}

    virtual bool Execute([[maybe_unused]] Event event) { return true; }

    /**
     * @brief First validation check - determines if this action is contextually useful
     *
     * Performs lightweight checks to evaluate whether the action makes sense
     * in the current situation. Called before isPossible() during action selection.
     *
     * @return true if the action is useful, false otherwise
     */
    virtual bool isUseful() { return true; }

    /**
     * @brief Second validation check - determines if this action can be executed
     *
     * Performs hard pre-execution validation against the event and game state.
     * Called after isUseful() passes, before Execute().
     *
     * @return true if the action is possible, false otherwise
     */
    virtual bool isPossible() { return true; }

    virtual std::vector<NextAction> getPrerequisites() { return {}; }
    virtual std::vector<NextAction> getAlternatives() { return {}; }
    virtual std::vector<NextAction> getContinuers() { return {}; }
    virtual ActionThreatType getThreatType() { return ActionThreatType::None; }
    virtual bool isUsefulWithoutControl() { return false; }
    void Update() {}
    void Reset() {}
    virtual Unit* GetTarget();
    virtual Value<Unit*>* GetTargetValue();
    virtual std::string const GetTargetName() { return "self target"; }
    void MakeVerbose() { verbose = true; }
    void setRelevance(uint32 relevance1) { relevance = relevance1; };
    virtual float getRelevance() { return relevance; }

    // Reaction system
    bool IsReaction() const { return reaction; }
    void SetReaction(bool inReaction) { reaction = inReaction; }
    uint32 GetDuration() const { return duration; }
    void ResetDuration() { duration = 0; }
    virtual bool ShouldReactionInterruptCast() const { return false; }
    virtual bool ShouldReactionInterruptMovement() const { return false; }

    // Logic cost LG12a, for LG12b's kept PerfMonitor row: the row this action's start last found and the parent
    // row it was found under (a start under another parent looks its row up again)
    PerformanceData* perfRow = nullptr;
    PerformanceData const* perfRowParent = nullptr;

    // The name the context made the action under, as the table rows and the nodes say it; getName() can be another one
    // ("hamstring" calls itself "hamstring on snare target"). Empty for an action no context made
    std::string registeredName;

    // Skill-reaction VS14: what the action answers, kept by SkillAnswers::Of
    KeptAnswer keptAnswer;

protected:
    void SetDuration(uint32 inDuration) { duration = inDuration; }
    bool verbose;
    float relevance = 0;
    bool reaction = false;
    uint32 duration = 0;
};

class ActionNode
{
public:
    ActionNode(
        std::string name,
        std::vector<NextAction> prerequisites = {},
        std::vector<NextAction> alternatives = {},
        std::vector<NextAction> continuers = {}
    ) :
    name(std::move(name)),
    action(nullptr),
    continuers(continuers),
    alternatives(alternatives),
    prerequisites(prerequisites)
    {}

    virtual ~ActionNode() = default;

    Action* getAction() { return action; }
    void setAction(Action* action) { this->action = action; }
    std::string const& getName() { return name; }
    // Logic cost LG12a: the name's process-wide id (NameIds), looked up at the first call on this node
    uint32 getId() const
    {
        if (!id)
            id = NameIds::Of(name);
        return id;
    }

    // Logic cost LG12a, for LG12b's node templates: a pooled node takes a template's name, id and lists; its action
    // is set per push (InitializeAction)
    void Assign(ActionNode const& from)
    {
        name = from.name;
        id = from.id;
        row = -1;
        keptRow = -1;
        action = nullptr;
        continuers = from.continuers;
        alternatives = from.alternatives;
        prerequisites = from.prerequisites;
    }

    // The spec table row whose push gave the queued action its relevance, and the one of its kept relevance (the
    // queue merges them with the relevances, spec::Merge); -1 for no row. The node carries them from push to press
    int16 row = -1;
    int16 keptRow = -1;

    // The node's own lists, without the action's (the names check reads them with no action set)
    std::vector<NextAction> const& ownContinuers() const { return continuers; }
    std::vector<NextAction> const& ownAlternatives() const { return alternatives; }
    std::vector<NextAction> const& ownPrerequisites() const { return prerequisites; }

    std::vector<NextAction> getContinuers()
    {
        return NextAction::merge(this->continuers, action->getContinuers());
    }
    std::vector<NextAction> getAlternatives()
    {
        return NextAction::merge(this->alternatives, action->getAlternatives());
    }
    std::vector<NextAction> getPrerequisites()
    {
        return NextAction::merge(this->prerequisites, action->getPrerequisites());
    }

private:
    std::string name;
    mutable uint32 id = 0;
    Action* action;
    std::vector<NextAction> continuers;
    std::vector<NextAction> alternatives;
    std::vector<NextAction> prerequisites;
};

class ActionBasket
{
public:
    ActionBasket(ActionNode* action, float relevance, bool skipPrerequisites, Event event, bool fresh = false);

    virtual ~ActionBasket(void) {}

    float getRelevance() { return relevance; }
    ActionNode* getAction() { return action; }
    Event getEvent() { return event; }
    bool isSkipPrerequisites() { return skipPrerequisites; }
    void AmendRelevance(float k) { relevance *= k; }
    void setRelevance(float relevance) { this->relevance = relevance; }
    // The highest relevance a persistent push gave the basket; 0 when only fresh pushes did
    float getKept() const { return kept; }
    void setKept(float kept) { this->kept = kept; }
    bool isExpired(uint32_t msecs);
    // When the basket was made (getMSTime), the start of its expiry
    uint32_t getCreated() const { return created; }
    void setCreated(uint32_t ms) { created = ms; }
    // PacePass::Mark; none after the constructor and Reset
    uint8 getMarks() const { return marks; }
    void setMarks(uint8 value) { marks = value; }
    // Logic cost LG12a, for LG12b's basket pool: sets every field as the constructor does, `created` included
    void Reset(ActionNode* action, float relevance, bool skipPrerequisites, Event const& event, bool fresh = false);

private:
    ActionNode* action;
    float relevance;
    float kept;
    bool skipPrerequisites;
    Event event;
    uint32_t created;
    uint8 marks = 0;
};

#endif
