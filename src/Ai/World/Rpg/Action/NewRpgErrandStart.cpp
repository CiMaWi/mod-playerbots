/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <array>
#include <chrono>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include "AuctionBuyList.h"
#include "AuctionIndex.h"
#include "BankMailConfig.h"
#include "BankMailService.h"
#include "BankMailState.h"
#include "BankRulesInput.h"
#include "BankVisit.h"
#include "BotTraitMgr.h"
#include "BotTravel.h"
#include "CraftVisit.h"
#include "DBCStores.h"
#include "ErrandRules.h"
#include "ErrandTasks.h"
#include "ErrandTrip.h"
#include "GoalInterface.h"
#include "GoalTripStart.h"
#include "GroupPurposeMgr.h"
#include "GuildBankVisit.h"
#include "GuildGiftVisit.h"
#include "GuildOrderWish.h"
#include "GuildOrderWork.h"
#include "InterludeInputs.h"
#include "InventorySlots.h"
#include "ItemUsageValue.h"
#include "ItemWorthRules.h"
#include "MailVisit.h"
#include "NewRpgAction.h"
#include "NewRpgErrandInternal.h"
#include "NewRpgInfo.h"
#include "NewRpgInternal.h"
#include "NewRpgStatusEnd.h"
#include "NewRpgTriggers.h"
#include "PerfMonitor.h"
#include "PlannerBotState.h"
#include "PlannerIndexViews.h"
#include "PlannerIndexes.h"
#include "PlannerInternal.h"
#include "PlannerRouteCost.h"
#include "PlannerService.h"
#include "PlannerSubmitKept.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PvpCatalogue.h"
#include "QuestDef.h"
#include "QuestGroupBoard.h"
#include "QuestIndex.h"
#include "QuestPlaceGate.h"
#include "RouteService.h"
#include "RpgMemos.h"
#include "SkillPathLive.h"
#include "Spell.h"
#include "SpellAuraEffects.h"
#include "SpellInfo.h"
#include "StartingHistoryRules.h"
#include "StrengthBuy.h"
#include "TestConstraints.h"
#include "TestProbe.h"
#include "TraitRules.h"
#include "TravelGraph.h"
#include "TravelMgr.h"
#include "UpkeepIndex.h"
#include "UpkeepNeedRules.h"
#include "UpkeepRules.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"
#include "WorldLogStatus.h"
#include "WorldTravelConfig.h"
#include "WorldTravelRules.h"

using namespace NewRpgInternal;

// The bank, mail, guild bank and auction figures of a trip, and what reading them found: the start that acts on them
// tells the bot (NoteBankMail)
struct WorldTravel::BankMailReading
{
    ErrandSnapshot figures;               // these fields only
    BankMail::UnspentRecord unspentThen;  // the record as this read found it
    BankMail::UnspentRecord unspent;      // and as it leaves it
    std::vector<AuctionRules::BuyLine> wanted;
    uint64 purse{0};
};

