/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "AmmoFit.h"
#include "AuctionBuyList.h"
#include "AuctionVisit.h"
#include "BankMailState.h"
#include "BudgetValues.h"
#include "BuyPriceRules.h"
#include "ChatHelper.h"
#include "Creature.h"
#include "DBCStores.h"
#include "EnchantPieces.h"
#include "ErrandRules.h"
#include "EventLog.h"
#include "EventLogFormat.h"
#include "GearWorthInput.h"
#include "GearWorthRules.h"
#include "GuildOrderAsk.h"
#include "GuildOrderBoard.h"
#include "InventorySlots.h"
#include "ItemDemandShop.h"
#include "ItemUsageValue.h"
#include "LoadoutBuy.h"
#include "LoadoutSwap.h"
#include "Log.h"
#include "NewRpgErrandInternal.h"
#include "ObjectMgr.h"
#include "ObjectiveTokens.h"
#include "PlannerIndexViews.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "ProfessionConfig.h"
#include "PvpCatalogue.h"
#include "RandomPlayerbotMgr.h"
#include "ScrollWorthRules.h"
#include "SkillPathLive.h"
#include "UpkeepIndex.h"
#include "UpkeepNeedRules.h"
#include "UpkeepRules.h"
#include "VendorBuyRules.h"
#include "WorldLog.h"

// The one buy list at the errand's vendor: the live source of VendorBuyRules.h's walk
namespace NewRpgInternal
{
// Lots of one vendor row through the core's purchase (Player::BuyItemFromVendorSlot: count is lots, the price the
// game's with the reputation discount; it rechecks every cost and the bag room), judged by the item count because its
// return is no success flag. One call for all lots, then lot by lot when that fails (the bags hold fewer), up to the
// first failure. Returns the lots bought
uint32 BuyLots(Player* bot, Creature* vendor, uint32 slot, uint32 item, uint32 lots)
{
    uint32 const before = bot->GetItemCount(item, false);
    bot->BuyItemFromVendorSlot(vendor->GetGUID(), slot, item, static_cast<uint8>(lots), NULL_BAG, NULL_SLOT);
    if (bot->GetItemCount(item, false) > before)
        return lots;

    uint32 bought = 0;
    for (; lots > 1 && bought < lots; ++bought)
    {
        uint32 const count = bot->GetItemCount(item, false);
        bot->BuyItemFromVendorSlot(vendor->GetGUID(), slot, item, 1, NULL_BAG, NULL_SLOT);
        if (bot->GetItemCount(item, false) <= count)
            break;
    }
    return bought;
}

namespace
{
using VendorBuy::Line;
using VendorBuy::Need;

bool IsGear(ItemTemplate const* proto) { return proto->Class == ITEM_CLASS_WEAPON || proto->Class == ITEM_CLASS_ARMOR; }

bool IsEquipUsage(ItemUsage usage)
{
    return usage == ITEM_USAGE_REPLACE || usage == ITEM_USAGE_EQUIP || usage == ITEM_USAGE_BAD_EQUIP ||
           usage == ITEM_USAGE_BROKEN_EQUIP;
}

class VendorSource
{
public:
    VendorSource(PlayerbotAI* ai, Creature* seller, bool wasRepaired, uint32 mountRank)
        : botAI(ai),
          bot(ai->GetBot()),
          vendor(seller),
          items(seller->GetVendorItems()),
          discount(bot->GetReputationPriceDiscount(seller)),
          index(Planner::UpkeepIndexReady() ? Planner::CurrentUpkeepIndex() : nullptr),
          repaired(wasRepaired),
          plannedMount(mountRank),
          ammoKind(WornAmmoKind())
    {
    }

    uint64 Money() const { return bot->GetMoney(); }

    // Without a needs list nothing is spendable
    uint64 Kept() const
    {
        std::shared_ptr<UpkeepNeeds::VisitNeeds const> const now = index ? ErrandNeeds(botAI, index) : nullptr;
        return now ? UpkeepNeeds::MarketKept(now->needs) : std::numeric_limits<uint64>::max();
    }

    std::size_t Rows(Need need)
    {
        switch (need)
        {
            case Need::Stock:
                return index && ItemCount() ? ReadStock() : 0;
            case Need::Ammo:
                return index && ItemCount() && WornAmmoKind() != ammoKind ? ReadNewAmmo() : 0;
            case Need::Mount:
                return index && ItemCount() ? 1 : 0;
            case Need::PvpGear:
                return index ? ReadPvp() : 0;
            case Need::Token:
                return 1;
            case Need::Bag:
                return index ? 1 : 0;
            case Need::Shelf:
                return ReadShelf();
            case Need::Craft:
            {
                BankMail::TownRun const& run = botAI->bankMail.townRun;
                return items && run.recipe && !run.crafted ? run.vendor.size() : 0;
            }
            default:
                return 0;
        }
    }

