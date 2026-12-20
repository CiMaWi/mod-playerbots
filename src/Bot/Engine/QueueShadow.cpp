/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "QueueShadow.h"

#include <algorithm>
#include <cstring>
#include <iomanip>
#include <sstream>

#include "Log.h"
#include "Playerbots.h"
#include "Queue.h"
#include "SpecTable.h"
#include "TestConstraints.h"
#include "Timer.h"

namespace
{
// The model's push runs a moment after the real one in the same step, so a basket both add has a later age stamp in
// the model; a stamp more than this far apart is a basket the real push did not stamp anew
constexpr uint32 CREATED_SLACK_MS = 50;

// Event's getters are not const: both are copies
bool SameEvent(Event a, Event b)
{
    if (a.GetSource() != b.GetSource() || a.getParam() != b.getParam() || a.getOwner() != b.getOwner())
        return false;

    WorldPacket& packetA = a.getPacket();
    WorldPacket& packetB = b.getPacket();
    if (packetA.GetOpcode() != packetB.GetOpcode() || packetA.size() != packetB.size())
        return false;

    return packetA.size() == 0 || std::memcmp(packetA.contents(), packetB.contents(), packetA.size()) == 0;
}

bool SameList(std::vector<NextAction> const& a, std::vector<NextAction> const& b)
{
    if (a.size() != b.size())
        return false;

    for (std::size_t i = 0; i < a.size(); ++i)
    {
        NextAction x = a[i];
        NextAction y = b[i];
        if (x.getName() != y.getName() || x.getRelevance() != y.getRelevance() || x.isFresh() != y.isFresh())
            return false;
    }

    return true;
}

std::vector<NextAction> const& NoActions()
{
    static std::vector<NextAction> const none;
    return none;
}
}  // namespace

QueueShadow::QueueShadow(PlayerbotAI* botAI, Queue const& queue, NamedObjectFactoryList<ActionNode>& nodes)
    : botAI(botAI), nodes(nodes), on(botAI && TestConstraints::QueueShadow(botAI->testConstraints))
{
    if (!on)
        return;

    for (ActionBasket* basket : queue.Baskets())
        model.push_back(EntryOf(basket));
}

void QueueShadow::Push(std::vector<NextAction> const& actions, float forceRelevance, bool skipPrerequisites,
                       Event const& event)
{
    if (!on)
        return;

    uint32 const now = getMSTime();
    for (NextAction nextAction : actions)
    {
        // The old path queued the factory's node, whose name is the creator's (a plain node of the name without one)
        std::string name = nextAction.getName();
        if (ActionNode* node = nodes.GetContextObject(nextAction.getName(), botAI))
        {
            name = node->getName();
            delete node;
        }

        float k = nextAction.getRelevance();
        if (forceRelevance > 0.0f)
            k = forceRelevance;

        if (k <= 0)
            continue;

        // ActionBasket's constructor: a fresh push keeps nothing
        spec::BasketRelevance const push = spec::PushOf(k, forceRelevance <= 0.0f && nextAction.isFresh());
        auto const existing =
            std::find_if(model.begin(), model.end(), [&name](Entry const& entry) { return entry.name == name; });
        if (existing != model.end())
        {
            spec::BasketRelevance merged{existing->relevance, existing->kept};
            spec::Merge(merged, push);
            existing->relevance = merged.relevance;
            existing->kept = merged.kept;
            continue;
        }

        Entry entry;
        entry.name = name;
        entry.relevance = push.relevance;
        entry.kept = push.kept;
        entry.skip = skipPrerequisites;
        entry.event = event;
        entry.created = now;
        entry.pushed = true;
        model.push_back(entry);
    }
}

void QueueShadow::End(Queue const& queue, char const* where)
{
    if (!on)
        return;

    std::vector<Entry> real;
    for (ActionBasket* basket : queue.Baskets())
        real.push_back(EntryOf(basket));

    bool same = real.size() == model.size();
    for (std::size_t i = 0; same && i < real.size(); ++i)
        same = Same(real[i], model[i]);

    std::string const nodeLines = NodeDifferences(queue);
    if (same && nodeLines.empty())
        return;

    Player* bot = botAI->GetBot();
    LOG_INFO("playerbots", "[Route] {} [QueueShadow] differs: {} real [{}] legacy [{}]{}", bot ? bot->GetName() : "?",
             where, Describe(real), Describe(model), nodeLines);
}

QueueShadow::Entry QueueShadow::EntryOf(ActionBasket* basket)
{
    Entry entry;
    entry.name = basket->getAction()->getName();
    entry.relevance = basket->getRelevance();
    entry.kept = basket->getKept();
    entry.skip = basket->isSkipPrerequisites();
    entry.event = basket->getEvent();
    entry.created = basket->getCreated();
    return entry;
}

bool QueueShadow::Same(Entry const& real, Entry const& model)
{
    if (real.name != model.name || real.relevance != model.relevance || real.kept != model.kept ||
        real.skip != model.skip || !SameEvent(real.event, model.event))
        return false;

    if (!model.pushed)
        return real.created == model.created;

    return getMSTimeDiff(real.created, model.created) <= CREATED_SLACK_MS;
}

std::string QueueShadow::Describe(std::vector<Entry> const& entries)
{
    std::ostringstream out;
    out << std::setprecision(9);
    for (std::size_t i = 0; i < entries.size(); ++i)
    {
        Entry const& entry = entries[i];
        Event event = entry.event;
        out << (i ? ", " : "") << entry.name << ' ' << entry.relevance << '/' << entry.kept << (entry.skip ? " again" : "")
            << " @" << entry.created;
        if (!!event)
            out << " (" << event.GetSource() << ')';
    }
    return out.str();
}

std::string QueueShadow::NodeDifferences(Queue const& queue)
{
    std::string differences;
    for (ActionBasket* basket : queue.Baskets())
    {
        ActionNode* node = basket->getAction();
        ActionNode* fresh = nodes.GetContextObject(node->getName(), botAI);
        bool const same = SameList(node->ownPrerequisites(), fresh ? fresh->ownPrerequisites() : NoActions()) &&
                          SameList(node->ownAlternatives(), fresh ? fresh->ownAlternatives() : NoActions()) &&
                          SameList(node->ownContinuers(), fresh ? fresh->ownContinuers() : NoActions());
        delete fresh;
        if (!same)
            differences += " node " + node->getName() + " lists differ from a fresh node's;";
    }
    return differences;
}