namespace
{
using WorldTravel::BankMailReading;

// What the buy list's lines save at their typical prices (WA4b, AuctionBuyList.h WantedWorth; WA.4: no current offer
// read here) for the gold the market may spend: the needs list's (cached per trip state, ErrandNeeds)
struct WantedRead
{
    uint32 worth{0};
    uint64 spendable{0};  // what the market may spend: the unspent record's purse (UnspentRules.h)
    std::vector<AuctionRules::BuyLine> lines;
};

WantedRead WantedWorthOf(PlayerbotAI* botAI, Player* bot)
{
    std::shared_ptr<Planner::UpkeepIndex const> const upkeep =
        Planner::UpkeepIndexReady() ? Planner::CurrentUpkeepIndex() : nullptr;
    std::shared_ptr<AuctionIndex::Snapshot const> const market = AuctionIndex::Current();
    std::optional<PerfMonitorScope> needsTimer(std::in_place,
                                               NewRpgInternal::SubmitRow(botAI, "planner errand: wanted worth needs"));
    std::shared_ptr<UpkeepNeeds::VisitNeeds const> const needs =
        upkeep && market ? NewRpgInternal::ErrandNeeds(botAI, upkeep) : nullptr;
    needsTimer.reset();
    if (!needs)
        return {};
    uint64 const spendable = AuctionRules::Spendable(bot->GetMoney(), UpkeepNeeds::MarketKept(needs->needs), 0);
    if (!spendable)
        return {};
    uint64 worth = 0;
    std::vector<AuctionRules::BuyLine> lines = Planner::BuyListOf(botAI);
    for (AuctionRules::BuyLine const& line : lines)
        if (AuctionIndex::ItemEntry const* entry = market->Find(line.item))
            worth += AuctionRules::WantedWorth(line, entry->typical.unitPrice, spendable);
    return {static_cast<uint32>(std::min<uint64>(worth, std::numeric_limits<uint32>::max())), spendable,
            std::move(lines)};
}

// Only a bot the bank rule governs (keeps its possessions) has any. Changes nothing the bot remembers but the caches of
// its mail and its carried keeps
BankMailReading ReadBankMail(PlayerbotAI* botAI, Player* bot, bool strengthGear)
{
    BankMailReading reading;
    WorldTravel::ErrandSnapshot& snapshot = reading.figures;
    snapshot.Governed = botAI->KeepsPossessions();
    if (!snapshot.Governed)
        return reading;

    BankMail::BotBankMail& known = botAI->bankMail;
    reading.unspentThen = reading.unspent = known.unspent;
    BankMail::RefreshMailKnowledge(bot, known.mail);
    BankMail::DueTotal const due = BankMail::DueAt(known.bank.kept, bot->GetLevel());
    // Read here, whatever sale was read before: the deposits and the bag stock's gain over a vendor (WA3b)
    std::optional<PerfMonitorScope> part;  // logic cost LH25: the row of the part that runs now
    part.emplace(NewRpgInternal::SubmitRow(botAI, "planner errand: carried keeps"));
    BankMail::CarriedKeeps const& keeps = BankMail::ReadCarriedKeeps(botAI);
    part.reset();
    uint32 const carried = BankMail::DepositStacks(keeps.items, bot->GetLevel());
    snapshot.Orderliness = BotTraitMgr::instance().Trait(bot->GetGUID().GetCounter(), TraitRules::Trait::Orderliness);
    snapshot.MailWaiting = known.mail.waiting;
    snapshot.MailDefaultWorth = sPlayerbotAIConfig.BankMail.MailDefaultWorthCopper;
    snapshot.MailExpectedCopper = known.mail.expectedCopper;
    snapshot.OrderMail = Guilds::HasOrderMail(botAI);
    part.emplace(NewRpgInternal::SubmitRow(botAI, "planner errand: wanted worth"));
    WantedRead wanted = WantedWorthOf(botAI, bot);
    part.reset();
    // PW12: a visit that left worth unspent (mail for want of room, lots held back, wanted lines no lot satisfied)
    // leaves that worth out of the offers until the record changes
    BankMail::UnspentNow const now{bot->GetLevel(),
                                   WorldTravel::FreeGeneralSlots(bot),
                                   known.mail.waiting,
                                   known.mail.expectedCopper,
                                   keeps.auctionGain,
                                   wanted.worth,
                                   wanted.spendable,
                                   due.count,
                                   std::min<uint32>(carried, known.bank.freeSlots)};
    BankMail::UnspentOffer const counts =
        BankMail::CountedOffer(reading.unspent, now, {known.mail.seenCopper, keeps.auctionGain, wanted.worth});
    reading.wanted = std::move(wanted.lines);
    reading.purse = wanted.spendable;
    snapshot.MailSeenCopper = counts.seenCopper;
    snapshot.AuctionStockWorth = counts.stockGain;
    snapshot.AuctionWantedWorth = counts.wantedWorth;
    // EC43: a bank visit that moved nothing leaves the due items and the deposit slots out until room or the due list
    // grows
    snapshot.BankDueCount = counts.bankHeld ? 0 : due.count;
    snapshot.BankDueWorth = counts.bankHeld ? 0 : due.worth;
    snapshot.BankDepositSlots = counts.bankHeld ? 0 : std::min<uint32>(carried, known.bank.freeSlots);
    // Strength SG7: the buy trip claims the auctioneer at a typical upgrade's price for the bot's level, read from the
    // market now; at least a copper, so the ordered stop joins while the market knows no price for the band
    if (strengthGear)
    {
        std::shared_ptr<AuctionIndex::Snapshot const> const market = AuctionIndex::Current();
        snapshot.AuctionGearWorth =
            std::max<uint32>(market ? Strength::TypicalGearPrice(market->items, bot->GetLevel()) : 0, 1);
    }
    // NR12b: the banked sale stock's gain draws an auctioneer and the banker before it, only together (PlanTrip)
    snapshot.BankStockWorth = known.bank.stockGain;
    // noauction (AH20): no auctioneer stop joins the plan, nor the banker the banked stock would draw
    if (!TestConstraints::AuctionStopsOffered(botAI->testConstraints))
        snapshot.AuctionStockWorth = snapshot.AuctionWantedWorth = snapshot.AuctionGearWorth = snapshot.BankStockWorth =
            0;

    bool const asks = !botAI->planner.submit || !botAI->planner.submit->readsTrip;
    snapshot.GuildBankOpen = BankMail::GuildBankOffers(botAI, false, asks);
    snapshot.GuildBankTrip = snapshot.GuildBankOpen && BankMail::GuildBankOffers(botAI, true, asks);
    return reading;
}

// What a bot that acts on the reading does with it: a guildmate may make a line it wants, and the worths that count
// again end their record, unless a visit wrote a newer one since
void NoteBankMail(PlayerbotAI* botAI, BankMailReading const& reading)
{
    if (!reading.figures.Governed)
        return;
    Guilds::LookForOrder(botAI, reading.wanted, reading.purse);
    if (botAI->bankMail.unspent == reading.unspentThen)
        botAI->bankMail.unspent = reading.unspent;
}

// Where the bot stands and which people trade with it
WorldTravel::TripPlaces ReadPlaces(Player* bot, std::shared_ptr<Planner::PlannerIndexes const> const& indexes)
{
    WorldTravel::TripPlaces places;
    places.Index = indexes;
    places.Here = {bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    places.RunSpeed = bot->GetSpeed(MOVE_RUN);
    places.Race = bot->getRace();
    places.Level = bot->GetLevel();
    for (uint32 const faction : indexes->tradeFactions)
        if (Planner::TradesWith(bot, faction))
            places.Trades.push_back(faction);
    return places;
}

// The bot's completed quests with the nearest ender on its map that it can use (EnderUsable; the planner's quest
// index, none before it is built)
void AddCompletedQuests(Player* bot, std::vector<WorldTravel::CompletedQuest>& completed)
{
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    if (!index)
        return;

    uint32 const mapId = bot->GetMapId();
    uint8 const team = static_cast<uint8>(bot->GetTeamId());
    for (uint16 slot = 0; slot < bot->GetQuestLogSize(); ++slot)
    {
        uint32 const questId = bot->GetQuestSlotQuestId(slot);
        if (!questId || bot->GetQuestStatus(questId) != QUEST_STATUS_COMPLETE)
            continue;

        Planner::QuestRecord const* record = index->Find(questId);
        if (!record)
            continue;

        Planner::QuestPlace const* ender = nullptr;
        float enderYards = std::numeric_limits<float>::max();
        for (uint32 const placeIdx : record->enders)
        {
            if (placeIdx >= index->places.size() || index->places[placeIdx].mapId != mapId ||
                !Planner::EnderUsable(index->places[placeIdx], team) ||
                !Planner::PlaceGate::OpenFor(bot, index->places[placeIdx]))
                continue;

            Planner::QuestPlace const& place = index->places[placeIdx];
            float const yards = bot->GetExactDist(place.x, place.y, place.z);
            if (yards < enderYards)
            {
                ender = &place;
                enderYards = yards;
            }
        }
        if (!ender)
            continue;

        WorldTravel::CompletedQuest quest;
        quest.QuestId = questId;
        quest.Ender = ender->entry;
        quest.EnderIsObject = ender->isObject;
        quest.Place = {ender->mapId, ender->x, ender->y, ender->z};
        completed.push_back(quest);
    }
}

}  // namespace

// What a goals submit's town run read of the bot (TownRunSnapshot): the trip's figures of the same submit take it over
struct NewRpgInternal::RunRead
{
    WorldTravel::CraftLine line;
    WorldTravel::CraftTried tried;
    std::vector<WorldTravel::ServiceStop> supply;
    std::optional<BankMailReading> bankMail;        // read for a lagging line only
    std::optional<WorldTravel::TripPlaces> places;  // likewise
};

namespace
{
// Everything the trip's plan needs to know of the bot, read on its map thread. Changes nothing (ReadBankMail).
// strengthGear: the auctioneer is claimed at a typical upgrade's price. known: what the same submit's town run read
WorldTravel::TripFigures ReadTrip(PlayerbotAI* botAI, Player* bot,
                                  std::shared_ptr<Planner::PlannerIndexes const> const& indexes, bool strengthGear,
                                  uint32 sellableSlots, NewRpgInternal::RunRead const* known = nullptr,
                                  std::optional<WorldTravel::TripTown> const& town = std::nullopt)
{
    // The PerfMonitor row of the part that runs now, at a goals submit only
    std::optional<PerfMonitorScope> part;
    auto const startPart = [&part, read = botAI->planner.submit != nullptr](char const* name)
    { part.emplace(read ? sPerfMonitor.acquire(PERF_MON_TOTAL, name) : nullptr); };
    WorldTravel::TripFigures figures;
    startPart("planner errand: trip places");
    figures.Places = known && known->places ? *known->places : ReadPlaces(bot, indexes);
    figures.Places.Town = town;
    startPart("planner errand: trip needs");
    float const reachYards = figures.Places.ReachYards();
    figures.Class = bot->getClass();
    figures.NowMs = getMSTime();
    figures.Repair = WorldTravel::RepairLevelOf(bot);
    figures.BuysAtVendors = BuysAtVendors(botAI);
    figures.Upkeep = Planner::UpkeepIndexReady() ? Planner::CurrentUpkeepIndex() : nullptr;
    figures.Visit = figures.Upkeep ? ErrandNeeds(botAI, figures.Upkeep) : nullptr;
    if (figures.Visit)
    {
        // Funded once, from the bot's gold (PN32): the trip's stops spend what this gives them
        figures.Needs = figures.Visit->needs;
        UpkeepNeeds::Fund(figures.Needs);
    }
    figures.BankMailWaits =
        !botAI->HasGameClientMaster() && (BankMail::ErrandWaits(botAI->bankMail, bot->GetLevel(),
                                                                [bot] { return WorldTravel::FreeGeneralSlots(bot); }) ||
                                          Guilds::HasOrderMail(botAI));
    WorldTravel::NeedPicks const picks = WorldTravel::PicksOf(figures.Needs, figures.BuysAtVendors);
    if (picks.Pvp)
        figures.PvpSellers = PvpCatalogue::Instance().VendorsOf(picks.Pvp->item);

    // What each errand is worth now
    uint8 const masterTask = figures.Visit ? PayableMasterTask(bot, UpkeepNeeds::MarketKept(figures.Needs)) : 0;
    WorldTravelConfig const& config = sPlayerbotAIConfig.WorldTravel;
    WorldTravel::SlotBand const& band = config.SlotBands[WorldTravel::LevelBand(bot->GetLevel())];
    // Economy EC15b: the lagging line's town run. The trip's profession learn may teach its recipe or lift its cap. It
    // comes before the bank and mail part, which reads the mail anew
    startPart("planner errand: trip craft line");
    WorldTravel::ErrandSnapshot run;
    if (picks.Profession)
        run.Profession = {picks.Profession->item, picks.ProfessionDue};
    if (known && !picks.Profession)  // the town run knew of no lesson
    {
        run.Craft.Line = known->line;
        run.Tried = known->tried;
        figures.CraftSupply = known->supply;
    }
    else
        AddCraftLine(botAI, bot, *indexes, reachYards, run, figures.CraftSupply);
    startPart("planner errand: trip bank mail");
    figures.BankMail = std::make_shared<BankMailReading const>(
        known && known->bankMail && !strengthGear ? *known->bankMail : ReadBankMail(botAI, bot, strengthGear));
    startPart("planner errand: trip crafts");
    figures.Bot = figures.BankMail->figures;
    WorldTravel::ErrandSnapshot& snapshot = figures.Bot;
    snapshot.Profession = run.Profession;
    snapshot.Craft = std::move(run.Craft);
    snapshot.Tried = run.Tried;
    snapshot.Level = bot->GetLevel();
    snapshot.Money = bot->GetMoney();
    snapshot.Rates = WorldTravel::CurrentRates(
        botAI->GetAiObjectContext()->GetValue<WorldTravel::SlotMeasure>("slot measure")->RefGet(), band);
    snapshot.BagHorizonHours = band.BagHorizonHours;
    snapshot.Weight = Planner::CopperWeightOf(botAI);
    snapshot.FreeSlots = WorldTravel::FreeGeneralSlots(bot);
    snapshot.SellableSlots = sellableSlots;
    snapshot.MinutesToNextStop = static_cast<float>(config.ErrandNextStopMinutes);
    snapshot.MasterTask = masterTask;
    AddCompletedQuests(bot, snapshot.Completed);
    AddCraft(botAI, bot, snapshot);
    figures.RuneDue = !BankMail::RunesToCast(botAI, bot).empty();

    // The bot's work (QS5): the route order it runs, else its plan's next; the trip's last stop is priced there and
    // back. The order's place has no height: the bot's stands for it. No route, or a planner a test holds (its plan is
    // from before the hold): one-way
    Planner::GoalApply::BotGoals const* goals = botAI->planner.goals.get();
    if (goals && Planner::PlannerFree(botAI))
    {
        Planner::QuestOrder const* work = goals->route.running ? &*goals->route.running : nullptr;
        if (!work && goals->plan && goals->route.next < goals->plan->route.orders.size())
            work = &goals->plan->route.orders[goals->route.next];
        if (work)
            figures.Work = {work->mapId, work->x, work->y, bot->GetPositionZ()};
        figures.WorkOfPlan = !goals->route.running;
    }
    figures.NoProfession = !TestConstraints::ProfessionErrandsOffered(botAI->testConstraints);
    figures.NoAuction = !TestConstraints::AuctionStopsOffered(botAI->testConstraints);
    figures.FreeRides = TestConstraints::RidesFree(botAI->testConstraints);
    figures.Failures = botAI->GetTravel().Failures();
    // NR3 (NR.4): a sick bot keeps to the safe area it stands in
    startPart("planner errand: trip safe places");
    figures.Sick = bot->HasAura(Upkeep::SPELL_RESURRECTION_SICKNESS);
    if (figures.Sick)
    {
        Upkeep::SafeAreas const here = Planner::SafeAreasHere(bot, *indexes);
        for (WorldTravel::ErrandPlace const& place : WorldTravel::PlacesToJudge(figures))
            if (Planner::SafeWalkTo(bot, *indexes, here, place.MapId, place.X, place.Y, place.Z))
                figures.SafePlaces.push_back(place);
    }
    return figures;
}

// A test bot's profession inputs at its check: the needs, and the kept path's ranks (UpkeepNeeds::ComputeNeeds skips a
// capped skill's rank that a known path does not buy)
void LogProfessionCheck(PlayerbotAI* botAI, WorldTravel::TripFigures const& figures)
{
    if (!botAI->testConstraints || !figures.Visit || !sLog->ShouldLog("playerbots", LOG_LEVEL_DEBUG))
        return;
    std::string text;
    for (UpkeepNeeds::Need const& need : figures.Needs.needs)
        if (need.kind == UpkeepKind::Profession)
            text += " need " + std::to_string(need.skill) + " step " + std::to_string(uint32(need.step)) + " copper " +
                    std::to_string(need.copper) + " funded " + std::to_string(need.funded) + (need.due ? " due" : "");
    SkillPath::Path const* const path = Planner::KeptPath(botAI);
    text += path ? " path chosen " + std::to_string(path->chosen) : std::string(" no path");
    if (path)
        for (SkillPath::Purchase const& purchase : path->needs)
            text += " buys " + std::to_string(purchase.spell);
    for (Planner::Skill const& held : figures.Visit->snapshot.skills)
        text += " skill " + std::to_string(held.id) + " " + std::to_string(held.value) + "/" + std::to_string(held.max);
    LOG_DEBUG("playerbots", "[Professions] {} errand check:{}", botAI->GetBot()->GetName(), text);
}

// The needs no vendor in reach answers, once per errand check
void WriteNeedSkips(Player* bot, WorldTravel::TripFigures const& figures, WorldTravel::PlannedErrands const& trip)
{
    if (trip.RepairSkip)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "skip", trip.RepairSkip,
                           trip.KnownRepairer ? static_cast<float>(Planner::PriceRepair(bot).total) : 0.0f);
    for (WorldTravel::NeedSkip const& skip : trip.Skips)
    {
        UpkeepNeeds::Need const& need = figures.Needs.needs[skip.Need];
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "skip", skip.Reason,
                           static_cast<float>(need.copper),
                           {{UpkeepNeeds::ShopWord(need.stock), static_cast<float>(need.units)},
                            {"funded", static_cast<float>(need.funded)}},
                           need.item);
    }
}

