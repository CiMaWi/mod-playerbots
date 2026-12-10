/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_SHAREDVALUECONTEXT_H
#define PLAYERBOTS_SHAREDVALUECONTEXT_H

#include <mutex>

#include "LootValues.h"
#include "NamedObjectContext.h"
#include "PlayerbotAI.h"
#include "PvpValues.h"
#include "QuestValues.h"
#include "ReachCounter.h"

class SharedValueContext : public NamedObjectContext<UntypedValue>
{
public:
    static SharedValueContext& instance()
    {
        static SharedValueContext instance;

        return instance;
    }

    // Bots ask from their updates on any map or chunk. A value is made, calculated once (SingleCalculatedValue) and
    // kept in created under the lock before any thread can find it, so a value found here is complete and only read
    // afterwards. The calculation reads static data only and takes no other lock, but it may ask for another shared
    // value on the same thread (entry quest relation asks item drop list, which asks drop map): a recursive lock.
    // The factory makes the value without keeping it (a context list would delete the value, and this context with
    // it, when it goes out of scope)
    template <class T>
    Value<T>* getGlobalValue(std::string const name)
    {
        std::lock_guard<std::recursive_mutex> const guard(_lock);
        auto const found = created.find(name);
        if (found != created.end())
            return dynamic_cast<Value<T>*>(found->second);

        ReachCounter::BotSharedWrite(ReachCounter::BotSharedContext);
        PlayerbotAI* botAI = new PlayerbotAI();
        UntypedValue* value = NamedObjectFactory<UntypedValue>::create(name, botAI);
        Value<T>* typed = dynamic_cast<Value<T>*>(value);
        if (typed)
            typed->Get();

        delete botAI;
        if (value)
            created[name] = value;

        return typed;
    }

    template <class T>
    Value<T>* getGlobalValue(std::string const name, std::string const param)
    {
        return getGlobalValue<T>((std::string(name) + "::" + param));
    }

    template <class T>
    Value<T>* getGlobalValue(std::string const name, uint32 param)
    {
        std::ostringstream out;
        out << param;
        return getGlobalValue<T>(name, out.str());
    }

private:
    SharedValueContext() : NamedObjectContext(true)
    {
        creators["bg masters"] = &SharedValueContext::bg_masters;
        creators["drop map"] = &SharedValueContext::drop_map;
        creators["item drop list"] = &SharedValueContext::item_drop_list;
        creators["entry loot list"] = &SharedValueContext::entry_loot_list;

        creators["entry quest relation"] = &SharedValueContext::entry_quest_relation;
        creators["quest guidp map"] = &SharedValueContext::quest_guidp_map;
    }
    ~SharedValueContext() = default;

    SharedValueContext(SharedValueContext const&) = delete;
    SharedValueContext& operator=(SharedValueContext const&) = delete;

    SharedValueContext(SharedValueContext&&) = delete;
    SharedValueContext& operator=(SharedValueContext&&) = delete;

    static UntypedValue* bg_masters(PlayerbotAI* botAI) { return new BgMastersValue(botAI); }
    static UntypedValue* drop_map(PlayerbotAI* botAI) { return new DropMapValue(botAI); }
    static UntypedValue* item_drop_list(PlayerbotAI* botAI) { return new ItemDropListValue(botAI); }
    static UntypedValue* entry_loot_list(PlayerbotAI* botAI) { return new EntryLootListValue(botAI); }

    static UntypedValue* entry_quest_relation(PlayerbotAI* botAI) { return new EntryQuestRelationMapValue(botAI); }
    static UntypedValue* quest_guidp_map(PlayerbotAI* botAI) { return new QuestGuidpMapValue(botAI); }

    std::recursive_mutex _lock;  // a leaf: guards created and each value's one calculation (getGlobalValue)
};

#define sSharedValueContext SharedValueContext::instance()

#endif
