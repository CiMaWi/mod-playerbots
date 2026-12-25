/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GuildOrderWish.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>

#include "AuctionBuyList.h"
#include "AuctionIndex.h"
#include "AuctionPricing.h"
#include "AuctionVisit.h"
#include "BankMailState.h"
#include "Chat.h"
#include "GameTime.h"
#include "GuildBankVisit.h"
#include "GuildBook.h"
#include "GuildOrderBoard.h"
#include "ItemTemplate.h"
#include "Log.h"
#include "MailRules.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "PlannerRecipes.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "RandomPlayerbotMgr.h"
#include "RecipeIndex.h"
#include "SkillPathLive.h"
#include "SkillPathTypes.h"
#include "StringConvert.h"
#include "StringFormat.h"
#include "TestConstraints.h"
#include "ThreadCheck.h"
#include "Tokenize.h"

namespace Guilds
{
using namespace GuildOrderRules;

namespace
{
static_assert(ORDER_STACKS == BankMail::SEND_ITEMS_MAX);

// What a new item of the kind lets the core mail (WorldSession::HandleSendMail)
bool Mailable(ItemTemplate const* proto)
{
    return proto->Bonding != BIND_WHEN_PICKED_UP && proto->Bonding != BIND_QUEST_ITEM && !proto->Duration &&
           !proto->HasFlag(ITEM_FLAG_CONJURED);
}

// The market as the bot may use it: the lots of its side's house, none of its own
struct Market
{
    std::shared_ptr<AuctionIndex::Snapshot const> index;
    uint8 house = 0;  // 0: the bot goes to no auctioneer
    uint32 seller = 0;
    int64 now = 0;

    explicit Market(PlayerbotAI* botAI) : index(AuctionIndex::Current())
    {
        Player* bot = botAI->GetBot();
        seller = bot->GetGUID().GetCounter();
        now = GameTime::GetGameTime().count();
        if (TestConstraints::AuctionStopsOffered(botAI->testConstraints))
            house = bot->GetTeamId() == TEAM_ALLIANCE ? AuctionRules::HOUSE_ALLIANCE : AuctionRules::HOUSE_HORDE;
    }

    std::vector<Lot> LotsOf(uint32 entry) const
    {
        std::vector<Lot> lots;
        AuctionIndex::ItemEntry const* known = index && house ? index->Find(entry) : nullptr;
        if (!known)
            return lots;
        AuctionMemory::SellerMemory const memory = AuctionMemory::MemoryOf(seller);
        for (AuctionIndex::OfferLine const& offer : known->offers.cheapest)
        {
            bool const own =
                std::any_of(memory.listings.begin(), memory.listings.end(),
                            [&offer](AuctionMemory::Listing const& listing) { return listing.auctionId == offer.id; });
            if (offer.houseId == house && offer.buyout && offer.count && offer.endTime >= now && !own &&
                !AuctionIndex::Gone(offer.id))
                lots.push_back({(uint64(offer.buyout) + offer.count - 1) / offer.count, offer.count});
        }
        return lots;
    }

