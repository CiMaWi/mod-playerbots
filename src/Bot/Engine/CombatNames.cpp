/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "CombatNames.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

#include "Action.h"
#include "AiFactory.h"
#include "AiObjectContext.h"
#include "Chat.h"
#include "CombatNamesKnown.inc"
#include "GenericSpellActions.h"
#include "Log.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "SpecTableStrategy.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Strategy.h"
#include "Trigger.h"

namespace CombatNames
{
namespace
{
struct ClassResult
{
    std::atomic<bool> done{false};  // read without the lock by every later bot of the class
    Referrers unresolved;           // from the class's own referrers
    Referrers general;              // from referrers every class shares; the intersection over all classes is `shared`
    uint32 strategies = 0;
    uint32 skipped = 0;    // strategies whose rows are data, and triggers and actions that returned no object
    uint32 nonCombat = 0;  // class strategies with nodes when built for the non-combat engine
};

std::mutex resultMutex;  // guards the results' maps and the once-set below
ClassResult results[MAX_CLASSES];
bool sharedJudged = false;
Referrers sharedResult;
std::unordered_set<std::string> reportedStrategies;

// The strategy that reads its rows from the database (CustomStrategy::InitTriggers queries twice, with an empty
// qualifier); no synchronous database query belongs in the walk. No other strategy is Qualified or reads data
bool IsDataStrategy(std::string const& name) { return name == "custom"; }

// Every spell name of the spell store, lowercased as SpellIdValue does; built once, then only read
std::once_flag spellNamesOnce;
std::unordered_set<std::string> spellNames;        // any spell
std::unordered_set<std::string> activeSpellNames;  // at least one spell of the name is not passive
// The effect numbers of the spells that deal damage on the cast (KC.30), by lowercased name: those in a rank chain
// (SpellMgr::GetSpellRank above 0) and those outside one; chainSpellNames: every name that has a chain
std::unordered_set<std::string> chainSpellNames;
std::unordered_map<std::string, std::vector<std::array<uint32_t, 3>>> chainDamage;
std::unordered_map<std::string, std::vector<std::array<uint32_t, 3>>> looseDamage;

std::string LowerSpellName(std::string_view name)
{
    std::wstring wide;
    std::string lower;
    if (!Utf8toWStr(std::string(name), wide))
        return std::string(name);
    wstrToLower(wide);
    WStrToUtf8(wide, lower);
    return lower;
}

spec::SpellName SpellNamed(std::string_view name)
{
    std::call_once(spellNamesOnce,
                   []()
                   {
                       for (uint32 id = 0; id < sSpellMgr->GetSpellInfoStoreSize(); ++id)
                       {
                           SpellInfo const* const info = sSpellMgr->GetSpellInfo(id);
                           if (!info || !info->SpellName[0] || !*info->SpellName[0])
                               continue;
                           std::string const lower = LowerSpellName(info->SpellName[0]);
                           spellNames.insert(lower);
                           if (!info->IsPassive())
                               activeSpellNames.insert(lower);
                           bool const inChain = sSpellMgr->GetSpellRank(id) > 0;
                           if (inChain)
                               chainSpellNames.insert(lower);
                           std::array<uint32_t, 3> const effects = {info->Effects[0].Effect, info->Effects[1].Effect,
                                                                    info->Effects[2].Effect};
                           if (spec::DealsDamageOnCast(effects))
                               (inChain ? chainDamage : looseDamage)[lower].push_back(effects);
                       }
                   });
    std::string const lower = LowerSpellName(name);
    if (activeSpellNames.count(lower))
        return spec::SpellName::Active;
    return spellNames.count(lower) ? spec::SpellName::Passive : spec::SpellName::Unknown;
}

// Every rank of the spell's chain that deals damage on the cast, or, where no chain holds the name, every spell of the
// name that does (a same-named spell outside a chain, such as a dispel backlash, does not count where a chain exists)
std::vector<std::array<uint32_t, 3>> const& DamageRanks(std::string_view name)
{
    static std::vector<std::array<uint32_t, 3>> const none;
    SpellNamed(name);  // builds the tables once
    std::string const lower = LowerSpellName(name);
    auto const& map = chainSpellNames.count(lower) ? chainDamage : looseDamage;
    auto const found = map.find(lower);
    return found == map.end() ? none : found->second;
}

constexpr float HUNDREDTHS = 100.0f;

// The relevances a strategy's hand-written nodes and default actions push, in hundredths (a table's own row nodes
// excluded)
void HandWritten(std::vector<TriggerNode*>& nodes, std::vector<NextAction> defaults, std::set<uint32_t>& relevances)
{
    for (TriggerNode* node : nodes)
        if (BaseName(node->getName()) != spec::ROW_TRIGGER)
            for (NextAction handler : node->getHandlers())
                relevances.insert(static_cast<uint32_t>(std::lround(handler.getRelevance() * HUNDREDTHS)));
    for (NextAction handler : defaults)
        relevances.insert(static_cast<uint32_t>(std::lround(handler.getRelevance() * HUNDREDTHS)));
}

struct Walker
{
    AiObjectContext* context;
    NodeKeys nodeKeys;
    ClassResult& result;

