/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "AuctionBuyList.h"
#include "AuctionHouseMgr.h"
#include "AuctionIndex.h"
#include "AuctionVisit.h"
#include "BankMailService.h"
#include "BankMailState.h"
#include "CraftRules.h"
#include "CraftVisit.h"
#include "Creature.h"
#include "ErrandRules.h"
#include "EventLog.h"
#include "FarTaste.h"
#include "GoalInterface.h"
#include "GoalModel.h"
#include "GuildBankStore.h"
#include "GuildOrderAsk.h"
#include "GuildOrderBoard.h"
#include "InventorySlots.h"
#include "NewRpgErrandInternal.h"
#include "NewRpgInternal.h"
#include "ObjectMgr.h"
#include "PerfMonitor.h"
#include "PlannerBotState.h"
#include "PlannerIndexViews.h"
#include "PlannerIndexes.h"
#include "PlannerRecipes.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotFactory.h"
#include "Playerbots.h"
#include "ProfessionConfig.h"
#include "ProfessionVisit.h"
#include "RecipeIndex.h"
#include "SessionRules.h"
#include "SkillPathTypes.h"
#include "TestConstraints.h"
#include "Trainer.h"
#include "UpkeepIndex.h"
#include "UpkeepNeedRules.h"
#include "UpkeepRules.h"
#include "WorldLog.h"

// The profession errand of the RPG action layer (professions WR4b; split from NewRpgTrainers.cpp and
// NewRpgErrandStart.cpp, WR5c): the trip's profession need and its teachers, the trainer visit and its test command,
// and the trainer part of an errand stop (from NewRpgErrandVisit.cpp at landing WRL1, CS13's line ceiling)
using namespace NewRpgInternal;

namespace NewRpgInternal
{
// The profession trainer visit of an errand stop (professions §3.3, WR4b): each profession need (recomputed here) whose
// spell this trainer teaches, taught and paid through the core's trainer path at the reputation price when the need's
// funded share pays it. Every spell passes MayLearn (WR.11) and the factory's test of what a bot may learn from a
// trainer; the core's own CanTeachSpell runs before the teach and reads it back. One ProfessionVisit event (what the
// stop paid, in copper) and one profession decision row per need, its value in copper
// A spell behind a specialisation the bot lacks says so (`specialisation`): the path plans none (WPC.36), so the night
// check trainer_refused_specialisation expects no such row
void LearnAtProfessionTrainer(PlayerbotAI* botAI, Creature* creature)
{
    using Professions::Choice;
    using Professions::Reason;
    Player* bot = botAI->GetBot();
    std::shared_ptr<Planner::UpkeepIndex const> const index =
        Planner::UpkeepIndexReady() ? Planner::CurrentUpkeepIndex() : nullptr;
    Trainer::Trainer* trainer = sObjectMgr->GetTrainer(creature->GetEntry());
    uint32 const moneyBefore = bot->GetMoney();
    uint32 wanted = 0;
    uint32 learns = 0;
    uint32 ranks = 0;
    if (index && trainer && trainer->GetTrainerType() == Trainer::Type::Tradeskill &&
        trainer->IsTrainerValidForPlayer(bot) && BuysAtVendors(botAI))
    {
        std::shared_ptr<UpkeepNeeds::VisitNeeds const> const visit = ErrandNeeds(botAI, index);
        float const discount = bot->GetReputationPriceDiscount(creature);
        for (UpkeepNeeds::Need const& need : visit->needs.needs)
        {
            bool const mine = need.kind == UpkeepKind::Profession && need.step != UpkeepNeeds::ProfessionStep::Tool;
            Trainer::Spell const* spell = mine && need.due ? trainer->GetSpell(need.item) : nullptr;
            if (!spell)
                continue;  // not a due profession need, or another trainer teaches it
            ++wanted;
            Choice const choice = need.step == UpkeepNeeds::ProfessionStep::Rank     ? Choice::Rank
                                  : need.step == UpkeepNeeds::ProfessionStep::Recipe ? Choice::Recipe
                                                                                     : Choice::Learn;
            uint32 const price = UpkeepNeeds::TrainerPrice(spell->MoneyCost, discount);
            WorldLogFormat::Alternatives weighed = {{"price", static_cast<float>(price)},
                                                    {"funded", static_cast<float>(need.funded)},
                                                    {"gold", static_cast<float>(bot->GetMoney())}};
            Reason skip = Reason::GoldShort;
            if (!UpkeepNeeds::MayLearn(spell->SpellId) ||
                !PlayerbotFactory::IsTrainerSpellAllowedForBot(bot, trainer, spell))
                skip = Reason::Locked;
            else if (price > need.funded)
                skip = Reason::GoldShort;
            else if (!trainer->CanTeachSpell(bot, spell))
                skip = Reason::Access;
            else
            {
                uint32 const before = bot->GetMoney();
                trainer->TeachSpell(creature, bot, spell->SpellId);
                if (!trainer->CanTeachSpell(bot, spell))
                {
                    ++(choice == Choice::Rank ? ranks : learns);
                    uint32 const spent = before > bot->GetMoney() ? before - bot->GetMoney() : 0;
                    SpendFunded(botAI, need, spent);
                    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Profession, Professions::ChoiceWord(choice),
                                       Professions::ReasonWord(Reason::Taught), static_cast<float>(spent), weighed,
                                       spell->SpellId);
                    continue;
                }
                skip = Reason::Access;  // taught but the core still offers it: the teach did not take
            }
            for (uint32 const ability : spell->ReqAbility)
                if (Recipes::SpecialisationRuleOf(ability) && !bot->HasSpell(ability))
                    weighed.Add({"specialisation", static_cast<float>(ability)});
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Profession, Professions::ChoiceWord(Choice::Skip),
                               Professions::ReasonWord(skip), static_cast<float>(price), weighed, spell->SpellId);
        }
    }

    uint32 const paid = moneyBefore > bot->GetMoney() ? moneyBefore - bot->GetMoney() : 0;
    EventLog::Emit(bot, EventLog::EventType::ProfessionVisit, learns ? "learn" : (ranks ? "rank" : "none"),
                   creature->GetEntry(), int64(paid));
    if (!wanted)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Profession, Professions::ChoiceWord(Choice::Skip),
                           Professions::ReasonWord(Reason::NoSource), 0.0f, {}, creature->GetEntry());
}