// What the bot remembers of the trip its errand start holds, and the rows of what the trip leaves out
void NoteTrip(PlayerbotAI* botAI, WorldTravel::TripFigures const& figures, WorldTravel::PlannedErrands const& trip)
{
    Player* bot = botAI->GetBot();
    if (trip.NearestVendor)
    {
        AiObjectContext* context = botAI->GetAiObjectContext();
        WorldTravel::SlotMeasure& measure = context->GetValue<WorldTravel::SlotMeasure>("slot measure")->RefGet();
        measure.HasVendor = true;
        measure.VendorMapId = trip.NearestPlace.MapId;
        measure.VendorX = trip.NearestPlace.X;
        measure.VendorY = trip.NearestPlace.Y;
        measure.VendorZ = trip.NearestPlace.Z;
    }
    NoteBankMail(botAI, *figures.BankMail);
    NoteTownRun(botAI, bot, trip.Bot, trip.Plan);
    if (WorldLog::Active())
        for (WorldTravel::DroppedVendor const& vendor : trip.Dropped)
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand, "vendor_drop", vendor.Reason,
                               vendor.RouteSeconds,
                               {{"straight_yd", WorldTravel::Yards(trip.Request.Start, vendor.Place)}}, vendor.Entry);
}

// The errand row's numbers: the sellable stacks and free slots, the trip's stops and the errands it weighed, and the
// seconds the planner priced a goal's whole tour at
WorldLogFormat::Alternatives WeighedOf(WorldTravel::PlannedErrands const& trip)
{
    if (!WorldLog::Active())
        return {};
    std::size_t errands = 0;
    for (WorldTravel::TripStop const& stop : trip.Plan.Stops)
        errands += stop.Errands.size();
    WorldLogFormat::Alternatives weighed{{"sellable", static_cast<float>(trip.Bot.SellableSlots)},
                                         {"free_slots", static_cast<float>(trip.Bot.FreeSlots)},
                                         {"stops", static_cast<float>(trip.Stops.size())},
                                         {"errands", static_cast<float>(errands)}};
    if (trip.Minutes > 0.0f)
        weighed.Add({"tour_s", trip.Minutes * MINUTE});
    return weighed;
}

