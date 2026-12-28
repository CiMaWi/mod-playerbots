/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Selftest of the vendor visit's buy list (src/Ai/World/Rpg/VendorBuyRules.h, consolidation 4 CN22c) over drawn purses,
// needs and shelves. Two questions per world:
// - The gold: no purchase takes more than its need's share. A bag, gear, an enchant and craft material leave what the
//   needs keep (UpkeepNeeds::MarketKept). A shelf item leaves what the old budget saves; how often that is less than
//   the needs keep is counted, not judged.
// - The purchases: the same as the six buyers made one after the other (OldVisit, written from their code). The old
//   visit with the named differences taken out buys exactly the list's purchases; each difference is counted by itself.
// Then mutants, each of which must be found. Usage: vendor-buy-selftest. Exit code 1 on a failed check.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <numeric>
#include <optional>
#include <random>
#include <tuple>
#include <utility>
#include <vector>

#include "UpkeepNeedRules.h"
#include "VendorBuyRules.h"

namespace
{
using GearWorth::Offer;
using VendorBuy::Line;
using VendorBuy::Need;

constexpr int CASES = 60000;
constexpr int MUTANT_CASES = 20000;
constexpr std::uint32_t SEED = 20261228;
constexpr std::uint32_t WORN_SLOTS = 4;

int passed = 0;
int failed = 0;

void Check(bool ok, char const* what)
{
    ++(ok ? passed : failed);
    if (!ok)
        std::printf("FAIL: %s\n", what);
}

struct Purchase
{
    Need need;
    std::uint32_t item;
    std::uint32_t lots;
    std::uint64_t paid;
    bool operator==(Purchase const&) const = default;
};

struct Goods
{
    std::uint32_t item{0};
    std::uint32_t price{0};   // one lot, before the discount
    std::uint32_t room{255};  // lots the bags or the core still take
};

struct StockWant
{
    Goods goods;
    std::uint32_t lots{0};  // up to the target
    std::size_t need{0};    // its place in the needs list
};

struct GearRow
{
    Goods goods;
    std::uint32_t slot{0};
    std::uint32_t slots{0};
    std::uint32_t score{0};
    std::uint32_t rate{0};  // copper a point of gain is worth
    bool beside{false};     // on the shelf of another vendor in reach
    bool rekinds{false};    // a weapon that fires another kind of ammunition
};

struct EnchantRow
{
    Goods goods;
    std::uint32_t worth{0};
    bool stored{false};
};

enum class Kind
{
    None,
    Quest,
    Material,
    Quiver
};

struct ShelfRow
{
    Goods goods;
    Kind kind{Kind::None};
    std::uint32_t units{1};  // a lot
    std::uint32_t wants{0};  // a quest's or a material's units, a quiver's slots
    std::uint32_t itemLevel{0};
    float score{0.0f};  // the old order's
    bool consumable{false};
};

struct CraftWant
{
    Goods goods;
    std::uint32_t lots{0};
};

// One bot at one vendor
struct World
{
    std::uint64_t money{0};
    float discount{1.0f};
    std::uint64_t saved{0};  // what the old budget saves of the purse for repair, training and travel
    UpkeepNeeds::NeedList needs;
    UpkeepNeeds::TripFunds plan;
    std::vector<StockWant> stock;
    std::optional<Goods> mount;
    std::size_t mountNeed{0};
    bool pvp{false};
    bool token{false};
    std::optional<Goods> bag;
    std::vector<GearRow> gear;
    std::vector<EnchantRow> enchants;
    std::vector<ShelfRow> shelf;
    std::vector<CraftWant> craft;

    std::array<std::uint32_t, WORN_SLOTS> worn{};
    std::vector<std::uint32_t> carried;
    std::vector<std::uint32_t> shelfHeld;
    std::uint32_t quiver{0};
    std::optional<StockWant> newAmmo;  // the vendor's ammunition for such a weapon
    bool rekinded{false};

    std::vector<Purchase> log;
    bool shareBroken{false};  // the checker's finding
    long belowKept{0};        // shelf purchases that leave less than the needs keep

    UpkeepNeeds::NeedList NeedsNow() const
    {
        UpkeepNeeds::NeedList now = needs;
        now.money = money;
        UpkeepNeeds::ApplyTripFunds(now, plan);
        return now;
    }