// The trip's profession need: one learn or rank per trip, the first due one with a trainer, a funded one before an
// unfunded one (UpkeepNeeds::ProfessionErrandDue). A tool is a stock need, bought by the shop errand (WR5b)
UpkeepNeeds::Need const* ProfessionErrand(UpkeepNeeds::NeedList const& needs, bool buysAtVendors)
{
    UpkeepNeeds::Need const* profession = nullptr;
    for (UpkeepNeeds::Need const& need : needs.needs)
        if (buysAtVendors && need.kind == UpkeepKind::Profession && need.step != UpkeepNeeds::ProfessionStep::Tool &&
            need.due && need.trainer && need.copper > 0 &&
            (!profession || (!UpkeepNeeds::ProfessionErrandDue(*profession) && UpkeepNeeds::ProfessionErrandDue(need))))
            profession = &need;
    return profession;
}

// Every tradeskill trainer that teaches the profession spell as the trip's stops; a vendor stop within
// STOP_JOIN_YARDS of one that has no trainer yet takes it too
void AddProfessionTeachers(Player* bot, Planner::PlannerIndexes const& indexes, Planner::UpkeepIndex const& index,
                           uint32 spellId, float reachYards, std::vector<WorldTravel::ServiceStop>& stops)
{
    std::vector<WorldTravel::ServiceStop> teacherStops;
    for (Planner::UpkeepTrainer const& trainer : index.trainers)
        if (trainer.kind == Planner::TrainerKind::Tradeskill && UpkeepNeeds::Teaches(index, trainer, spellId))
            AddTrainerStops(TrainerSpawns(bot, indexes, index, trainer.key, reachYards),
                            WorldTravel::SERVICE_PROFESSION_TRAINER, teacherStops);
    WorldTravel::JoinTrainers(stops, teacherStops, WorldTravel::SERVICE_PROFESSION_TRAINER);
    stops.insert(stops.end(), teacherStops.begin(), teacherStops.end());
}

// The trainer part of an errand stop, read by the errand visit (NewRpgErrandVisit.cpp): the class trainer at the one
// stop that took the training errand (the first trainer stop of the trip), a weapon master or a profession trainer at a
// stop that took its errand, a riding trainer at each of its stops. False when the stop has no trainer part
bool TrainerPart(WorldTravel::TripStop const& tripStop, NewRpgInfo::ErrandStop& stop)
{
    auto const takes = [&tripStop](uint32 service, WorldTravel::ErrandKind kind)
    {
        return (tripStop.Services & service) &&
               std::any_of(tripStop.Errands.begin(), tripStop.Errands.end(),
                           [kind](WorldTravel::ErrandOffer const& errand) { return errand.Kind == kind; });
    };
    bool const classTrainer = takes(WorldTravel::SERVICE_TRAINER, WorldTravel::ErrandKind::Train);
    bool const weaponMaster = takes(WorldTravel::SERVICE_WEAPON_MASTER, WorldTravel::ErrandKind::Weapon);
    bool const professionTrainer = takes(WorldTravel::SERVICE_PROFESSION_TRAINER, WorldTravel::ErrandKind::Profession);
    if (!classTrainer && !weaponMaster && !professionTrainer &&
        !(tripStop.Services & WorldTravel::SERVICE_RIDING_TRAINER))
        return false;

    stop.trainerEntry = tripStop.Trainer ? tripStop.Trainer : tripStop.Id;
    stop.trainerProfession = !classTrainer && !weaponMaster && professionTrainer;
    stop.trainerRiding = !classTrainer && !weaponMaster && !professionTrainer;
    stop.trainerWeapon = !classTrainer && weaponMaster;
    return true;
}