    // A unit's market value: its typical price, at least what a vendor pays for it
    uint64 WorthOf(ItemTemplate const* proto) const
    {
        AuctionIndex::ItemEntry const* known = index ? index->Find(proto->ItemId) : nullptr;
        return std::max<uint64>({known ? known->typical.unitPrice : 0, proto->SellPrice, 1});
    }
};

// The units the bot last saw in its guild's bank
uint32 BankedUnits(PlayerbotAI* botAI, uint32 entry)
{
    std::shared_ptr<BankMail::GuildBankState const> const known = botAI->bankMail.guildBank;
    if (!known || known->guild != botAI->GetBot()->GetGuildId())
        return 0;
    uint32 units = 0;
    for (BankMail::GuildBankTab const& tab : known->tab)
        for (GuildBankRules::TabStack const& stack : tab.stacks)
            if (stack.entry == entry)
                units += stack.count;
    return units;
}

std::optional<WishRecipe> RecipeFor(PlayerbotAI* botAI, Market const& market, AuctionRules::BuyLine const& line,
                                    Recipes::Recipe const& recipe, uint64 purse)
{
    ItemTemplate const* product = sObjectMgr->GetItemTemplate(line.item);
    std::vector<StackedUnits> reagents;
    for (Recipes::ItemCount const& reagent : recipe.reagents)
    {
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(reagent.item);
        if (!proto || !Mailable(proto))
            return std::nullopt;
        reagents.push_back({reagent.count, proto->GetMaxStackSize()});
    }
    uint32 const casts = CastsThatFit(line.units, {recipe.productCount, product->GetMaxStackSize()}, reagents);
    if (!casts)
        return std::nullopt;

    Player* bot = botAI->GetBot();
    SkillPath::Path const* path = Planner::KeptPath(botAI);
    WishRecipe wish;
    wish.spell = recipe.spell;
    wish.units = std::min(line.units, casts * recipe.productCount);
    wish.postage = BankMail::Postage(MaterialStacks(reagents, casts));
    std::vector<Supply> supplies;
    for (Recipes::ItemCount const& reagent : recipe.reagents)
    {
        SkillPath::Material const* used = path ? SkillPath::MaterialOf(*path, reagent.item) : nullptr;
        Supply supply;
        supply.units = reagent.count * casts;
        supply.atHand = OwnOf(OwnInBags(bot, reagent.item), used ? used->used : 0);
        supply.banked = BankedUnits(botAI, reagent.item);
        supply.worthEach = market.WorthOf(sObjectMgr->GetItemTemplate(reagent.item));
        supply.lots = market.LotsOf(reagent.item);
        supplies.push_back(std::move(supply));
        wish.materials.push_back({reagent.item, reagent.count * casts});
    }
    wish.weighed = Weigh(supplies, purse, wish.postage);
    wish.offer = LimitOf(CostOf(market.LotsOf(line.item), wish.units), AuctionRules::CeilingOf(line), wish.units);
    return wish;
}

// A herb or an ore that a guildmate may gather; none when the bot can gather it itself
std::optional<WishRecipe> GatherFor(Player const* bot, Recipes::RecipeIndex const& index,
                                    AuctionRules::BuyLine const& line, uint32 stackSize)
{
    Recipes::NodeRow const* easiest = nullptr;
    for (std::size_t const at : index.NodesOf(line.item))
    {
        Recipes::NodeRow const& node = index.Nodes()[at];
        if ((node.skill == SKILL_HERBALISM || node.skill == SKILL_MINING) &&
            (!easiest || node.reqSkill < easiest->reqSkill))
            easiest = &node;
    }
    if (!easiest || !line.units)
        return std::nullopt;

    WishRecipe wish;
    wish.kind = Kind::Gather;
    wish.skill = easiest->skill;
    wish.reqSkill = std::max<uint32>(easiest->reqSkill, 1);
    if (bot->GetSkillValue(wish.skill) >= wish.reqSkill)
        return std::nullopt;
    wish.units = std::min(line.units, ORDER_STACKS * std::max<uint32>(stackSize, 1));
    return wish;
}

// A material the bot's path uses only at a later skill is not wanted now
bool WantedNow(Player const* bot, SkillPath::Path const* path, AuctionRules::BuyLine const& line)
{
    if (line.auctionId || line.owner == AuctionRules::LineOwner::Order)
        return false;
    SkillPath::Material const* material =
        path && line.owner == AuctionRules::LineOwner::Path ? SkillPath::MaterialOf(*path, line.item) : nullptr;
    return !material || bot->GetSkillValue(material->skill) >= material->dueSkill;
}

std::string Describe(Order const& order)
{
    return Acore::StringFormat("order {} {}, item {} x{}, spell {}, asker {}, crafter {}, materials {}", order.id,
                               StateWord(order.state), order.item, order.units, order.spell, order.asker, order.crafter,
                               WriteMaterials(order.materials));
}

Player* OnlineBot(ChatHandler* handler, char const* verb, std::vector<std::string_view> const& words)
{
    Player* bot = words.empty() ? nullptr : ObjectAccessor::FindPlayerByName(std::string(words[0]));
    if (bot && sRandomPlayerbotMgr.IsRandomBot(bot) && GET_PLAYERBOT_AI(bot))
        return bot;
    handler->SendErrorMessage("GUILDS order {}: refused, wants an online random bot", verb);
    return nullptr;
}
}  // namespace

Wish WishOf(PlayerbotAI* botAI, std::vector<AuctionRules::BuyLine> const& lines, uint64 purse)
{
    Player* bot = botAI->GetBot();
    Wish wish;
    wish.asker = bot->GetGUID().GetCounter();
    std::shared_ptr<Recipes::RecipeIndex const> const index = Planner::CurrentRecipeIndex();
    if (!index)
        return wish;

    Market const market(botAI);
    SkillPath::Path const* path = Planner::KeptPath(botAI);
    for (AuctionRules::BuyLine const& line : lines)
    {
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(line.item);
        if (!proto || !WantedNow(bot, path, line))
            continue;

        WishLine made;
        made.item = line.item;
        made.mailable = Mailable(proto);
        bool ownWork = false;
        for (std::size_t const at : index->MadeBy(line.item))
        {
            Recipes::Recipe const& recipe = index->Recipes()[at];
            if (Recipes::IsScrollKey(recipe.spell) || recipe.product != line.item || !recipe.productCount ||
                recipe.reagents.empty())
                continue;
            ownWork = ownWork || bot->HasSpell(recipe.spell);
            if (std::optional<WishRecipe> each = RecipeFor(botAI, market, line, recipe, purse))
                made.recipes.push_back(std::move(*each));
        }
        // Behind the recipes: a line is crafted before it is gathered
        if (std::optional<WishRecipe> gather = GatherFor(bot, *index, line, proto->GetMaxStackSize()))
            made.recipes.push_back(std::move(*gather));
        if (!ownWork && !made.recipes.empty())
            wish.lines.push_back(std::move(made));
    }
    return wish;
}

void LookForOrder(PlayerbotAI* botAI, std::vector<AuctionRules::BuyLine> const& lines, uint64 purse)
{
    Player* bot = botAI->GetBot();
    if (lines.empty() || !bot->GetGuildId() || !View()->contains(bot->GetGuildId()) ||
        OpenOf(OrdersOf(bot->GetGUID().GetCounter())->asked, Kind::Craft) >= ASKER_MOST_OPEN)
        return;

    Wish wish = WishOf(botAI, lines, purse);
    if (!wish.lines.empty())
        GuildBook::Instance().PushWish(std::move(wish));
}

void AddOrderLines(PlayerbotAI* botAI, std::vector<AuctionRules::BuyLine>& lines,
                   std::function<uint32(uint32)> const& held, std::function<uint32(uint32)> const& vendor)
{
    std::shared_ptr<BotOrders const> const orders = OrdersOf(botAI->GetBot()->GetGUID().GetCounter());
    if (orders->asked.empty())
        return;

    Market const market(botAI);
    std::set<uint32> bought;  // two orders of one material are one line
    std::vector<AuctionRules::BuyLine> materials;
    for (Order const& order : orders->asked)
    {
        auto const line =
            std::find_if(lines.begin(), lines.end(), [&order](AuctionRules::BuyLine const& each)
                         { return each.item == order.item && !each.auctionId && AuctionRules::CeilingOf(each); });
        if (line == lines.end())
            continue;

        uint64 const limit =
            LimitOf(CostOf(market.LotsOf(order.item), order.units), AuctionRules::CeilingOf(*line), order.units);
        line->units = OwnOf(line->units, order.units);
        if (order.state != State::Asked)
            continue;

        uint64 worth = 0;
        uint32 stacks = 0;
        for (Material const& each : order.materials)
            if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(each.entry))
            {
                worth += market.WorthOf(proto) * each.units;
                stacks += StacksFor(each.units, proto->GetMaxStackSize());
            }
        for (Material const& each : order.materials)
        {
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(each.entry);
            uint32 const lacking = OwnOf(AskedUnits(*orders, each.entry), held(each.entry));
            if (!proto || !lacking || !bought.insert(each.entry).second)
                continue;
            uint64 const most = MaterialLimit(market.WorthOf(proto), worth, BankMail::Postage(stacks), limit);
            uint32 const stocked = vendor(each.entry);
            materials.push_back(
                AuctionRules::LineOf(AuctionRules::LineOwner::Order, each.entry, lacking, static_cast<double>(most),
                                     stocked ? static_cast<double>(stocked) : -1.0, 1.0f, proto->SellPrice));
        }
    }
    lines.insert(lines.end(), materials.begin(), materials.end());
}

