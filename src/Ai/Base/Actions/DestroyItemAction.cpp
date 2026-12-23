/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "DestroyItemAction.h"

#include "Event.h"
#include "EventLog.h"
#include "Playerbots.h"

bool DestroyItemAction::Execute(Event event)
{
    std::string const text = event.getParam();
    ItemIds ids = chat->parseItems(text);

    for (ItemIds::iterator i = ids.begin(); i != ids.end(); i++)
    {
        FindItemByIdVisitor visitor(*i);
        DestroyItem(&visitor);
    }

    return true;
}

void DestroyItemAction::DestroyItem(FindItemVisitor* visitor)
{
    IterateItems(visitor);
    std::vector<Item*> items = visitor->GetResult();
    for (Item* item : items)
        DestroyOne(item);
}

bool DestroyItemAction::DestroyOne(Item* item)
{
    std::ostringstream out;
    out << chat->FormatItem(item->GetTemplate()) << " destroyed";
    botAI->TellMaster(out);

    EventLog::Emit(bot, EventLog::EventType::ItemOut, "destroyed", item->GetEntry(), item->GetCount());
    bot->DestroyItem(item->GetBagSlot(), item->GetSlot(), true);
    return true;
}