// The bag slots the order's first cast takes beyond what its reagents free; a part stack of the product is room
uint32 CraftSlots(Player* bot, BankMail::CraftOrder const& order)
{
    // The visit asks one free slot of a processing cast, whose yield is random
    if (order.source)
        return 1;

    std::shared_ptr<Recipes::RecipeIndex const> const index = Planner::CurrentRecipeIndex();
    Recipes::Recipe const* recipe = index ? index->RecipeOf(order.spell) : nullptr;
    if (!recipe || !recipe->product)
        return 0;

    CraftRules::BagState bags;
    auto const note = [&bags, bot](uint32 item)
    {
        bags.items[item] = bot->GetItemCount(item, false);
        if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item))
            bags.maxStack[item] = proto->GetMaxStackSize();
    };
    for (Recipes::ItemCount const& reagent : recipe->reagents)
        note(reagent.item);
    note(recipe->product);
    uint32 const before = bags.SlotsUsed();
    for (Recipes::ItemCount const& reagent : recipe->reagents)
        bags.items[reagent.item] -= std::min<uint32>(reagent.count, bags.items[reagent.item]);
    bags.items[recipe->product] += recipe->productCount;
    uint32 const after = bags.SlotsUsed();
    return after > before ? after - before : 0;
}

bool QueuedCraftFindsRoom(PlayerbotAI* botAI, BankMail::CraftOrder const& order)
{
    Player* const bot = botAI->GetBot();
    uint32 const slots = CraftSlots(bot, order);
    uint32 const free = WorldTravel::FreeGeneralSlots(bot);
    return WorldTravel::CraftFindsRoom(slots, free, 0) ||
           WorldTravel::CraftFindsRoom(slots, free, SellableSlots(botAI));
}

namespace
{
// The nearest stations of a focus within the walk limit as the trip's stops; a vendor or other stop within
// STOP_JOIN_YARDS of a station takes the station too
void AddStations(Player* bot, Planner::PlannerIndexes const& indexes, uint32 focus, float reachYards,
                 std::vector<WorldTravel::ServiceStop>& stops)
{
    constexpr std::size_t STATION_STOPS = 3;
    std::vector<WorldTravel::ServiceStop> stations;
    auto const usable = [&](Planner::Service const& spot)
    { return spot.focus == focus && Planner::FarTaste::HomeService(spot.zoneId, bot->getRace(), bot->GetLevel()); };
    for (Planner::Nearby const& found :
         indexes.NearestWhere(Planner::ServiceKind::Station, bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(),
                              bot->GetPositionZ(), STATION_STOPS, usable, reachYards))
    {
        Planner::Service const& station = indexes.services[found.index];
        stations.push_back(
            {station.entry, {station.mapId, station.x, station.y, station.z}, WorldTravel::SERVICE_STATION});
    }
    WorldTravel::MergeServiceStops(stops, stations);
}

// A vendor's gold-only row of an item: its slot, or the list's size when it sells none
uint32 VendorSlotOf(VendorItemData const* items, uint32 item)
{
    uint32 const count = items ? items->GetItemCount() : 0;
    uint32 slot = 0;
    while (slot < count && (items->GetItem(slot)->item != item || items->GetItem(slot)->ExtendedCost))
        ++slot;
    return slot;
}

// The units the bot holds of an item for itself: its bags and bank, and what waits for it in the mail
uint64 HeldUnits(PlayerbotAI* botAI, Player* bot, uint32 item)
{
    return GuildOrderRules::OwnOf(bot->GetItemCount(item, true) + BankMail::UnitsOf(botAI->bankMail.mail.units, item),
                                  Guilds::HeldForCrafts(bot->GetGUID().GetCounter(), item));
}
}  // namespace

// The skill path's first queued craft the bags allow (WR14; the first at a station before one without, WR14b), and the
// nearest stations of its focus within the walk limit as the trip's stops; a vendor or other stop within
// STOP_JOIN_YARDS of a station takes the station too. A station the bot lights itself (a cook's campfire, WR15) is
// carried: any stop takes the craft
void AddCraft(PlayerbotAI* botAI, Player* bot, Planner::PlannerIndexes const& indexes, float reachYards,
              WorldTravel::ErrandSnapshot& snapshot)
{
    std::size_t at = 0;
    float worth = 0.0f;
    std::optional<BankMail::CraftOrder> order = BankMail::QueuedStationCraft(botAI, worth);
    // A guildmate's order without a station of its own joins the trip (guilds WGU4c)
    if (!order)
        for (BankMail::CraftOrder const& owed : BankMail::GuildOrderCrafts(botAI))
            if (!owed.focus)
            {
                order = owed;
                break;
            }
    if (!order)
    {
        // Economy EC60: a craft with a focus left here waits for the bot's own fire to cool down: no trip takes it
        order = BankMail::QueuedCraft(botAI, 0, at, worth);
        while (order && order->focus)
            order = BankMail::QueuedCraft(botAI, at + 1, at, worth);
    }
    // An item for the disenchant outlet (WR14c) is done where the trip stops, as a craft without a station: it joins
    if (!order)
    {
        order = BankMail::DisenchantOrder(botAI);
        worth = 0.0f;
    }
    if (!order)
        return;

    WorldTravel::CraftLine line = std::move(snapshot.Craft.Line);  // AddCraftLine's, filled before
    snapshot.Craft = {order->spell, order->focus, worth,
                      BankMail::OwnFireOf(bot, order->focus) != CraftRules::OwnFire::None, CraftSlots(bot, *order)};
    snapshot.Craft.Line = std::move(line);
    if (!order->focus)
        return;
    AddStations(bot, indexes, order->focus, reachYards, snapshot.Stops);
}