bool HandleOrderAskCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("HandleOrderAskCommand");
    constexpr std::string_view UNITS = "units=";
    constexpr double ANY_PRICE = 1e9;  // copper a unit
    std::vector<std::string_view> const words = Acore::Tokenize(args ? args : "", ' ', false);
    Player* bot = OnlineBot(handler, "ask", words);
    if (!bot)
        return false;

    uint32 const item = words.size() > 1 ? Acore::StringTo<uint32>(words[1]).value_or(0) : 0;
    uint32 const units = words.size() > 2 && words[2].starts_with(UNITS)
                             ? Acore::StringTo<uint32>(words[2].substr(UNITS.size())).value_or(0)
                             : 1;
    if (!sObjectMgr->GetItemTemplate(item) || !units)
    {
        handler->SendErrorMessage("GUILDS order ask: wants <bot> <item> and maybe units=<number>");
        return false;
    }

    Wish const wish = WishOf(
        GET_PLAYERBOT_AI(bot),
        {AuctionRules::LineOf(AuctionRules::LineOwner::Use, item, units, ANY_PRICE, -1.0, 1.0f, 0)}, bot->GetMoney());
    std::string reply;
    if (wish.lines.empty())
        reply = Acore::StringFormat("FIXTURE order {}: gap, no recipe or node for a guildmate", bot->GetName());
    else
    {
        Chosen const chosen = GuildBook::Instance().AskFor(wish);
        reply = chosen.answer == Ask::Ask
                    ? Acore::StringFormat("FIXTURE order {}: ok, {}", bot->GetName(), Describe(chosen.order))
                    : Acore::StringFormat("FIXTURE order {}: gap, {}; {}", bot->GetName(), AskWord(chosen.answer),
                                          Describe(chosen.order));
    }
    LOG_INFO("playerbots", "{}", reply);
    handler->SendSysMessage(reply);
    return true;
}

