/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "SpecTableStrategy.h"

#include <array>
#include <string_view>

#include "AiObjectContext.h"
#include "Chat.h"
#include "GenericSpellActions.h"
#include "Item.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "StringFormat.h"
#include "Timer.h"
#include "Trigger.h"
#include "Value.h"

namespace
{
constexpr std::array<std::string_view, 4> ROLE_WORDS = {"melee", "ranged", "healer", "tank"};

bool Knows(AiObjectContext* context, std::string const& spell)
{
    return context->GetValue<uint32>("spell id", spell)->Get() != 0;
}

ItemTemplate const* Equipped(Player* bot, uint8 slot)
{
    Item* const item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
    return item ? item->GetTemplate() : nullptr;
}

bool Wields(Player* bot, spec::Gear gear)
{
    switch (gear)
    {
        case spec::Gear::OffHandWeapon:
        {
            ItemTemplate const* const item = Equipped(bot, EQUIPMENT_SLOT_OFFHAND);
            return item && item->Class == ITEM_CLASS_WEAPON;
        }
        case spec::Gear::Shield:
        {
            ItemTemplate const* const item = Equipped(bot, EQUIPMENT_SLOT_OFFHAND);
            return item && item->Class == ITEM_CLASS_ARMOR && item->SubClass == ITEM_SUBCLASS_ARMOR_SHIELD;
        }
        case spec::Gear::TwoHand:
        {
            ItemTemplate const* const item = Equipped(bot, EQUIPMENT_SLOT_MAINHAND);
            return item && item->InventoryType == INVTYPE_2HWEAPON;
        }
        case spec::Gear::Wand:
        {
            ItemTemplate const* const item = Equipped(bot, EQUIPMENT_SLOT_RANGED);
            return item && item->Class == ITEM_CLASS_WEAPON && item->SubClass == ITEM_SUBCLASS_WEAPON_WAND;
        }
        case spec::Gear::Ranged:
        {
            ItemTemplate const* const item = Equipped(bot, EQUIPMENT_SLOT_RANGED);
            return item && item->Class == ITEM_CLASS_WEAPON &&
                   (item->SubClass == ITEM_SUBCLASS_WEAPON_BOW || item->SubClass == ITEM_SUBCLASS_WEAPON_GUN ||
                    item->SubClass == ITEM_SUBCLASS_WEAPON_CROSSBOW || item->SubClass == ITEM_SUBCLASS_WEAPON_THROWN);
        }
        default:
            return false;
    }
}

// A role node's action at its role's number
NextAction RoleNodeAction(spec::RoleNode node)
{
    switch (node)
    {
        case spec::RoleNode::ReachMelee:
            return NextAction("reach melee", ACTION_HIGH + 1);
        case spec::RoleNode::ReachHeal:
            return NextAction("reach party member to heal", ACTION_CRITICAL_HEAL + 10);
        default:
            return NextAction("flee", ACTION_MOVE + 9);
    }
}
}  // namespace

SpecTableStrategy::SpecTableStrategy(PlayerbotAI* botAI, spec::TableView table)
    : CombatStrategy(botAI),
      table(table),
      name(table.name),
      standing(table.count, spec::Standing::Known),
      counts(table.count)
{
}

void SpecTableStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    CombatStrategy::InitTriggers(triggers);
    // The role nodes: an extra role's goes through "spec role" (an option's is due only while the option is on, which
    // InitTriggers cannot ask: it runs before the engine is the bot's combat engine); the engine ends a reach it
    // granted when it is no longer due (CF.120)
    std::vector<spec::RoleNodeEntry> const roleNodes = spec::RoleNodes(table);
    for (size_t k = 0; k < roleNodes.size(); ++k)
    {
        std::string const trigger = !roleNodes[k].extra
                                        ? RoleNodeTrigger(table, roleNodes[k].node, roleNodes[k].trigger)
                                        : std::string(spec::ROLE_TRIGGER) + "::" + spec::RowQualifier(table.name, k);
        triggers.push_back(new TriggerNode(trigger, {RoleNodeAction(roleNodes[k].node)}));
    }
    std::vector<spec::Node> const nodes = spec::Nodes(table);
    for (size_t i = 0; i < nodes.size(); ++i)
        triggers.push_back(new TriggerNode(
            nodes[i].trigger,
            {NextAction(std::string(nodes[i].action), nodes[i].relevance, true, static_cast<int16>(i))}));

    // Only a mark: CF4's name check runs this on a throwaway context with the bot's real PlayerbotAI
    rebuilt = true;
}

void SpecTableStrategy::InitReactionTriggers(std::vector<TriggerNode*>& triggers)
{
    std::vector<spec::Node> const nodes = spec::Nodes(table);
    for (size_t i = 0; i < nodes.size(); ++i)
        if (spec::IsCastReaction(table.rows[i].kind))
            triggers.push_back(new TriggerNode(
                nodes[i].trigger,
                {NextAction(std::string(nodes[i].action), nodes[i].relevance, true, static_cast<int16>(i))}));
}

spec::Standing SpecTableStrategy::StandingAt(size_t index, uint32 now)
{
    if (rebuilt || now - refreshedMs >= spec::SPELL_ID_REFRESH_MS)
        Refresh(now);
    return standing[index];
}

