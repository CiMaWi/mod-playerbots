/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GuildOrderWork.h"

#include <algorithm>
#include <limits>
#include <memory>
#include <string>
#include <utility>

#include "AuctionBuyList.h"
#include "AuctionVisit.h"
#include "Bag.h"
#include "BankMailState.h"
#include "BotTraitMgr.h"
#include "CraftRecord.h"
#include "CraftRules.h"
#include "GameTime.h"
#include "GuildBankStore.h"
#include "GuildBook.h"
#include "GuildGiftRules.h"
#include "GuildGiftVisit.h"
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

MailFacts FactsOf(Player* bot, Mail const* mail)
{
    MailFacts facts;
    facts.mark = ReadMark(mail->subject);
    facts.sender = static_cast<uint32>(mail->sender);
    facts.returned = (mail->checked & MAIL_CHECK_MASK_RETURNED) != 0;
    facts.opened = (mail->checked & MAIL_CHECK_MASK_READ) != 0;
    facts.id = mail->messageID;
    facts.cod = mail->COD != 0;
    facts.money = mail->money;
    for (MailItemInfo const& info : mail->items)
        if (Item const* item = bot->GetMItem(info.item_guid))
            facts.items.push_back({item->GetEntry(), item->GetCount()});
    return facts;
}

// An item the core did not load is missing from the facts: such a mail is not judged by what is in it
bool IsLoaded(MailFacts const& facts, Mail const* mail) { return facts.items.size() == mail->items.size(); }