    uint32 Times(Need need, std::size_t row) const
    {
        return need == Need::Shelf && shelf[row].proto->Class == ITEM_CLASS_CONSUMABLE
                   ? VendorBuy::SHELF_CONSUMABLE_BUYS
                   : 1;
    }

    std::optional<Line> Read(Need need, std::size_t row)
    {
        switch (need)
        {
            case Need::Stock:
            case Need::Ammo:
                return StockLine(row);
            case Need::Mount:
                return MountLine();
            case Need::PvpGear:
            case Need::Token:
            {
                Line line;
                line.need = need;
                line.otherCurrency = true;
                line.row = row;
                return line;
            }
            case Need::Bag:
                return BagLine();
            case Need::Shelf:
                return ShelfLine(row);
            case Need::Craft:
                return CraftLine(row);
            default:
                return std::nullopt;
        }
    }

    bool Buy(Line const& line)
    {
        switch (line.need)
        {
            case Need::Stock:
                return BuyStock(line);
            case Need::Mount:
                return BuyMount(line);
            case Need::PvpGear:
                // The world thread rechecks every cost and writes the rows
                Loadout::QueuePurchase(bot, pvp[line.row].seller, pvp[line.row].choice);
                return true;
            case Need::Token:
                ObjectiveTokens::BuyAt(botAI, vendor);
                return true;
            case Need::Bag:
                return BuyBag(line);
            case Need::Shelf:
                return BuyShelf(line);
            case Need::Craft:
                return BuyCraft(line);
            default:
                return false;
        }
    }

    void Short(Line const& line)
    {
        switch (line.need)
        {
            case Need::Mount:
                SkipMount("budget", line.item);
                break;
            case Need::Bag:
            {
                float const price = static_cast<float>(VendorBuy::PriceOf(line, 1));
                WorldLog::Decision(
                    bot, WorldLogFormat::DecisionKind::Upkeep, "bag", "reserve", price,
                    {{"money", static_cast<float>(bot->GetMoney())}, {"reserve", static_cast<float>(Kept())}});
                ProbeBag("reserve", line.item, static_cast<uint32>(VendorBuy::PriceOf(line, 1)));
                break;
            }
            case Need::Craft:
                WriteReagent(line, 0, 0, 0);
                break;
            default:
                break;
        }
    }

    std::vector<GearWorth::Offer> GearOffers()
    {
        std::vector<GearWorth::Offer> offers;
        offered.clear();
        // A bought item is worn at once (R4): nothing is bought where the equip pass would refuse
        if (!items || (!sPlayerbotAIConfig.AutoEquipUpgradeLoot && !sRandomPlayerbotMgr.IsRandomBot(bot)) ||
            Loadout::GearUpkeepHeld(bot))
            return offers;
        std::optional<AuctionRules::CopperWeight> weight;
        for (std::size_t slot = 0; slot < items->m_items.size(); ++slot)
        {
            VendorItem const* const row = items->m_items[slot];
            ItemTemplate const* const proto = sObjectMgr->GetItemTemplate(row->item);
            // A carried copy that could not be worn would be bought again
            if (!proto || !IsGear(proto) || row->ExtendedCost || bot->HasItemCount(proto->ItemId) ||
                !InStock(row, proto) || !IsEquipUsage(UsageOf(proto->ItemId)))
                continue;
            ItemUsage const upgrade =
                botAI->GetAiObjectContext()->GetValue<ItemUsage>("item upgrade", std::to_string(proto->ItemId))->Get();
            if (upgrade != ITEM_USAGE_EQUIP && upgrade != ITEM_USAGE_REPLACE)
                continue;
            std::optional<GearWorth::LiveInput> const input = GearWorth::ReadInput(botAI, proto, 0);
            if (!input)
                continue;
            if (!weight)
                weight = Planner::CopperWeightOf(botAI);

            GearWorth::Offer offer;
            offer.item = proto->ItemId;
            offer.slot = input->slot;
            offer.slots = input->slots;
            offer.worth = GearWorth::Worth(input->worth);
            offer.price = GoldOf(proto);
            offer.ceiling = GearWorth::CeilingOf(offer.worth, 0, *weight);
            offers.push_back(offer);
            offered.push_back({proto, static_cast<uint32>(slot)});
        }
        return offers;
    }