// How an errand start names its trip
struct WalkedAs
{
    char const* word;             // the start's Status row word
    char const* reason{nullptr};  // the errand row's when nothing on the trip is due
    bool forge{false};            // the order's stop is a runeforge
    bool strengthGear{false};     // the strength buy trip
};

// The part every errand start shares: the bot walks the trip from here on. dropped: tasks the start left out
void WalkTrip(PlayerbotAI* botAI, WorldTravel::TripFigures const& figures, WorldTravel::PlannedErrands const& trip,
              std::vector<WorldTravel::ErrandTask> const& dropped, WalkedAs const& as)
{
    Player* bot = botAI->GetBot();
    // A start inside a running errand trip reads that trip's kept list (its plan's funding): the riding row says so
    bool const replacesTrip = std::holds_alternative<NewRpgInfo::Errands>(botAI->rpgInfo.data);
    float tripMinutes = 0.0f;
    // The bank and mail errands' rows: joined when the stop's other errands pay its detour, else detour (WB8b)
    struct BankMailRow
    {
        WorldTravel::ErrandOffer offer;
        char const* word;
        float cost;  // the stop's detour cost, copper
    };
    std::vector<BankMailRow> bankMail;
    std::array<bool, WorldTravel::ERRAND_KIND_COUNT> due{};  // a due need's errand is on the trip, by kind
    auto const isDropped = [&dropped](WorldTravel::ErrandKind kind)
    {
        return std::any_of(dropped.begin(), dropped.end(),
                           [kind](WorldTravel::ErrandTask const& task) { return task.Kind == kind; });
    };
    for (WorldTravel::TripStop const& tripStop : trip.Plan.Stops)
    {
        for (WorldTravel::ErrandOffer const& errand : tripStop.Errands)
            if (errand.Due && !isDropped(errand.Kind))
                due[static_cast<std::size_t>(errand.Kind)] = true;
        if (WorldLog::Active())
        {
            float const stopCost =
                WorldTravel::DetourCost(trip.Request.Rates, tripStop.CostMinutes, tripStop.OpensTrip);
            float otherWorth = 0.0f;
            for (WorldTravel::ErrandOffer const& errand : tripStop.Errands)
                if (!WorldTravel::BoxErrand(errand.Kind))
                    otherWorth += errand.WorthCopper;
            bool const joined = tripStop.OnRoute || otherWorth > stopCost;
            for (WorldTravel::ErrandOffer const& errand : tripStop.Errands)
                if (WorldTravel::BoxErrand(errand.Kind))
                    bankMail.push_back({errand, joined ? "joined" : "detour", stopCost});
        }
        tripMinutes += tripStop.DetourMinutes;
    }

    std::vector<NewRpgInfo::ErrandStop> stops;
    for (WorldTravel::PlannedStop const& stop : trip.Stops)
        stops.push_back({WorldPosition(stop.Place.MapId, stop.Place.X, stop.Place.Y, stop.Place.Z), stop.tasks});

    // The trip's row names the vendor, else the trainer, else its first errand (turn_in, mail, bank_withdraw)
    char const* tripWord = trip.Sells ? "vendor" : "trainer";
    if (!trip.Sells && !trip.Learns)
        tripWord = as.forge || trip.Plan.Stops.empty() ? "rune"
                   : trip.Plan.Stops.front().Errands.empty()
                       ? "turn_in"
                       : WorldTravel::ErrandKindName(trip.Plan.Stops.front().Errands.front().Kind);
    RpgStatus::Start(botAI, RpgStatus::ErrandTrip(std::move(stops), bot->GetMoney()), as.word);
    botAI->bankMail.strengthTrip.on = as.strengthGear;  // strength SG7: after the replaced status's end
    // The trip keeps the list: a first stop in reach reads it (a walk forgets it)
    // Its minutes measure t when a stop opened the trip: a priced one (OpensTrip), or the order's vendor added in front
    // farther than STOP_JOIN_YARDS (NQ8)
    if (auto* errands = std::get_if<NewRpgInfo::Errands>(&botAI->rpgInfo.data))
    {
        errands->needs = figures.Visit;
        if (figures.Visit)
            errands->funds = std::make_shared<UpkeepNeeds::TripFunds>(UpkeepNeeds::PlanFunds(figures.Needs));
        // The order's stop stands behind the hand-ins on the way to it (PN5)
        WorldTravel::ErrandPlace const& first =
            trip.Stops[std::min<std::size_t>(trip.Plan.BeforeOrdered, trip.Stops.size() - 1)].Place;
        errands->opened =
            WorldTravel::TripOpened(trip.Plan) ||
            (trip.Ordered && WorldTravel::Yards(trip.Request.Start, first) > WorldTravel::STOP_JOIN_YARDS);
    }
    auto const dueOnTrip = [&due](WorldTravel::ErrandKind kind) { return due[static_cast<std::size_t>(kind)]; };
    if (dueOnTrip(WorldTravel::ErrandKind::Repair))
    {
        uint32 const repairCopper = Planner::PriceRepair(bot).total;
        WorldLogFormat::Alternatives repairWeighed;
        if (WorldLog::Active())
            repairWeighed = {{"repair_copper", static_cast<float>(repairCopper)},
                             {"lowest_durability", static_cast<float>(Planner::ReadGearWear(bot).lowestPercent)},
                             {"sellable", static_cast<float>(trip.Bot.SellableSlots)}};
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "repair", "due", static_cast<float>(repairCopper),
                           repairWeighed);
    }
    // The errand row's reason: the first due need on the trip in the fixed order
    char const* const reason = dueOnTrip(WorldTravel::ErrandKind::Repair)       ? "repair_due"
                               : dueOnTrip(WorldTravel::ErrandKind::Shop)       ? "stock_due"
                               : dueOnTrip(WorldTravel::ErrandKind::Train)      ? "train_due"
                               : dueOnTrip(WorldTravel::ErrandKind::Weapon)     ? "weapon_due"
                               : dueOnTrip(WorldTravel::ErrandKind::Profession) ? "profession_due"
                               : dueOnTrip(WorldTravel::ErrandKind::Ride)       ? "ride_due"
                               : dueOnTrip(WorldTravel::ErrandKind::Stable)     ? "pet_swap"
                               : dueOnTrip(WorldTravel::ErrandKind::Tame)       ? "pet_due"
                               : dueOnTrip(WorldTravel::ErrandKind::Charter)    ? "charter_due"
                               : as.reason                                      ? as.reason
                                                                                : "worth_it";
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand, tripWord, reason, tripMinutes * MINUTE,
                       WeighedOf(trip));
    if (figures.Visit)
        Guilds::TellMountGold(bot, figures.Needs);
    // The trip start's riding row (PV10), for a bot whose lowest missing rank it may learn: the reason of the start's
    // funded list, ref the rank's spell; kept: what the list the trip keeps for a first stop in reach funds the riding
    // need; replaced: the start came inside a running errand trip
    if (WorldLog::Active() && figures.Visit && !figures.Needs.ranks.empty() && figures.Needs.ranks.front().eligible)
    {
        UpkeepNeeds::RidingWhy const why = UpkeepNeeds::RidingReason(figures.Needs);
        UpkeepNeeds::RidingWhy const kept = UpkeepNeeds::RidingReason(figures.Visit->needs);
        WorldLogFormat::Alternatives numbers;
        // A row holds five alternatives: where the word has four, gold gives way, so kept and replaced are written
        for (std::size_t i = 0; i < why.count; ++i)
            if (why.count + 2 <= WorldLogFormat::DECISION_ALTERNATIVES ||
                std::string_view(why.numbers[i].first) != "gold")
                numbers.Add({why.numbers[i].first, why.numbers[i].second});
        numbers.Add({"kept", kept.need ? static_cast<float>(kept.need->funded) : 0.0f});
        numbers.Add({"replaced", replacesTrip ? 1.0f : 0.0f});
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "ride", why.word, static_cast<float>(why.price),
                           numbers, why.rank ? why.rank->rank.spellId : 0);
    }
    // The bank and mail errands it takes, then the errands it leaves out: those at a place the record refuses
    // (place_refused), the detour rule's refusals (detour_not_worth, too_far, no_stop)
    if (WorldLog::Active())
        for (BankMailRow const& row : bankMail)
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand, WorldTravel::ErrandKindName(row.offer.Kind),
                               row.word, 0.0f, {{"worth", row.offer.WorthCopper}, {"cost", row.cost}});
    if (WorldLog::Active())
        for (WorldTravel::Refusal const& refusal : trip.PlaceRefused)
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand,
                               WorldTravel::ErrandKindName(refusal.Offer.Kind), refusal.Reason, 0.0f,
                               {{"worth", refusal.Offer.WorthCopper}});
    // The ready hand-ins the trip passes (PN5): the value the seconds passing the ender would add, the ref the quest
    if (WorldLog::Active())
        for (WorldTravel::PassedHandIn const& passed : trip.Plan.Passed)
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand,
                               WorldTravel::ErrandKindName(passed.Offer.Kind), "passed", passed.DetourMinutes * MINUTE,
                               {}, passed.Offer.Id);
    // With the bot's work known the cost holds the way back there (QS5): back_min, what it adds to the walk
    if (WorldLog::Active())
        for (WorldTravel::Refusal const& refusal : trip.Plan.Refused)
        {
            WorldLogFormat::Alternatives priced{{"worth", refusal.Offer.WorthCopper}, {"cost", refusal.CostCopper}};
            if (trip.Request.HasWork)
                priced.Add({"back_min", refusal.BackMinutes});
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand,
                               WorldTravel::ErrandKindName(refusal.Offer.Kind), refusal.Reason,
                               refusal.WalkMinutes * MINUTE, priced);
        }
}
}  // namespace