namespace
{
// The auction house a town run may buy at, within the ceilings of the path's buy lines, which cover every unit (economy
// ED5c: the run's casts bound the units, FillHouse): none for a bot that noauction keeps from it
struct RunMarket
{
    std::shared_ptr<AuctionIndex::Snapshot const> index;
    AuctionHouseEntry const* house = nullptr;
    std::vector<AuctionRules::BuyLine> buyList;
};

RunMarket MarketOfRun(PlayerbotAI* botAI, Player* bot)
{
    RunMarket market;
    market.index = TestConstraints::AuctionStopsOffered(botAI->testConstraints) ? AuctionIndex::Current() : nullptr;
    if (market.index)
        market.house = AuctionHouseMgr::GetAuctionHouseEntryFromFactionTemplate(bot->GetFaction());
    if (market.house)
        market.buyList = Planner::BuyListOf(botAI, {}, [](uint32) { return std::numeric_limits<uint32>::max(); });
    return market;
}

// A craft's station and whether the bot lights it itself
void FillStation(Player* bot, uint32 focus, WorldTravel::CraftLine& line)
{
    line.Focus = focus;
    CraftRules::OwnFire const own = BankMail::OwnFireOf(bot, focus);
    line.Carried = own != CraftRules::OwnFire::None;
    line.Cooling = own == CraftRules::OwnFire::Cooling;
}

// A reagent of the line (its item and what a cast takes are set) as the bags, the bank and the mail hold it and as the
// bot's side's house lists it for the line's casts within the path's buy line (FillHouse); the line's points are set
// before
void FillReagent(PlayerbotAI* botAI, Player* bot, RunMarket const& market, WorldTravel::CraftLine const& line,
                 WorldTravel::CraftReagent& unit)
{
    unit.Bags = Guilds::OwnInBags(bot, unit.Item);
    unit.Bank = bot->GetItemCount(unit.Item, true) - bot->GetItemCount(unit.Item, false);
    unit.Mail = GuildOrderRules::OwnInMail(BankMail::UnitsOf(botAI->bankMail.mail.units, unit.Item),
                                           GuildBankStore::InBags(bot, unit.Item),
                                           Guilds::HeldForCrafts(bot->GetGUID().GetCounter(), unit.Item));
    auto const buyLine =
        std::find_if(market.buyList.begin(), market.buyList.end(), [&unit](AuctionRules::BuyLine const& want)
                     { return want.item == unit.Item && want.owner == AuctionRules::LineOwner::Path; });
    AuctionIndex::ItemEntry const* entry = buyLine != market.buyList.end() ? market.index->Find(unit.Item) : nullptr;
    if (entry)
        WorldTravel::FillHouse(line, unit, *buyLine, entry->offers, static_cast<uint8>(market.house->houseId));
}

// A recipe's reagents on the line (FillReagent)
void FillReagents(PlayerbotAI* botAI, Player* bot, Recipes::Recipe const& recipe, RunMarket const& market,
                  WorldTravel::CraftLine& line)
{
    for (Recipes::ItemCount const& reagent : recipe.reagents)
    {
        if (!reagent.count)
            continue;
        WorldTravel::CraftReagent& unit = line.Reagents.emplace_back();
        unit.Item = reagent.item;
        unit.PerCast = reagent.count;
        FillReagent(botAI, bot, market, line, unit);
    }
}

// The nearest supply vendors that always stock a reagent the bot lacks for the line's casts, and their prices on the
// line. A limited stock is not counted on: a run planned 18 casts on a vendor's 3 herbs (economy ED5d)
std::vector<WorldTravel::ServiceStop> SupplyVendors(Player* bot, Planner::PlannerIndexes const& indexes,
                                                    float reachYards, WorldTravel::CraftLine& line)
{
    uint32 const casts = WorldTravel::RunCasts(line);
    std::vector<uint32> lacking;
    for (WorldTravel::CraftReagent const& unit : line.Reagents)
        if (uint64(unit.Bags) + unit.Bank + unit.Mail < WorldTravel::RunUnits(casts, unit))
            lacking.push_back(unit.Item);
    std::vector<WorldTravel::ServiceStop> stops;
    if (lacking.empty())
        return stops;

    constexpr std::size_t SUPPLY_VENDORS = 2;
    auto const stocks = [](VendorItemData const* items, uint32 item)
    {
        uint32 const slot = VendorSlotOf(items, item);
        return slot < items->GetItemCount() && !items->GetItem(slot)->maxcount;
    };
    auto const usable = [&](Planner::Service const& spot)
    {
        VendorItemData const* items = sObjectMgr->GetNpcVendorItemList(spot.entry);
        return items && Planner::Usable(bot, spot.factionTemplate, spot.zoneId) &&
               std::any_of(lacking.begin(), lacking.end(), [&](uint32 item) { return stocks(items, item); });
    };
    for (Planner::Nearby const& found :
         indexes.NearestWhere(Planner::ServiceKind::Vendor, bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(),
                              bot->GetPositionZ(), SUPPLY_VENDORS, usable, reachYards))
    {
        Planner::Service const& spot = indexes.services[found.index];
        VendorItemData const* items = sObjectMgr->GetNpcVendorItemList(spot.entry);
        for (WorldTravel::CraftReagent& unit : line.Reagents)
        {
            ItemTemplate const* proto = stocks(items, unit.Item) ? sObjectMgr->GetItemTemplate(unit.Item) : nullptr;
            if (!proto)
                continue;
            uint32 const price = static_cast<uint32>(std::max<int32>(proto->BuyPrice, 0));
            uint32 const each = std::max<uint32>(price / std::max<uint32>(proto->BuyCount, 1), 1);
            unit.VendorCopper = unit.VendorCopper ? std::min(unit.VendorCopper, each) : each;
        }
        stops.push_back({spot.entry,
                         {spot.mapId, spot.x, spot.y, spot.z},
                         WorldTravel::SERVICE_VENDOR | WorldTravel::SERVICE_SUPPLY_VENDOR});
    }
    return stops;
}

// Economy ED5d: the next craft's line once per herb the bot can mill for one of its reagents, that reagent as the herb,
// each with its supply vendors
void MilledLines(PlayerbotAI* botAI, Player* bot, Planner::PlannerIndexes const& indexes, float reachYards,
                 Recipes::RecipeIndex const& index, SkillPath::Path const& path, RunMarket const& market,
                 WorldTravel::CraftLine const& next, std::vector<WorldTravel::CraftLine>& milled,
                 std::vector<std::vector<WorldTravel::ServiceStop>>& vendors)
{
    if (!bot->HasSpell(Recipes::ProcessSpell(Recipes::ProcessKind::Mill)))
        return;
    for (std::size_t slot = 0; slot < next.Reagents.size(); ++slot)
        for (std::size_t const at : index.YieldedBy(next.Reagents[slot].Item))
        {
            Recipes::Process const& process = index.Processes()[at];
            if (process.kind != Recipes::ProcessKind::Mill || process.rank > next.Skill)
                continue;
            WorldTravel::CraftReagent herb;
            herb.Item = process.source;
            herb.PerCast = next.Reagents[slot].PerCast;
            herb.Pigment = next.Reagents[slot].Item;
            herb.Takes = std::max<uint32>(process.consumed, 1);
            for (Recipes::Yield const& yield : process.yields)
                if (yield.item == herb.Pigment)
                    herb.Yields += yield.expected;
            if (!(herb.Yields > 0.0))
                continue;
            FillReagent(botAI, bot, market, next, herb);
            if (!SkillPath::MaterialOf(path, herb.Item))
                herb.Bank = 0;  // the bank visit withdraws only what the path uses
            WorldTravel::CraftLine line = next;
            line.Reagents[slot] = herb;
            line.Slots = std::max<uint32>(line.Slots, 1);  // a milling cast asks a free slot
            vendors.push_back(SupplyVendors(bot, indexes, reachYards, line));
            milled.push_back(std::move(line));
        }
}

// Economy ED5a: the lines of the known recipes of `next`'s craft that make one of its reagents, each with the supply
// vendors of its own reagents. A craft cast once per wait is no run of casts (WPC42)
void PartLines(PlayerbotAI* botAI, Player* bot, Planner::PlannerIndexes const& indexes, float reachYards,
               Recipes::RecipeIndex const& index, Recipes::Recipe const& next, RunMarket const& market,
               WorldTravel::CraftLine const& nextLine, std::vector<WorldTravel::CraftLine>& parts,
               std::vector<std::vector<WorldTravel::ServiceStop>>& vendors)
{
    for (Recipes::ItemCount const& reagent : next.reagents)
        for (std::size_t const at : index.MadeBy(reagent.item))
        {
            Recipes::Recipe const& made = index.Recipes()[at];
            if (made.skill != next.skill || made.effect != Recipes::Effect::Make || Recipes::IsScrollKey(made.spell) ||
                Recipes::Waits(made) || !bot->HasSpell(made.spell))
                continue;
            WorldTravel::CraftLine line;
            line.Recipe = made.spell;
            line.Known = true;
            line.Skill = nextLine.Skill;
            line.Cap = nextLine.Cap;
            line.RankBy = nextLine.RankBy;
            line.LagPoints = nextLine.LagPoints;
            line.PointMinutes = nextLine.PointMinutes;
            line.SpendCopper = nextLine.SpendCopper;
            WorldTravel::SetPoints(line, made.yellow, made.grey, index.Rates().Step(true));
            if (!(line.PointsPerCast > 0.0f))
                continue;
            FillStation(bot, made.focus, line);
            line.Slots = CraftSlots(bot, BankMail::CraftOrder{made.spell, 0, made.focus, 1});
            line.Part.Item = reagent.item;
            FillReagents(botAI, bot, made, market, line);
            vendors.push_back(SupplyVendors(bot, indexes, reachYards, line));
            parts.push_back(std::move(line));
        }
}
}  // namespace