    bool Has(char const* kind, std::string const& name)
    {
        if (std::string(kind) == "trigger")
            return context->HasTrigger(name);
        if (std::string(kind) == "strategy")
            return context->HasStrategy(name);
        return ResolvesAction(name, nodeKeys, [this](std::string const& action) { return context->HasAction(action); });
    }

    void Note(bool general, char const* kind, std::string const& name, std::string const& referrer)
    {
        if (!Has(kind, name))
            (general ? result.general : result.unresolved).emplace(Entry(kind, name), referrer);
    }

    void Handlers(bool general, std::vector<NextAction> const& handlers, std::string const& referrer)
    {
        for (NextAction handler : handlers)
            Note(general, "action", handler.getName(), referrer);
    }

    void Nodes(bool general, std::vector<TriggerNode*>& nodes, std::string const& referrer)
    {
        for (TriggerNode* node : nodes)
        {
            Note(general, "trigger", node->getName(), referrer);
            Handlers(general, node->getHandlers(), referrer);
            delete node;
        }
        nodes.clear();
    }
};

// What the engine would look up for the class, judged where the referrer speaks: every strategy of the class (not the
// active set: coarse on purpose) with its trigger rows, default actions and action nodes, then every registered
// trigger's handlers and every action's prerequisites, alternatives, continuers and spell. A referrer every class
// shares fills `general`, a class's own `unresolved`. Action names resolve as the engine resolves them (ResolvesAction)
void Collect(Player* bot, PlayerbotAI* botAI, ClassResult& result)
{
    std::unique_ptr<AiObjectContext> context(AiFactory::createAiObjectContext(bot, botAI));
    Walker walker{context.get(), {}, result};

    std::set<std::string> const strategyNames = context->GetSupportedStrategies();
    std::vector<SpecTableStrategy*> tables;  // owned by the context
    std::set<uint32_t> handWritten;

    // First pass: the node factory keys and the names of the nodes they create
    for (std::string const& name : strategyNames)
    {
        Strategy* strategy = IsDataStrategy(name) ? nullptr : context->GetStrategy(name);
        if (!strategy)
            continue;
        for (auto const& factory : strategy->actionNodeFactories.creators)
            if (std::unique_ptr<ActionNode> node{factory.second(botAI)})
                walker.nodeKeys[factory.first].insert(node->getName());
    }

    for (std::string const& name : strategyNames)
    {
        if (IsDataStrategy(name))
        {
            ++result.skipped;
            continue;
        }
        bool const general = context->IsGeneralStrategy(name);
        std::string const referrer = "strategy:" + name;
        Strategy* strategy = context->GetStrategy(name);
        if (!strategy)
        {
            walker.Note(general, "strategy", name, referrer);
            continue;
        }
        ++result.strategies;

        std::vector<TriggerNode*> nodes;
        strategy->InitTriggers(nodes);
        strategy->InitReactionTriggers(nodes);
        SpecTableStrategy* const table = dynamic_cast<SpecTableStrategy*>(strategy);
        if (table)
            tables.push_back(table);
        if (table || !general)
            HandWritten(nodes, strategy->getDefaultActions(), handWritten);
        walker.Nodes(general, nodes, referrer);
        walker.Handlers(general, strategy->getDefaultActions(), referrer);

        // A class's own list may emit only for the non-combat engine, so it is walked a second time built for that one
        if (!table && !general)
        {
            strategy->builtFor = BOT_STATE_NON_COMBAT;
            strategy->InitTriggers(nodes);
            strategy->InitReactionTriggers(nodes);
            strategy->builtFor = BOT_STATE_COMBAT;
            if (!nodes.empty())
                ++result.nonCombat;
            walker.Nodes(false, nodes, referrer);
        }

        for (auto const& factory : strategy->actionNodeFactories.creators)
        {
            std::unique_ptr<ActionNode> node(factory.second(botAI));
            if (!node)
                continue;
            walker.Note(general, "action", node->getName(), referrer);
            walker.Handlers(general, node->ownPrerequisites(), referrer);
            walker.Handlers(general, node->ownAlternatives(), referrer);
            walker.Handlers(general, node->ownContinuers(), referrer);
        }
    }

    // A table is the class's own strategy: its findings stand in the class's section (CF.16)
    spec::RowResolvers resolve;
    resolve.hasTrigger = [&](std::string_view name) { return context->HasTrigger(std::string(name)); };
    resolve.hasStrategy = [&](std::string_view name) { return context->HasStrategy(std::string(name)); };
    resolve.spell = SpellNamed;
    resolve.actionSpell = [&](std::string_view name)
    {
        CastSpellAction* const cast = dynamic_cast<CastSpellAction*>(context->GetAction(std::string(name)));
        return cast ? cast->getSpell() : std::string();
    };
    resolve.inSiblingGroup = [&](std::string_view name)
    { return !context->GetSiblingStrategy(std::string(name)).empty(); };
    resolve.lifeKept = [&](std::string_view name)
    {
        Action* const action = context->GetAction(std::string(name));
        if (dynamic_cast<CastDebuffSpellAction*>(action) != nullptr)
            return true;
        CastSpellAction* const cast = dynamic_cast<CastSpellAction*>(action);
        return cast && !cast->getSpell().empty() && spec::LifeKeptBy(false, DamageRanks(cast->getSpell()));
    };
    resolve.handWritten = handWritten;
    for (SpecTableStrategy* const table : tables)
        for (spec::RowFinding const& finding : spec::RowChecks(table->Table(), resolve))
            result.unresolved.emplace(Entry(std::string(finding.kind), finding.name), "strategy:" + table->getName());

    for (std::string const& name : context->GetSupportedTriggers())
    {
        Trigger* trigger = context->GetTrigger(name);
        if (!trigger)
        {
            ++result.skipped;
            continue;
        }
        walker.Handlers(context->IsGeneralTrigger(name), trigger->getHandlers(), "trigger:" + name);
    }

    for (std::string const& name : context->GetSupportedActions())
    {
        Action* action = context->GetAction(name);
        if (!action)
        {
            ++result.skipped;
            continue;
        }
        bool const general = context->IsGeneralAction(name);
        std::string const referrer = "action:" + name;
        // A spell action whose spell names no spell, or only a passive one, can never cast (CF.179)
        if (CastSpellAction* const cast = dynamic_cast<CastSpellAction*>(action))
            if (std::string const spell = cast->getSpell();
                !spell.empty() && SpellNamed(spell) != spec::SpellName::Active)
                (general ? result.general : result.unresolved).emplace(Entry("action-spell", spell), referrer);
        walker.Handlers(general, action->getPrerequisites(), referrer);
        walker.Handlers(general, action->getAlternatives(), referrer);
        walker.Handlers(general, action->getContinuers(), referrer);
    }
}

// The classes that have no result yet, as " name name"
std::string MissingClasses()
{
    std::string missing;
    for (uint8 classId = 1; classId < MAX_CLASSES; ++classId)
        if (ClassName(classId)[0] && !results[classId].done.load(std::memory_order_acquire))
            missing += std::string(" ") + ClassName(classId);
    return missing;
}

// R3 for one section: unexpected and stale entries against the known file are errors
void ReportAgainstKnown(std::string const& section, Referrers const& found)
{
    Known const known = ParseKnown(COMBAT_NAMES_KNOWN);
    auto const it = known.byClass.find(section);
    std::set<std::string> const none;
    Diff const diff = Compare(Entries(found), it == known.byClass.end() ? none : it->second);
    for (std::string const& entry : diff.unexpected)
        LOG_ERROR("playerbots", "Combat names: {}: {} does not resolve and is not in combat-names-known.txt", section,
                  entry);
    for (std::string const& entry : diff.stale)
        LOG_ERROR("playerbots", "Combat names: {}: {} is in combat-names-known.txt but resolves now", section, entry);
}

std::string Lower(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return std::tolower(c); });
    return text;
}
}  // namespace

