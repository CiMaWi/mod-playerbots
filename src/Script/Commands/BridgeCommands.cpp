/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <list>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "BridgeAbilities.h"
#include "BridgeBotFacts.h"
#include "BridgeBotState.h"
#include "BridgeBotTraits.h"
#include "CellImpl.h"
#include "Chat.h"
#include "ChatCommandTags.h"
#include "CommandShared.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "ObjectMgr.h"
#include "PlannerCommands.h"
#include "PlayerbotAI.h"
#include "ScriptMgr.h"
#include "StringConvert.h"
#include "ThreadCheck.h"
#include "Tokenize.h"
#include "WorldSession.h"

using namespace Acore::ChatCommands;

class playerbots_bridge_commandscript : public CommandScript
{
public:
    playerbots_bridge_commandscript() : CommandScript("playerbots_bridge_commandscript") {}

    ChatCommandTable GetCommands() const override
    {
        // Living conversation LC8: what the conversation bridge reads of a bot (LC9 adds facts; learnflight is the
        // record test's fixture, LC6; LC18g's sides: every town's and service NPC's side, Planner::HandleSidesCommand)
        static ChatCommandTable playerbotsBridgeCommandTable = {
            {"state", HandleBridgeStateCommand, SEC_GAMEMASTER, Console::Yes},
            {"check", HandleBridgeCheckCommand, SEC_GAMEMASTER, Console::Yes},
            {"facts", HandleBridgeFactsCommand, SEC_GAMEMASTER, Console::Yes},
            {"traits", HandleBridgeTraitsCommand, SEC_GAMEMASTER, Console::Yes},
            {"learnflight", HandleBridgeLearnFlightCommand, SEC_GAMEMASTER, Console::Yes},
            {"sides", Planner::HandleSidesCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsCommandTable = {
            {"bridge", playerbotsBridgeCommandTable},
        };

        static ChatCommandTable commandTable = {
            {"playerbots", playerbotsCommandTable},
        };

        return commandTable;
    }

    // Professions WR18: one topic's entries of `bridge state <bot> <topic> [argument]` (the selftests word them; this
    // shows them live)
    static bool PrintBridgeTopic(ChatHandler* handler, PlayerIdentifier const& target, std::string_view text)
    {
        std::size_t const space = text.find(' ');
        std::string_view const name = text.substr(0, space);
        std::string const argument(space == std::string_view::npos ? std::string_view() : text.substr(space + 1));
        PlayerbotBridge::TopicRow const* row = PlayerbotBridge::FindTopic(name);
        if (!row)
        {
            handler->SendErrorMessage("{}: no topic {}", target.GetName(), name);
            return false;
        }

        std::vector<PlayerbotBridge::BotStateItem> items;
        if (!PlayerbotBridge::ReadBotStateTopic(target.GetGUID(), row->Topic, argument, items))
        {
            handler->SendErrorMessage("{}: no state (only the console reads it, for a bot in the world)",
                                      target.GetName());
            return false;
        }

        handler->PSendSysMessage("Bridge topic {} of {}: {} entries", row->Name, target.GetName(), items.size());
        for (std::size_t index = 0; index < items.size(); ++index)
        {
            PlayerbotBridge::BotStateItem const& item = items[index];
            handler->PSendSysMessage("TOPIC {} {} code {} word {} name {} value {} extra {} text {}", target.GetName(),
                                     index + 1, static_cast<uint32>(item.code), item.word, item.name, item.value,
                                     item.extra, item.text);
        }
        return true;
    }

    // LC8: the bot's state facts as the conversation bridge reads them (lab tests; the wire carries `around` from
    // LC10): "AROUND <bot> <n> <kind> <detail> x<count> <name>" per entry ("AROUNDKEY <bot> <n> <key> <value>" per
    // open text key, LC18d), then "SERVANT <bot> <name|none>" and
    // "MOUNT <bot> <name|none>", then "DEED <bot> <sentence>" per recent deed (LC7), then "STATEKEY <bot> <key>
    // <value>" per open state key (groups-2 GR20: purpose, aim, wish, wish_state). Console: ReadBotState reads only on
    // the world thread, which a game client's command is not on. With a topic word (the ability table's name, then its
    // argument if it takes one; professions WR18): that topic's entries as the wire gets them, "TOPIC <bot> <n> code
    // <code> word <word> name <name> value <value> extra <extra> text <text>" per entry.
    static bool HandleBridgeStateCommand(ChatHandler* handler, PlayerIdentifier target, Tail topic)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;

        if (!topic.empty())
            return PrintBridgeTopic(handler, target, topic);

        PlayerbotBridge::BotStateFacts facts;
        if (!PlayerbotBridge::ReadBotState(target.GetGUID(), ObjectGuid::Empty, facts))
        {
            handler->SendErrorMessage("{}: no state (only the console reads it, for a bot in the world)",
                                      target.GetName());
            return false;
        }

        handler->PSendSysMessage("Bridge state of {}: {} around", target.GetName(), facts.around.size());
        for (std::size_t index = 0; index < facts.around.size(); ++index)
        {
            PlayerbotBridge::AroundEntry const& entry = facts.around[index];
            handler->PSendSysMessage("AROUND {} {} {} {} x{} {}", target.GetName(), index + 1,
                                     PlayerbotBridge::AroundKindWord(entry.Kind), entry.Detail, entry.Count,
                                     entry.Name);
            for (PlayerbotBridge::StateKey const& key : entry.open)
                if (std::string const* word = std::get_if<std::string>(&key.value))
                    handler->PSendSysMessage("AROUNDKEY {} {} {} {}", target.GetName(), index + 1, key.key, *word);
        }
        handler->PSendSysMessage("SERVANT {} {}", target.GetName(),
                                 facts.servantName.empty() ? "none" : facts.servantName);
        handler->PSendSysMessage("MOUNT {} {}", target.GetName(), facts.mountName.empty() ? "none" : facts.mountName);
        for (std::string const& deed : facts.deeds)
            handler->PSendSysMessage("DEED {} {}", target.GetName(), deed);
        for (PlayerbotBridge::StateKey const& key : facts.open)
            handler->PSendSysMessage("STATEKEY {} {} {}", target.GetName(), key.key, StateKeyText(key));
        return true;
    }

    static std::string StateKeyText(PlayerbotBridge::StateKey const& key)
    {
        if (bool const* flag = std::get_if<bool>(&key.value))
            return *flag ? "true" : "false";
        if (int64_t const* number = std::get_if<int64_t>(&key.value))
            return std::to_string(*number);
        return std::get<std::string>(key.value);
    }

    // A check term's words: underscores read as spaces
    static std::string CheckSpaced(std::string_view word)
    {
        std::string out(word);
        std::replace(out.begin(), out.end(), '_', ' ');
        return out;
    }

    // Groups-2 GR20: a test's check of what the bridge reads of a bot, in the fixture check form ("FIXTURE check <bot>:
    // ok|gap, ...", a row of the scenario runner). Terms: <key>=<value> an open state key (ReadBotState's open; none:
    // absent, *: present), <topic>.<row>=<name>[/<word>...] an entry of the topic (name * any) whose text holds each
    // word, <topic>.<row>#<value> an entry with that value, follows=<name> whom the bot keeps with (FollowedBy, while
    // its movement is told as follow; none: nobody); underscores read as spaces. Console only, like `bridge state`
    static bool HandleBridgeCheckCommand(ChatHandler* handler, PlayerIdentifier target, Tail terms)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;

        PlayerbotBridge::BotStateFacts facts;
        if (!PlayerbotBridge::ReadBotState(target.GetGUID(), ObjectGuid::Empty, facts))
        {
            handler->PSendSysMessage("FIXTURE check {}: error, no state", target.GetName());
            return true;
        }

        std::string keys;
        for (PlayerbotBridge::StateKey const& key : facts.open)
            keys += (keys.empty() ? "" : " ") + key.key + "=" + StateKeyText(key);
        std::map<std::string, std::vector<PlayerbotBridge::BotStateItem>> topics;
        std::string gaps;
        std::istringstream in{std::string(terms)};
        for (std::string term; in >> term;)
        {
            std::size_t const dot = term.find('.');
            std::size_t const mark = term.find_first_of("=#");
            if (mark == std::string::npos || mark == 0)
            {
                handler->PSendSysMessage("FIXTURE check {}: error, bad term {}", target.GetName(), term);
                return true;
            }

            std::string const want = term.substr(mark + 1);
            bool met = false;
            if (term.substr(0, mark) == "follows")
            {
                Player* bot = botAI->GetBot();
                Player* followed =
                    facts.follow ? ObjectAccessor::FindConnectedPlayer(ObjectGuid(PlayerbotBridge::FollowedBy(bot)))
                                 : nullptr;
                met = want == (followed ? followed->GetName() : "none");
            }
            else if (dot == std::string::npos || dot > mark)
            {
                auto const found = std::find_if(facts.open.begin(), facts.open.end(),
                                                [&term, mark](PlayerbotBridge::StateKey const& key)
                                                { return key.key == std::string_view(term).substr(0, mark); });
                met = want == "none" ? found == facts.open.end()
                      : want == "*"  ? found != facts.open.end()
                                     : found != facts.open.end() && StateKeyText(*found) == CheckSpaced(want);
            }
            else
            {
                std::string const topic = term.substr(0, dot);
                std::string const row = term.substr(dot + 1, mark - dot - 1);
                PlayerbotBridge::TopicRow const* topicRow = PlayerbotBridge::FindTopic(topic);
                if (!topicRow)
                {
                    handler->PSendSysMessage("FIXTURE check {}: error, no topic {}", target.GetName(), topic);
                    return true;
                }

                auto [entry, fresh] = topics.try_emplace(topic);
                if (fresh)
                    PlayerbotBridge::ReadBotStateTopic(target.GetGUID(), topicRow->Topic, "", entry->second);
                std::vector<std::string> words;
                std::istringstream parts(want);
                for (std::string part; std::getline(parts, part, '/');)
                    words.push_back(CheckSpaced(part));
                for (PlayerbotBridge::BotStateItem const& item : entry->second)
                {
                    if (item.word != row)
                        continue;
                    if (term[mark] == '#')
                        met = met || std::to_string(item.value) == want;
                    else if (!words.empty() && (words[0] == "*" || item.name == words[0]))
                        met = met || std::all_of(words.begin() + 1, words.end(), [&item](std::string const& word)
                                                 { return item.text.find(word) != std::string::npos; });
                }
            }
            if (!met)
                gaps += " " + term;
        }

        std::string seen;
        for (auto const& [topic, items] : topics)
            for (PlayerbotBridge::BotStateItem const& item : items)
                seen += Acore::StringFormat(" {}.{}={}#{}", topic, item.word, item.name, item.value);
        handler->PSendSysMessage("FIXTURE check {}: {}, keys [{}] topics [{}]{}", target.GetName(),
                                 gaps.empty() ? "ok" : "gap", keys, seen.empty() ? "" : seen.substr(1),
                                 gaps.empty() ? "" : " wants" + gaps);
        return true;
    }