void AddCraftLine(PlayerbotAI* botAI, Player* bot, Planner::PlannerIndexes const& indexes, float reachYards,
                  WorldTravel::ErrandSnapshot& snapshot)
{
    WorldTravel::CraftLine& line = snapshot.Craft.Line;
    line = {};
    snapshot.Tried = botAI->bankMail.triedRun;  // economy EC61
    Planner::GoalApply::BotGoals const* goals = botAI->KeepsPossessions() ? botAI->planner.goals.get() : nullptr;
    SkillPath::Path const* path = goals ? goals->path.get() : nullptr;
    std::shared_ptr<Recipes::RecipeIndex const> const index = path ? Planner::CurrentRecipeIndex() : nullptr;
    if (!index || path->chosen < 0 || path->chosen >= static_cast<int>(path->weighed.size()))
        return;

    // The chosen stretch's line when it is a crafter's that lags its reference (the session's own test), and its next
    // craft that gives a point; none leaves the recipe 0 (no_recipe). A craft cast once per wait is no run of casts
    // (WPC42): the stop makes it from the queue
    SkillPath::Stretch const& stretch = path->weighed[path->chosen];
    auto const state =
        std::find_if(path->session.begin(), path->session.end(),
                     [&stretch](SessionRules::SkillState const& skill) { return skill.skill == stretch.skill; });
    if (state == path->session.end() || !state->crafter || !SessionRules::Lags(*state))
        return;
    // The pure skill, as the path and the reference read it (economy ED5a): a racial bonus gains no point
    uint32 const value = bot->GetPureSkillValue(stretch.skill);
    line.LagPoints = SessionRules::Lag(state->reference, value);
    auto const next = std::find_if(stretch.steps.begin(), stretch.steps.end(),
                                   [value, &index](SkillPath::PathStep const& step)
                                   {
                                       if (step.kind != SkillPath::StepKind::Craft || step.to <= value)
                                           return false;
                                       Recipes::Recipe const* made = index->RecipeOf(step.id);
                                       return !made || !Recipes::Waits(*made);
                                   });
    Recipes::Recipe const* recipe = next != stretch.steps.end() ? index->RecipeOf(next->id) : nullptr;
    if (!line.LagPoints || !recipe)
        return;
    line.Recipe = next->id;
    line.Skill = value;
    uint32 const cast = Recipes::CastSpell(next->id);
    line.Known = bot->HasSpell(cast);
    std::shared_ptr<Planner::UpkeepIndex const> const upkeep =
        Planner::UpkeepIndexReady() ? Planner::CurrentUpkeepIndex() : nullptr;
    // Economy EC45: a recipe the trip's trainer stop teaches (the errand start's profession learn) counts as known
    line.TaughtBy = !line.Known && upkeep ? upkeep->TradeskillSpell(cast) : 0;
    // The errand start's profession learn may be the next rank of this skill, which lifts the cap before the craft
    WorldTravel::TripRank rank;
    if (uint32 const sold = upkeep ? snapshot.Profession.Spell : 0)
        for (Recipes::Rung const& rung : index->Ladder(stretch.skill))
            if (upkeep->TradeskillSpell(rung.spell) == sold)
                rank = {sold, rung.cap};
    WorldTravel::LimitToCap(line, bot->GetPureMaxSkillValue(stretch.skill), rank);
    WorldTravel::SetPoints(line, recipe->yellow, recipe->grey, index->Rates().Step(true));
    if (!WorldTravel::KnownOnTrip(snapshot) || !(line.PointsPerCast > 0.0f))
        return;
    FillStation(bot, recipe->focus, line);
    if (line.Cooling)
        return;  // economy EC60: no run (CraftTownOf's cause), so nothing to price
    line.Slots = CraftSlots(bot, BankMail::CraftOrder{next->id, 0, recipe->focus, 1});
    line.PointMinutes = Planner::Goals::SKILLUP_MINUTES;
    std::optional<PerfMonitorScope> part;  // logic cost LH25: the row of the part that runs now
    part.emplace(SubmitRow(botAI, "planner errand: craft line needs"));
    std::shared_ptr<UpkeepNeeds::VisitNeeds const> const needs = upkeep ? ErrandNeeds(botAI, upkeep) : nullptr;
    part.reset();
    line.SpendCopper = needs ? AuctionRules::Spendable(bot->GetMoney(), UpkeepNeeds::MarketKept(needs->needs), 0) : 0;

    BankMail::RefreshMailKnowledge(bot, botAI->bankMail.mail);
    part.emplace(SubmitRow(botAI, "planner errand: craft line market"));
    RunMarket const market = MarketOfRun(botAI, bot);
    part.emplace(SubmitRow(botAI, "planner errand: craft line reagents"));
    FillReagents(botAI, bot, *recipe, market, line);
    std::vector<WorldTravel::ServiceStop> supply = SupplyVendors(bot, indexes, reachYards, line);
    part.emplace(SubmitRow(botAI, "planner errand: craft line parts"));

    auto const givesCast = [&line]
    { return WorldTravel::CraftCastsWithin(line, 1, {true, true, true, true}, std::numeric_limits<uint64>::max()); };
    // Economy ED5d: no source gives a cast of it, but the bot can mill the pigment it lacks
    if (!givesCast())
    {
        std::vector<WorldTravel::CraftLine> milled;
        std::vector<std::vector<WorldTravel::ServiceStop>> vendors;
        MilledLines(botAI, bot, indexes, reachYards, *index, *path, market, line, milled, vendors);
        if (std::size_t const at = WorldTravel::MilledCraftOf(line, milled); at < milled.size())
        {
            line = std::move(milled[at]);
            supply = std::move(vendors[at]);
        }
    }
    // Economy ED5a: nor that, but the bot makes a part it lacks: the run makes that part
    if (!givesCast())
    {
        std::vector<WorldTravel::CraftLine> parts;
        std::vector<std::vector<WorldTravel::ServiceStop>> vendors;
        PartLines(botAI, bot, indexes, reachYards, *index, *recipe, market, line, parts, vendors);
        line = WorldTravel::RunCraftOf(line, static_cast<uint32>(std::ceil(next->casts)), parts);
        for (std::size_t at = 0; at < parts.size(); ++at)
            if (parts[at].Recipe == line.Recipe)
                supply = std::move(vendors[at]);
    }
    part.reset();

    // The run's stops: its stations, then the supply vendors by their entry: a merge by distance would put the supply
    // on another vendor's stop, which the visit uses in its place
    if (line.Focus && !line.Carried)
        AddStations(bot, indexes, line.Focus, reachYards, snapshot.Stops);
    for (WorldTravel::ServiceStop const& vendor : supply)
    {
        auto const same =
            std::find_if(snapshot.Stops.begin(), snapshot.Stops.end(),
                         [&vendor](WorldTravel::ServiceStop const& stop)
                         {
                             return stop.Id == vendor.Id &&
                                    WorldTravel::Yards(stop.Place, vendor.Place) <= WorldTravel::STOP_JOIN_YARDS;
                         });
        if (same != snapshot.Stops.end())
            same->Services |= vendor.Services;
        else
            snapshot.Stops.push_back(vendor);
    }
}

