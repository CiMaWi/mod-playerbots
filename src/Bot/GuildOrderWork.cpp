/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GuildOrderWork.h"

#include <algorithm>
#include <memory>
#include <string>
#include <utility>

#include "Bag.h"
#include "BankMailState.h"
#include "CraftRecord.h"
#include "CraftRules.h"
#include "GameTime.h"
#include "GuildBankStore.h"
#include "GuildBook.h"
#include "GuildOrderBoard.h"
#include "InventorySlots.h"
#include "Item.h"
#include "ItemTemplate.h"
#include "Mail.h"
#include "MailRules.h"
#include "PlannerRecipes.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotTextMgr.h"
#include "RecipeIndex.h"
#include "SkillPathLive.h"
#include "SkillPathTypes.h"

namespace Guilds
{
using namespace GuildOrderRules;

namespace
{
uint32 GuidOf(Player const* bot) { return bot->GetGUID().GetCounter(); }

bool IsThere(Mail const* mail, time_t now)
{
    return mail->messageType == MAIL_NORMAL && mail->state != MAIL_STATE_DELETED && now <= mail->expire_time;
}

MailFacts FactsOf(Mail const* mail)
{
    return {ReadMark(mail->subject), static_cast<uint32>(mail->sender), (mail->checked & MAIL_CHECK_MASK_RETURNED) != 0,
            (mail->checked & MAIL_CHECK_MASK_READ) != 0};
}

// The materials the asker sent for the order are still in the bot's mailbox
bool MaterialsInMail(Player const* bot, Order const& order)
{
    time_t const now = GameTime::GetGameTime().count();
    for (Mail const* mail : bot->GetMails())
    {
        if (!IsThere(mail, now) || !mail->HasItems())
            continue;
        MailFacts const facts = FactsOf(mail);
        if (facts.mark.order == order.id && facts.mark.leg == Leg::Materials && !facts.returned &&
            facts.sender == order.asker)
            return true;
    }
    return false;
}

bool HasTools(Player const* bot, Recipes::Recipe const& recipe)
{
    return std::all_of(recipe.tools.begin(), recipe.tools.end(),
                       [bot](uint32 tool) { return bot->HasItemCount(tool, 1); }) &&
           std::all_of(recipe.toolCategories.begin(), recipe.toolCategories.end(),
                       [bot](uint32 category) { return bot->HasItemTotemCategory(category); });
}

// The crafter can make it as things stand. Full bags are a wait, not a no
bool CanMake(PlayerbotAI* botAI, Player* bot, Recipes::Recipe const& recipe)
{
    if (!bot->HasSpell(Recipes::CastSpell(recipe.spell)) || !HasTools(bot, recipe))
        return false;
    if (!BankMail::RecordRefuses(botAI, bot, recipe.spell, 0, &recipe))
        return true;
    CraftRules::FailedCraft const* record = CraftRules::RecordOf(botAI->bankMail.failedCrafts, recipe.spell, 0);
    return record && record->bagsFull;
}

struct Work
{
    WorkFacts facts;
    Duty duty;
    uint32 mate = 0;
};

uint32 MateOf(Order const& order, uint32 bot) { return bot == order.asker ? order.crafter : order.asker; }

// The bot's open orders, each with its part of the bags
std::vector<OrderWork> SharesOf(PlayerbotAI* botAI, BotOrders const& orders, Recipes::RecipeIndex const& index)
{
    Player const* bot = botAI->GetBot();
    uint32 const guid = GuidOf(bot);
    std::vector<OrderWork> works;
    for (std::vector<Order> const* side : {&orders.toMake, &orders.asked})
        for (Order const& order : *side)
        {
            OrderWork& work = works.emplace_back();
            work.order = &order;
            if (Recipes::Recipe const* recipe = order.spell ? index.RecipeOf(order.spell) : nullptr)
                work.facts.perCast = recipe->productCount;
            work.facts.inMail = guid == order.crafter && order.kind == Kind::Craft && MaterialsInMail(bot, order);
        }
    ShareBags(
        works, guid, [bot](uint32 entry) { return GuildBankStore::InBags(bot, entry); },
        [botAI](uint32 entry)
        {
            SkillPath::Path const* path = Planner::KeptPath(botAI);
            SkillPath::Material const* used = path ? SkillPath::MaterialOf(*path, entry) : nullptr;
            return used ? static_cast<uint32>(used->used) : 0u;
        });
    return works;
}

Work WorkOn(PlayerbotAI* botAI, Player* bot, OrderWork const& share, Recipes::RecipeIndex const& index)
{
    Order const& order = *share.order;
    uint32 const guid = GuidOf(bot);
    Work work;
    work.facts = share.facts;
    work.mate = MateOf(order, guid);
    if (guid == order.crafter && order.kind == Kind::Craft)
    {
        Recipes::Recipe const* recipe = index.RecipeOf(order.spell);
        work.facts.canMake = recipe && CanMake(botAI, bot, *recipe);
    }
    work.duty = DutyOf(order, guid, work.facts);
    return work;
}

template <typename Visitor>
void ForEachBagSlot(Player const* bot, Visitor&& visit)
{
    for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
        visit(uint8(INVENTORY_SLOT_BAG_0), slot, bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot), true);
    for (uint8 bagSlot = INVENTORY_SLOT_BAG_START; bagSlot < INVENTORY_SLOT_BAG_END; ++bagSlot)
        if (Bag const* bag = bot->GetBagByPos(bagSlot))
        {
            bool const plain = bag->GetTemplate()->Class == ITEM_CLASS_CONTAINER &&
                               bag->GetTemplate()->SubClass == ITEM_SUBCLASS_CONTAINER;
            for (uint32 slot = 0; slot < bag->GetBagSize(); ++slot)
                visit(bagSlot, static_cast<uint8>(slot), bag->GetItemByPos(static_cast<uint8>(slot)), plain);
        }
}

std::string SubjectOf(OrderMark const& mark)
{
    PlayerbotTextMgr& texts = PlayerbotTextMgr::instance();
    std::string const text =
        mark.leg == Leg::Materials ? texts.GetBotTextOrDefault("mail_order_materials", "Materials for you", {})
        : mark.leg == Leg::Product ? texts.GetBotTextOrDefault("mail_order_product", "Made for you", {})
                                   : texts.GetBotTextOrDefault("mail_order_back", "Your materials back", {});
    return text + " " + WriteMark(mark);
}

// The mail of a duty as the bags and the purse allow it now
std::optional<OrderMail> MailOf(Player const* bot, Order const& order, Work const& work, std::string const& mateName)
{
    std::vector<BagStack> stacks;
    std::optional<std::pair<uint8, uint8>> freeSlot;
    ForEachBagSlot(bot,
                   [&](uint8 bag, uint8 slot, Item const* item, bool plain)
                   {
                       if (item && item->CanBeTraded(true))
                           stacks.push_back(
                               {static_cast<uint32>(item->GetGUID().GetCounter()), item->GetEntry(), item->GetCount()});
                       else if (!item && plain && !freeSlot)
                           freeSlot.emplace(bag, slot);
                   });
    Leg const leg = work.duty.leg;
    Parcel const parcel = ParcelOf(std::move(stacks), LoadOf(order, leg, work.facts), leg == Leg::Back);
    OrderMail mail;
    mail.order = order.id;
    if (parcel.split)
    {
        Item const* stack = bot->GetItemByGuid(ObjectGuid::Create<HighGuid::Item>(parcel.split));
        if (!stack || !freeSlot)
            return std::nullopt;
        mail.split = SplitOff{parcel.split,     parcel.splitUnits, stack->GetBagSlot(),
                              stack->GetSlot(), freeSlot->first,   freeSlot->second};
        return mail;
    }
    if (parcel.items.empty() || mateName.empty() || BankMail::Postage(parcel.items.size()) > bot->GetMoney())
        return std::nullopt;
    mail.send.receiver = work.mate;
    mail.send.receiverName = mateName;
    mail.send.items = parcel.items;
    mail.send.subject = SubjectOf({order.id, leg});
    mail.send.order = order.id;
    return mail;
}

// A send whose visit ended before the core's answer: the bags say now whether it went. A queued packet waits while the
// bot teleports
void SettleUnanswered(PlayerbotAI* botAI, Player const* bot)
{
    std::optional<BankMail::MailSendOrder>& open = botAI->bankMail.unansweredOrder;
    if (!open || bot->IsBeingTeleported())
        return;
    bool const gone = std::none_of(open->items.begin(), open->items.end(), [bot](uint32 item)
                                   { return bot->GetItemByGuid(ObjectGuid::Create<HighGuid::Item>(item)); });
    if (gone)
        GuildBook::Instance().TellOrder(open->order, GuidOf(bot), EventOf(ReadMark(open->subject).leg));
    open.reset();
}

// Each open order of the bot with its work, until `visit` says stop. One it cannot make is given up at any look, so
// its materials go back with the next mail visit
template <typename Visitor>
void ForEachWork(PlayerbotAI* botAI, Visitor&& visit)
{
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot || !botAI->KeepsPossessions())
        return;
    std::shared_ptr<BotOrders const> const orders = OrdersOf(GuidOf(bot));
    if (orders->asked.empty() && orders->toMake.empty())
        return;
    std::shared_ptr<Recipes::RecipeIndex const> const index = Planner::CurrentRecipeIndex();
    if (!index)
        return;
    SettleUnanswered(botAI, bot);
    for (OrderWork const& share : SharesOf(botAI, *orders, *index))
    {
        Work const work = WorkOn(botAI, bot, share, *index);
        if (work.duty.kind == Duty::Kind::GiveUp)
            GuildBook::Instance().TellOrder(share.order->id, GuidOf(bot), GuildOrderRules::Event::GaveUp);
        if (!visit(bot, *orders, *share.order, work))
            return;
    }
}
}  // namespace

