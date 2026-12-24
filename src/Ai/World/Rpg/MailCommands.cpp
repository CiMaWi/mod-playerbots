/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "MailCommands.h"

#include <algorithm>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "Bag.h"
#include "BankMailConfig.h"
#include "BankMailService.h"
#include "BankMailState.h"
#include "BotKind.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "Log.h"
#include "MailRulesInput.h"
#include "MailVisit.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "StringConvert.h"
#include "Timer.h"

namespace BankMail
{
namespace
{
// The command lists at most this many mails, one line each
constexpr size_t MAILS_SHOWN = 20;

// The bot a command names, online; the error is sent when there is none
PlayerbotAI* FindBot(ChatHandler* handler, char const* what, std::string name)
{
    std::string const asked = name;
    Player* bot = normalizePlayerName(name) ? ObjectAccessor::FindPlayerByName(name) : nullptr;
    PlayerbotAI* botAI = bot && bot->IsInWorld() ? GET_PLAYERBOT_AI(bot) : nullptr;
    if (!botAI)
        handler->SendErrorMessage("MAIL {}: no bot {} online", what, asked);
    return botAI;
}

bool StartVisit(ChatHandler* handler, char const* what, PlayerbotAI* botAI, MailSendOrder const* send)
{
    Player* bot = botAI->GetBot();
    // Lab fixtures, arena bots and bots with a real master keep today's behaviour (the chat command `mail`)
    char const* refusal = nullptr;
    if (!BotKind::KeepsPossessions(bot))
        refusal = "the bot does not keep its possessions (not a persistent bot)";
    else if (!bot->IsAlive())
        refusal = "the bot is dead";
    else if (!botAI->HasStrategy("new rpg", BOT_STATE_NON_COMBAT))
        refusal = "the bot has no new rpg strategy";
    else
        refusal = VisitStartRefusal(botAI->bankMail, VisitKind::Mail);
    // World thread, between the map updates: the bot's place and its visit state are read and set at rest
    std::optional<MailboxSpot> const spot = refusal ? std::nullopt : FindMailboxSpot(bot, refusal);
    // A test command (WB.12): the bot stands near a mailbox; getting to a far one is the travel errand's job
    if (spot && !WithinVisitReach(spot->distance))
    {
        handler->SendErrorMessage("MAIL {} {}: refused, {} (the nearest mailbox is {:.0f} yd away, reach {:.0f} yd)",
                                  what, bot->GetName(), VISIT_TOO_FAR, spot->distance, VISIT_COMMAND_REACH_YARDS);
        return false;
    }
    if (!spot || !BeginMailVisit(botAI, *spot, send))
    {
        handler->SendErrorMessage("MAIL {} {}: refused, {}", what, bot->GetName(), refusal ? refusal : "no visit");
        return false;
    }

    handler->PSendSysMessage("MAIL {} {}: started at ({:.0f}, {:.0f}) on map {}, {:.0f} yd away", what, bot->GetName(),
                             spot->x, spot->y, spot->mapId, spot->distance);
    return true;
}

// A whole stack of the entry in the bags that is not in `taken`; 0: none
uint32 FindStack(Player* bot, uint32 entry, std::vector<uint32> const& taken)
{
    auto const fits = [entry, &taken](Item const* item)
    {
        return item && item->GetEntry() == entry &&
               std::find(taken.begin(), taken.end(), item->GetGUID().GetCounter()) == taken.end();
    };

    for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
        if (Item const* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot); fits(item))
            return item->GetGUID().GetCounter();

    for (uint8 bagSlot = INVENTORY_SLOT_BAG_START; bagSlot < INVENTORY_SLOT_BAG_END; ++bagSlot)
        if (Bag const* bag = bot->GetBagByPos(bagSlot))
            for (uint32 slot = 0; slot < bag->GetBagSize(); ++slot)
                if (Item const* item = bag->GetItemByPos(static_cast<uint8>(slot)); fits(item))
                    return item->GetGUID().GetCounter();
    return 0;
}
}  // namespace