void NoteTownRun(PlayerbotAI* botAI, Player* bot, WorldTravel::ErrandSnapshot const& snapshot,
                 WorldTravel::TripPlan const& plan)
{
    using Professions::Choice;
    using Professions::Reason;
    WorldTravel::CraftLine const& line = snapshot.Craft.Line;
    WorldTravel::CraftTown const town = WorldTravel::CraftTownOf(snapshot);
    auto const runCraft = [&line](WorldTravel::ErrandOffer const& errand)
    { return errand.Kind == WorldTravel::ErrandKind::Craft && !errand.Held && errand.Id == line.Recipe; };
    WorldTravel::TripStop const* at = nullptr;
    for (WorldTravel::TripStop const& stop : plan.Stops)
        if (town.Casts && std::any_of(stop.Errands.begin(), stop.Errands.end(), runCraft))
        {
            at = &stop;
            break;
        }

    BankMail::TownRun& run = botAI->bankMail.townRun;
    botAI->bankMail.saleRun = {};  // economy EC40b: a new trip buys its own
    run.recipe = at ? line.Recipe : 0;
    run.casts = at ? town.Casts : 0;
    run.lag = line.LagPoints;
    run.post = at && WorldTravel::PostsAfterCraft(*at) && TestConstraints::AuctionStopsOffered(botAI->testConstraints);
    run.crafted = run.postDue = run.began = run.greenDue = run.open = run.cut = false;
    run.planned = at ? WorldTravel::CraftTriedOf(snapshot) : WorldTravel::CraftTried{};
    run.part = WorldTravel::KeptPart(run.part, line, at != nullptr);
    run.herb = {};
    run.milled = false;
    run.orders.clear();
    run.held.clear();
    run.vendor.clear();
    if (at)
    {
        for (WorldTravel::CraftReagent const& unit : line.Reagents)
        {
            run.held.emplace_back(unit.Item, unit.Bags + unit.Bank + unit.Mail);
            if (unit.Takes)
                run.herb = unit;
        }
        run.vendor.assign(town.VendorUnits.begin(), town.VendorUnits.end());
    }

    // The row: planned; not worth it (the run makes casts, the trip took no stop for it); or the refusal's cause
    uint8 word = 0;
    std::string_view text;
    if (at)
    {
        word = 1;
        text = Professions::ReasonWord(Reason::Planned);
    }
    else if (town.Casts)
    {
        word = 2;
        text = Professions::ReasonWord(Reason::NotWorthIt);
    }
    else if (town.Cause != WorldTravel::CraftCause::None)
    {
        word = static_cast<uint8>(2 + static_cast<uint8>(town.Cause));
        text = WorldTravel::CraftCauseWord(town.Cause);
    }
    if (word == run.lastWord && line.Recipe == run.lastRecipe)
        return;
    run.lastWord = word;
    run.lastRecipe = line.Recipe;
    if (word)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Profession, Professions::ChoiceWord(Choice::Town), text,
                           static_cast<float>(line.LagPoints),
                           {{"casts", static_cast<float>(town.Casts)},
                            {"worth", town.WorthCopper},
                            {"buy", static_cast<float>(town.BuyCopper)}},
                           Recipes::CastSpell(line.Recipe));
}