bool HandleOrderAgeCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("HandleOrderAgeCommand");
    std::vector<std::string_view> const words = Acore::Tokenize(args ? args : "", ' ', false);
    Player* bot = OnlineBot(handler, "age", words);
    if (!bot)
        return false;

    uint32 const hours = words.size() > 1 ? Acore::StringTo<uint32>(words[1]).value_or(0) : 0;
    if (!hours || hours > 30 * 24)
    {
        handler->SendErrorMessage("GUILDS order age: wants <bot> <hours>, at most 720");
        return false;
    }

    uint32 const aged = GuildBook::Instance().AgeOrders(bot->GetGUID().GetCounter(), hours * GuildRules::HOUR);
    std::string const reply = Acore::StringFormat("FIXTURE order {}: {}, {} open orders aged {} h", bot->GetName(),
                                                  aged ? "ok" : "gap", aged, hours);
    LOG_INFO("playerbots", "{}", reply);
    handler->SendSysMessage(reply);
    return true;
}

bool HandleOrderListCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("HandleOrderListCommand");
    Player* bot = OnlineBot(handler, "list", Acore::Tokenize(args ? args : "", ' ', false));
    if (!bot)
        return false;

    std::shared_ptr<BotOrders const> const orders = OrdersOf(bot->GetGUID().GetCounter());
    handler->PSendSysMessage("GUILDS orders of {}: {} asked, {} to make", bot->GetName(), orders->asked.size(),
                             orders->toMake.size());
    for (std::vector<Order> const* side : {&orders->asked, &orders->toMake})
        for (Order const& order : *side)
            handler->PSendSysMessage("  {}", Describe(order));
    return true;
}
}  // namespace Guilds