    // LC9: the bot's lasting facts as the conversation bridge reads them (lab tests; the wire carries them from LC10):
    // "FACT <bot> phrase <text>", "FACT <bot> craft <name> <rank word>", "FACT <bot> makes <craft>: <item>, ...",
    // "FACT <bot> servant <name>", "FACT <bot> standing <faction> <word>", "FACT <bot> guild <name|none>", "FACT <bot>
    // circle none" or "FACT <bot> circle <kind> shared <n> with <name>[, <name>]|none" (LC20f), "FACT <bot> before <n>
    // <text>" (LC20a, in order from 1), "FACT <bot> visit <zone|dungeon|continent> <seconds ago> <name>[ (<land>)]".
    // Console only, like `bridge state`.
    static bool HandleBridgeFactsCommand(ChatHandler* handler, PlayerIdentifier target)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;

        PlayerbotBridge::BotFacts facts;
        if (!PlayerbotBridge::ReadBotFacts(target.GetGUID(), facts))
        {
            handler->SendErrorMessage("{}: no facts (only the console reads them, for a bot in the world)",
                                      target.GetName());
            return false;
        }

        std::string const& name = target.GetName();
        handler->PSendSysMessage("Bridge facts of {}", name);
        handler->PSendSysMessage("FACT {} phrase {}", name, facts.phrase);
        for (auto const& [craft, rank] : facts.crafts)
            handler->PSendSysMessage("FACT {} craft {} {}", name, craft, rank);
        for (PlayerbotBridge::BotMake const& make : facts.makes)
        {
            std::string items;
            for (std::string const& item : make.items)
                items += (items.empty() ? "" : ", ") + item;
            handler->PSendSysMessage("FACT {} makes {}: {}", name, make.craft, items);
        }
        for (std::string const& servant : facts.servants)
            handler->PSendSysMessage("FACT {} servant {}", name, servant);
        for (auto const& [faction, word] : facts.standing)
            handler->PSendSysMessage("FACT {} standing {} {}", name, faction, word);
        handler->PSendSysMessage("FACT {} guild {}", name, facts.guild.empty() ? "none" : facts.guild);
        if (!facts.circle)
            handler->PSendSysMessage("FACT {} circle none", name);
        else
        {
            std::string others;
            for (PlayerbotBridge::BotCircleMember const& member : facts.circle->members)
                others += (others.empty() ? "" : ", ") + member.name;
            handler->PSendSysMessage("FACT {} circle {} shared {} with {}", name, facts.circle->kind,
                                     facts.circle->shared, others.empty() ? "none" : others);
        }
        for (std::size_t index = 0; index < facts.before.size(); ++index)
            handler->PSendSysMessage("FACT {} before {} {}", name, index + 1, facts.before[index]);
        for (PlayerbotBridge::BotVisit const& visit : facts.visits)
            handler->PSendSysMessage("FACT {} visit {} {} {}{}", name, visit.kind, visit.ago, visit.name,
                                     visit.land.empty() ? std::string() : " (" + visit.land + ")");
        return true;
    }

    // LC15c: what the bridge gets of a bot's nature, as ReadBotPersonality gives it: one "TRAIT <bot> <area> <word>"
    // per word in the module's order, then "INTEREST <bot> <name>" per interest. Console: any thread, cache read only.
    static bool HandleBridgeTraitsCommand(ChatHandler* handler, PlayerIdentifier target)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;

        PlayerbotBridge::BotPersonality personality;
        if (!PlayerbotBridge::ReadBotPersonality(target.GetGUID(), personality))
        {
            handler->SendErrorMessage("{}: no traits", target.GetName());
            return false;
        }

        std::string const& name = target.GetName();
        handler->PSendSysMessage("Bridge traits of {}", name);
        for (std::size_t i = 0; i < personality.words.size(); ++i)
        {
            std::string const area = i < personality.areas.size() ? personality.areas[i] : "none";
            handler->PSendSysMessage("TRAIT {} {} {}", name, area, personality.words[i]);
        }
        for (std::string const& interest : personality.interests)
            handler->PSendSysMessage("INTEREST {} {}", name, interest);
        return true;
    }

    // LC6, a test fixture (only a test calls it): the bot learns the flight point of its nearest flight master within
    // FLIGHT_MASTER_YARDS through the engine's own path, WorldSession::SendLearnNewTaxiNode, which fires
    // OnPlayerLearnTaxiNode (the world log's TaxiNode row and the record's flight row). A point the bot knew is
    // forgotten first, so that it is learnt now. "FLIGHT <bot>: ok, node N at <flight master>, was known 0|1", else an
    // error. Console: the world thread, maps idle.
    static bool HandleBridgeLearnFlightCommand(ChatHandler* handler, PlayerIdentifier target)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;

        PLAYERBOT_CHECK_WORLD_THREAD("HandleBridgeLearnFlightCommand");
        constexpr float FLIGHT_MASTER_YARDS = 30.0f;
        Player* const bot = botAI->GetBot();
        std::list<Unit*> units;
        Acore::AnyUnitInObjectRangeCheck check(bot, FLIGHT_MASTER_YARDS);
        Acore::UnitListSearcher<Acore::AnyUnitInObjectRangeCheck> searcher(bot, units, check);
        Cell::VisitObjects(bot, searcher, FLIGHT_MASTER_YARDS);
        Creature* master = nullptr;
        for (Unit* const unit : units)
        {
            Creature* const creature = unit->ToCreature();
            if (!creature || !creature->IsAlive() || !(creature->GetNpcFlags() & UNIT_NPC_FLAG_FLIGHTMASTER))
                continue;
            if (!master || bot->GetDistance(creature) < bot->GetDistance(master))
                master = creature;
        }
        if (!master)
        {
            handler->SendErrorMessage("FLIGHT {}: error, no flight master within {} yd", bot->GetName(),
                                      static_cast<uint32>(FLIGHT_MASTER_YARDS));
            return false;
        }

        uint32 const node = sObjectMgr->GetNearestTaxiNode(*master, bot->GetTeamId(true));
        if (!node)
        {
            handler->SendErrorMessage("FLIGHT {}: error, {} has no flight point of the bot's side", bot->GetName(),
                                      master->GetName());
            return false;
        }

        bool const known = bot->m_taxi.IsTaximaskNodeKnown(node);
        if (known)
        {
            // The mask as the character saves it, one number per field, without this node's bit
            std::ostringstream saved;
            saved << bot->m_taxi;
            std::string const fields = saved.str();
            std::string mask;
            uint32 field = 0;
            for (std::string_view const token : Acore::Tokenize(fields, ' ', false))
            {
                uint32 value = Acore::StringTo<uint32>(token).value_or(0);
                if (field == (node - 1) / 32)
                    value &= ~(1u << ((node - 1) % 32));
                mask += Acore::StringFormat("{}{}", field ? " " : "", value);
                ++field;
            }
            bot->m_taxi.LoadTaxiMask(mask);
        }

        bot->GetSession()->SendLearnNewTaxiNode(master);
        if (!bot->m_taxi.IsTaximaskNodeKnown(node))
        {
            handler->SendErrorMessage("FLIGHT {}: error, node {} at {} not learnt", bot->GetName(), node,
                                      master->GetName());
            return false;
        }

        handler->PSendSysMessage("FLIGHT {}: ok, node {} at {}, was known {}", bot->GetName(), node, master->GetName(),
                                 known ? 1 : 0);
        return true;
    }
};

void AddPlayerbotsBridgeCommandscript() { new playerbots_bridge_commandscript(); }