    std::uint64_t Kept() const { return UpkeepNeeds::MarketKept(NeedsNow()); }

    std::uint64_t Price(Goods const& goods, std::uint32_t lots) const
    {
        return static_cast<std::uint64_t>(std::floor(static_cast<float>(goods.price * lots) * discount));
    }

    // The core's purchase (NewRpgInternal::BuyLots): all lots, else one by one up to the first failure
    std::uint32_t Buy(Need need, Goods& goods, std::uint32_t lots, std::uint64_t share)
    {
        std::uint64_t const before = money;
        std::uint64_t const kept = Kept();
        std::uint32_t bought = 0;
        if (goods.room >= lots && Price(goods, lots) <= money)
        {
            money -= Price(goods, lots);
            bought = lots;
        }
        else if (lots > 1)
            for (; bought < lots && goods.room > bought && Price(goods, 1) <= money; ++bought)
                money -= Price(goods, 1);
        if (!bought)
            return 0;
        goods.room -= bought;
        std::uint64_t const paid = before - money;
        log.push_back({need, goods.item, bought, paid});

        if (paid > share)
            shareBroken = true;
        if (paid && need == Need::Shelf)
        {
            shareBroken = shareBroken || money < saved;
            belowKept += money < kept;
        }
        else if (paid && need != Need::Stock && need != Need::Mount && need != Need::Ammo && money < kept)
            shareBroken = true;
        return bought;
    }

    void Spent(std::size_t need, std::uint64_t paid)
    {
        UpkeepNeeds::SpendFund(plan, needs.needs[need], paid);
        needs.needs[need].copper -= std::min(needs.needs[need].copper, paid);
    }

    std::uint32_t LotsFunded(StockWant const& want, std::uint64_t funded) const
    {
        return want.goods.price
                   ? static_cast<std::uint32_t>(std::min<std::uint64_t>(want.lots, funded / want.goods.price))
                   : want.lots;
    }

    std::vector<Offer> GearOffers(bool beside, std::uint32_t filled) const
    {
        std::vector<Offer> offers;
        std::uint32_t const strength = std::accumulate(worn.begin(), worn.end(), 0u);
        for (GearRow const& row : gear)
        {
            if (row.beside != beside || row.score <= worn[row.slot] || (row.slots & filled) ||
                std::find(carried.begin(), carried.end(), row.goods.item) != carried.end())
                continue;
            Offer offer;
            offer.item = row.goods.item;
            offer.slot = static_cast<std::uint8_t>(row.slot);
            offer.slots = row.slots;
            // A gain is a share of all the bot wears (GearWorth::Gain), so each piece worn makes the next worth less
            offer.worth = (row.score - worn[row.slot]) * row.rate * 100 / (100 + strength);
            offer.price = static_cast<std::uint32_t>(Price(row.goods, 1));
            // The copper weight falls with the purse
            offer.ceiling = static_cast<std::uint32_t>(static_cast<double>(offer.worth) * (money > 100000  ? 1.5
                                                                                           : money > 20000 ? 1.0
                                                                                                           : 0.6));
            offers.push_back(offer);
        }
        return offers;
    }

    bool BuyGear(Offer const& offer, std::uint64_t share)
    {
        GearRow& row = *std::find_if(gear.begin(), gear.end(),
                                     [&offer](GearRow const& each) { return each.goods.item == offer.item; });
        if (!Buy(Need::Gear, row.goods, 1, share))
            return false;
        worn[row.slot] = row.score;
        carried.push_back(row.goods.item);
        rekinded = rekinded || row.rekinds;
        return true;
    }

    // The new ammunition's funds: the list as it is now, without the trip's plan
    std::uint64_t NewAmmoShare() const
    {
        UpkeepNeeds::NeedList now = needs;
        now.money = money;
        std::erase_if(now.needs, [](UpkeepNeeds::Need const& each) { return each.kind == UpkeepKind::Ammo; });
        UpkeepNeeds::Need ammo;
        ammo.order = UpkeepNeeds::NeedOrder::Ammo;
        ammo.kind = UpkeepKind::Ammo;
        ammo.stock = Planner::UpkeepStock::Ammo;
        ammo.item = newAmmo->goods.item;
        ammo.copper = std::uint64_t(newAmmo->goods.price) * newAmmo->lots;
        now.needs.push_back(ammo);
        UpkeepNeeds::Fund(now);
        return std::find_if(now.needs.begin(), now.needs.end(),
                            [](UpkeepNeeds::Need const& each) { return each.kind == UpkeepKind::Ammo; })
            ->funded;
    }