void OnEnginesBuilding(Player* bot, PlayerbotAI* botAI)
{
    uint8 const classId = bot->getClass();
    if (classId >= MAX_CLASSES || results[classId].done.load(std::memory_order_acquire))
        return;

    std::lock_guard<std::mutex> lock(resultMutex);
    ClassResult& result = results[classId];
    if (result.done.load(std::memory_order_relaxed))
        return;

    Collect(bot, botAI, result);
    result.done.store(true, std::memory_order_release);
    LOG_INFO("playerbots",
             "Combat names: {}: {} unresolved (playerbots combat names {}); {} strategies, {} skipped; "
             "{} non-combat lists",
             ClassName(classId), result.unresolved.size(), ClassName(classId), result.strategies, result.skipped,
             result.nonCombat);
    ReportAgainstKnown(ClassName(classId), result.unresolved);

    // shared: the names unresolved in every class, judged when the tenth class has its result
    if (sharedJudged || !MissingClasses().empty())
        return;
    std::vector<Referrers const*> sets;
    for (uint8 id = 1; id < MAX_CLASSES; ++id)
        if (ClassName(id)[0])
            sets.push_back(&results[id].general);
    sharedResult = Intersect(sets);
    sharedJudged = true;
    LOG_INFO("playerbots", "Combat names: shared: {} unresolved (playerbots combat names shared)", sharedResult.size());
    ReportAgainstKnown("shared", sharedResult);
}

