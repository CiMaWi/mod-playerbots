/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "EncounterGateCheck.h"

#include <algorithm>
#include <cstddef>
#include <map>
#include <memory>
#include <set>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <vector>

#include "Chat.h"
#include "DBCStores.h"
#include "DungeonStrategyContext.h"
#include "EncounterBook.h"
#include "EncounterGate.h"
#include "Engine.h"
#include "InstanceStrategies.h"
#include "Multiplier.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "RaidStrategyContext.h"
#include "Strategy.h"

using namespace EncounterGate;

namespace
{
// A trigger node with its first action: two nodes of a strategy may share the trigger's name
std::string KeyOf(TriggerNode* node)
{
    std::vector<NextAction> const actions = node->getHandlers();
    return node->getName() + " -> " + (actions.empty() ? "" : NextAction(actions.front()).getName());
}

struct Rule
{
    std::string Name;  // the table's
    std::string Key;   // tells it from the strategy's other rules
};

struct Installed
{
    std::vector<Rule> Triggers;
    std::vector<Rule> Multipliers;
    std::set<std::string> Exclusions;

    std::multiset<std::string> Keys() const
    {
        std::multiset<std::string> keys;
        for (Rule const& rule : Triggers)
            keys.insert("trigger " + rule.Key);
        for (Rule const& rule : Multipliers)
            keys.insert("multiplier " + rule.Key);
        for (std::string const& name : Exclusions)
            keys.insert("exclusion " + name);
        return keys;
    }