    std::array<std::vector<Offer>, 2> EnchantOffers() const
    {
        std::array<std::vector<Offer>, 2> offers;
        for (EnchantRow const& row : enchants)
        {
            Offer offer;
            offer.item = row.goods.item;
            offer.worth = row.worth;
            offer.price = static_cast<std::uint32_t>(Price(row.goods, 1));
            offer.ceiling = row.worth;
            offers[row.stored ? 1 : 0].push_back(offer);
        }
        return offers;
    }

    bool BuyEnchant(Offer const& offer, std::uint64_t share)
    {
        EnchantRow& row = *std::find_if(enchants.begin(), enchants.end(),
                                        [&offer](EnchantRow const& each) { return each.goods.item == offer.item; });
        return Buy(Need::Enchant, row.goods, 1, share) != 0;
    }

    bool Wants(std::size_t at) const
    {
        ShelfRow const& row = shelf[at];
        if (row.kind == Kind::Quiver)
            return row.wants > quiver;
        return row.kind != Kind::None && shelfHeld[at] < row.wants;
    }

    std::uint32_t TimesOf(std::size_t at) const { return shelf[at].consumable ? 10 : 1; }

    std::uint64_t ShelfShare() const { return money > saved ? money - saved : 0; }

    bool BuyShelf(std::size_t at, std::uint64_t share)
    {
        ShelfRow& row = shelf[at];
        if (!Buy(Need::Shelf, row.goods, 1, share))
            return false;
        shelfHeld[at] += row.units;
        if (row.kind == Kind::Quiver)
            quiver = row.wants;
        return true;
    }
};

// What the old visit did that the list does not
struct Differences
{
    bool beside{true};     // gear of every vendor in reach
    bool scored{true};     // shelf items in the order of their scores, a lower one of its kind skipped after a purchase
    bool craftFree{true};  // craft material without a limit
};

// The six buyers one after the other
void OldVisit(World& world, Differences const& old)
{
    constexpr std::uint64_t ANY = std::numeric_limits<std::uint64_t>::max();
    UpkeepNeeds::NeedList const start = world.NeedsNow();
    for (StockWant& want : world.stock)
    {
        std::uint64_t const funded = start.needs[want.need].funded;
        std::uint32_t const lots = world.LotsFunded(want, funded);
        std::uint64_t const before = world.money;
        if (lots && world.Buy(Need::Stock, want.goods, lots, funded))
            world.Spent(want.need, before - world.money);
    }
    if (world.mount)
    {
        std::uint64_t const funded = world.NeedsNow().needs[world.mountNeed].funded;
        std::uint64_t const before = world.money;
        if (world.Price(*world.mount, 1) <= funded && world.Buy(Need::Mount, *world.mount, 1, funded))
            world.Spent(world.mountNeed, before - world.money);
    }
    if (world.pvp)
        world.log.push_back({Need::PvpGear, 1, 1, 0});
    if (world.token)
        world.log.push_back({Need::Token, 1, 1, 0});
    if (world.bag && world.money >= world.Price(*world.bag, 1) + world.Kept())
        world.Buy(Need::Bag, *world.bag, 1, ANY);

    if (world.money >= 1000)
    {
        std::optional<std::uint64_t> kept;
        std::uint32_t filled = 0;
        std::vector<std::uint32_t> refused;
        auto const drop = [&refused](std::vector<Offer>& offers)
        {
            std::erase_if(offers, [&refused](Offer const& offer)
                          { return std::find(refused.begin(), refused.end(), offer.item) != refused.end(); });
        };
        for (bool const beside : {false, true})
            while (!beside || old.beside)
            {
                std::vector<Offer> offers = world.GearOffers(beside, filled);
                drop(offers);
                if (offers.empty())
                    break;
                if (!kept)
                    kept = world.Kept();
                std::uint64_t const spendable = world.money > *kept ? world.money - *kept : 0;
                std::size_t const best = GearWorth::BestBuy(offers, filled, spendable);
                if (best == GearWorth::NO_OFFER)
                    break;
                if (world.BuyGear(offers[best], spendable))
                    filled |= offers[best].slots;
                else
                    refused.push_back(offers[best].item);
            }
        if (world.rekinded && world.newAmmo)
        {
            std::uint64_t const share = world.NewAmmoShare();
            if (std::uint32_t const lots = world.LotsFunded(*world.newAmmo, share))
                world.Buy(Need::Ammo, world.newAmmo->goods, lots, share);
        }
        while (true)
        {
            std::array<std::vector<Offer>, 2> offers = world.EnchantOffers();
            drop(offers[0]);
            drop(offers[1]);
            if (offers[0].empty() && offers[1].empty())
                break;
            if (!kept)
                kept = world.Kept();
            std::uint64_t const spendable = world.money > *kept ? world.money - *kept : 0;
            ScrollWorth::Ordered const best = ScrollWorth::PickInOrder(offers[0], offers[1], spendable);
            if (best.offer == GearWorth::NO_OFFER)
                break;
            Offer const& offer = offers[best.stored ? 1 : 0][best.offer];
            if (world.BuyEnchant(offer, spendable))
                break;
            refused.push_back(offer.item);
        }

        std::vector<std::size_t> order;
        for (std::size_t at = 0; at < world.shelf.size(); ++at)
            order.push_back(at);
        std::stable_sort(order.begin(), order.end(),
                         [&](std::size_t a, std::size_t b)
                         {
                             ShelfRow const& one = world.shelf[a];
                             ShelfRow const& other = world.shelf[b];
                             if (old.scored && one.score != other.score)
                                 return one.score > other.score;
                             return one.itemLevel > other.itemLevel;
                         });
        std::array<std::optional<float>, 2> bought;  // the best score bought, for quivers and for the rest
        for (std::size_t const at : order)
            for (std::uint32_t times = world.TimesOf(at); times; --times)
            {
                ShelfRow const& row = world.shelf[at];
                std::optional<float>& best = bought[row.kind == Kind::Quiver ? 1 : 0];
                if (!world.Wants(at) || (old.scored && best && *best > row.score) ||
                    world.ShelfShare() < world.Price(row.goods, 1) || !world.BuyShelf(at, world.ShelfShare()))
                    break;
                best = row.score;
            }
    }

    std::optional<std::uint64_t> kept;
    if (!old.craftFree && !world.craft.empty())
        kept = world.Kept();
    for (CraftWant& want : world.craft)
    {
        std::uint32_t lots = want.lots;
        std::uint64_t const share = kept ? (world.money > *kept ? world.money - *kept : 0) : ANY;
        while (kept && lots && world.Price(want.goods, lots) > share)
            --lots;
        if (lots)
            world.Buy(Need::Craft, want.goods, lots, share);
    }
}

enum class Mutant
{
    None,
    ShareIgnored,  // the needs keep nothing and every line takes the whole purse
    GearOnce,      // gear is judged once, before its first purchase
    ShelfLost,     // no quest items, materials and quivers
    GearFirst,     // gear before the bag
    CraftFirst,    // craft material before the shelf
    AmmoFirst,     // the ammunition asked again before the gear
    NoBalance,     // a bot below the balance buys gear
    StockUnfunded  // a supply line takes the whole purse
};

// The list's Source over a drawn world
struct DrawnSource
{
    World& world;
    Mutant mutant{Mutant::None};
    UpkeepNeeds::NeedList start{};
    std::vector<std::size_t> shelfOrder{};
    std::optional<std::vector<Offer>> onceOffers{};
    bool balanceAsked{false};