// The materials the asker sent for the order are still in the bot's mailbox
bool MaterialsInMail(Player* bot, Order const& order)
{
    time_t const now = GameTime::GetGameTime().count();
    for (Mail const* mail : bot->GetMails())
    {
        if (IsThere(mail, now) && mail->HasItems() && IsMaterialMail(FactsOf(bot, mail), order))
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
    Player* bot = botAI->GetBot();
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

std::string SubjectOf(Order const& order, Leg leg)
{
    PlayerbotTextMgr& texts = PlayerbotTextMgr::instance();
    std::string const text =
        IsGoldGift(order)          ? texts.GetBotTextOrDefault("mail_order_mount", "For your first mount", {})
        : order.kind == Kind::Gift ? texts.GetBotTextOrDefault("mail_order_gift", "A gift for you", {})
        : leg == Leg::Materials    ? texts.GetBotTextOrDefault("mail_order_materials", "Materials for you", {})
        : leg == Leg::Product      ? texts.GetBotTextOrDefault("mail_order_product", "Made for you", {})
                                   : texts.GetBotTextOrDefault("mail_order_back", "Your materials back", {});
    return text + " " + WriteMark({order.id, leg});
}

// The mail of a gift of gold: what its receiver still misses. Away from the mailbox the purse alone is asked, as the
// bot's own needs cost much to read; there the sponsor is judged again, and gives the order up when it may not pay
std::optional<OrderMail> GoldMailOf(PlayerbotAI* botAI, Order const& order, BotOrders const& orders,
                                    std::string const& mateName, bool atMailbox)
{
    Player const* bot = botAI->GetBot();
    if (mateName.empty())
        return std::nullopt;

    OrderMail mail;
    mail.order = order.id;
    mail.send.receiver = order.asker;
    mail.send.receiverName = mateName;
    mail.send.money = order.money;
    mail.send.subject = SubjectOf(order, Leg::Product);
    mail.send.order = order.id;
    if (!atMailbox)
        return BankMail::SendCost(0, order.money) <= bot->GetMoney() ? std::optional(mail) : std::nullopt;

    uint64 const kept = BankMail::MarketKeptNow(botAI);
    // Its needs are not known yet
    if (kept == std::numeric_limits<uint64>::max())
        return std::nullopt;
    mail.send.money = GuildGiftRules::PayNow(order, order.money, AuctionRules::Spendable(bot->GetMoney(), kept, 0),
                                             orders.given.Today(static_cast<uint32>(GameTime::GetGameTime().count())),
                                             BotTraitMgr::instance().Trait(GuidOf(bot), TraitRules::Trait::Generosity));
    if (mail.send.money)
        return mail;
    GuildBook::Instance().TellOrder(order.id, GuidOf(bot), GuildOrderRules::Event::GaveUp);
    return std::nullopt;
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
    Parcel const parcel = ParcelOf(std::move(stacks), LoadOf(order, leg, work.facts), MayGoInParts(order, leg));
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
    mail.send.subject = SubjectOf(order, leg);
    mail.send.order = order.id;
    if (EventOfSend(order, leg, parcel) == GuildOrderRules::Event::PartSent)
        for (Material const& each : parcel.rest)
            mail.send.orderRest.push_back({each.entry, each.units});
    return mail;
}

// The mail went. The gold counts even when its order ended meanwhile, so nobody is given it twice
void TellSent(PlayerbotAI* botAI, BankMail::MailSendOrder const& sent)
{
    Player const* bot = botAI->GetBot();
    std::shared_ptr<BotOrders const> const orders = OrdersOf(GuidOf(bot));
    if (!sent.orderRest.empty())
    {
        // The product is in the first mail; the word of the order's last mail is only of what goes back
        if (ReadMark(sent.subject).leg == Leg::Product)
            if (Order const* order = FindOrder(orders->toMake, sent.order))
                GuildBook::Instance().PushNotice(GuidOf(bot), order->asker, "guild_order_sent");
        Brought rest;
        for (BankMail::WaitingUnits const& each : sent.orderRest)
            rest.units.push_back({each.entry, each.units});
        GuildBook::Instance().TellOrder(sent.order, GuidOf(bot), GuildOrderRules::Event::PartSent, {}, std::move(rest));
        return;
    }
    GuildOrderRules::Event const event = EventOf(ReadMark(sent.subject).leg);
    // Guilds WGU6g: a person hears that its item, or its materials, are on the way
    if (event == GuildOrderRules::Event::ProductSent || event == GuildOrderRules::Event::MaterialsReturned)
        // Guilds WGU6h: and of a gift that is on the way; of a bot asker the notice says nothing
        if (Order const* order = FindOrder(orders->toMake, sent.order);
            order && (order->byPerson || (order->kind == GuildOrderRules::Kind::Gift && order->item)))
            GuildBook::Instance().PushNotice(GuidOf(bot), order->asker,
                                             !order->byPerson                               ? "guild_gift_sent"
                                             : event == GuildOrderRules::Event::ProductSent ? "guild_order_sent"
                                                                                            : "guild_order_back");
    if (!sent.money)
    {
        GuildBook::Instance().TellOrder(sent.order, GuidOf(bot), event);
        return;
    }
    botAI->bankMail.goldOrderSent = sent.order;
    GuildBook::Instance().TellOrder(sent.order, GuidOf(bot), event, {sent.receiver, sent.money});
    NoteGiftPaid(bot, sent.money);
}

// A send without the core's clear answer: the bags, or for gold the purse, say now whether it went. A queued packet
// waits for the drain after its tick, and while the bot teleports
void SettleUnanswered(PlayerbotAI* botAI, Player const* bot)
{
    std::optional<BankMail::UnansweredSend>& open = botAI->bankMail.unansweredOrder;
    if (!open || bot->IsBeingTeleported() || open->tick == static_cast<uint32>(GameTime::GetGameTimeMS().count()))
        return;
    std::vector<uint32> const& items = open->send.items;
    auto const gone = std::count_if(items.begin(), items.end(), [bot](uint32 item)
                                    { return !bot->GetItemByGuid(ObjectGuid::Create<HighGuid::Item>(item)); });
    if (BankMail::MayHaveGone(static_cast<uint32>(items.size()), static_cast<uint32>(gone), open->moneyBefore,
                              bot->GetMoney()))
        TellSent(botAI, open->send);
    open.reset();
}

// The order's gold is sent, or may be: the view may still show the order
bool IsGoldOut(PlayerbotAI* botAI, Order const& order)
{
    BankMail::BotBankMail const& state = botAI->bankMail;
    return IsGoldGift(order) && (state.goldOrderSent == order.id ||
                                 (state.unansweredOrder && state.unansweredOrder->send.order == order.id));
}

// Each open order of the bot with its work, until `visit` says stop. One it cannot make is given up at any look, so
// its materials go back with the next mail visit
template <typename Visitor>
void ForEachWork(PlayerbotAI* botAI, Visitor&& visit)
{
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot || !botAI->KeepsPossessions())
        return;
    SettleUnanswered(botAI, bot);
    std::shared_ptr<BotOrders const> const orders = OrdersOf(GuidOf(bot));
    if (orders->asked.empty() && orders->toMake.empty())
        return;
    std::shared_ptr<Recipes::RecipeIndex const> const index = Planner::CurrentRecipeIndex();
    if (!index)
        return;
    for (OrderWork const& share : SharesOf(botAI, *orders, *index))
    {
        if (IsGoldOut(botAI, *share.order))
            continue;
        Work const work = WorkOn(botAI, bot, share, *index);
        if (work.duty.kind == Duty::Kind::GiveUp)
            GuildBook::Instance().TellOrder(share.order->id, GuidOf(bot), GuildOrderRules::Event::GaveUp);
        else if (work.duty.kind == Duty::Kind::Settle)
            GuildBook::Instance().TellOrder(share.order->id, GuidOf(bot), GuildOrderRules::Event::MaterialsReturned);
        if (!visit(bot, *orders, *share.order, work))
            return;
    }
}

std::optional<OrderMail> FindOrderMail(PlayerbotAI* botAI, std::vector<uint32> const& tried, bool atMailbox)
{
    std::optional<OrderMail> next;
    ForEachWork(
        botAI,
        [&](Player* bot, BotOrders const& orders, Order const& order, Work const& work)
        {
            if (work.duty.kind != Duty::Kind::Send || std::find(tried.begin(), tried.end(), order.id) != tried.end())
                return true;
            auto const found = orders.names.find(work.mate);
            std::string const name = found != orders.names.end() ? found->second : std::string();
            next =
                IsGoldGift(order) ? GoldMailOf(botAI, order, orders, name, atMailbox) : MailOf(bot, order, work, name);
            return !next;
        });
    return next;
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
        for (std::size_t i = 0; i < share.order->extra.size(); ++i)
            units += share.order->extra[i].entry == entry ? share.facts.extra[i] : 0;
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
    return FindOrderMail(botAI, tried, true);
}

bool HasOrderMail(PlayerbotAI* botAI)
{
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot || !botAI->KeepsPossessions())
        return false;
    // Also once the order is over: gold that went counts
    SettleUnanswered(botAI, bot);
    std::shared_ptr<BotOrders const> const orders = OrdersOf(GuidOf(bot));
    if (orders->asked.empty() && orders->toMake.empty() && orders->closed.empty())
        return false;

    time_t const now = GameTime::GetGameTime().count();
    for (Mail const* mail : bot->GetMails())
    {
        // What a visit opened and left has its worth seen: the mail errand's own rules send the bot for it
        if (!IsThere(mail, now) || now < mail->deliver_time || (mail->checked & MAIL_CHECK_MASK_READ))
            continue;
        MailFacts const facts = FactsOf(bot, mail);
        if (facts.mark.leg != Leg::None &&
            (FindOrder(orders->toMake, facts.mark.order) || FindOrder(orders->asked, facts.mark.order)))
            return true;
        if (IsLoaded(facts, mail) && JudgeHandMail(facts, *orders))
            return true;
    }
    return FindOrderMail(botAI, {}, false).has_value();
}