void SpecTableStrategy::Refresh(uint32 now)
{
    rebuilt = false;
    refreshedMs = now;
    AiObjectContext* const context = botAI->GetAiObjectContext();
    Player* const player = botAI->GetBot();
    bool changed = !standingVersion;
    for (size_t i = 0; i < table.count; ++i)
    {
        spec::Row const& row = table.rows[i];
        Action* const action = context->GetAction(std::string(row.action));
        CastSpellAction* const cast = dynamic_cast<CastSpellAction*>(action);

        spec::StandingFacts facts;
        facts.actionExists = action != nullptr;
        facts.castsSpell = cast != nullptr;
        facts.spellKnown = !cast || Knows(context, cast->getSpell());
        facts.requirementsHold = spec::RequirementsHold(row,
                                                        [&](spec::Requirement const& requirement)
                                                        {
                                                            return requirement.need == spec::Need::Wields
                                                                       ? Wields(player, requirement.gear)
                                                                       : Knows(context, std::string(requirement.spell));
                                                        });
        facts.optionOn = row.option.empty() || botAI->HasStrategy(std::string(row.option), BOT_STATE_COMBAT);

        spec::Standing const state = spec::StandingOf(facts);
        if (state != standing[i])
            changed = true;
        standing[i] = state;
    }
    if (changed)
        ++standingVersion;
}

spec::SharedAnswer* SpecTableStrategy::AnswerFor(Trigger* trigger)
{
    for (auto const& answer : answers)
        if (answer.first == trigger)
            return answer.second.get();

    answers.emplace_back(trigger, std::make_unique<spec::SharedAnswer>());
    return answers.back().second.get();
}

void SpecTableStrategy::ClearCounts()
{
    for (RowCount& count : counts)
        count = RowCount();
}

SpecTableStrategy* SpecTableStrategy::Of(PlayerbotAI* botAI)
{
    if (!botAI)
        return nullptr;

    for (std::string const& strategy : botAI->GetStrategies(BOT_STATE_COMBAT))
        if (SpecTableStrategy* const table =
                dynamic_cast<SpecTableStrategy*>(botAI->GetStrategy(strategy, BOT_STATE_COMBAT)))
            return table;
    return nullptr;
}

std::string RoleNodeTrigger(spec::TableView const& table, spec::RoleNode node, std::string_view entryTrigger)
{
    if (!entryTrigger.empty())
        return std::string(entryTrigger);
    if (node == spec::RoleNode::Flee && !table.fleeTrigger.empty())
        return std::string(table.fleeTrigger);
    switch (node)
    {
        case spec::RoleNode::ReachMelee:
            return "enemy out of melee";
        case spec::RoleNode::ReachHeal:
            return "party member to heal out of spell range";
        default:
            return "enemy too close for spell";
    }
}

namespace SpecTableView
{
std::string Describe(PlayerbotAI* botAI)
{
    SpecTableStrategy* const strategy = SpecTableStrategy::Of(botAI);
    if (!strategy)
        return "no table strategy on the combat engine";

    spec::TableView const& table = strategy->Table();
    uint32 const now = getMSTime();
    std::vector<spec::Node> const nodes = spec::Nodes(table);
    std::string text =
        Acore::StringFormat("{} ({}), {} rows", table.name, ROLE_WORDS[static_cast<size_t>(table.role)], table.count);
    for (size_t i = 0; i < table.count; ++i)
    {
        spec::Row const& row = table.rows[i];
        text += Acore::StringFormat("\n#{} {} {:.2f} {} {}", i, spec::BandInfo(spec::BandOf(row.kind)).word,
                                    nodes[i].relevance, spec::KindWord(row.kind), row.action);
        if (!row.option.empty())
            text += Acore::StringFormat(" option {}", row.option);
        text += Acore::StringFormat(" {}", spec::StandingWord(strategy->StandingAt(i, now)));
        if (row.resource != spec::Resource::None)
            text += Acore::StringFormat(" [refused {}]", spec::ResourceWord(row.resource));
        if (!row.instead.empty())
            text += Acore::StringFormat(" [instead {}]", row.instead);
    }
    if (!table.fleeTrigger.empty())
        text += Acore::StringFormat("\nflee trigger {}", table.fleeTrigger);
    for (size_t e = 0; e < table.extraCount; ++e)
        if (!table.extra[e].trigger.empty())
            text +=
                Acore::StringFormat("\n{} trigger {}", table.extra[e].option.empty() ? "role" : table.extra[e].option,
                                    table.extra[e].trigger);
    return text;
}

bool HandleTableCommand(ChatHandler* handler, char const* args)
{
    std::string const name = args ? args : "";
    Player* const bot = name.empty() ? nullptr : ObjectAccessor::FindPlayerByName(name, false);
    PlayerbotAI* const botAI = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
    if (!botAI)
    {
        handler->PSendSysMessage("COMBAT table {}: no bot of that name online", name);
        return true;
    }

    std::string text;
    uint32 takenMs = 0;
    botAI->RequestCombatTableSnapshot();
    if (!botAI->GetCombatTableSnapshot(text, takenMs))
    {
        handler->PSendSysMessage("COMBAT table {}: requested, taken at the bot's next update (show again)",
                                 bot->GetName());
        return true;
    }

    handler->PSendSysMessage("COMBAT table {} ({} ms old; a new snapshot is taken at the bot's next update):",
                             bot->GetName(), GetMSTimeDiffToNow(takenMs));
    size_t start = 0;
    while (start <= text.size())
    {
        size_t end = text.find('\n', start);
        if (end == std::string::npos)
            end = text.size();
        handler->PSendSysMessage("COMBAT table {} {}", bot->GetName(), text.substr(start, end - start));
        start = end + 1;
    }
    return true;
}
}  // namespace SpecTableView
