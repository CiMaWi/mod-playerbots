/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GuildOrderPerson.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "Chat.h"
#include "GuildBook.h"
#include "GuildOrderAsk.h"
#include "GuildOrderBoard.h"
#include "GuildOrderWish.h"
#include "ItemTemplate.h"
#include "Log.h"
#include "Mail.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "PlannerRecipes.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotTextMgr.h"
#include "Playerbots.h"
#include "RandomPlayerbotMgr.h"
#include "RecipeIndex.h"
#include "StarterMgr.h"
#include "StringConvert.h"
#include "StringFormat.h"
#include "ThreadCheck.h"
#include "Tokenize.h"

namespace Guilds
{
using namespace GuildOrderRules;

namespace
{
// Mails that are in the box now are no order's materials
uint32 HighestMail(Player const* bot)
{
    uint32 highest = 0;
    for (Mail const* mail : bot->GetMails())
        highest = std::max<uint32>(highest, mail->messageID);
    return highest;
}

// The casts of the recipe that one mail each way holds; none: a material cannot be mailed, or not even one cast fits
std::optional<uint32> CastsOf(Recipes::Recipe const& recipe, uint32 stackSize, uint32 units)
{
    std::vector<StackedUnits> reagents;
    for (Recipes::ItemCount const& reagent : recipe.reagents)
    {
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(reagent.item);
        if (!proto || !Mailable(proto))
            return std::nullopt;
        reagents.push_back({reagent.count, proto->GetMaxStackSize()});
    }
    uint32 const casts = CastsThatFit(units, {recipe.productCount, stackSize}, reagents);
    return casts ? std::optional(casts) : std::nullopt;
}

bool Gathers(Player const* bot, Recipes::RecipeIndex const& index, uint32 item)
{
    std::vector<std::size_t> const& nodes = index.NodesOf(item);
    return std::any_of(nodes.begin(), nodes.end(),
                       [&](std::size_t at)
                       {
                           Recipes::NodeRow const& node = index.Nodes()[at];
                           return (node.skill == SKILL_HERBALISM || node.skill == SKILL_MINING) &&
                                  bot->GetSkillValue(node.skill) >= std::max<uint32>(node.reqSkill, 1);
                       });
}
}  // namespace

PersonOrder PersonOrderOf(Player* bot, uint32 person, uint32 item, uint32 units)
{
    PersonOrder made;
    Order& order = made.order;
    order.asker = person;
    order.crafter = bot->GetGUID().GetCounter();
    order.item = item;
    order.units = units;
    order.byPerson = true;
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
    std::shared_ptr<Recipes::RecipeIndex const> const index = Planner::CurrentRecipeIndex();
    if (!proto || !units || !index)
        return made;

    for (std::size_t const at : index->MadeBy(item))
    {
        Recipes::Recipe const& recipe = index->Recipes()[at];
        if (Recipes::IsScrollKey(recipe.spell) || recipe.product != item || !recipe.productCount ||
            recipe.reagents.empty() || !bot->HasSpell(recipe.spell))
            continue;
        if (!Mailable(proto))
        {
            made.answer = Ask::NotMailable;
            return made;
        }
        std::optional<uint32> const casts = CastsOf(recipe, proto->GetMaxStackSize(), units);
        if (!casts)
        {
            made.answer = Ask::NoMaterials;
            continue;
        }
        order.kind = Kind::Craft;
        order.spell = recipe.spell;
        order.units = *casts * recipe.productCount;
        for (Recipes::ItemCount const& reagent : recipe.reagents)
            order.materials.push_back({reagent.item, reagent.count * *casts});
        order.afterMail = HighestMail(bot);
        made.answer = Ask::Ask;
        return made;
    }
    if (Mailable(proto) && Gathers(bot, *index, item))
    {
        order.kind = Kind::Gather;
        order.units = std::min(units, ORDER_STACKS * std::max<uint32>(proto->GetMaxStackSize(), 1));
        made.answer = Ask::Ask;
    }
    return made;
}

PersonOrder AskForPerson(Player* bot, uint32 person, uint32 item, uint32 units)
{
    PLAYERBOT_CHECK_WORLD_THREAD("AskForPerson");
    PersonOrder made = PersonOrderOf(bot, person, item, units);
    if (made.answer == Ask::Ask)
        made.answer = GuildBook::Instance().AskOrder(made.order);
    return made;
}

void TellNotice(uint32 botGuid, uint32 personGuid, char const* detail, std::vector<Material> const& missing)
{
    PLAYERBOT_CHECK_WORLD_THREAD("TellNotice");
    Player* bot = ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(botGuid));
    Player* person = ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(personGuid));
    if (!bot || !person || GET_PLAYERBOT_AI(person))
        return;

    std::string words;
    for (Material const& each : missing)
        if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(each.entry))
            words += Acore::StringFormat("{}{} {}", words.empty() ? "" : ", ", each.units, proto->Name1);
    LOG_INFO("playerbots", "Guild order notice {} to {}: {} {}", bot->GetName(), person->GetName(), detail, words);
    if (StarterMgr::Instance().HasReader())
    {
        StarterMgr::Instance().OnAnswer(bot, person, detail);
        return;
    }

    std::string_view const key(detail);
    std::string const line =
        key == "guild_order_short"
            ? PlayerbotTextMgr::instance().GetBotTextOrDefault(
                  detail, "Your materials were not all there, so I sent them back. Missing: %missing",
                  {{"%missing", words}})
        : key == "guild_gift_sent"
            ? PlayerbotTextMgr::instance().GetBotTextOrDefault(detail, "I sent you a little something by mail.", {})
        : key == "guild_order_sent"
            ? PlayerbotTextMgr::instance().GetBotTextOrDefault(detail, "Your order is in the mail to you.", {})
            : PlayerbotTextMgr::instance().GetBotTextOrDefault(detail, "I sent your things back to you by mail.", {});
    bot->Whisper(line, LANG_UNIVERSAL, person);
}