    // The worn pieces' offers and the stored PvP set's (VL22): gold only, the bot's level and standing met
    std::array<std::vector<GearWorth::Offer>, 2> EnchantOffers(uint64 spendable)
    {
        std::array<std::vector<GearWorth::Offer>, 2> offers;
        offered.clear();
        if (!items || Loadout::GearUpkeepHeld(bot))
            return offers;
        std::optional<EnchantPieces::ScrollReader> reader;
        for (std::size_t slot = 0; slot < items->m_items.size(); ++slot)
        {
            VendorItem const* const row = items->m_items[slot];
            ItemTemplate const* const proto = sObjectMgr->GetItemTemplate(row->item);
            if (!EnchantPieces::IsUpgrade(proto) || row->ExtendedCost || bot->HasItemCount(proto->ItemId) ||
                bot->CanUseItem(proto) != EQUIP_ERR_OK || !InStock(row, proto))
                continue;
            if (!reader)
                reader.emplace(botAI, spendable);
            for (EnchantPieces::ScrollReader::Target const& target : reader->UpgradesOf(proto))
                offers[target.stored ? 1 : 0].push_back(ScrollWorth::OfferOf(
                    proto->ItemId, target.slot, target.worth, GoldOf(proto), reader->Weight(), target.bound));
            offered.push_back({proto, static_cast<uint32>(slot)});
        }
        return offers;
    }

    bool BuyOffer(Need need, GearWorth::Offer const& offer, uint64 spendable)
    {
        auto const at = std::find_if(offered.begin(), offered.end(),
                                     [&offer](ShelfRow const& row) { return row.proto->ItemId == offer.item; });
        if (at == offered.end() || !BuyOne(at->proto, at->slot))
            return false;
        LogOffer("buy", "under_worth", offer, spendable);
        if (need == Need::Gear)
            botAI->DoSpecificAction("equip upgrades packet action");
        return true;
    }

    void GearRefused(std::vector<GearWorth::Offer> const& offers, std::vector<GearWorth::Refusal> const& refusals,
                     uint64 spendable) const
    {
        for (GearWorth::Refusal const& refusal : refusals)
            LogOffer("skip", refusal.noGold ? "no_gold" : "over_worth", offers[refusal.offer], spendable);
    }

private:
    struct ShelfRow
    {
        ItemTemplate const* proto;
        uint32 slot;  // the vendor's row
    };

    struct PvpPick
    {
        ObjectGuid seller;
        LoadoutRules::BuyChoice choice;
    };

    uint32 ItemCount() const { return items ? items->GetItemCount() : 0; }

    // The vendor's first row of the item payable in gold alone, or the row count when it has none
    uint32 GoldRowOf(uint32 item) const
    {
        uint32 slot = 0;
        while (slot < ItemCount() && (items->GetItem(slot)->item != item || items->GetItem(slot)->ExtendedCost))
            ++slot;
        return slot;
    }

    bool InStock(VendorItem const* row, ItemTemplate const* proto) const
    {
        return !row->maxcount || vendor->GetVendorItemCurrentCount(row) >= proto->BuyCount;
    }

    uint32 GoldOf(ItemTemplate const* proto) const
    {
        return BuyPriceRules::GoldCharged(proto->BuyPrice, discount, false, false);
    }

    ItemUsage UsageOf(uint32 item) const
    {
        return botAI->GetAiObjectContext()->GetValue<ItemUsage>("item usage", item)->Get();
    }

    Line LineOf(Need need, ItemTemplate const* proto, uint32 lots, uint64 share, std::size_t row) const
    {
        Line line;
        line.need = need;
        line.item = proto->ItemId;
        line.wanted = lots;
        line.lots = lots;
        line.buyPrice = proto->BuyPrice;
        line.discount = discount;
        line.share = share;
        line.row = row;
        return line;
    }

    // One lot of a gear, enchant or shelf row
    bool BuyOne(ItemTemplate const* proto, uint32 slot) const
    {
        if (!BuyLots(bot, vendor, slot, proto->ItemId, 1))
            return false;
        botAI->TellMaster("Buying " + ChatHelper::FormatItem(proto));
        return true;
    }

    void LogOffer(std::string_view choice, std::string_view reason, GearWorth::Offer const& offer,
                  uint64 spendable) const
    {
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Gear, choice, reason, static_cast<float>(offer.worth),
                           {{"price", static_cast<float>(offer.price)},
                            {"ceiling", static_cast<float>(offer.ceiling)},
                            {"spare", static_cast<float>(spendable)}},
                           offer.item);
    }