void BuyCraftSupply(PlayerbotAI* botAI, Player* bot, Creature* vendor)
{
    using Professions::Choice;
    using Professions::Reason;
    BankMail::TownRun& run = botAI->bankMail.townRun;
    VendorItemData const* items = run.recipe && !run.crafted ? vendor->GetVendorItems() : nullptr;
    if (!items)
        return;

    // economy EC21: only what the plan buys here; a unit the house lists cheaper comes from there, by mail
    for (auto& [item, planned] : run.vendor)
    {
        uint32 const slot = VendorSlotOf(items, item);
        ItemTemplate const* proto = slot < items->GetItemCount() ? sObjectMgr->GetItemTemplate(item) : nullptr;
        uint64 const wanted = BankMail::RunBuyUnits(run, item);
        // The bank's units were withdrawn at the stop's start or are on the trip; the mail's are taken at the town
        uint64 const held = HeldUnits(botAI, bot, item);
        if (!proto || held >= wanted)
            continue;
        uint64 const units = std::min<uint64>(wanted - held, planned);
        uint32 const perLot = std::max<uint32>(proto->BuyCount, 1);
        uint32 const lots =
            static_cast<uint32>(std::min<uint64>((units + perLot - 1) / perLot, std::numeric_limits<uint8>::max()));
        uint32 const before = bot->GetItemCount(item, false);
        uint64 const money = bot->GetMoney();
        uint32 const bought = BuyLots(bot, vendor, slot, item, lots);
        uint32 const after = bot->GetItemCount(item, false);
        planned -= std::min(planned, after > before ? after - before : 0u);  // held now (ED5c)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Profession, Professions::ChoiceWord(Choice::Reagent),
                           Professions::ReasonWord(bought == lots ? Reason::Access : Reason::GoldShort),
                           static_cast<float>(money > bot->GetMoney() ? money - bot->GetMoney() : 0),
                           {{"units", static_cast<float>(after > before ? after - before : 0)}}, item);
    }
}
}  // namespace NewRpgInternal