uint32 MailUnitsFor(PlayerbotAI* botAI, uint32 order, uint32 receiver, uint32 entry)
{
    std::shared_ptr<Recipes::RecipeIndex const> const index = Planner::CurrentRecipeIndex();
    if (!botAI || !index)
        return 0;
    uint32 const guid = GuidOf(botAI->GetBot());
    std::shared_ptr<BotOrders const> const orders = OrdersOf(guid);
    for (OrderWork const& share : SharesOf(botAI, *orders, *index))
    {
        if (share.order->id != order || receiver != MateOf(*share.order, guid))
            continue;
        uint32 units = entry == share.order->item ? share.facts.product : 0;
        for (std::size_t i = 0; i < share.order->materials.size(); ++i)
            units += share.order->materials[i].entry == entry ? share.facts.materials[i] : 0;
        return units;
    }
    return 0;
}

uint32 MailableInBags(Player const* bot, uint32 entry)
{
    uint32 units = 0;
    ForEachBagSlot(bot,
                   [&units, entry](uint8, uint8, Item const* item, bool)
                   {
                       if (item && item->GetEntry() == entry && item->CanBeTraded(true))
                           units += item->GetCount();
                   });
    return units;
}

std::optional<OrderMail> NextOrderMail(PlayerbotAI* botAI, std::vector<uint32> const& tried)
{
    std::optional<OrderMail> next;
    ForEachWork(
        botAI,
        [&](Player* bot, BotOrders const& orders, Order const& order, Work const& work)
        {
            if (work.duty.kind != Duty::Kind::Send || std::find(tried.begin(), tried.end(), order.id) != tried.end())
                return true;
            auto const name = orders.names.find(work.mate);
            next = MailOf(bot, order, work, name != orders.names.end() ? name->second : std::string());
            return !next;
        });
    return next;
}