    // The supplies (upkeep WU6, §3.6): the needs from a fresh snapshot, since the sell and the repair changed the gold,
    // each stock in Fund's order. A part repair leaves worn gear priced in the list: it already spent what the gold
    // pays, so the shopping is planned without it
    std::size_t ReadStock()
    {
        visit = ErrandNeeds(botAI, index);
        Planner::Snapshot const* snapshot = &visit->snapshot;
        needs = &visit->needs;
        if (repaired && visit->snapshot.repairCost)
        {
            own = visit->snapshot;
            own->repairCost = 0;
            ownNeeds = Planner::ComputeErrandNeeds(botAI, *own, *index);
            snapshot = &*own;
            needs = &*ownNeeds;
        }
        stock = UpkeepNeeds::PlanShopping(*needs, *index, *snapshot, vendor->GetEntry());
        UpkeepNeeds::DropRefused(stock, BankMail::RefusedNow(botAI));
        return stock.size();
    }

    // The kind of ammunition the worn ranged weapon fires, 0 for none
    uint32 WornAmmoKind() const
    {
        Item const* const ranged = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_RANGED);
        return AmmoFit::KindOf(ranged ? ranged->GetTemplate() : nullptr);
    }

    // The ammunition lines alone, for the weapon the bot wears now. The trip's plan set gold aside for the old
    // weapon's ammunition, so these are not held to it
    std::size_t ReadNewAmmo()
    {
        own = Planner::FillSnapshot(bot, 0);
        if (repaired)
            own->repairCost = 0;
        ownNeeds = Planner::ComputeErrandNeeds(botAI, *own, *index, false);
        needs = &*ownNeeds;
        stock = UpkeepNeeds::PlanShopping(*needs, *index, *own, vendor->GetEntry());
        std::erase_if(stock, [](UpkeepNeeds::ShopLine const& each) { return each.kind != Planner::UpkeepStock::Ammo; });
        UpkeepNeeds::DropRefused(stock, BankMail::RefusedNow(botAI));
        return stock.size();
    }