    std::uint64_t Money()
    {
        if (mutant == Mutant::NoBalance && !std::exchange(balanceAsked, true))
            return std::max(world.money, VendorBuy::MIN_BALANCE);
        return world.money;
    }

    std::uint64_t Kept() const { return mutant == Mutant::ShareIgnored ? 0 : world.Kept(); }

    std::size_t Rows(Need need)
    {
        switch (need)
        {
            case Need::Stock:
                start = world.NeedsNow();
                return world.stock.size();
            case Need::Mount:
                return world.mount ? 1 : 0;
            case Need::PvpGear:
                return world.pvp ? 1 : 0;
            case Need::Token:
                return world.token ? 1 : 0;
            case Need::Bag:
                return world.bag ? 1 : 0;
            case Need::Ammo:
                return world.rekinded && world.newAmmo ? 1 : 0;
            case Need::Shelf:
                for (std::size_t at = 0; at < world.shelf.size(); ++at)
                    shelfOrder.push_back(at);
                std::stable_sort(shelfOrder.begin(), shelfOrder.end(), [this](std::size_t a, std::size_t b)
                                 { return world.shelf[a].itemLevel > world.shelf[b].itemLevel; });
                return mutant == Mutant::ShelfLost ? 0 : shelfOrder.size();
            case Need::Craft:
                return world.craft.size();
            default:
                return 0;
        }
    }

