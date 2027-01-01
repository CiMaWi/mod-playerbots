/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_TRIGGER_H
#define PLAYERBOTS_TRIGGER_H

#include "Action.h"

class PlayerbotAI;
class Unit;

class Trigger : public AiNamedObject
{
public:
    Trigger(
        PlayerbotAI* botAI,
        const std::string name = "trigger",
        int32_t checkInterval = 1
    );

    virtual ~Trigger() {}

    virtual Event Check();
    virtual void ExternalEvent([[maybe_unused]] std::string const param, [[maybe_unused]] Player* owner = nullptr) {}
    virtual void ExternalEvent([[maybe_unused]] WorldPacket& packet, [[maybe_unused]] Player* owner = nullptr) {}
    virtual bool IsActive() { return false; }
    virtual bool IsBuffTrigger() { return false; }
    virtual bool IsDebuffTrigger() { return false; }
    // Once it fired there may be more to do at its next check, which no event tells: the bot looks then (LI27h, LI27k)
    virtual bool ComesAgain() { return IsBuffTrigger() && !IsDebuffTrigger(); }
    // Answers an event the natural reaction times (cure, dispel): asked at once while the answer to an
    // aura is due or a friend has a new one
    virtual bool IsReactionTrigger() { return false; }
    virtual bool IsChatCommand() { return false; }
    virtual std::vector<NextAction> getHandlers() { return {}; }
    void Update() {}
    virtual void Reset() {}
    // Logic cost LG12a, for LG14: true in every class that overrides Reset() (ChatCommandTrigger,
    // WorldPacketTrigger), so a trigger pass can skip the calls that do nothing
    virtual bool OverridesReset() const { return false; }
    virtual Unit* GetTarget();
    virtual Value<Unit*>* GetTargetValue();
    virtual std::string const GetTargetName() { return "self target"; }

    bool needCheck(uint32 now);
    // The ms to the next check needCheck lets through, 0 for every tick
    uint32 CheckLeftMs(uint32 now);
    // The interval needCheck uses now, in ms; 0 = every tick. Changes nothing
    uint32 CheckIntervalMs();
    // LI27h: the bot waits for this trigger's next check (a buff it gave or lost): every look before it names it again,
    // since the buff triggers share one known time (BotEvents::Due::Buff)
    bool nextCheckWanted = false;
    // Holds at single checks only, longer apart than two presses (the pace, PacePass.h: upkeep, no button of the
    // moment)
    virtual bool IsCheckedSeldom() const { return checkInterval >= SELDOM_CHECK_MS; }

    // Logic cost LG12a, for LG12b's kept PerfMonitor row: the row this trigger's check last found and the parent
    // row it was found under (a check under another parent looks its row up again)
    PerformanceData* perfRow = nullptr;
    PerformanceData const* perfRowParent = nullptr;

protected:
    static constexpr int32_t SELDOM_CHECK_MS = 2000;
    int32_t checkInterval;
    uint32_t lastCheckTime;
};

class TriggerNode
{
public:
    TriggerNode(
        std::string const& name,
        std::vector<NextAction> handlers = {}
    ) :
    trigger(nullptr),
    handlers(std::move(handlers)),
    name(name)
    {}

    Trigger* getTrigger() { return trigger; }
    void setTrigger(Trigger* trigger)
    {
        this->trigger = trigger;
        _chatCommand = trigger && trigger->IsChatCommand();
    }

    bool IsChatCommand() const { return _chatCommand; }
    std::string const& getName() { return name; }

    std::vector<NextAction> getHandlers()
    {
        std::vector<NextAction> result = this->handlers;

        if (trigger != nullptr)
        {
            std::vector<NextAction> extra = trigger->getHandlers();
            result.insert(result.end(), extra.begin(), extra.end());
        }

        return result;
    }

    float getFirstRelevance()
    {
        if (this->handlers.size() > 0)
            return this->handlers[0].getRelevance();

        return -1;
    }

private:
    Trigger* trigger;
    std::vector<NextAction> handlers;
    const std::string name;
    bool _chatCommand = false;
};

#endif
