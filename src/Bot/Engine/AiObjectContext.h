/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_AIOBJECTCONTEXT_H
#define PLAYERBOTS_AIOBJECTCONTEXT_H

#include "Common.h"
#include "DynamicObject.h"
#include "NamedObjectContext.h"
#include "PlayerbotAIAware.h"
#include "Strategy.h"
#include "Trigger.h"
#include "Value.h"
#include <sstream>
#include <string>

class PlayerbotAI;

typedef Strategy* (*StrategyCreator)(PlayerbotAI* botAI);
typedef Action* (*ActionCreator)(PlayerbotAI* botAI);
typedef Trigger* (*TriggerCreator)(PlayerbotAI* botAI);
typedef UntypedValue* (*ValueCreator)(PlayerbotAI* botAI);

// Logic cost LG15: a value name read by a literal at a call site (AI_VALUE and its kin, Playerbots.h). Made at the
// site's first read, never at static initialization; it holds only the name and the name's slot index (dense, shared
// by every site of the name, never reused), never an object, so one handle serves every bot and thread
class ValueHandle
{
public:
    explicit ValueHandle(char const* name);

    std::string const name;
    uint32 const index;
};

// A context's slot of a handle's index: the created value of the name (null until a read finds one; the context's
// created values live as long as the context and are never replaced) and its last Value<T> cast
struct ValueSlot
{
    UntypedValue* value = nullptr;
    void const* type = nullptr;  // &valueSlotType<T> of the cast below
    void* typed = nullptr;       // dynamic_cast<Value<T>*>(value)
};

template <class T>
inline constexpr char valueSlotType = 0;

class AiObjectContext : public PlayerbotAIAware
{
public:
    static BoolCalculatedValue* custom_glyphs(PlayerbotAI* botAI); // Added for cutom glyphs
    AiObjectContext(PlayerbotAI* botAI,
                    SharedNamedObjectContextList<Strategy>& sharedStrategyContext = sharedStrategyContexts,
                    SharedNamedObjectContextList<Action>& sharedActionContext = sharedActionContexts,
                    SharedNamedObjectContextList<Trigger>& sharedTriggerContext = sharedTriggerContexts,
                    SharedNamedObjectContextList<UntypedValue>& sharedValueContext = sharedValueContexts);
    virtual ~AiObjectContext() {}

    virtual Strategy* GetStrategy(std::string const& name);
    virtual std::set<std::string> GetSiblingStrategy(std::string const& name);
    virtual Trigger* GetTrigger(std::string const& name);
    virtual Action* GetAction(std::string const& name);
    virtual UntypedValue* GetUntypedValue(std::string const& name);

    template <class T>
    Value<T>* GetValue(std::string const& name)
    {
        return dynamic_cast<Value<T>*>(GetUntypedValue(name));
    }

    template <class T>
    Value<T>* GetValue(std::string const& name, std::string const& param)
    {
        return GetValue<T>((std::string(name) + "::" + param));
    }

    template <class T>
    Value<T>* GetValue(std::string const& name, int32 param)
    {
        return GetValue<T>(name, std::to_string(param));
    }

    // Logic cost LG15: a read by handle counts as GetUntypedValue does and gives the same object; the slot keeps the
    // created value, and the Value<T> cast runs once per slot and type (a type mismatch stays nullptr, as by name)
    template <class T>
    Value<T>* ById(ValueHandle const& handle)
    {
        bool shadowed = false;
        ValueSlot* const slot = SlotOf(handle, shadowed);
        if (!slot)
            return nullptr;

        if (slot->type != &valueSlotType<T>)
        {
            slot->typed = dynamic_cast<Value<T>*>(slot->value);
            slot->type = &valueSlotType<T>;
        }

        Value<T>* const typed = static_cast<Value<T>*>(slot->typed);
        if (shadowed && typed != dynamic_cast<Value<T>*>(slot->value))
            NoteHandleDiffers(handle, "cast", typed, dynamic_cast<Value<T>*>(slot->value));

        return typed;
    }

    std::set<std::string> GetValues();
    std::set<std::string> GetSupportedStrategies();
    std::set<std::string> GetSupportedActions();
    std::set<std::string> GetSupportedTriggers();

    // Whether the name (a "::qualifier" is dropped) is registered; engine-build time, one hash lookup each
    bool HasStrategy(std::string const& name) const;
    bool HasTrigger(std::string const& name) const;
    bool HasAction(std::string const& name) const;

    // Whether the name is the creator every class shares (the class list holds the same creator as the base list) or
    // a class's own (an override or an addition); the name check judges a name where its referrer speaks
    bool IsGeneralStrategy(std::string const& name) const;
    bool IsGeneralTrigger(std::string const& name) const;
    bool IsGeneralAction(std::string const& name) const;
    std::string const FormatValues();

    std::vector<std::string> Save();
    void Load(std::vector<std::string> data);

    PerformanceStack performanceStack;

    // Chat command triggers that are set and not yet reset; only this bot's own update changes it.
    void NotePendingChatCommand() { ++_pendingChatCommands; }
    void ClearPendingChatCommand() { --_pendingChatCommands; }
    bool HasPendingChatCommands() const { return _pendingChatCommands > 0; }

    static void BuildAllSharedContexts();

    static void BuildSharedContexts();
    static void BuildSharedStrategyContexts(SharedNamedObjectContextList<Strategy>& strategyContexts);
    static void BuildSharedActionContexts(SharedNamedObjectContextList<Action>& actionContexts);
    static void BuildSharedTriggerContexts(SharedNamedObjectContextList<Trigger>& triggerContexts);
    static void BuildSharedValueContexts(SharedNamedObjectContextList<UntypedValue>& valueContexts);

protected:
    NamedObjectContextList<Strategy> strategyContexts;
    NamedObjectContextList<Action> actionContexts;
    NamedObjectContextList<Trigger> triggerContexts;
    NamedObjectContextList<UntypedValue> valueContexts;

private:
    // Counts the read; the handle's slot with its created value, or nullptr when the name has none (an unknown name:
    // read by name at every read, which leaves its null entry in `created` as before). `shadowed`: under the test
    // constraint value_shadow a slot read was compared with the read by name (a difference writes its line)
    ValueSlot* SlotOf(ValueHandle const& handle, bool& shadowed);
    // value_shadow: `[Route] <bot> [ValueShadow] handle differs: <name> <where> handle <..> name <..>`
    void NoteHandleDiffers(ValueHandle const& handle, char const* where, void const* kept, void const* byName);

    uint32 _pendingChatCommands = 0;
    // Logic cost LG15 (reserved by LG12a): the slots of the handles' indexes, grown at a handle's first read here
    std::vector<ValueSlot> valueById;

    static SharedNamedObjectContextList<Strategy> sharedStrategyContexts;
    static SharedNamedObjectContextList<Action> sharedActionContexts;
    static SharedNamedObjectContextList<Trigger> sharedTriggerContexts;
    static SharedNamedObjectContextList<UntypedValue> sharedValueContexts;
};

#endif