PerformanceData* NewRpgInternal::SubmitRow(PlayerbotAI* botAI, char const* name)
{
    return botAI->planner.submit && !botAI->planner.submit->readsTrip ? sPerfMonitor.acquire(PERF_MON_TOTAL, name)
                                                                      : nullptr;
}

bool NewRpgInternal::TownRunSnapshot(PlayerbotAI* botAI, Player* bot,
                                     std::shared_ptr<Planner::PlannerIndexes const> const& indexes, float reachYards,
                                     WorldTravel::ErrandSnapshot& snapshot)
{
    std::vector<WorldTravel::ServiceStop> supply;
    {
        PerfMonitorScope const lineTimer(SubmitRow(botAI, "planner errand: craft line"));
        AddCraftLine(botAI, bot, *indexes, reachYards, snapshot, supply);
    }
    std::shared_ptr<RunRead> kept;
    if (botAI->planner.submit)
    {
        kept = std::make_shared<RunRead>();
        kept->line = snapshot.Craft.Line;
        kept->tried = snapshot.Tried;
        kept->supply = supply;
        botAI->planner.submit->run = kept;
    }
    if (!snapshot.Craft.Line.LagPoints)
        return false;
    PerfMonitorScope const bankTimer(SubmitRow(botAI, "planner errand: bank mail"));
    BankMailReading reading = ReadBankMail(botAI, bot, false);
    NoteBankMail(botAI, reading);
    if (kept)
        kept->bankMail = reading;
    WorldTravel::ErrandSnapshot& run = reading.figures;
    run.Rates = snapshot.Rates;
    run.FreeSlots = snapshot.FreeSlots;
    run.SellableSlots = snapshot.SellableSlots;
    run.Tried = snapshot.Tried;
    run.Craft = std::move(snapshot.Craft);
    snapshot = std::move(run);
    PerfMonitorScope const stopsTimer(SubmitRow(botAI, "planner errand: town stops"));
    WorldTravel::TripPlaces const places = ReadPlaces(bot, indexes);
    if (kept)
        kept->places = places;
    WorldTravel::AddCraftLineStops(places, supply, snapshot);
    WorldTravel::AddBankMailStops(places, !TestConstraints::AuctionStopsOffered(botAI->testConstraints), snapshot);
    return true;
}