bool HandleMailStatusCommand(ChatHandler* handler, char const* args)
{
    std::istringstream in(args ? args : "");
    std::string name;
    in >> name;
    if (name.empty())
    {
        handler->SendErrorMessage("Usage: playerbots mail status <bot name>");
        return false;
    }
    std::string const asked = name;
    Player* bot = normalizePlayerName(name) ? ObjectAccessor::FindPlayerByName(name) : nullptr;
    PlayerbotAI* botAI = bot && bot->IsInWorld() ? GET_PLAYERBOT_AI(bot) : nullptr;
    if (!botAI)
    {
        handler->SendErrorMessage("MAIL: no bot {} online", asked);
        return false;
    }

    // Read only, on the world thread (BankMailState.h's rule for the mail list): the knowledge is printed as stored,
    // the waiting count is also counted again now
    MailKnowledge const& known = botAI->bankMail.mail;
    BankMailConfig const& config = sPlayerbotAIConfig.BankMail;
    uint32 const errand = MailErrandWorth(known.waiting, config.MailDefaultWorthCopper, known.seenCopper,
                                          known.expectedCopper, DEFAULT_ORDERLINESS_WEIGHT);
    handler->PSendSysMessage(
        "MAIL {}: waiting {} (counted now {}, core unread {}), seen {}, expected {}, errand worth {}, {} mails in the "
        "list, refreshed {}, keeps possessions {}",
        bot->GetName(), known.waiting, CountWaitingMail(bot), bot->unReadMails, known.seenCopper, known.expectedCopper,
        errand, bot->GetMails().size(),
        known.refreshedMs ? std::to_string(getMSTimeDiff(known.refreshedMs, getMSTime()) / IN_MILLISECONDS) + " s ago"
                          : std::string("never"),
        BotKind::KeepsPossessions(bot) ? "yes" : "no");

    MailSendResult const& sent = botAI->bankMail.lastSend;
    if (sent.receiver || sent.word != SendWord::None)
        handler->PSendSysMessage("  last send: to character {}, {}, {} copper paid", sent.receiver,
                                 SendWordOf(sent.word), sent.paid);
    BagSpace const space = BuildBagSpace(bot);
    VisitPlan const plan = PlanMailVisit(BuildMailIn(botAI), space, BuildMailOptions(known.uniqueMails));
    handler->PSendSysMessage("  bags: {} free slots, {} partial stacks; at a mailbox now: {}", space.freeSlots,
                             space.stackRoom.size(), DescribePlan(plan));
    for (size_t i = 0; i < plan.verdicts.size() && i < MAILS_SHOWN; ++i)
        handler->PSendSysMessage("  {}", DescribeVerdict(plan.verdicts[i]));
    if (plan.verdicts.size() > MAILS_SHOWN)
        handler->PSendSysMessage("  ... {} more mails", plan.verdicts.size() - MAILS_SHOWN);
    return true;
}

bool HandleMailVisitCommand(ChatHandler* handler, char const* args)
{
    std::istringstream in(args ? args : "");
    std::string name;
    in >> name;
    if (name.empty())
    {
        handler->PSendSysMessage("MAIL visits: {} (usage: playerbots mail visit <bot name>)", MailVisitCounters());
        return true;
    }
    PlayerbotAI* botAI = FindBot(handler, "visit", name);
    return botAI && StartVisit(handler, "visit", botAI, nullptr);
}

bool HandleMailSendCommand(ChatHandler* handler, char const* args)
{
    constexpr std::string_view MONEY = "money=";
    constexpr std::string_view ITEM = "item=";
    std::istringstream in(args ? args : "");
    std::string name;
    MailSendOrder order;
    in >> name >> order.receiverName;
    std::vector<uint32> entries;
    bool good = !order.receiverName.empty();
    for (std::string word; good && in >> word;)
    {
        std::string_view const text = word;
        bool const money = text.starts_with(MONEY);
        Optional<uint32> const number = money                    ? Acore::StringTo<uint32>(text.substr(MONEY.size()))
                                        : text.starts_with(ITEM) ? Acore::StringTo<uint32>(text.substr(ITEM.size()))
                                                                 : std::nullopt;
        good = number && *number;
        if (good && money)
            order.money = *number;
        else if (good)
            entries.push_back(*number);
    }
    if (!good || (!order.money && entries.empty()))
    {
        handler->SendErrorMessage(
            "Usage: playerbots mail send <bot name> <receiver> [money=<copper>] [item=<entry>]..., at least one of "
            "them");
        return false;
    }

    PlayerbotAI* botAI = FindBot(handler, "send", name);
    if (!botAI)
        return false;

    for (uint32 const entry : entries)
    {
        uint32 const stack = FindStack(botAI->GetBot(), entry, order.items);
        if (!stack)
        {
            handler->SendErrorMessage("MAIL send {}: refused, no (other) stack of item {} in the bags",
                                      botAI->GetBot()->GetName(), entry);
            return false;
        }
        order.items.push_back(stack);
    }
    // A name of no character stays 0: the visit refuses it with its row
    if (normalizePlayerName(order.receiverName))
        order.receiver = sCharacterCache->GetCharacterGuidByName(order.receiverName).GetCounter();
    return StartVisit(handler, "send", botAI, &order);
}
}  // namespace BankMail