    std::string Counts() const
    {
        return Acore::StringFormat("{}/{}/{}", Triggers.size(), Multipliers.size(), Exclusions.size());
    }
};

// What Engine::Init takes from the strategy behind this gate
Installed Build(Strategy& strategy, Gate const& gate)
{
    std::vector<TriggerNode*> triggers;
    std::vector<Multiplier*> multipliers;
    strategy.builtFor = BOT_STATE_COMBAT;
    strategy.InitMultipliers(multipliers);
    strategy.InitTriggers(triggers);
    DropHeld(multipliers, 0, Kind::Multiplier, gate);
    DropHeld(triggers, 0, Kind::Trigger, gate);

    Installed installed;
    for (TriggerNode* node : triggers)
    {
        installed.Triggers.push_back({node->getName(), KeyOf(node)});
        delete node;
    }
    for (Multiplier* multiplier : multipliers)
    {
        installed.Multipliers.push_back({multiplier->getName(), multiplier->getName()});
        delete multiplier;
    }
    if (strategy.HasTargetExclusions())
    {
        for (Row const& row : gate.Rows)
            if (row.What == Kind::Exclusion && gate.Installs(Kind::Exclusion, row.Name))
                installed.Exclusions.emplace(row.Name);
        if (gate.Rows.empty() && gate.InstallsAny(Kind::Exclusion))
            installed.Exclusions.emplace("all");
    }
    return installed;
}

bool IsRowOf(Table table, Kind what, std::string_view name, uint32 encounter)
{
    return std::any_of(table.begin(), table.end(), [&](Row const& row)
                       { return row.What == what && row.Name == name && row.Encounter == encounter; });
}

// The part of `all` that the table gives to one encounter or to GENERAL
Installed PartOf(Installed const& all, Table table, uint32 encounter)
{
    Installed part;
    for (Rule const& rule : all.Triggers)
        if (IsRowOf(table, Kind::Trigger, rule.Name, encounter))
            part.Triggers.push_back(rule);
    for (Rule const& rule : all.Multipliers)
        if (IsRowOf(table, Kind::Multiplier, rule.Name, encounter))
            part.Multipliers.push_back(rule);
    for (std::string const& name : all.Exclusions)
        if (IsRowOf(table, Kind::Exclusion, name, encounter))
            part.Exclusions.insert(name);
    return part;
}

void PrintRules(ChatHandler* handler, Installed const& all, Table table)
{
    auto const print = [&](Kind what, char const* kind, std::string_view name, std::string_view key)
    {
        std::string encounters;
        for (Row const& row : table)
            if (row.What == what && row.Name == name)
                encounters +=
                    row.Encounter == EncounterGate::GENERAL ? " general" : " " + std::to_string(row.Encounter);
        handler->PSendSysMessage("GATE rule {} '{}'{}", kind, key, encounters.empty() ? " whole instance" : encounters);
    };
    for (Rule const& rule : all.Triggers)
        print(Kind::Trigger, "trigger", rule.Name, rule.Key);
    for (Rule const& rule : all.Multipliers)
        print(Kind::Multiplier, "multiplier", rule.Name, rule.Key);
    for (std::string const& name : all.Exclusions)
        print(Kind::Exclusion, "exclusion", name, name);
}

// One strategy's line; whether it is right
bool CheckStrategy(ChatHandler* handler, std::string const& name, Strategy& strategy, bool rules)
{
    Table const table = strategy.GetEncounterTable();
    std::optional<uint32> const map = InstanceStrategies::MapOf(name);
    EncounterBook::View const nothing;
    EncounterBook::View const everything{.All = true};
    Installed const all = Build(strategy, {table, true, everything});
    Installed const none = Build(strategy, {table, false, nothing});
    Installed const whole = Build(strategy, {{}, true, nothing});
    Installed const general = PartOf(all, table, EncounterGate::GENERAL);

    std::vector<std::string> faults;
    if (!map)
        faults.push_back("no map gives it");
    if (all.Triggers.size() != whole.Triggers.size() || all.Multipliers.size() != whole.Multipliers.size())
        faults.push_back("everything opened leaves a rule out");
    if (none.Keys() != general.Keys())
        faults.push_back("nothing opened installs other than the general rules");

    std::set<uint32> encounters;
    for (Row const& row : table)
        if (row.Encounter != EncounterGate::GENERAL)
            encounters.insert(row.Encounter);
    for (uint32 const encounter : encounters)
    {
        DungeonEncounterEntry const* entry = sDungeonEncounterStore.LookupEntry(encounter);
        if (!entry || !map || entry->mapId != *map)
            faults.push_back(Acore::StringFormat("encounter {} is not of its map", encounter));

        EncounterBook::View const one{.Opened = {encounter}};
        std::multiset<std::string> expected = general.Keys();
        expected.merge(PartOf(all, table, encounter).Keys());
        if (Build(strategy, {table, false, one}).Keys() != expected)
            faults.push_back(Acore::StringFormat("encounter {} opens other than its rules", encounter));
    }

    std::string wrong;
    for (std::string const& fault : faults)
        wrong += (wrong.empty() ? "" : "; ") + fault;
    handler->PSendSysMessage("GATE {} map {} table {} everything {} nothing {} encounters {} {}", name, map.value_or(0),
                             table.empty() ? "no" : "yes", all.Counts(), none.Counts(), encounters.size(),
                             faults.empty() ? "ok" : "FAIL: " + wrong);
    if (rules)
        PrintRules(handler, all, table);
    return faults.empty();
}

PlayerbotAI* AnyBot()
{
    std::shared_lock<std::shared_mutex> lock(*HashMapHolder<Player>::GetLock());
    for (auto const& [guid, player] : ObjectAccessor::GetPlayers())
        if (PlayerbotAI* botAI = GET_PLAYERBOT_AI(player))
            return botAI;
    return nullptr;
}
}  // namespace