std::shared_ptr<WorldTravel::TripFigures const> NewRpgInternal::ReadTripAtSubmit(
    PlayerbotAI* botAI, Player* bot, std::shared_ptr<Planner::PlannerIndexes const> const& indexes,
    uint32 sellableSlots)
{
    Planner::SubmitKept* const submit = botAI->planner.submit;
    if (!submit)
        return nullptr;
    Planner::NeedRatesOf(botAI, submit->snapshot);  // the job needs them anyway: no cost of this read
    PerfMonitorScope const timer(SubmitRow(botAI, "planner errand: trip figures"));
    submit->readsTrip = true;
    WorldTravel::TripFigures figures = ReadTrip(botAI, bot, indexes, false, sellableSlots, submit->run.get());
    submit->readsTrip = false;
    // CN.101: the planner's trips leave out a need whose errand waits
    if (botAI->planner.goals)
        figures.Waiting = Planner::GoalApply::WaitingNeeds(*botAI->planner.goals, Planner::ErrandNow(bot));
    return std::make_shared<WorldTravel::TripFigures const>(std::move(figures));
}

char const* NewRpgInternal::ErrandBlocked(PlayerbotAI* botAI)
{
    Player* bot = botAI->GetBot();
    if (BankMail::VisitRuns(botAI->bankMail))
        return "visit";
    if (bot->IsInCombat())
        return "combat";
    if (!bot->IsAlive())
        return "dead";
    // A sick bot's order passes once recover has handed it over (NR3: the goal model's sick gate chose it)
    if (bot->HasAura(Upkeep::SPELL_RESURRECTION_SICKNESS) && !WorldTravel::SickErrandOpen(botAI))
        return "sick";
    if (!Planner::IndexesReady())
        return "indexes";
    return nullptr;
}

char const* NewRpgInternal::ErrandsHeld(Player* bot)
{
    // A sick bot's party does not hold it (PY18a)
    if (!bot->HasAura(Upkeep::SPELL_RESURRECTION_SICKNESS) && GroupPurposeMgr::Instance().HoldsErrands(bot))
        return "group";
    return bot->GetMap()->Instanceable() ? "instance" : nullptr;
}

bool NewRpgInternal::StartOrderedTrip(PlayerbotAI* botAI, ErrandOrder const& order)
{
    Player* bot = botAI->GetBot();
    AiObjectContext* context = botAI->GetAiObjectContext();
    // An order skips the worth rules, not the refusals of what cannot be done (ErrandBlocked)
    char const* blocked = ErrandBlocked(botAI);
    if (!blocked)
        blocked = ErrandsHeld(bot);
    if (blocked)
    {
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand, "skip", blocked, 0.0f);
        return false;
    }

    // Strength SG7: the buy trip is on from its errand's start until its strength goal ends (set once the trip
    // started, below); any errand start clears it, so a refused start leaves none for a later visit
    botAI->bankMail.strengthTrip = BankMail::StrengthTrip{};
    WorldTravel::SlotMeasure& measure = context->GetValue<WorldTravel::SlotMeasure>("slot measure")->RefGet();
    measure.HasVendor = false;
    // The errand stops come from the planner's index; while it is built (a worker) the check finds no vendor
    std::shared_ptr<Planner::PlannerIndexes const> const indexes =
        Planner::IndexesReady() ? Planner::Indexes() : nullptr;
    if (!indexes)
        return false;

    WorldTravel::TripFigures figures =
        ReadTrip(botAI, bot, indexes, order.strengthGear, SellableSlots(botAI), nullptr, order.town);
    if (TravelGraph::Instance().IsReady())
        figures.Route = Planner::RouteViewOf(bot);
    WorldTravel::TripOrder wanted = order.trip;
    // CN.98: a rune is pressing. A member with nothing listed goes to a runeforge for it, out of town too
    if (order.town && figures.RuneDue && wanted.Vendors.empty() && !wanted.Trainer)
        for (uint32 const map : {bot->GetMapId(), bot->m_homebindMapId})
        {
            bool const here = map == bot->GetMapId();
            auto const found = indexes->StationNearest(
                CraftRules::Focus::RUNEFORGE, map, here ? bot->GetPositionX() : bot->m_homebindX,
                here ? bot->GetPositionY() : bot->m_homebindY, here ? bot->GetPositionZ() : bot->m_homebindZ, 1);
            if (found.empty())
                continue;
            Planner::Service const& forge = indexes->services[found.front().index];
            wanted.Forge = forge.entry;
            wanted.ForgePlace = WorldTravel::PlaceOf(forge);
            break;
        }
    WorldTravel::PlannedErrands const trip =
        WorldTravel::PlanErrandTrip(figures, wanted, Planner::RouteCostInputsNow());

    LogProfessionCheck(botAI, figures);
    WriteNeedSkips(bot, figures, trip);
    if (trip.Unplanned)
    {
        LOG_DEBUG("playerbots", "[New RPG] {} errands: no vendor on map {} ({} not usable)", bot->GetName(),
                  bot->GetMapId(), trip.UnusableVendors);
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand, "skip", trip.NoTrip, 0.0f);
        return false;
    }

    NoteTrip(botAI, figures, trip);
    if (trip.NoTrip)
    {
        LOG_DEBUG("playerbots",
                  "[New RPG] {} errands: no trip, {} (nearest vendor {} at {:.0f} yd, {} sellable, {} free slots, {} "
                  "errands refused)",
                  bot->GetName(), trip.NoTrip, trip.NearestVendor, trip.NearestYards, trip.Bot.SellableSlots,
                  trip.Bot.FreeSlots, trip.Plan.Refused.size());
        // The walk to the nearest vendor; none for an order whose stop could not be placed
        float const walkMinutes = trip.NearestVendor && !trip.OrderLost
                                      ? WorldTravel::WalkMinutes(trip.NearestYards, figures.Places.RunSpeed)
                                      : 0.0f;
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand, "skip", trip.NoTrip, walkMinutes * MINUTE,
                           WeighedOf(trip));
        return false;
    }

    // The night checks: a member leaves the town of its group's stop for a pressing need only
    if (order.town && WorldLog::Active())
        for (WorldTravel::PlannedStop const& stop : trip.Stops)
            if (!figures.Places.InTown(stop.Place))
                for (WorldTravel::ErrandTask const& task : stop.tasks)
                    WorldLog::Decision(
                        bot, WorldLogFormat::DecisionKind::Errand, "outside",
                        task.Step == WorldTravel::ErrandStep::Rune ? "rune" : WorldTravel::ErrandKindName(task.Kind),
                        0.0f, {}, task.Entry);
    WalkTrip(botAI, figures, trip, {}, {order.word, order.reason, wanted.Forge != 0, order.strengthGear});
    return true;
}