bool FirstUnknownStrategy(std::string const& name)
{
    std::lock_guard<std::mutex> lock(resultMutex);
    return reportedStrategies.insert(name).second;
}

bool HandleNamesCommand(ChatHandler* handler, char const* args)
{
    std::string const wanted = Lower(args ? args : "");
    uint32 total = 0;
    uint32 sections = 0;
    std::string missing;

    std::lock_guard<std::mutex> lock(resultMutex);
    for (uint8 classId = 1; classId < MAX_CLASSES; ++classId)
    {
        std::string const name = ClassName(classId);
        if (name.empty() || (!wanted.empty() && wanted != name))
            continue;
        if (!results[classId].done.load(std::memory_order_acquire))
        {
            missing += " " + name;
            continue;
        }
        ++sections;
        for (auto const& item : results[classId].unresolved)
        {
            handler->PSendSysMessage("COMBAT names {} {} <- {}", name, item.first, item.second);
            ++total;
        }
    }
    if (wanted.empty() || wanted == "shared")
    {
        if (sharedJudged)
        {
            ++sections;
            for (auto const& item : sharedResult)
            {
                handler->PSendSysMessage("COMBAT names shared {} <- {}", item.first, item.second);
                ++total;
            }
        }
        else
            handler->PSendSysMessage("COMBAT names: shared not judged, classes without a result:{}", MissingClasses());
    }
    handler->PSendSysMessage("COMBAT names: {} unresolved in {} sections", total, sections);
    if (!missing.empty())
        handler->PSendSysMessage("COMBAT names: no result yet (no bot of the class built engines):{}", missing);
    return true;
}
}  // namespace CombatNames