bool EncounterGateCheck::HandleCheckCommand(ChatHandler* handler, char const* args)
{
    PlayerbotAI* botAI = AnyBot();
    if (!botAI)
    {
        handler->PSendSysMessage("GATE refused: no bot is online");
        return true;
    }

    std::string const asked = args ? args : "";
    // Contexts of this call: the bot's own strategy objects stay as they are
    DungeonStrategyContext dungeons;
    RaidStrategyContext raids;
    std::set<std::string> names = dungeons.supports();
    names.merge(raids.supports());
    for (InstanceStrategies::Entry const& entry : InstanceStrategies::ENTRIES)
        names.emplace(entry.Name);
    if (!asked.empty() && !names.contains(asked))
    {
        handler->PSendSysMessage("GATE refused: no instance strategy '{}'", asked);
        return true;
    }

    uint32 checked = 0;
    uint32 failed = 0;
    for (std::string const& name : names)
    {
        if (!asked.empty() && name != asked)
            continue;
        ++checked;
        Strategy* strategy = dungeons.create(name, botAI);
        if (!strategy)
            strategy = raids.create(name, botAI);
        if (!strategy)
        {
            handler->PSendSysMessage("GATE {} FAIL: a map gives it, nothing registers it", name);
            ++failed;
        }
        else if (!CheckStrategy(handler, name, *strategy, !asked.empty()))
            ++failed;
    }
    handler->PSendSysMessage("GATE checked {} failed {} (triggers/multipliers/exclusions)", checked, failed);
    return true;
}

bool EncounterGateCheck::HandleBotCommand(ChatHandler* handler, char const* args)
{
    Player* bot = ObjectAccessor::FindPlayerByName(args ? args : "");
    PlayerbotAI* botAI = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
    if (!botAI || !bot->FindMap())
    {
        handler->PSendSysMessage("KNOWS refused: no bot '{}' in the world", args ? args : "");
        return true;
    }

    EncounterBook::View const& view = botAI->GetEncounterKnowledge();
    uint32 opened = 0;
    for (uint32 const encounter : view.Opened)
        if (DungeonEncounterEntry const* entry = sDungeonEncounterStore.LookupEntry(encounter))
            opened += entry->mapId == bot->GetMapId() ? 1 : 0;

    std::string const name(InstanceStrategies::NameOf(bot->GetMapId()));
    Strategy* strategy = name.empty() ? nullptr : botAI->GetAiObjectContext()->GetStrategy(name);
    std::string held = "none";
    if (strategy)
    {
        Installed const all = Build(*strategy, {{}, true, view});
        for (BotState const state : {BOT_STATE_COMBAT, BOT_STATE_NON_COMBAT})
        {
            std::set<std::string> triggers;
            std::set<std::string> multipliers;
            Engine const* engine = botAI->GetEngine(state);
            for (TriggerNode* node : engine->GetTriggers())
                triggers.insert(KeyOf(node));
            for (Multiplier* multiplier : engine->GetMultipliers())
                multipliers.insert(multiplier->getName());
            auto const count = [](std::vector<Rule> const& rules, std::set<std::string> const& in)
            {
                return std::count_if(rules.begin(), rules.end(),
                                     [&](Rule const& rule) { return in.contains(rule.Key); });
            };
            std::vector<Strategy*> const& excluding = engine->GetExcludingStrategies();
            held = (state == BOT_STATE_COMBAT ? "" : held + " ") +
                   Acore::StringFormat("{} {}/{} of {}/{}", state == BOT_STATE_COMBAT ? "combat" : "other",
                                       count(all.Triggers, triggers), count(all.Multipliers, multipliers),
                                       all.Triggers.size(), all.Multipliers.size());
            if (state == BOT_STATE_COMBAT)
                held += std::find(excluding.begin(), excluding.end(), strategy) != excluding.end() ? " excludes" : "";
        }
    }
    handler->PSendSysMessage("KNOWS {} map {} instance {} {} strategy {} {} builds {}", bot->GetName(), bot->GetMapId(),
                             bot->GetInstanceId(), view.All ? "all" : Acore::StringFormat("opened {}", opened),
                             name.empty() ? "none" : name, held, botAI->GetEngine(BOT_STATE_COMBAT)->GetBuildCount());
    return true;
}