    std::uint32_t Times(Need need, std::size_t row) const
    {
        return need == Need::Shelf && world.shelf[shelfOrder[row]].consumable ? VendorBuy::SHELF_CONSUMABLE_BUYS : 1;
    }

    Line LineOf(Need need, std::size_t row, Goods const& goods, std::uint32_t lots, std::uint64_t share) const
    {
        Line line;
        line.need = need;
        line.item = goods.item;
        line.wanted = lots;
        line.lots = lots;
        line.buyPrice = goods.price;
        line.discount = world.discount;
        line.share = mutant == Mutant::ShareIgnored ? world.money : share;
        line.row = row;
        return line;
    }

    std::optional<Line> Read(Need need, std::size_t row)
    {
        switch (need)
        {
            case Need::Stock:
            {
                StockWant const& want = world.stock[row];
                bool const free = mutant == Mutant::StockUnfunded;
                std::uint64_t const funded = free ? world.money : start.needs[want.need].funded;
                std::uint32_t const lots = world.LotsFunded(want, funded);
                return lots ? std::optional<Line>(LineOf(need, row, want.goods, lots, funded)) : std::nullopt;
            }
            case Need::Mount:
                return LineOf(need, row, *world.mount, 1, world.NeedsNow().needs[world.mountNeed].funded);
            case Need::Ammo:
            {
                std::uint64_t const funded = world.NewAmmoShare();
                std::uint32_t const lots = world.LotsFunded(*world.newAmmo, funded);
                return lots ? std::optional<Line>(LineOf(need, row, world.newAmmo->goods, lots, funded)) : std::nullopt;
            }
            case Need::PvpGear:
            case Need::Token:
            {
                Line line;
                line.need = need;
                line.item = 1;
                line.otherCurrency = true;
                return line;
            }
            case Need::Bag:
                return LineOf(need, row, *world.bag, 1, 0);
            case Need::Shelf:
            {
                std::size_t const at = shelfOrder[row];
                if (!world.Wants(at))
                    return std::nullopt;
                return LineOf(need, at, world.shelf[at].goods, 1, world.ShelfShare());
            }
            default:
                return LineOf(need, row, world.craft[row].goods, world.craft[row].lots, 0);
        }
    }

    bool Buy(Line const& line)
    {
        // The checker takes the share as the world has it, not as the line says
        std::uint64_t const before = world.money;
        switch (line.need)
        {
            case Need::Stock:
            {
                StockWant& want = world.stock[line.row];
                bool const bought = world.Buy(line.need, want.goods, line.lots, start.needs[want.need].funded);
                if (bought)
                    world.Spent(want.need, before - world.money);
                return bought;
            }
            case Need::Mount:
            {
                bool const bought =
                    world.Buy(line.need, *world.mount, 1, world.NeedsNow().needs[world.mountNeed].funded);
                if (bought)
                    world.Spent(world.mountNeed, before - world.money);
                return bought;
            }
            case Need::Ammo:
                return world.Buy(line.need, world.newAmmo->goods, line.lots, world.NewAmmoShare()) != 0;
            case Need::Bag:
                return world.Buy(line.need, *world.bag, 1, line.share);
            case Need::Shelf:
                return world.BuyShelf(line.row, world.ShelfShare());
            case Need::Craft:
                return world.Buy(line.need, world.craft[line.row].goods, line.lots, line.share) != 0;
            default:
                world.log.push_back({line.need, 1, 1, 0});
                return true;
        }
    }