namespace
{
// The needs a cheap look at the bot finds gone since the trip was planned. The others the visit judges: the stock, the
// bank, the mail, the auction house, a craft
bool NeedGone(PlayerbotAI* botAI, WorldTravel::TripFigures const& read, uint32 sellableSlots,
              WorldTravel::ErrandTask const& task)
{
    using WorldTravel::ErrandKind;
    Player* bot = botAI->GetBot();
    switch (task.Step)
    {
        case WorldTravel::ErrandStep::TurnIn:
            return bot->GetQuestStatus(task.Id) != QUEST_STATUS_COMPLETE;
        case WorldTravel::ErrandStep::Rune:
            return BankMail::RunesToCast(botAI, bot).empty();
        case WorldTravel::ErrandStep::Tame:
            return bot->GetPet() != nullptr;
        case WorldTravel::ErrandStep::GuildMaster:
            return !PayableMasterTask(bot, UpkeepNeeds::MarketKept(read.Needs));
        case WorldTravel::ErrandStep::Trainer:
            if (task.Kind != ErrandKind::Train)
                return task.Id && bot->HasSpell(task.Id);
            for (UpkeepNeeds::Need const& need : read.Needs.needs)
                if (need.kind == UpkeepKind::TrainerSpell && need.lastSpell)
                    return bot->HasSpell(need.lastSpell) && (!need.item || bot->HasSpell(need.item));
            return false;
        case WorldTravel::ErrandStep::Vendor:
            break;
        default:
            return false;
    }
    switch (task.Kind)
    {
        case ErrandKind::Sell:
            return !sellableSlots;
        case ErrandKind::Repair:
            return WorldTravel::RepairLevelOf(bot) == WorldTravel::NeedLevel::None;
        case ErrandKind::BuyBag:
        {
            ItemTemplate const* const bag = sObjectMgr->GetItemTemplate(task.Id);
            return bag && bag->ContainerSlots <= ItemUsageValue::SmallestBagSize(bot);
        }
        case ErrandKind::PvpGear:
            return bot->HasItemCount(task.Id, 1, true);
        default:
            return false;
    }
}
}  // namespace

TripAnswer NewRpgInternal::StartGoalTrip(PlayerbotAI* botAI, Planner::Goals::Goal const& goal, char const* word)
{
    Player* bot = botAI->GetBot();
    if (ErrandBlocked(botAI))
        return TripAnswer::NotNow;
    if (char const* const held = ErrandsHeld(bot))
    {
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand, "not_here", held, 0.0f);
        return TripAnswer::NotHere;
    }
    Planner::Goals::BotAtStart now;
    now.Here = {bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    now.Sick = bot->HasAura(Upkeep::SPELL_RESURRECTION_SICKNESS);
    now.Gone = [&, sellable = SellableSlots(botAI)](WorldTravel::ErrandTask const& task)
    { return NeedGone(botAI, *goal.trip->Read, sellable, task); };
    Planner::Goals::TripAtStart const start = Planner::Goals::StartOf(goal, now);
    if (start.Changed)
    {
        WorldLogFormat::Alternatives since;
        if (goal.trip && goal.trip->Read)
            since = {
                {"age_s", static_cast<float>(getMSTimeDiff(goal.trip->Read->NowMs, getMSTime())) / IN_MILLISECONDS},
                {"moved_yd", WorldTravel::Yards(goal.trip->Read->Places.Here, now.Here)}};
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand, "changed", start.Changed, 0.0f, since);
        return TripAnswer::Changed;
    }

    WorldTravel::TripFigures const& figures = *goal.trip->Read;
    AiObjectContext* context = botAI->GetAiObjectContext();
    context->GetValue<WorldTravel::SlotMeasure>("slot measure")->RefGet().HasVendor = false;
    LogProfessionCheck(botAI, figures);
    WriteNeedSkips(bot, figures, start.Trip);
    NoteTrip(botAI, figures, start.Trip);
    if (WorldLog::Active())
        for (WorldTravel::ErrandTask const& task : start.Dropped)
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand, "task_drop",
                               WorldTravel::ErrandKindName(task.Kind), 0.0f, {}, task.Entry);
    WalkTrip(botAI, figures, start.Trip, start.Dropped,
             {word, goal.reason.c_str(), goal.errand == Planner::Goals::ErrandPurpose::Rune,
              goal.errand == Planner::Goals::ErrandPurpose::StrengthGear});
    return TripAnswer::Started;
}

namespace
{
// Groups-2 GR26b (GR.19): a questing member whose stone goes to another continent than its group's stop leaves the
// group (GroupLeave apart), as a player going home does. A company's stone is its wish's
void LeaveForStone(PlayerbotAI* botAI)
{
    Player* bot = botAI->GetBot();
    Group const* const group = bot->GetGroup();
    if (!group)
        return;
    std::optional<GroupPurposeMgr::ViewEntry> const purpose = GroupPurposeMgr::Instance().PurposeOf(bot);
    if (!purpose || purpose->kind != GroupPurposeRules::Kind::Questing)
        return;
    char const* const cause =
        QuestGroupBoard::Instance().LeavesApart(bot->GetGUID().GetRawValue(), bot->m_homebindMapId);
    if (!cause)
        return;
    uint32 const id = group->GetGUID().GetCounter();
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QGroup, "leave", cause, 0.0f,
                       {{Planner::Goals::KindWord(Planner::Goals::GoalKind::Errand), 0.0f}}, id);
    LOG_INFO("playerbots", "Quest group: {} leaves {} ({})", bot->GetName(), id, cause);
    botAI->LeaveOrDisbandGroup(cause);
}
}  // namespace