bool HandleOrderPersonCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("HandleOrderPersonCommand");
    constexpr std::string_view UNITS = "units=";
    std::vector<std::string_view> const words = Acore::Tokenize(args ? args : "", ' ', false);
    Player* bot = words.empty() ? nullptr : ObjectAccessor::FindPlayerByName(std::string(words[0]));
    Player* person = words.size() > 1 ? ObjectAccessor::FindPlayerByName(std::string(words[1])) : nullptr;
    bool const cancel = words.size() == 3 && words[2] == "cancel";
    uint32 const item = words.size() > 2 && !cancel ? Acore::StringTo<uint32>(words[2]).value_or(0) : 0;
    uint32 const units = words.size() > 3 && words[3].starts_with(UNITS)
                             ? Acore::StringTo<uint32>(words[3].substr(UNITS.size())).value_or(0)
                             : 1;
    if (!bot || !sRandomPlayerbotMgr.IsRandomBot(bot) || !person || GET_PLAYERBOT_AI(person) ||
        (!cancel && (!sObjectMgr->GetItemTemplate(item) || !units)))
    {
        handler->SendErrorMessage(
            "GUILDS order person: wants <online random bot> <online person> <item> [units=<number>] or cancel");
        return false;
    }

    uint32 const asker = person->GetGUID().GetCounter();
    std::string reply;
    if (cancel)
    {
        uint32 cancelled = 0;
        std::shared_ptr<BotOrders const> const orders = OrdersOf(bot->GetGUID().GetCounter());
        for (Order const& order : orders->toMake)
            if (order.asker == asker && GuildBook::Instance().CancelOrder(order.id, asker))
                ++cancelled;
        reply = Acore::StringFormat("FIXTURE order {}: {}, {} orders of {} cancelled", bot->GetName(),
                                    cancelled ? "ok" : "gap", cancelled, person->GetName());
    }
    else
    {
        PersonOrder const made = AskForPerson(bot, asker, item, units);
        reply = Acore::StringFormat("FIXTURE order {}: {}{}; {}", bot->GetName(),
                                    made.answer == Ask::Ask ? "ok, " : "gap, ", AskWord(made.answer),
                                    DescribeOrder(made.order));
    }
    LOG_INFO("playerbots", "{}", reply);
    handler->SendSysMessage(reply);
    return true;
}
}  // namespace Guilds