    void Short(Line const& /*line*/) {}

    std::vector<Offer> GearOffers()
    {
        if (mutant != Mutant::GearOnce)
            return world.GearOffers(false, 0);
        if (!onceOffers)
            onceOffers = world.GearOffers(false, 0);
        return *onceOffers;
    }

    std::array<std::vector<Offer>, 2> EnchantOffers(std::uint64_t /*spendable*/) const { return world.EnchantOffers(); }

    bool BuyOffer(Need need, Offer const& offer, std::uint64_t spendable)
    {
        return need == Need::Gear ? world.BuyGear(offer, spendable) : world.BuyEnchant(offer, spendable);
    }

    void GearRefused(std::vector<Offer> const& /*offers*/, std::vector<GearWorth::Refusal> const& /*refusals*/,
                     std::uint64_t /*spendable*/)
    {
    }
};

void NewVisit(World& world, Mutant mutant = Mutant::None)
{
    DrawnSource source{world, mutant};
    std::array<Need, VendorBuy::BUY_ORDER.size()> order = VendorBuy::BUY_ORDER;
    auto const swap = [&order](Need a, Need b)
    { std::iter_swap(std::find(order.begin(), order.end(), a), std::find(order.begin(), order.end(), b)); };
    if (mutant == Mutant::GearFirst)
        swap(Need::Bag, Need::Gear);
    if (mutant == Mutant::CraftFirst)
        swap(Need::Shelf, Need::Craft);
    if (mutant == Mutant::AmmoFirst)
        swap(Need::Gear, Need::Ammo);
    VendorBuy::Walk<DrawnSource>(source).Run(order);
}

struct Draw
{
    std::mt19937 random;
    std::uint32_t nextItem{100};

    std::uint32_t To(std::uint32_t most) { return std::uniform_int_distribution<std::uint32_t>(0, most)(random); }
    bool Chance(std::uint32_t percent) { return To(99) < percent; }

    // Prices and purses from nothing to thousands of gold, small ones as often as large ones
    std::uint32_t Copper(std::uint32_t digits)
    {
        std::uint32_t most = 1;
        for (std::uint32_t left = To(digits); left; --left)
            most *= 10;
        return To(most);
    }

    Goods Thing(std::uint32_t digits)
    {
        Goods goods;
        goods.item = nextItem++;
        goods.price = Copper(digits);
        goods.room = Chance(10) ? To(2) : 255;
        return goods;
    }