bool NewRpgInternal::StartSickHearth(PlayerbotAI* botAI, char const* word, bool bound)
{
    constexpr uint32 HEARTHSTONE_SPELL = 8690;  // the stone's spell (NewRpgBaseAction.cpp's HEARTHSTONE_CAST_SPELL)
    Player* bot = botAI->GetBot();
    // Planner-4 PW1 (PW.1, PW.8): the stone home at the no-option bound needs no sickness (a sick bot still waits for
    // recover's hand-over), and no group holds it back: the goal model already drops it for a live purpose of a kind
    // whose members do not play free, and a group without a live purpose waits on nothing
    bool const sick = bot->HasAura(Upkeep::SPELL_RESURRECTION_SICKNESS);
    bool const handedOver = sick ? WorldTravel::SickErrandOpen(botAI) : bound;
    if (!handedOver || !TestConstraints::HearthAllowed(botAI->testConstraints) ||
        !bot->HasItemCount(StartingHistory::ITEM_HEARTHSTONE, 1, false) ||
        bot->GetSpellHistory()->HasCooldown(HEARTHSTONE_SPELL) || bot->IsInCombat() || bot->IsFlying() ||
        bot->IsInFlight() || bot->IsNonMeleeSpellCast(false) || bot->GetMap()->Instanceable())
        return false;
    Unit::AuraEffectList const& mounts = bot->GetAuraEffectsByType(SPELL_AURA_MOUNTED);
    uint32 const mountSpell = mounts.empty() ? 0 : mounts.front()->GetId();
    bool const cast = botAI->DoSpecificAction("hearthstone", Event(), true);
    // NR3c's trace (run 1: two paladins' casts ended interrupted:other within 0.1 s): the mount before, what the bot
    // casts after the use; one line per start
    Spell const* casting = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
    LOG_DEBUG("playerbots", "[NR3] {} sick hearth: use {}, mount spell {}, mounted after {}, stand {}, casting {}",
              bot->GetName(), cast, mountSpell, bot->IsMounted(), static_cast<uint32>(bot->getStandState()),
              casting ? casting->GetSpellInfo()->Id : 0);
    if (!cast)
    {
        // NQ5: the use itself failed (a moving bot is only stopped by it): a plan asked after 30 s tries
        // again (planner-5 PY25, GoalApply::NoteStoneStart)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "not_yet", "stone",
                           static_cast<float>(Planner::Goals::GoalKind::Errand));
        return false;
    }
    // Only once the stone is in use: a refused use leaves the bot where it is, in its group. The leave is the session's
    // next packet, long before the cast ends
    LeaveForStone(botAI);
    // The cast runs in a rest that ends at the bind (GoalApply::PlannedEnd, hearth_bind); the bot stands while it casts
    RpgStatus::Start(botAI, NewRpgInfo::Rest{}, word);
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, bound ? "bound_hearth" : "sick_hearth", "cast",
                       static_cast<float>(bot->GetExactDist(bot->m_homebindX, bot->m_homebindY, bot->m_homebindZ)));
    return true;
}

bool NewRpgInternal::StartBind(PlayerbotAI* botAI, BindOrder const& order)
{
    Player* bot = botAI->GetBot();
    auto const probe = [botAI, bot](char const* word)  // a test bot's trace (WT63d)
    {
        if (TestProbe::On(botAI->testConstraints))
            LOG_INFO("playerbots", "[Probe] {} bind start {}", bot->GetName(), word);
    };
    if (ErrandBlocked(botAI) || GroupPurposeMgr::Instance().HoldsErrands(bot) || bot->GetMap()->Instanceable())
    {
        probe("refused");
        return false;
    }

    // A planner bot's retry after a failed bind is the planner's
    uint32 const now = getMSTime();

    // The inns of the planner's index the bot can use on its map within the inn walk (straight line at run speed): the
    // order's, else the nearest whose zone fits the bot's level (the planner weighs the same list, PlannerService)
    std::shared_ptr<Planner::PlannerIndexes const> const indexes =
        Planner::IndexesReady() ? Planner::Indexes() : nullptr;
    float const runSpeed = bot->GetSpeed(MOVE_RUN);
    float const maxYards = WorldTravel::INN_MAX_WALK_SECONDS * std::max(runSpeed, 1.0f);
    Planner::Place const here{bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    std::vector<Planner::Goals::Inn> const inns =
        indexes
            ? Planner::Goals::InnInputs(Planner::InnsNear(bot, *indexes, here, maxYards),
                                        {bot->m_homebindMapId, bot->m_homebindX, bot->m_homebindY, bot->m_homebindZ},
                                        FailedAttempts::LiveEntries(botAI->GetTravel().Failures(), now))
            : std::vector<Planner::Goals::Inn>{};
    int const pick = Planner::Goals::PickBindInn(inns, order.innkeeper, maxYards);
    // The world log's decision row: the three nearest other inns in walk seconds (inn_usual: the bind is not far from
    // it, no bind target; inn_unfit: not for the bot's level). NQ1: the planner's inn puts its home rating and the
    // present home's first (inn_rating, home_rating), then the nearest other inn
    WorldLogFormat::Alternatives others;
    if (WorldLog::Active())
    {
        WorldLogFormat::Alternatives nearest;
        for (size_t i = 0; i < inns.size(); ++i)
            if (static_cast<int>(i) != pick)
            {
                char const* word = inns[i].usual ? "inn_usual" : (inns[i].fits ? "inn" : "inn_unfit");
                nearest.Offer({word, WorldLogFormat::WalkSeconds(inns[i].yards, runSpeed)}, true);
            }
        if (order.innkeeper && pick >= 0)
        {
            others.Add({"inn_rating", static_cast<float>(order.innRating)});
            others.Add({"home_rating", static_cast<float>(order.homeRating)});
        }
        for (size_t i = 0; i < nearest.Count(); ++i)
            others.Add(nearest[i]);
    }
    if (pick < 0)
    {
        probe("no_inn");
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Inn, "none", "no_fitting_inn", 0.0f, others);
        return false;
    }

    Planner::Goals::Inn const& inn = inns[static_cast<size_t>(pick)];
    RpgStatus::Start(botAI, RpgStatus::TripTo(WorldPosition(inn.place.map, inn.place.x, inn.place.y, inn.place.z)),
                     order.word);
    uint32 tripId = 0;
    if (auto* travel = botAI->GetTravel().Trip())
    {
        travel->bindInn = true;
        travel->innEntry = inn.id;
        tripId = travel->tripId;
    }
    probe(order.innkeeper ? "ordered" : "picked");
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Inn, "bind_far",
                       order.innkeeper ? "inn_ordered" : "inn_picked", WorldLogFormat::WalkSeconds(inn.yards, runSpeed),
                       others, tripId);
    return true;
}