bool HasOrderMail(PlayerbotAI* botAI)
{
    Player const* bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot || !botAI->KeepsPossessions())
        return false;
    std::shared_ptr<BotOrders const> const orders = OrdersOf(GuidOf(bot));
    if (orders->asked.empty() && orders->toMake.empty())
        return false;

    time_t const now = GameTime::GetGameTime().count();
    for (Mail const* mail : bot->GetMails())
    {
        // What a visit opened and left has its worth seen: the mail errand's own rules send the bot for it
        if (!IsThere(mail, now) || now < mail->deliver_time || (mail->checked & MAIL_CHECK_MASK_READ))
            continue;
        MailFacts const facts = FactsOf(mail);
        if (facts.mark.leg != Leg::None &&
            (FindOrder(orders->toMake, facts.mark.order) || FindOrder(orders->asked, facts.mark.order)))
            return true;
    }
    return NextOrderMail(botAI, {}).has_value();
}

void NoteOrderSend(PlayerbotAI* botAI, BankMail::MailSendOrder const& sent, BankMail::SendWord word)
{
    if (!sent.order)
        return;
    if (word == BankMail::SendWord::Sent)
        GuildBook::Instance().TellOrder(sent.order, GuidOf(botAI->GetBot()), EventOf(ReadMark(sent.subject).leg));
    else if (word == BankMail::SendWord::Unanswered)
        botAI->bankMail.unansweredOrder = sent;
}

MailRead ReadOrderMail(Player const* bot, Mail const* mail, uint32& order)
{
    order = 0;
    if (mail->messageType != MAIL_NORMAL || mail->COD)
        return {};
    MailFacts const facts = FactsOf(mail);
    if (facts.mark.leg == Leg::None)
        return {};
    order = facts.mark.order;
    return JudgeMail(facts, *OrdersOf(GuidOf(bot)));
}

void TellOrderMails(Player const* bot)
{
    time_t const now = GameTime::GetGameTime().count();
    for (Mail const* mail : bot->GetMails())
    {
        if (!IsThere(mail, now) || now < mail->deliver_time)
            continue;
        uint32 order = 0;
        MailRead const read = ReadOrderMail(bot, mail, order);
        if (read.tell && read.step != MailStep::SendBack)
            GuildBook::Instance().TellOrder(order, GuidOf(bot), *read.tell);
    }
}

std::vector<OrderCraft> OrderCrafts(PlayerbotAI* botAI)
{
    std::vector<OrderCraft> crafts;
    ForEachWork(botAI,
                [&](Player*, BotOrders const&, Order const& order, Work const& work)
                {
                    if (work.duty.kind == Duty::Kind::Craft)
                        crafts.push_back({order.id, order.spell, work.duty.casts});
                    return true;
                });
    return crafts;
}
}  // namespace Guilds