    World Make()
    {
        nextItem = 100;
        World world;
        world.money = Copper(8);
        world.discount = 1.0f - 0.05f * static_cast<float>(To(4));
        world.saved = Copper(7);
        world.needs.money = world.money;
        world.needs.reserve = Copper(7);

        auto const need = [&](UpkeepNeeds::NeedOrder order, UpkeepKind kind, Planner::UpkeepStock stock,
                              std::uint32_t item, std::uint64_t copper)
        {
            UpkeepNeeds::Need each;
            each.order = order;
            each.kind = kind;
            each.stock = stock;
            each.item = item;
            each.copper = copper;
            world.needs.needs.push_back(each);
        };
        if (Chance(40))
            need(UpkeepNeeds::NeedOrder::Repair, UpkeepKind::Repair, Planner::UpkeepStock::Count, 0, Copper(5));
        if (Chance(40))
            need(UpkeepNeeds::NeedOrder::Training, UpkeepKind::TrainerSpell, Planner::UpkeepStock::Count, 0, Copper(6));
        for (auto const& [order, kind, stock] :
             {std::tuple{UpkeepNeeds::NeedOrder::Ammo, UpkeepKind::Ammo, Planner::UpkeepStock::Ammo},
              std::tuple{UpkeepNeeds::NeedOrder::FoodWater, UpkeepKind::Food, Planner::UpkeepStock::Food},
              std::tuple{UpkeepNeeds::NeedOrder::ReagentPoison, UpkeepKind::Reagent, Planner::UpkeepStock::Reagent},
              std::tuple{UpkeepNeeds::NeedOrder::Use, UpkeepKind::Consumable, Planner::UpkeepStock::Use},
              std::tuple{UpkeepNeeds::NeedOrder::Profession, UpkeepKind::Reagent, Planner::UpkeepStock::Tool}})
        {
            if (!Chance(35))
                continue;
            StockWant want;
            want.goods = Thing(5);
            want.lots = 1 + To(12);
            need(order, kind, stock, want.goods.item, std::uint64_t(want.goods.price) * want.lots);
            world.stock.push_back(want);
        }
        if (Chance(20))
        {
            world.mount = Thing(6);
            need(UpkeepNeeds::NeedOrder::Riding, UpkeepKind::Riding, Planner::UpkeepStock::Count, world.mount->item,
                 world.mount->price);
        }
        if (Chance(20))
            need(UpkeepNeeds::NeedOrder::Market, UpkeepKind::Gold, Planner::UpkeepStock::Count, nextItem++, Copper(6));
        UpkeepNeeds::Fund(world.needs);
        world.plan = UpkeepNeeds::PlanFunds(world.needs);
        for (StockWant& want : world.stock)
            for (std::size_t at = 0; at < world.needs.needs.size(); ++at)
                if (world.needs.needs[at].item == want.goods.item)
                    want.need = at;
        for (std::size_t at = 0; world.mount && at < world.needs.needs.size(); ++at)
            if (world.needs.needs[at].item == world.mount->item)
                world.mountNeed = at;

        world.pvp = Chance(10);
        world.token = Chance(10);
        if (Chance(20))
        {
            world.bag = Thing(6);
            world.bag->price += 100;  // the old buyer refused a bag that costs nothing; no vendor sells one
        }
        for (std::uint32_t& worn : world.worn)
            worn = To(50);
        for (std::uint32_t left = Chance(50) ? To(8) : 0; left; --left)
        {
            GearRow row;
            row.goods = Thing(6);
            row.slot = To(WORN_SLOTS - 1);
            row.slots = 1u << row.slot;
            if (Chance(15))
                row.slots |= 1u << To(WORN_SLOTS - 1);
            row.score = To(100);
            row.rate = Copper(4);
            row.beside = Chance(15);
            row.rekinds = Chance(30);
            world.gear.push_back(row);
        }
        if (!world.gear.empty() && Chance(70))
        {
            StockWant want;
            want.goods = Thing(5);
            want.lots = 1 + To(12);
            world.newAmmo = want;
        }
        for (std::uint32_t left = Chance(20) ? 1 + To(3) : 0; left; --left)
            world.enchants.push_back({Thing(6), Copper(6), Chance(40)});
        std::uint32_t const shelf = Chance(50) ? 1 + To(6) : 0;
        for (std::uint32_t at = 0; at < shelf; ++at)
        {
            ShelfRow row;
            row.goods = Thing(5);
            row.kind = static_cast<Kind>(To(3));
            row.units = 1 + To(4);
            row.wants = 1 + To(19);
            row.itemLevel = To(80);
            row.score = Chance(10) ? static_cast<float>(To(20)) : 0.0f;
            row.consumable = Chance(30);
            world.shelf.push_back(row);
        }
        world.shelfHeld.assign(world.shelf.size(), 0);
        for (std::uint32_t left = Chance(30) ? 1 + To(3) : 0; left; --left)
            world.craft.push_back({Thing(5), 1 + To(254)});
        return world;
    }
};

struct Found
{
    long broken{0};
    long different{0};
};

Found RunMutant(Mutant mutant)
{
    Draw draw{std::mt19937(SEED)};
    Found found;
    for (int at = 0; at < MUTANT_CASES; ++at)
    {
        World const drawn = draw.Make();
        World list = drawn;
        World old = drawn;
        NewVisit(list, mutant);
        OldVisit(old, {false, false, false});
        found.broken += list.shareBroken;
        found.different += list.log != old.log;
    }
    return found;
}

void TestGenerator()
{
    Draw draw{std::mt19937(SEED)};
    long broken = 0;
    long unnamed = 0;
    long beside = 0;
    long scored = 0;
    long craftFree = 0;
    long craftBeyond = 0;
    long craftWorlds = 0;
    long shelfBelow = 0;
    std::array<long, VendorBuy::BUY_ORDER.size()> bought{};
    for (int at = 0; at < CASES; ++at)
    {
        World const drawn = draw.Make();
        auto const old = [&drawn](Differences const& differences)
        {
            World world = drawn;
            OldVisit(world, differences);
            return world;
        };
        World list = drawn;
        NewVisit(list);
        std::vector<Purchase> const plain = old({false, false, false}).log;
        unnamed += list.log != plain;
        broken += list.shareBroken;
        beside += old({true, false, false}).log != plain;
        scored += old({false, true, false}).log != plain;
        World const free = old({false, false, true});
        craftFree += free.log != plain;
        craftBeyond += free.shareBroken;
        craftWorlds += !drawn.craft.empty();
        shelfBelow += list.belowKept;
        for (Purchase const& each : list.log)
            ++bought[static_cast<std::size_t>(each.need)];
    }
    Check(!broken, "no purchase takes more gold than its need's share");
    Check(!unnamed, "the purchases of the old buyers, but for the named differences");
    for (long const count : bought)
        Check(count > CASES / 100, "every need buys in the drawn worlds");
    Check(beside && scored && craftFree && craftBeyond, "every named difference occurs");
    std::printf(
        "%d worlds; purchases stock %ld, mount %ld, pvp %ld, token %ld, bag %ld, gear %ld, new ammo %ld, enchant "
        "%ld, shelf %ld, craft %ld\n",
        CASES, bought[0], bought[1], bought[2], bought[3], bought[4], bought[5], bought[6], bought[7], bought[8],
        bought[9]);
    std::printf(
        "worlds with other purchases before, by cause: a vendor beside this one %ld, shelf order by score %ld, "
        "craft material without a limit %ld of %ld (%ld took gold the needs keep)\n",
        beside, scored, craftFree, craftWorlds, craftBeyond);
    std::printf("shelf purchases that leave less than the needs keep, as before: %ld\n", shelfBelow);
}

void TestMutants()
{
    struct Row
    {
        Mutant mutant;
        char const* name;
        bool breaksShare;
    };
    for (Row const& row :
         {Row{Mutant::ShareIgnored, "share ignored", true}, Row{Mutant::GearOnce, "gear once", false},
          Row{Mutant::ShelfLost, "quest items lost", false}, Row{Mutant::GearFirst, "gear before the bag", false},
          Row{Mutant::CraftFirst, "craft before the shelf", false}, Row{Mutant::NoBalance, "no balance", false},
          Row{Mutant::StockUnfunded, "supplies beyond their share", true},
          Row{Mutant::AmmoFirst, "ammunition before the gear", false}})
    {
        Found const found = RunMutant(row.mutant);
        std::printf("mutant %s: share broken %ld, other purchases %ld\n", row.name, found.broken, found.different);
        Check(row.breaksShare ? found.broken > 0 : found.different > 0, row.name);
    }
}

void TestLots()
{
    Line line;
    line.wanted = 7;
    line.buyPrice = 11;
    line.discount = 0.9f;
    Check(VendorBuy::PriceOf(line, 7) == 69, "one discount on the whole purchase");
    Check(VendorBuy::LotsWithin(line, 69) == 7, "the exact price pays all lots");
    Check(VendorBuy::LotsWithin(line, 68) == 6, "one copper less pays a lot less");
    Check(VendorBuy::LotsWithin(line, 8) == 0, "less than a lot pays none");
    line.buyPrice = 2000000000;
    Check(VendorBuy::LotsWithin(line, 3000000000) == 1, "a price beyond 32 bits does not wrap");
    line.buyPrice = 0;
    Check(VendorBuy::LotsWithin(line, 0) == 7, "goods without a gold price need no gold");
    Check(VendorBuy::CraftShare(100, 40) == 60 && VendorBuy::CraftShare(40, 100) == 0, "the craft material's share");
}
}  // namespace

int main()
{
    TestLots();
    TestGenerator();
    TestMutants();
    std::printf("vendor-buy: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