void NoteOrderSend(PlayerbotAI* botAI, BankMail::MailSendOrder const& sent, BankMail::SendWord word)
{
    if (!sent.order)
        return;
    if (word == BankMail::SendWord::Sent)
        TellSent(botAI, sent);
    // Gold that came in meanwhile makes a sent mail of gold look refused
    else if (word == BankMail::SendWord::Unanswered || (word == BankMail::SendWord::Core && sent.money))
        botAI->bankMail.unansweredOrder =
            BankMail::UnansweredSend{sent, botAI->bankMail.mailData.moneyBefore, botAI->bankMail.mailData.stepTick};
}

MailRead ReadOrderMail(Player* bot, Mail const* mail)
{
    if (mail->messageType != MAIL_NORMAL)
        return {};
    MailFacts const facts = FactsOf(bot, mail);
    return IsLoaded(facts, mail) ? JudgeMail(facts, *OrdersOf(GuidOf(bot))) : MailRead{};
}

bool TellOrderMails(Player* bot)
{
    bool pending = false;
    time_t const now = GameTime::GetGameTime().count();
    for (Mail const* mail : bot->GetMails())
    {
        if (!IsThere(mail, now) || now < mail->deliver_time)
            continue;
        MailRead const read = ReadOrderMail(bot, mail);
        if (!read.tell || read.step == MailStep::SendBack)
            continue;
        Brought const brought = read.hand == HandMail::Accepted ? Brought{mail->messageID, read.units} : Brought{};
        GuildBook::Instance().TellOrder(read.order, GuidOf(bot), *read.tell, {}, brought);
        pending = pending || read.step == MailStep::Tell;
    }
    return pending;
}

void TellReturn(Player* bot, uint32 mailId)
{
    Mail const* mail = bot->GetMail(mailId);
    if (!mail)
        return;
    MailRead const read = ReadOrderMail(bot, mail);
    if (read.step != MailStep::SendBack)
        return;
    // The materials of an order that ended before they were taken out are no HandMail
    std::shared_ptr<BotOrders const> const orders = OrdersOf(GuidOf(bot));
    Order const* order = FindOrder(orders->toMake, read.order);
    if (read.hand == HandMail::None && !(order && order->byPerson))
        return;
    bool const missing = read.hand == HandMail::Short;
    GuildBook::Instance().PushNotice(GuidOf(bot), mail->sender, missing ? "guild_order_short" : "guild_order_back",
                                     missing ? read.units : std::vector<Material>{});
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