namespace ProfessionVisit
{
// `playerbots professions visit <bot>` (a GM test command): the profession stop's handler run now on the nearest
// tradeskill trainer within VISIT_REACH_YARDS of the bot, as the bank visit command does; the walk to a far trainer is
// the errand's job. World thread, between the map updates
bool Run(Player* bot, std::string& report)
{
    constexpr float VISIT_REACH_YARDS = 60.0f;
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI)
        report = "the bot is not a playerbot";
    else if (!botAI->KeepsPossessions())
        report = "the bot does not keep its possessions (not a persistent bot)";
    else if (!bot->IsAlive())
        report = "the bot is dead";
    else if (!Planner::IndexesReady() || !Planner::UpkeepIndexReady())
        report = "the planner's indexes are not ready";
    if (!report.empty())
        return false;

    std::shared_ptr<Planner::PlannerIndexes const> const indexes = Planner::Indexes();
    for (Planner::Nearby const& found :
         indexes->NearestAll(Planner::ServiceKind::Trainer, bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(),
                             bot->GetPositionZ(), VISIT_REACH_YARDS))
    {
        uint32 const entry = indexes->services[found.index].entry;
        Trainer::Trainer const* trainer = sObjectMgr->GetTrainer(entry);
        if (!trainer || trainer->GetTrainerType() != Trainer::Type::Tradeskill)
            continue;
        Creature* creature = bot->FindNearestCreature(entry, VISIT_REACH_YARDS);
        if (!creature)
            continue;
        uint32 const before = bot->GetMoney();
        NewRpgInternal::LearnAtProfessionTrainer(botAI, creature);
        report = "trainer " + std::to_string(entry) + " " + std::to_string(static_cast<uint32>(found.distance)) +
                 " yd away, paid " + std::to_string(before > bot->GetMoney() ? before - bot->GetMoney() : 0) +
                 " copper";
        return true;
    }

    report = "no tradeskill trainer within " + std::to_string(static_cast<uint32>(VISIT_REACH_YARDS)) + " yd";
    return false;
}
}  // namespace ProfessionVisit