    void WriteTool(UpkeepNeeds::ShopLine const& each, Professions::Choice choice, Professions::Reason reason,
                   uint64 copper) const
    {
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Profession, Professions::ChoiceWord(choice),
                           Professions::ReasonWord(reason), static_cast<float>(copper),
                           {{"price", static_cast<float>(each.wanted)},
                            {"funded", static_cast<float>(each.funded)},
                            {"gold", static_cast<float>(bot->GetMoney())}},
                           each.item);
    }

    // The supply's line, or its skip row: gold short, not sold here, sold out
    std::optional<Line> StockLine(std::size_t at) const
    {
        UpkeepNeeds::ShopLine const& each = stock[at];
        bool const tool = each.kind == Planner::UpkeepStock::Tool;
        std::string_view const word = ItemUse::ViewShopLine(each).word;
        if (each.outcome == UpkeepNeeds::ShopOutcome::Budget)
        {
            if (tool)
                WriteTool(each, Professions::Choice::Skip, Professions::Reason::GoldShort, each.wanted);
            else
                WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "skip", "budget",
                                   static_cast<float>(each.wanted),
                                   {{word, static_cast<float>(each.units)},
                                    {"funded", static_cast<float>(each.funded)},
                                    {"gold", static_cast<float>(bot->GetMoney())}},
                                   each.item);
            return std::nullopt;
        }

        uint32 const slot = each.outcome == UpkeepNeeds::ShopOutcome::Buy ? GoldRowOf(each.item) : ItemCount();
        ItemTemplate const* const proto = slot < ItemCount() ? sObjectMgr->GetItemTemplate(each.item) : nullptr;
        uint32 lots = proto ? each.lots : 0;
        if (proto && items->GetItem(slot)->maxcount)
            lots = std::min(lots, vendor->GetVendorItemCurrentCount(items->GetItem(slot)) / each.lotSize);
        if (lots)
            return LineOf(Need::Stock, proto, lots, each.funded, at);

        if (tool)
            WriteTool(each, Professions::Choice::Skip, Professions::Reason::NoSource, each.wanted);
        else
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "skip", proto ? "sold_out" : "not_sold",
                               static_cast<float>(each.wanted),
                               {{word, static_cast<float>(each.units)}, {"target", static_cast<float>(each.target)}},
                               each.item);
        return std::nullopt;
    }

    bool BuyStock(Line const& line)
    {
        UpkeepNeeds::ShopLine const& each = stock[line.row];
        bool const tool = each.kind == Planner::UpkeepStock::Tool;
        auto const [word, fundWord, fund] = ItemUse::ViewShopLine(each);
        uint32 const before = bot->GetMoney();
        uint32 const bought = BuyLots(bot, vendor, GoldRowOf(line.item), line.item, line.lots);
        uint32 const paid = before > bot->GetMoney() ? before - bot->GetMoney() : 0;
        if (each.need < needs->needs.size())
            SpendFunded(botAI, needs->needs[each.need], paid);
        if (!bought)
        {
            // Economy 2 ED12: with the bags full the kind is not offered again until a lot fits
            uint32 const free = WorldTravel::FreeGeneralSlots(bot);
            BankMail::ShopRefused(botAI->bankMail.unspent.shop, {Planner::StockBit(each.kind), each.item, each.lotSize},
                                  free);
            if (tool)
                WriteTool(each, Professions::Choice::Skip, Professions::Reason::Access, each.copper);
            else
                WorldLog::Decision(
                    bot, WorldLogFormat::DecisionKind::Upkeep, "skip", "refused", static_cast<float>(each.copper),
                    {{word, static_cast<float>(each.units)}, {"free_slots", static_cast<float>(free)}}, each.item);
            return false;
        }

        Planner::NoteErrandGot(botAI, Planner::Goals::ErrandPurpose::Stock);
        if (tool)
        {
            // A tool line of a recipe item is the skill path's recipe (WR14b)
            ItemTemplate const* const proto = sObjectMgr->GetItemTemplate(each.item);
            bool const recipe = proto && proto->Class == ITEM_CLASS_RECIPE;
            WriteTool(each, recipe ? Professions::Choice::Recipe : Professions::Choice::Tool,
                      Professions::Reason::Access, paid);
        }
        else
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "buy", each.due ? "stock_low" : "top_up",
                               static_cast<float>(paid),
                               {{word, static_cast<float>(bought * each.lotSize)},
                                {"target", static_cast<float>(each.target)},
                                {fundWord, static_cast<float>(fund)}},
                               each.item);
        return true;
    }

    void SkipMount(char const* reason, uint32 item) const
    {
        WorldLog::Decision(
            bot, WorldLogFormat::DecisionKind::Upkeep, "skip", reason, static_cast<float>(ride->copper),
            {{"funded", static_cast<float>(ride->funded)}, {"gold", static_cast<float>(bot->GetMoney())}}, item);
    }

    // The mount of the riding rank bought by worth, when this vendor sells one the bot may use (upkeep §3.8, WU14).
    // Only a stop planned for a mount says why there is nothing to buy
    std::optional<Line> MountLine()
    {
        visit = ErrandNeeds(botAI, index);
        Planner::Snapshot const& snapshot = visit->snapshot;
        needs = &visit->needs;
        uint32 item = 0;
        ride = nullptr;
        for (UpkeepNeeds::Need const& each : needs->needs)
        {
            rank = each.kind == UpkeepKind::Riding ? UpkeepNeeds::BoughtRank(*needs, each.item) : nullptr;
            item = rank ? UpkeepNeeds::MountSoldBy(*index, snapshot.race, snapshot.cls, *rank, vendor->GetEntry()) : 0;
            if (item)
            {
                ride = &each;
                break;
            }
        }
        if (!ride)
        {
            if (UpkeepNeeds::RankValue const* const planned = UpkeepNeeds::RankOf(*needs, plannedMount))
            {
                uint32 const sold =
                    UpkeepNeeds::MountSoldBy(*index, snapshot.race, snapshot.cls, *planned, vendor->GetEntry());
                uint64 const price = static_cast<uint64>(std::floor(static_cast<float>(planned->mount) * discount));
                WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "skip",
                                   UpkeepNeeds::MountStopEnd(*planned, sold != 0, price, bot->GetMoney()),
                                   static_cast<float>(price), {{"gold", static_cast<float>(bot->GetMoney())}},
                                   sold ? sold : planned->mountItem);
            }
            return std::nullopt;
        }

        // A rank not known yet waits: the core's item test wants the riding skill
        ItemTemplate const* const proto = sObjectMgr->GetItemTemplate(item);
        uint32 const learn = LearnedBy(proto);
        char const* reason = nullptr;
        if (!rank->known)
            reason = "mount_no_rank";
        else if (!learn || bot->CanUseItem(proto) != EQUIP_ERR_OK)
            reason = "mount_unusable";
        else if (bot->HasSpell(learn))
            reason = "mount_known";
        if (reason)
        {
            SkipMount(reason, item);
            return std::nullopt;
        }

        Line line = LineOf(Need::Mount, proto, 1, ride->funded, 0);
        // A mount the bot carries already is learned, not bought again
        if (bot->HasItemCount(item, 1, false))
        {
            line.buyPrice = 0;
            return line;
        }
        uint32 const slot = GoldRowOf(item);
        if (slot == ItemCount() || !InStock(items->GetItem(slot), proto))
        {
            SkipMount("not_sold", item);
            return std::nullopt;
        }
        return line;
    }

    // The spell a mount item teaches (its second spell), 0 none
    static uint32 LearnedBy(ItemTemplate const* proto)
    {
        return proto && proto->Spells[1].SpellTrigger == ITEM_SPELLTRIGGER_LEARN_SPELL_ID ? proto->Spells[1].SpellId
                                                                                          : 0;
    }

    // Bought and learned as the item's own use learns it; the item is used up
    bool BuyMount(Line const& line)
    {
        uint32 const before = bot->GetMoney();
        if (!bot->HasItemCount(line.item, 1, false) && !BuyLots(bot, vendor, GoldRowOf(line.item), line.item, 1))
        {
            SkipMount("refused", line.item);
            return false;
        }
        uint32 const paid = before > bot->GetMoney() ? before - bot->GetMoney() : 0;
        SpendFunded(botAI, *ride, paid);
        uint32 const learn = LearnedBy(sObjectMgr->GetItemTemplate(line.item));
        {
            // The mount's price goes to its SpellLearn row as a lesson's (none when the item was bought before)
            EventLog::LessonScope const lesson(bot, paid);
            bot->learnSpell(learn);
        }
        if (!bot->HasSpell(learn))
        {
            // The item stays in the bags: the next visit learns it without a second purchase
            SkipMount("not_learned", line.item);
            return false;
        }

        bot->DestroyItemCount(line.item, 1, true);
        Planner::NoteErrandGot(botAI, Planner::Goals::ErrandPurpose::Riding);
        EventLog::Emit(bot, EventLog::EventType::RidingBought, "mount", line.item, int64(paid));
        WorldLog::Decision(
            bot, WorldLogFormat::DecisionKind::Upkeep, "buy",
            static_cast<float>(rank->Price()) <= rank->worth ? "worth" : "want", static_cast<float>(paid),
            {{"mount", static_cast<float>(rank->rank.skill)}, {"funded", static_cast<float>(ride->funded)}}, line.item);
        return true;
    }

    // Each due PvP pick this vendor sells, or a PvP vendor beside it: the vendors of one counter stand a few yards
    // apart, so one visit buys every pick sold there
    std::size_t ReadPvp()
    {
        PvpCatalogue const& catalogue = PvpCatalogue::Instance();
        if (!catalogue.IsPvpVendor(vendor->GetEntry()))
            return 0;
        std::shared_ptr<UpkeepNeeds::VisitNeeds const> const now = ErrandNeeds(botAI, index);
        for (UpkeepNeeds::Need const& need : now->needs.needs)
        {
            if (!UpkeepNeeds::PvpErrandDue(need))
                continue;
            std::vector<uint32> const& sellers = catalogue.VendorsOf(need.item);
            Creature* seller =
                std::find(sellers.begin(), sellers.end(), vendor->GetEntry()) != sellers.end() ? vendor : nullptr;
            for (std::size_t at = 0; !seller && at < sellers.size(); ++at)
                seller = bot->FindNearestCreature(sellers[at], INTERACTION_DISTANCE);
            if (!seller)
                continue;

            LoadoutRules::BuyChoice choice;
            choice.entry = need.item;
            choice.slot = need.gearSlot;
            choice.gain = need.gain;
            choice.cost.honor = need.honor;
            choice.cost.arenaPoints = need.arenaPoints;
            choice.cost.gold = static_cast<uint32>(need.copper);
            choice.vendor = seller->GetEntry();
            pvp.push_back({seller->GetGUID(), choice});
        }
        return pvp.size();
    }

    // A test bot logs the outcome word
    void ProbeBag(char const* word, uint32 item, uint32 price) const
    {
        if (botAI->testConstraints)
            LOG_INFO("playerbots", "[Probe] {} bag buy {} item {} vendor {} price {} money {}", bot->GetName(), word,
                     item, vendor->GetEntry(), price, bot->GetMoney());
    }

    // The bag the planner's plan weighed (Planner::OrderedBag)
    std::optional<Line> BagLine() const
    {
        uint32 const item = Planner::OrderedBag(botAI);
        ItemTemplate const* const proto = item ? sObjectMgr->GetItemTemplate(item) : nullptr;
        if (proto && GoldRowOf(item) < ItemCount())
            return LineOf(Need::Bag, proto, 1, 0, 0);
        ProbeBag(item ? "vendor_lacks" : "no_order", item, proto ? GoldOf(proto) : 0);
        return std::nullopt;
    }

    bool BuyBag(Line const& line)
    {
        uint32 const price = static_cast<uint32>(VendorBuy::PriceOf(line, 1));
        uint64 const reserve = bot->GetMoney() - line.share;
        // The core refuses for a full bag or a stock sold out
        bool const bought = BuyLots(bot, vendor, GoldRowOf(line.item), line.item, 1) != 0;
        if (bought)
        {
            EventLog::Emit(bot, EventLog::EventType::Inventory, "bag_bought", line.item, price);
            WorldLog::Decision(
                bot, WorldLogFormat::DecisionKind::Upkeep, "bag", "bought", static_cast<float>(price),
                {{"money_after", static_cast<float>(bot->GetMoney())}, {"reserve", static_cast<float>(reserve)}});
            Planner::NoteErrandGot(botAI, Planner::Goals::ErrandPurpose::Bag);
            botAI->DoSpecificAction("equip upgrades packet action");
        }
        ProbeBag(bought ? "bought" : "refused", line.item, price);
        return bought;
    }

    // The shelf without what other needs buy (gear, bags, ammunition), the highest item level first: a hunter takes the
    // largest quiver it can pay
    std::size_t ReadShelf()
    {
        for (uint32 slot = 0; slot < ItemCount(); ++slot)
        {
            ItemTemplate const* const proto = sObjectMgr->GetItemTemplate(items->GetItem(slot)->item);
            if (!proto || proto->Class == ITEM_CLASS_PROJECTILE ||
                (proto->Class == ITEM_CLASS_CONTAINER && proto->SubClass == ITEM_SUBCLASS_CONTAINER))
                continue;
            shelf.push_back({proto, slot});
        }
        std::stable_sort(shelf.begin(), shelf.end(),
                         [](ShelfRow const& a, ShelfRow const& b) { return a.proto->ItemLevel > b.proto->ItemLevel; });
        if (!shelf.empty())
            classReagents = ItemUsageValue::ClassSpellReagents(bot);
        return shelf.size();
    }

    // Stock and the tokens of the row; honor and arena points are the PvP purchase's alone
    bool Payable(VendorItem const* row, ItemTemplate const* proto) const
    {
        if (!InStock(row, proto))
            return false;
        if (!row->ExtendedCost)
            return true;
        ItemExtendedCostEntry const* const cost = sItemExtendedCostStore.LookupEntry(row->ExtendedCost);
        if (!cost || !BuyPriceRules::ShopMaySpend(cost->reqhonorpoints, cost->reqarenapoints))
            return false;
        for (uint8 at = 0; at < MAX_ITEM_EXTENDED_COST_REQUIREMENTS; ++at)
            if (cost->reqitem[at] && !bot->HasItemCount(cost->reqitem[at], cost->reqitemcount[at]))
                return false;
        return bot->GetMaxPersonalArenaRatingRequirement(cost->reqarenaslot) >= cost->reqpersonalarenarating;
    }

    // Asked again before each purchase: a unit bought may be the last one wanted
    std::optional<Line> ShelfLine(std::size_t at) const
    {
        auto const [proto, slot] = shelf[at];
        VendorItem const* const row = items->GetItem(slot);
        if (!Payable(row, proto))
            return std::nullopt;
        ItemUsage const usage = UsageOf(proto->ItemId);
        // The trip's needs buy the reagents of class spells
        bool const wanted =
            usage == ITEM_USAGE_QUEST || (proto->Class == ITEM_CLASS_QUIVER && IsEquipUsage(usage)) ||
            (usage == ITEM_USAGE_SKILL && UpkeepNeeds::ShelfSellsMaterial(classReagents, proto->ItemId));
        if (!wanted)
            return std::nullopt;
        // What repair, training and travel leave (BudgetValues.h)
        uint32 const share = botAI->GetAiObjectContext()
                                 ->GetValue<uint32>("free money for", static_cast<uint32>(NeedMoneyFor::anything))
                                 ->Get();
        Line line = LineOf(Need::Shelf, proto, 1, share, at);
        if (row->ExtendedCost && !proto->HasFlag2(ITEM_FLAG2_DONT_IGNORE_BUY_PRICE))
            line.buyPrice = 0;
        return line;
    }

    bool BuyShelf(Line const& line)
    {
        auto const [proto, slot] = shelf[line.row];
        // Read before the purchase, which may be the last one the path wants
        bool const material = UsageOf(proto->ItemId) == ITEM_USAGE_SKILL;
        uint32 const before = bot->GetMoney();
        if (!BuyOne(proto, slot))
            return false;
        SkillPath::Path const* const path = material ? Planner::KeptPath(botAI) : nullptr;
        if (path && SkillPath::MaterialOf(*path, proto->ItemId))
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Profession,
                               Professions::ChoiceWord(Professions::Choice::Reagent),
                               Professions::ReasonWord(Professions::Reason::UseSoon),
                               static_cast<float>(before > bot->GetMoney() ? before - bot->GetMoney() : 0),
                               {{"units", static_cast<float>(std::max<uint32>(proto->BuyCount, 1))}}, proto->ItemId);
        if (proto->Class == ITEM_CLASS_QUIVER)
            botAI->DoSpecificAction("equip upgrades packet action");
        return true;
    }

    // Economy EC21: only what the town run's plan buys here; a unit the house lists cheaper comes from there, by mail
    std::optional<Line> CraftLine(std::size_t at) const
    {
        auto const& [item, planned] = botAI->bankMail.townRun.vendor[at];
        ItemTemplate const* const proto = GoldRowOf(item) < ItemCount() ? sObjectMgr->GetItemTemplate(item) : nullptr;
        uint64 const wanted = BankMail::RunBuyUnits(botAI->bankMail.townRun, item);
        // The bank's units were withdrawn at the stop's start or are on the trip; the mail's are taken at the town
        uint64 const held =
            GuildOrderRules::OwnOf(bot->GetItemCount(item, true) + BankMail::UnitsOf(botAI->bankMail.mail.units, item),
                                   Guilds::HeldForCrafts(bot->GetGUID().GetCounter(), item));
        if (!proto || held >= wanted)
            return std::nullopt;
        uint64 const units = std::min<uint64>(wanted - held, planned);
        uint32 const perLot = std::max<uint32>(proto->BuyCount, 1);
        uint32 const lots =
            static_cast<uint32>(std::min<uint64>((units + perLot - 1) / perLot, std::numeric_limits<uint8>::max()));
        return lots ? std::optional<Line>(LineOf(Need::Craft, proto, lots, 0, at)) : std::nullopt;
    }

    void WriteReagent(Line const& line, uint32 lots, uint32 units, uint32 paid) const
    {
        WorldLog::Decision(
            bot, WorldLogFormat::DecisionKind::Profession, Professions::ChoiceWord(Professions::Choice::Reagent),
            Professions::ReasonWord(lots == line.wanted ? Professions::Reason::Access : Professions::Reason::GoldShort),
            static_cast<float>(paid), {{"units", static_cast<float>(units)}}, line.item);
    }

    bool BuyCraft(Line const& line)
    {
        uint32& planned = botAI->bankMail.townRun.vendor[line.row].second;
        uint32 const had = bot->GetItemCount(line.item, false);
        uint32 const before = bot->GetMoney();
        uint32 const lots = BuyLots(bot, vendor, GoldRowOf(line.item), line.item, line.lots);
        uint32 const have = bot->GetItemCount(line.item, false);
        uint32 const units = have > had ? have - had : 0;
        planned -= std::min(planned, units);  // held now (ED5c)
        WriteReagent(line, lots, units, before > bot->GetMoney() ? before - bot->GetMoney() : 0);
        return lots != 0;
    }

    PlayerbotAI* botAI;
    Player* bot;
    Creature* vendor;
    VendorItemData const* items;
    float discount;
    std::shared_ptr<Planner::UpkeepIndex const> index;
    bool repaired;        // the stop paid a repair
    uint32 plannedMount;  // the rank whose mount the trip planned at this stop, 0 none
    uint32 ammoKind;      // of the ranged weapon worn when the visit began

    // What the supplies and the mount were read from: the lines point into it
    std::shared_ptr<UpkeepNeeds::VisitNeeds const> visit;
    std::optional<Planner::Snapshot> own;  // read here: after a part repair, or for a new weapon
    std::optional<UpkeepNeeds::NeedList> ownNeeds;
    UpkeepNeeds::NeedList const* needs{nullptr};
    std::vector<UpkeepNeeds::ShopLine> stock;
    UpkeepNeeds::Need const* ride{nullptr};
    UpkeepNeeds::RankValue const* rank{nullptr};
    std::vector<PvpPick> pvp;
    std::vector<ShelfRow> offered;  // the rows of the last gear or enchant offers
    std::vector<ShelfRow> shelf;
    std::vector<uint32> classReagents;
};
}  // namespace

void BuyAtVendor(PlayerbotAI* botAI, Creature* vendor, bool repaired, uint32 mountRank)
{
    VendorSource source(botAI, vendor, repaired, mountRank);
    VendorBuy::Walk<VendorSource>(source).Run();
}
}  // namespace NewRpgInternal
