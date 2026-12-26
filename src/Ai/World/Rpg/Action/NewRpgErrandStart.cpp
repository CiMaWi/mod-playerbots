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
#include "DBCStores.h"
#include "ErrandRules.h"
#include "FarTaste.h"
#include "GoalInterface.h"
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
#include "ObjectMgr.h"
#include "PerfMonitor.h"
#include "PlannerBotState.h"
#include "PlannerIndexViews.h"
#include "PlannerIndexes.h"
#include "PlannerService.h"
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

namespace
{
// The spawns of a kind on the bot's map that trade with it, the nearest KIND_STOPS within reach: the stable masters
// (WU21c), the guild masters (guilds WGU1c)
std::vector<Planner::Service const*> KindSpawns(Player* bot, Planner::PlannerIndexes const& indexes,
                                                Planner::ServiceKind kind, float reachYards)
{
    constexpr std::size_t KIND_STOPS = 3;
    std::vector<Planner::Service const*> result;
    for (Planner::Nearby const& found : indexes.NearestAll(kind, bot->GetMapId(), bot->GetPositionX(),
                                                           bot->GetPositionY(), bot->GetPositionZ(), reachYards))
    {
        Planner::Service const& spawn = indexes.services[found.index];
        if (!Planner::Usable(bot, spawn.factionTemplate, spawn.zoneId))
            continue;
        result.push_back(&spawn);
        if (result.size() == KIND_STOPS)
            break;
    }
    return result;
}

// Mailboxes and bankers (each kind's nearest few) that join the trip's stops by position
constexpr std::size_t BANK_MAIL_STOPS = 4;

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

// The bank and mail part of the trip planner's view (WB8): only a bot the bank rule governs (keeps its possessions).
// With an errand to offer, the nearest mailboxes and bankers serving the bot within the walk limit go onto the vendor
// stops within STOP_JOIN_YARDS, or stand as stops of their own (MergeServiceStops)
void AddBankMail(PlayerbotAI* botAI, Player* bot, float reachYards, WorldTravel::ErrandSnapshot& snapshot,
                 bool strengthGear)
{
    snapshot.Governed = botAI->KeepsPossessions();
    if (!snapshot.Governed)
        return;

    BankMail::BotBankMail& known = botAI->bankMail;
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
    WantedRead const wanted = WantedWorthOf(botAI, bot);
    part.reset();
    Guilds::LookForOrder(botAI, wanted.lines, wanted.spendable);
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
        BankMail::CountedOffer(known.unspent, now, {known.mail.seenCopper, keeps.auctionGain, wanted.worth});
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

    bool const mail =
        snapshot.MailWaiting || snapshot.MailSeenCopper || snapshot.MailExpectedCopper || snapshot.OrderMail;
    bool const bank = snapshot.BankDueCount || snapshot.BankDepositSlots || snapshot.BankStockWorth;
    // The auction plan's worths (WA3b stock; WA4b wanted lines; NR12b banked stock): an auctioneer joins the stops only
    // for them (and the strength buy trip's claim, SG7)
    bool const auction = snapshot.AuctionStockWorth || snapshot.AuctionWantedWorth || snapshot.AuctionGearWorth ||
                         snapshot.BankStockWorth;
    // Economy EC15b: a lagging line's town run (AddCraftLine) needs a stop with an auctioneer and a mailbox
    // (SERVICE_TOWN), and the banker when its reagents lie in the bank. noauction (AH20): no auctioneer joins for the
    // run either (a craft without a station then has no town, no_town); a station run still takes its bank units
    WorldTravel::CraftLine const& line = snapshot.Craft.Line;
    bool const run = line.LagPoints && line.Recipe && WorldTravel::KnownOnTrip(snapshot);
    bool const town = run && TestConstraints::AuctionStopsOffered(botAI->testConstraints);
    bool const townBank = run && std::any_of(line.Reagents.begin(), line.Reagents.end(),
                                             [](WorldTravel::CraftReagent const& unit) { return unit.Bank > 0; });
    snapshot.GuildBankOpen = BankMail::GuildBankOffers(botAI);
    snapshot.GuildBankTrip = snapshot.GuildBankOpen && BankMail::GuildBankOffers(botAI, true);
    std::shared_ptr<Planner::PlannerIndexes const> const indexes =
        Planner::IndexesReady() ? Planner::Indexes() : nullptr;
    if (!indexes || (!mail && !bank && !auction && !town && !townBank && !snapshot.GuildBankOpen))
        return;

    part.emplace(NewRpgInternal::SubmitRow(botAI, "planner errand: town stops"));
    std::vector<WorldTravel::ServiceStop> extras;
    // NQ21: the cap counts only what the bot may use; a mailbox or a guild vault has no faction, only a zone
    auto const mailboxUsable = [&](Planner::Service const& spot)
    { return Planner::FarTaste::HomeService(spot.zoneId, bot->getRace(), bot->GetLevel()); };
    auto const npcUsable = [&](Planner::Service const& spot)
    { return Planner::Usable(bot, spot.factionTemplate, spot.zoneId); };
    auto const nearestOf = [&](Planner::ServiceKind kind)
    {
        return kind == Planner::ServiceKind::Mailbox || kind == Planner::ServiceKind::GuildBank
                   ? indexes->NearestWhere(kind, bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(),
                                           bot->GetPositionZ(), BANK_MAIL_STOPS, mailboxUsable, reachYards)
                   : indexes->NearestWhere(kind, bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(),
                                           bot->GetPositionZ(), BANK_MAIL_STOPS, npcUsable, reachYards);
    };
    auto const push = [&](Planner::Service const& spot, uint32 service)
    { extras.push_back({spot.IsObject() ? 0 : spot.entry, {spot.mapId, spot.x, spot.y, spot.z}, service}); };
    if (mail)
        for (Planner::Nearby const& found : nearestOf(Planner::ServiceKind::Mailbox))
            push(indexes->services[found.index], WorldTravel::SERVICE_MAILBOX);
    if (snapshot.GuildBankOpen)
        for (Planner::Nearby const& found : nearestOf(Planner::ServiceKind::GuildBank))
            push(indexes->services[found.index], WorldTravel::SERVICE_GUILD_BANK);
    if (bank || townBank)
        for (Planner::Nearby const& found : nearestOf(Planner::ServiceKind::Banker))
            push(indexes->services[found.index], WorldTravel::SERVICE_BANKER);
    if (auction || town)
    {
        // EC15b: a town run's auctioneer brings the mailbox nearest it within STOP_JOIN_YARDS, whatever mailboxes
        // lie nearest the bot (from a trainer or the field those stand elsewhere, and the run found no town). With a
        // town run only such auctioneers are offered, so the purchase falls where its mail is taken; with none of
        // them (a city whose auctioneers stand apart from its mailboxes) the nearest serve the auction errand alone
        std::vector<Planner::Nearby> const auctioneers = nearestOf(Planner::ServiceKind::Auctioneer);
        std::vector<Planner::Nearby> joined;
        if (town)
            for (Planner::Nearby const& found : auctioneers)
            {
                Planner::Service const& spot = indexes->services[found.index];
                std::vector<Planner::Nearby> const box =
                    indexes->NearestWhere(Planner::ServiceKind::Mailbox, spot.mapId, spot.x, spot.y, spot.z, 1,
                                          mailboxUsable, WorldTravel::STOP_JOIN_YARDS);
                if (box.empty())
                    continue;
                push(indexes->services[box.front().index], WorldTravel::SERVICE_MAILBOX);
                joined.push_back(found);
            }
        for (Planner::Nearby const& found : joined.empty() ? auctioneers : joined)
            push(indexes->services[found.index], WorldTravel::SERVICE_AUCTIONEER);
    }
    WorldTravel::MergeServiceStops(snapshot.Stops, extras);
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
// One PerfMonitor sample of a block's time; nothing while PerfMonitor is off
class ErrandTimer
{
public:
    explicit ErrandTimer(char const* name) : _row(sPerfMonitor.acquire(PERF_MON_TOTAL, name))
    {
        if (_row)
            _started = std::chrono::steady_clock::now();
    }
    ~ErrandTimer()
    {
        if (_row)
            _row->Record(static_cast<uint64>(
                std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - _started)
                    .count()));
    }
    ErrandTimer(ErrandTimer const&) = delete;
    ErrandTimer& operator=(ErrandTimer const&) = delete;

private:
    PerformanceData* _row;
    std::chrono::steady_clock::time_point _started;
};

// The trip planned with its vendor stops held to the walk limit by their route (NR13): one search each from the bot,
// asked as the trip's walk asks it (NewRpgTravelAction::RequestRoute) with the flight maps off (no flight search on a
// map thread, contract C3). Before the travel graph is ready the straight distance stands. The limit is one of time:
// the route's seconds, a deadly link's hour among them. The route the search picks is not changed. The PerfMonitor rows
// "errand trip plan" (one per start) and "errand vendor route" (one per search) give the searches per start
WorldTravel::TripPlan PlanErrandTrip(PlayerbotAI* botAI, WorldTravel::TripRequest const& request,
                                     std::vector<WorldTravel::ServiceStop> const& stops,
                                     std::vector<WorldTravel::ErrandOffer> const& offers,
                                     std::vector<WorldTravel::DroppedVendor>& dropped)
{
    ErrandTimer const timer("errand trip plan");
    if (!TravelGraph::Instance().IsReady())
        return WorldTravel::PlanTrip(request, stops, offers);

    Player* bot = botAI->GetBot();
    std::optional<TravelRoute::Snapshot> snapshot;
    std::shared_ptr<TravelRoute::StuckEdges const> stuck;
    TravelRoute::Params params;
    auto const routeSeconds = [&](WorldTravel::ErrandPlace const& place)
    {
        ErrandTimer const searchTimer("errand vendor route");
        if (!snapshot)
        {
            snapshot = TravelRoute::FillSnapshot(bot, 0);
            snapshot->allowTransport = true;
            if (!TestConstraints::HearthAllowed(botAI->testConstraints))
            {
                snapshot->hasHearthstone = false;
                snapshot->teleports.clear();
            }
            if (!TestConstraints::TaxiAllowed(botAI->testConstraints))
                snapshot->knownTaxi.fill(0);
            if (!TestConstraints::OwnFlyingAllowed(botAI->testConstraints))
                snapshot->flyOutland = snapshot->flyNorthrend = false;
            stuck = TravelRoute::StuckBook::Instance().Current();
            params = TravelRoute::ConfiguredParams();
            params.flightMaps = nullptr;
        }
        TravelRoute::Request ask(*snapshot, {place.MapId, place.X, place.Y, place.Z});
        ask.freeRides = TestConstraints::RidesFree(botAI->testConstraints);
        TravelRoute::Result const route = TravelRoute::Search(TravelGraph::Instance(), ask, *stuck, params);
        if (!route.ok)
        {
            LOG_DEBUG("playerbots", "[New RPG] {} errand vendor at ({:.0f}, {:.0f}, {:.0f}): no route", bot->GetName(),
                      place.X, place.Y, place.Z);
            return -1.0f;
        }
        LOG_DEBUG("playerbots", "[New RPG] {} errand vendor at ({:.0f}, {:.0f}, {:.0f}): route {:.0f} s",
                  bot->GetName(), place.X, place.Y, place.Z, route.totalSeconds);
        return route.totalSeconds;
    };
    return WorldTravel::PlanTripByRoute(request, stops, offers, routeSeconds, dropped);
}
}  // namespace

PerformanceData* NewRpgInternal::SubmitRow(PlayerbotAI* botAI, char const* name)
{
    return botAI->planner.submit ? sPerfMonitor.acquire(PERF_MON_TOTAL, name) : nullptr;
}

bool NewRpgInternal::TownRunSnapshot(PlayerbotAI* botAI, Player* bot, Planner::PlannerIndexes const& indexes,
                                     float reachYards, WorldTravel::ErrandSnapshot& snapshot)
{
    {
        PerfMonitorScope const lineTimer(SubmitRow(botAI, "planner errand: craft line"));
        AddCraftLine(botAI, bot, indexes, reachYards, snapshot);
    }
    if (!snapshot.Craft.Line.LagPoints)
        return false;
    PerfMonitorScope const bankTimer(SubmitRow(botAI, "planner errand: bank mail"));
    AddBankMail(botAI, bot, reachYards, snapshot, false);
    return true;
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

bool NewRpgInternal::StartErrand(PlayerbotAI* botAI, ErrandOrder const& order)
{
    Player* bot = botAI->GetBot();
    AiObjectContext* context = botAI->GetAiObjectContext();
    // A held errand row refuses the trigger's trip, also one fired before the hold was taken (WU15a); an order passes
    // it. An order skips the trigger's worth rules, not its refusals of what cannot be done (ErrandMayStart,
    // ErrandBlocked)
    if (order.order)
    {
        // Planner-5 PY18a: a sick bot here has been handed over by recover (ErrandBlocked refuses any other), and its
        // party does not hold it: the goal model chose the errand. A refusal writes its word
        char const* refused = ErrandBlocked(botAI);
        if (!refused && !bot->HasAura(Upkeep::SPELL_RESURRECTION_SICKNESS) &&
            GroupPurposeMgr::Instance().HoldsErrands(bot))
            refused = "group";
        if (!refused && bot->GetMap()->Instanceable())
            refused = "instance";
        if (refused)
        {
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand, "skip", refused, 0.0f);
            return false;
        }
    }
    else if (!TestConstraints::ErrandAllowed(botAI->testConstraints))
        return false;

    // Strength SG7: the buy trip is on from its errand's start until its strength goal ends (set once the trip
    // started, below); any errand start clears it, so a refused start leaves none for a later visit
    botAI->bankMail.strengthTrip = BankMail::StrengthTrip{};
    WorldTravel::SlotMeasure& measure = context->GetValue<WorldTravel::SlotMeasure>("slot measure")->RefGet();
    // The repair need's level (its wear test first): pressing makes a stop of its own, wanted joins the trip (NQ29)
    WorldTravel::NeedLevel const repairLevel = WorldTravel::RepairLevelOf(bot);
    measure.HasVendor = false;
    // The errand stops come from the planner's index; while it is built (a worker) the check finds no vendor
    std::shared_ptr<Planner::PlannerIndexes const> const indexes =
        Planner::IndexesReady() ? Planner::Indexes() : nullptr;
    if (!indexes)
        return false;

    // The needs (upkeep §3.3): the consumable stocks the gold pays a lot of, the due ones and the others, and the
    // vendors that cover them (the immutable index; one snapshot on the bot's map thread)
    std::shared_ptr<Planner::UpkeepIndex const> const index =
        Planner::UpkeepIndexReady() ? Planner::CurrentUpkeepIndex() : nullptr;
    // A start inside a running errand trip reads that trip's kept list (its plan's funding): the riding row says so
    bool const replacesTrip = std::holds_alternative<NewRpgInfo::Errands>(botAI->rpgInfo.data);
    std::shared_ptr<UpkeepNeeds::VisitNeeds const> const visit = index ? ErrandNeeds(botAI, index) : nullptr;
    UpkeepNeeds::NeedList needs;
    std::unordered_map<uint32, Planner::StockMask> cover;
    Planner::StockMask dueKinds = 0;
    Planner::StockMask unmetKinds = 0;
    if (visit)
    {
        // The trip's plan funds its needs once, from the bot's gold (PN32): its stops spend what it gives them
        needs = visit->needs;
        UpkeepNeeds::Fund(needs);
        dueKinds = UpkeepNeeds::PayableKinds(needs, true);
        unmetKinds = UpkeepNeeds::PayableKinds(needs, false);
        if (dueKinds | unmetKinds)
            cover = UpkeepNeeds::VendorCover(*index, visit->snapshot, needs, dueKinds | unmetKinds);
    }

    // The vendors on the bot's map that trade with the bot (the index; no route to other maps yet): each one an
    // upkeep candidate, the nearest one for the destroy rule, the nearest VENDOR_STOPS within the errand walk limit as
    // the trip's service stops
    constexpr std::size_t VENDOR_STOPS = 8;
    uint32 const mapId = bot->GetMapId();
    float const runSpeed = bot->GetSpeed(MOVE_RUN);
    float const reachYards = WorldTravel::ERRAND_MAX_WALK_MINUTES * MINUTE * runSpeed;
    std::vector<Planner::Nearby> const vendors = indexes->NearestAll(
        Planner::ServiceKind::Vendor, mapId, bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
    std::vector<UpkeepNeeds::VendorCandidate> candidates;
    Planner::Service const* nearest = nullptr;
    float nearestYards = std::numeric_limits<float>::max();
    std::vector<std::pair<float, Planner::Service const*>> inReach;
    uint32 refused = 0;
    for (Planner::Nearby const& found : vendors)
    {
        Planner::Service const& vendor = indexes->services[found.index];
        if (!Planner::Usable(bot, vendor.factionTemplate, vendor.zoneId))
        {
            ++refused;
            continue;
        }

        CreatureTemplate const* proto = sObjectMgr->GetCreatureTemplate(vendor.entry);
        float const yards = found.distance;
        auto const covered = cover.find(vendor.entry);
        candidates.push_back({vendor.entry, WorldTravel::WalkMinutes(yards, runSpeed),
                              proto && (proto->npcflag & UNIT_NPC_FLAG_REPAIR),
                              covered != cover.end() ? covered->second : Planner::StockMask(0)});
        if (!nearest)
        {
            nearest = &vendor;
            nearestYards = yards;
        }
        if (yards <= reachYards)
            inReach.emplace_back(yards, &vendor);
    }

    // The needs the trip planner cannot answer, once per errand check: the repair with no repairer on the map or none
    // within the walk limit; each due stock no vendor in reach sells, too far or on no vendor of this map
    float constexpr ANY_WALK = std::numeric_limits<float>::max();
    WorldTravel::NeedLevel repair = repairLevel;
    if (repair != WorldTravel::NeedLevel::None)
    {
        bool const pressing = repair >= WorldTravel::NeedLevel::Pressing;
        std::size_t const nearestRepairer = UpkeepNeeds::PickVendor(candidates, true, 0, 0, ANY_WALK);
        if (nearestRepairer == UpkeepNeeds::NO_VENDOR)
        {
            if (pressing)
                WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "skip", "no_repairer", 0.0f);
            repair = WorldTravel::NeedLevel::None;
        }
        else if (candidates[nearestRepairer].walkMinutes > WorldTravel::ERRAND_MAX_WALK_MINUTES)
        {
            if (pressing)
                WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "skip", "too_far",
                                   static_cast<float>(Planner::PriceRepair(bot).total));
            repair = WorldTravel::NeedLevel::None;
        }
    }
    bool const repairing = repair >= WorldTravel::NeedLevel::Pressing;

    Planner::StockMask dueInReach = 0;
    for (UpkeepNeeds::VendorCandidate const& candidate : candidates)
        if (candidate.walkMinutes <= WorldTravel::ERRAND_MAX_WALK_MINUTES)
            dueInReach |= static_cast<Planner::StockMask>(candidate.covers & dueKinds);
    UpkeepNeeds::Need const* training = nullptr;
    UpkeepNeeds::Need const* riding = nullptr;  // one rank per trip, the lowest the funded gold pays
    UpkeepNeeds::Need const* weapon = nullptr;  // one weapon skill per trip, the first the funded gold pays
    UpkeepNeeds::Need const* pet = nullptr;     // a hunter without a pet: the beast to tame (WU21b)
    UpkeepNeeds::Need const* pvp = nullptr;     // one PvP item per trip, the pick of the largest gain (WLO6b)
    bool const buysAtVendors = BuysAtVendors(botAI);
    // One profession learn or rank per trip (WR4b); a tool is a stock need, bought by the shop errand (WR5b)
    // A need whose share buys nothing puts no stop on the trip (UpkeepNeeds::StopBuys, PN.34)
    UpkeepNeeds::Need const* const learnable = ProfessionErrand(needs, buysAtVendors);
    UpkeepNeeds::Need const* const profession = learnable && UpkeepNeeds::StopBuys(*learnable) ? learnable : nullptr;
    bool const professionDue = profession && UpkeepNeeds::ProfessionErrandDue(*profession);
    // A test bot's profession inputs at its check: the needs, and the kept path's ranks (UpkeepNeeds::ComputeNeeds
    // skips a capped skill's rank that a known path does not buy)
    if (botAI->testConstraints && visit && sLog->ShouldLog("playerbots", LOG_LEVEL_DEBUG))
    {
        std::string text;
        for (UpkeepNeeds::Need const& need : needs.needs)
            if (need.kind == UpkeepKind::Profession)
                text += " need " + std::to_string(need.skill) + " step " + std::to_string(uint32(need.step)) +
                        " copper " + std::to_string(need.copper) + " funded " + std::to_string(need.funded) +
                        (need.due ? " due" : "");
        SkillPath::Path const* const path = Planner::KeptPath(botAI);
        text += path ? " path chosen " + std::to_string(path->chosen) : std::string(" no path");
        if (path)
            for (SkillPath::Purchase const& purchase : path->needs)
                text += " buys " + std::to_string(purchase.spell);
        for (Planner::Skill const& held : visit->snapshot.skills)
            text +=
                " skill " + std::to_string(held.id) + " " + std::to_string(held.value) + "/" + std::to_string(held.max);
        LOG_DEBUG("playerbots", "[Professions] {} errand check:{}", bot->GetName(), text);
    }
    for (UpkeepNeeds::Need const& need : needs.needs)
    {
        if (need.kind == UpkeepKind::TrainerSpell)
            training = UpkeepNeeds::StopBuys(need) ? &need : nullptr;
        else if (!riding && buysAtVendors && UpkeepNeeds::RidingErrandDue(need))
            riding = &need;
        else if (!weapon && buysAtVendors && UpkeepNeeds::WeaponErrandDue(need))
            weapon = &need;
        else if (!pet && buysAtVendors && UpkeepNeeds::PetErrandDue(need) && UpkeepNeeds::StopBuys(need))
            pet = &need;
        else if (!pvp && buysAtVendors && UpkeepNeeds::PvpErrandDue(need))
            pvp = &need;
        Planner::StockMask const bit = Planner::StockBit(need.stock);
        if (!need.due || !UpkeepNeeds::StockPayable(need) || (dueInReach & bit))
            continue;
        bool const onMap = std::any_of(candidates.begin(), candidates.end(),
                                       [bit](UpkeepNeeds::VendorCandidate const& c) { return c.covers & bit; });
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "skip", onMap ? "too_far" : "no_vendor",
                           static_cast<float>(need.copper),
                           {{UpkeepNeeds::ShopWord(need.stock), static_cast<float>(need.units)},
                            {"funded", static_cast<float>(need.funded)}},
                           need.item);
    }
    // Pressing training makes a trip of its own (UpkeepNeeds::TrainingLevel, as AnyErrandDue); wanted training joins a
    // stop near its trainer (ProvideTraining's join worth)
    bool const trainingDue = training && UpkeepNeeds::TrainingLevel(*training) >= WorldTravel::NeedLevel::Pressing;

    // A map without a vendor that trades with the bot still has its trainers (WU12 NOTE 4): a due class training, a
    // riding rank or a weapon skill to learn plans its trainer trip
    bool const trainerWanted = index && ((trainingDue && training->trainer) || (riding && riding->trainer) ||
                                         (weapon && weapon->trainer) || (professionDue && profession->trainer)) ||
                               order.forge;
    // A trip for the mail or the bank needs no vendor either (WB8b)
    bool const bankMailWanted =
        !botAI->HasGameClientMaster() && (BankMail::ErrandWaits(botAI->bankMail, bot->GetLevel(),
                                                                [bot] { return WorldTravel::FreeGeneralSlots(bot); }) ||
                                          Guilds::HasOrderMail(botAI));
    uint8 const masterTask = visit ? PayableMasterTask(bot, UpkeepNeeds::MarketKept(needs)) : 0;
    if (!WorldTravel::ErrandCheckPlans(nearest != nullptr, trainerWanted || bankMailWanted || pet || masterTask))
    {
        LOG_DEBUG("playerbots", "[New RPG] {} errands: no vendor on map {} ({} vendors, {} not usable)", bot->GetName(),
                  mapId, vendors.size(), refused);
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand, "skip", "no_vendor", 0.0f);
        return false;
    }

    float const walkMinutes = nearest ? WorldTravel::WalkMinutes(nearestYards, runSpeed) : 0.0f;
    if (nearest)
    {
        measure.HasVendor = true;
        measure.VendorMapId = mapId;
        measure.VendorX = nearest->x;
        measure.VendorY = nearest->y;
        measure.VendorZ = nearest->z;
    }

    uint32 const sellableSlots = NewRpgInternal::SellableSlots(botAI);
    uint32 const freeSlots = WorldTravel::FreeGeneralSlots(bot);

    // The trip planner's view of the bot (ErrandRules.h): what each errand is worth now and where it can be done
    WorldTravelConfig const& config = sPlayerbotAIConfig.WorldTravel;
    WorldTravel::SlotBand const& band = config.SlotBands[WorldTravel::LevelBand(bot->GetLevel())];
    WorldTravel::ErrandSnapshot snapshot;
    snapshot.Level = bot->GetLevel();
    snapshot.Money = bot->GetMoney();
    snapshot.Rates = WorldTravel::CurrentRates(measure, band);
    snapshot.BagHorizonHours = band.BagHorizonHours;
    snapshot.Weight = Planner::CopperWeightOf(botAI);
    snapshot.FreeSlots = freeSlots;
    snapshot.SellableSlots = sellableSlots;
    snapshot.MinutesToNextStop = static_cast<float>(config.ErrandNextStopMinutes);
    // The needs (one list, WU.4), each an errand provider's input; the stops that answer them carry its service
    snapshot.Repair = repair;
    snapshot.DueStock = dueKinds;
    snapshot.OtherStock = unmetKinds;
    if (training)
        snapshot.Training = {training->units, training->levelsBehind, trainingDue, training->item};
    if (riding)
    {
        // The mount at the nearest vendor in reach that sells one for the rank at its price (each race's vendor sells
        // its own mounts at the one price; the need names the vendor its pricing met first)
        uint32 mountVendor = riding->vendor;
        UpkeepNeeds::RankValue const* const rank = UpkeepNeeds::BoughtRank(needs, riding->item);
        float mountYards = std::numeric_limits<float>::max();
        if (index && rank && riding->vendor)
            for (std::pair<float, Planner::Service const*> const& vendor : inReach)
                if (vendor.first < mountYards &&
                    UpkeepNeeds::MountSoldBy(*index, bot->getRace(), bot->getClass(), *rank, vendor.second->entry))
                {
                    mountYards = vendor.first;
                    mountVendor = vendor.second->entry;
                }
        snapshot.Riding = {riding->item, mountVendor, riding->trainer != 0};
    }
    if (pvp)
    {
        // The PvP item at the nearest vendor in reach that sells it at its price (the pick named the nearest spawn
        // on the map; another entry may stand nearer the bot now), else the pick's vendor
        uint32 pvpVendor = pvp->vendor;
        std::vector<uint32> const& sellers = PvpCatalogue::Instance().VendorsOf(pvp->item);
        for (std::pair<float, Planner::Service const*> const& vendor : inReach)
            if (std::find(sellers.begin(), sellers.end(), vendor.second->entry) != sellers.end())
            {
                pvpVendor = vendor.second->entry;
                break;
            }
        snapshot.Pvp = {pvp->item, pvpVendor};
    }
    if (weapon)
        snapshot.Weapon = {weapon->item};
    if (profession)
        snapshot.Profession = {profession->item, professionDue};
    if (pet && pet->swap)
        snapshot.Stable = {pet->beast, {pet->beastAt.map, pet->beastAt.x, pet->beastAt.y, pet->beastAt.z}};
    else if (pet)
        snapshot.Pet = {pet->beast, {pet->beastAt.map, pet->beastAt.x, pet->beastAt.y, pet->beastAt.z}};
    // The nearest VENDOR_STOPS vendors within the walk limit (inReach is nearest first), and as many more of those
    // that answer a need; past that cap a stop still joins when it answers what no nearer stop does (a city's many
    // food and tool vendors do not crowd out its one poison or reagent vendor)
    std::size_t plainStops = 0;
    std::size_t needStops = 0;
    Planner::StockMask dueTaken = 0;
    bool repairTaken = false;
    bool mountTaken = false;
    bool pvpTaken = false;
    for (std::pair<float, Planner::Service const*> const& vendor : inReach)
    {
        uint32 const entry = vendor.second->entry;
        auto const covered = cover.find(entry);
        Planner::StockMask const covers = covered != cover.end() ? covered->second : Planner::StockMask(0);
        CreatureTemplate const* creature = sObjectMgr->GetCreatureTemplate(entry);
        bool const repairs = creature && (creature->npcflag & UNIT_NPC_FLAG_REPAIR);
        bool const repairStop = repairing && repairs;
        bool const mountStop = snapshot.Riding.MountVendor && entry == snapshot.Riding.MountVendor;
        bool const pvpStop = snapshot.Pvp.Vendor && entry == snapshot.Pvp.Vendor;
        // A stop answers a need only when it covers a due kind, repairs while a repair presses, sells the mount or
        // the PvP item
        bool const answers = (covers & dueKinds) || repairStop || mountStop || pvpStop;
        bool const answersNew = (covers & dueKinds & ~dueTaken) || (repairStop && !repairTaken) ||
                                (mountStop && !mountTaken) || (pvpStop && !pvpTaken);
        std::size_t& count = answers ? needStops : plainStops;
        if (count >= VENDOR_STOPS && !answersNew)
            continue;

        dueTaken |= static_cast<Planner::StockMask>(covers & dueKinds);
        repairTaken = repairTaken || repairStop;
        mountTaken = mountTaken || mountStop;
        pvpTaken = pvpTaken || pvpStop;
        ++count;
        snapshot.Stops.push_back(
            {entry, ErrandPlaceOf(*vendor.second), WorldTravel::VendorServices(snapshot, entry, repairs, covers)});
    }
    if (index && training)
    {
        // A vendor stop with a class trainer within STOP_JOIN_YARDS takes training too, and the trainer part of the
        // stop goes to that trainer; the trainer's own spawns are stops as well. Every class trainer that teaches the
        // highest waiting spell is one: a starter trainer that teaches only the first levels is none
        std::vector<WorldTravel::ServiceStop> trainerStops;
        for (Planner::UpkeepTrainer const& trainer : index->trainers)
            if (trainer.kind == Planner::TrainerKind::Class && trainer.requirement == bot->getClass() &&
                (trainer.key == training->trainer || UpkeepNeeds::Teaches(*index, trainer, training->lastSpell)))
                AddTrainerStops(TrainerSpawns(bot, *indexes, *index, trainer.key, reachYards),
                                WorldTravel::SERVICE_TRAINER, trainerStops);
        WorldTravel::JoinTrainers(snapshot.Stops, trainerStops, WorldTravel::SERVICE_TRAINER);
        snapshot.Stops.insert(snapshot.Stops.end(), trainerStops.begin(), trainerStops.end());
    }
    // Every riding trainer that teaches the rank: each race's riding trainer is a trainer of its own
    if (index && riding && riding->trainer)
        for (Planner::UpkeepTrainer const& trainer : index->trainers)
            if (trainer.kind == Planner::TrainerKind::Mount && UpkeepNeeds::Teaches(*index, trainer, riding->item))
                AddTrainerStops(TrainerSpawns(bot, *indexes, *index, trainer.key, reachYards),
                                WorldTravel::SERVICE_RIDING_TRAINER, snapshot.Stops);
    // Every weapon master that teaches the skill (WU15a); a vendor stop within STOP_JOIN_YARDS of one that has no
    // trainer yet takes it too
    if (index && weapon)
    {
        std::vector<WorldTravel::ServiceStop> masterStops;
        for (Planner::WeaponSkill const& skill : index->weaponSkills)
            if (skill.spellId == weapon->item)
                for (uint32 const key : skill.trainers)
                    AddTrainerStops(TrainerSpawns(bot, *indexes, *index, key, reachYards),
                                    WorldTravel::SERVICE_WEAPON_MASTER, masterStops);
        WorldTravel::JoinTrainers(snapshot.Stops, masterStops, WorldTravel::SERVICE_WEAPON_MASTER);
        snapshot.Stops.insert(snapshot.Stops.end(), masterStops.begin(), masterStops.end());
    }
    // Every tradeskill trainer that teaches the profession spell (WR4b)
    if (index && profession)
        AddProfessionTeachers(bot, *indexes, *index, profession->item, reachYards, snapshot.Stops);
    // The stable masters for a swap of the hunter's pet (WU21c)
    if (pet && pet->swap)
        AddTrainerStops(KindSpawns(bot, *indexes, Planner::ServiceKind::StableMaster, reachYards),
                        WorldTravel::SERVICE_STABLE_MASTER, snapshot.Stops);
    snapshot.MasterTask = masterTask;
    if (masterTask)
        AddTrainerStops(KindSpawns(bot, *indexes, Planner::ServiceKind::GuildMaster, reachYards),
                        WorldTravel::SERVICE_GUILD_MASTER, snapshot.Stops);
    AddCompletedQuests(bot, snapshot.Completed);
    // Economy EC15b: the lagging line's town run, before the bank and mail part, which adds its town's stops
    AddCraftLine(botAI, bot, *indexes, reachYards, snapshot);
    AddBankMail(botAI, bot, reachYards, snapshot, order.strengthGear);
    AddCraft(botAI, bot, *indexes, reachYards, snapshot);

    // No stop the bot makes anyway yet (WT16's goals bring the route): every stop is a detour that must pay
    WorldTravel::TripRequest request;
    request.Start = {mapId, bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    request.YardsPerSecond = runSpeed;
    request.Rates = snapshot.Rates;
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
        {
            request.HasWork = true;
            request.Work = {work->mapId, work->x, work->y, bot->GetPositionZ()};
        }
    }
    std::vector<WorldTravel::ErrandOffer> offers = WorldTravel::CollectOffers(snapshot, WorldTravel::TripProviders());
    if (!TestConstraints::ProfessionErrandsOffered(botAI->testConstraints))
        std::erase_if(offers,
                      [](WorldTravel::ErrandOffer const& offer)
                      {
                          return offer.Kind == WorldTravel::ErrandKind::Profession ||
                                 (offer.Kind == WorldTravel::ErrandKind::Shop &&
                                  offer.Id == Planner::StockBit(Planner::UpkeepStock::Tool));
                      });
    if (!TestConstraints::AuctionStopsOffered(botAI->testConstraints))
        WorldTravel::DropAuctionOffers(offers);
    // A sick bot's trip (NR3, NR.4) starts no fight and keeps to the safe area it stands in: the tame and the stable's
    // swap are left out, and so is every stop its walk would leave that area for
    if (bot->HasAura(Upkeep::SPELL_RESURRECTION_SICKNESS))
    {
        Upkeep::SafeAreas const here = Planner::SafeAreasHere(bot, *indexes);
        WorldTravel::KeepSickErrands(
            snapshot.Stops, offers, [bot, &indexes, &here](WorldTravel::ErrandPlace const& place)
            { return Planner::SafeWalkTo(bot, *indexes, here, place.MapId, place.X, place.Y, place.Z); });
    }
    // NR9: no stop at a place the record of failed attempts refuses (a trip's third death there, a route none): the
    // next stop that serves is planned instead (the ordered stop below skips refused spawns itself, NQ20)
    std::vector<WorldTravel::Refusal> placeRefused;
    FailedAttempts::Record const& failures = botAI->GetTravel().Failures();
    if (failures.count)
    {
        uint32 const now = getMSTime();
        placeRefused = WorldTravel::KeepUnrefusedErrands(
            snapshot.Stops, offers,
            [&failures, now](WorldTravel::ErrandPlace const& place)
            {
                return !FailedAttempts::PickRefusedBy(
                            failures, WorldTravel::SightPoint{place.MapId, place.X, place.Y, place.Z}, now)
                            .empty();
            });
    }
    // PN5: the plan places its hand-ins on the trip with the order's stop first
    std::optional<NewRpgInfo::ErrandStop> const spot = OrderedSpot(botAI, *indexes, order);
    if (spot)
    {
        request.OrderedEntry = order.trainer ? order.trainer : order.forge ? order.forge : order.vendor;
        request.OrderedPlace = {spot->pos.GetMapId(), spot->pos.GetPositionX(), spot->pos.GetPositionY(),
                                spot->pos.GetPositionZ()};
    }
    std::vector<WorldTravel::DroppedVendor> dropped;
    WorldTravel::TripPlan const plan = PlanErrandTrip(botAI, request, snapshot.Stops, offers, dropped);
    NoteTownRun(botAI, bot, snapshot, plan);
    if (WorldLog::Active())
        for (WorldTravel::DroppedVendor const& vendor : dropped)
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand, "vendor_drop", vendor.Reason,
                               vendor.RouteSeconds, {{"straight_yd", WorldTravel::Yards(request.Start, vendor.Place)}},
                               vendor.Entry);

    std::vector<NewRpgInfo::ErrandStop> stops;
    float tripMinutes = 0.0f;
    std::size_t errandCount = 0;
    bool anyVendor = false;
    // The bank and mail errands' rows: joined when the stop's other errands pay its detour, else detour (WB8b)
    struct BankMailRow
    {
        WorldTravel::ErrandOffer offer;
        char const* word;
        float cost;  // the stop's detour cost, copper
    };
    std::vector<BankMailRow> bankMail;
    bool anyTrainer = false;
    std::array<bool, WorldTravel::ERRAND_KIND_COUNT> due{};  // a due need's errand is on the trip, by kind
    for (WorldTravel::TripStop const& tripStop : plan.Stops)
    {
        NewRpgInfo::ErrandStop stop;
        stop.pos = WorldPosition(tripStop.Place.MapId, tripStop.Place.X, tripStop.Place.Y, tripStop.Place.Z);
        bool otherErrand = false;
        float otherWorth = 0.0f;
        for (WorldTravel::ErrandOffer const& errand : tripStop.Errands)
        {
            if (errand.Due)
                due[static_cast<std::size_t>(errand.Kind)] = true;
            switch (errand.Kind)
            {
                case WorldTravel::ErrandKind::BankWithdraw:
                    stop.bankBefore = true;
                    continue;
                case WorldTravel::ErrandKind::BankDeposit:
                    stop.bankAfter = true;
                    continue;
                case WorldTravel::ErrandKind::GuildBank:
                    stop.guildBank = true;
                    continue;
                case WorldTravel::ErrandKind::Mail:
                    stop.mail = true;
                    continue;
                case WorldTravel::ErrandKind::Auction:
                    stop.auction = true;
                    continue;
                case WorldTravel::ErrandKind::Craft:
                    stop.craft = true;
                    break;
                case WorldTravel::ErrandKind::TurnIn:
                    stop.turnIns.push_back({errand.Id, errand.Target, errand.TargetIsObject});
                    break;
                case WorldTravel::ErrandKind::Ride:
                    if (errand.Service == WorldTravel::SERVICE_MOUNT_VENDOR)
                        stop.mountRank = errand.Id;
                    break;
                case WorldTravel::ErrandKind::Tame:
                    stop.tameEntry = errand.Target;
                    break;
                case WorldTravel::ErrandKind::Stable:
                    stop.stableEntry = tripStop.Id;
                    stop.stableBeast = errand.Target;
                    stop.stableBeastAt = WorldPosition(snapshot.Stable.Place.MapId, snapshot.Stable.Place.X,
                                                       snapshot.Stable.Place.Y, snapshot.Stable.Place.Z);
                    break;
                case WorldTravel::ErrandKind::Charter:
                    stop.guildMasterEntry = tripStop.Id;
                    break;
                default:
                    break;
            }
            otherErrand = true;
            otherWorth += errand.WorthCopper;
        }
        stop.bankAfter = stop.bankAfter && !stop.bankBefore;
        // The vendor part runs where the stop has errands besides the bank and the mail (a mailbox beside a vendor
        // does not send the bot to that vendor)
        if (otherErrand && (tripStop.Services & WorldTravel::SERVICE_VENDOR))
        {
            stop.vendorEntry = tripStop.Id;
            anyVendor = true;
        }
        // The trainer part of the stop (class, weapon, profession or riding trainer)
        anyTrainer = TrainerPart(tripStop, stop) || anyTrainer;
        if (WorldLog::Active())
        {
            float const stopCost = WorldTravel::DetourCost(request.Rates, tripStop.CostMinutes, tripStop.OpensTrip);
            bool const joined = tripStop.OnRoute || otherWorth > stopCost;
            for (WorldTravel::ErrandOffer const& errand : tripStop.Errands)
                if (errand.Kind == WorldTravel::ErrandKind::Mail ||
                    errand.Kind == WorldTravel::ErrandKind::BankWithdraw ||
                    errand.Kind == WorldTravel::ErrandKind::BankDeposit ||
                    errand.Kind == WorldTravel::ErrandKind::GuildBank ||
                    errand.Kind == WorldTravel::ErrandKind::Auction)
                    bankMail.push_back({errand, joined ? "joined" : "detour", stopCost});
        }
        tripMinutes += tripStop.DetourMinutes;
        errandCount += tripStop.Errands.size();
        stops.push_back(std::move(stop));
    }

    // An order is not refused by worth (planning 3.19 (7)): the vendor it names is on the trip
    bool ordered = OrderedStop(order, spot, plan.BeforeOrdered, stops);
    // A weapon without its rune: the order's forge, else one beside a stop (the ordered trainer's among them)
    if (!order.forge || spot)
        ordered = (PlaceForgeStop(botAI, *indexes, index.get(), training, order.forge ? spot : std::nullopt,
                                  plan.BeforeOrdered, stops) &&
                   order.forge) ||
                  ordered;
    anyVendor = (ordered && !order.trainer && !order.forge) || anyVendor;
    anyTrainer = (ordered && order.trainer) || anyTrainer;
    // The world log's decision row: the sellable stacks and free slots, the trip's stops and errands it weighed
    WorldLogFormat::Alternatives weighed;
    if (WorldLog::Active())
        weighed = {{"sellable", static_cast<float>(sellableSlots)},
                   {"free_slots", static_cast<float>(snapshot.FreeSlots)},
                   {"stops", static_cast<float>(stops.size())},
                   {"errands", static_cast<float>(errandCount)}};
    // NQ25: the planner named a class trainer or a runeforge and none could be placed (its spawn refused): no trip
    // without it, the planner's own fallback follows
    if ((order.trainer || order.forge) && !ordered)
    {
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand, "skip", "no_stop", 0.0f, weighed);
        return false;
    }
    if (stops.empty())
    {
        LOG_DEBUG("playerbots",
                  "[New RPG] {} errands: trip not worth it (nearest vendor {} at {:.0f} yd, {:.1f} walk min, {} "
                  "sellable, {} free slots, {} errands refused)",
                  bot->GetName(), nearest ? nearest->entry : 0, nearest ? nearestYards : 0.0f, walkMinutes,
                  sellableSlots, snapshot.FreeSlots, plan.Refused.size());
        // Without a vendor walkMinutes is 0
        // A trip that only refused places left without a stop says so (NR9), not not_worth
        char const* const skip = !nearest                                        ? "no_vendor"
                                 : !placeRefused.empty() && plan.Refused.empty() ? WorldTravel::PLACE_REFUSED
                                                                                 : "not_worth";
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand, "skip", skip, walkMinutes * MINUTE, weighed);
        return false;
    }

    // The trip's row names the vendor, else the trainer, else its first errand (turn_in, mail, bank_withdraw)
    char const* tripWord = anyVendor ? "vendor" : "trainer";
    if (!anyVendor && !anyTrainer)
        tripWord = order.forge || plan.Stops.empty() ? "rune"
                   : plan.Stops.front().Errands.empty()
                       ? "turn_in"
                       : WorldTravel::ErrandKindName(plan.Stops.front().Errands.front().Kind);
    RpgStatus::Start(botAI, RpgStatus::ErrandTrip(std::move(stops), bot->GetMoney()), order.word);
    botAI->bankMail.strengthTrip.on = order.strengthGear;  // strength SG7: after the replaced status's end
    // The trip keeps the list: a first stop in reach reads it (a walk forgets it)
    // Its minutes measure t when a stop opened the trip: a priced one (OpensTrip), or the order's vendor added in front
    // farther than STOP_JOIN_YARDS (NQ8)
    if (auto* errands = std::get_if<NewRpgInfo::Errands>(&botAI->rpgInfo.data))
    {
        errands->needs = visit;
        if (visit)
            errands->funds = std::make_shared<UpkeepNeeds::TripFunds>(UpkeepNeeds::PlanFunds(needs));
        // The order's stop stands behind the hand-ins on the way to it (PN5)
        WorldPosition const& first =
            errands->stops[std::min<std::size_t>(plan.BeforeOrdered, errands->stops.size() - 1)].pos;
        errands->opened =
            WorldTravel::TripOpened(plan) ||
            (ordered && WorldTravel::Yards(request.Start, {first.GetMapId(), first.GetPositionX(), first.GetPositionY(),
                                                           first.GetPositionZ()}) > WorldTravel::STOP_JOIN_YARDS);
    }
    auto const dueOnTrip = [&due](WorldTravel::ErrandKind kind) { return due[static_cast<std::size_t>(kind)]; };
    if (dueOnTrip(WorldTravel::ErrandKind::Repair))
    {
        uint32 const repairCopper = Planner::PriceRepair(bot).total;
        WorldLogFormat::Alternatives repairWeighed;
        if (WorldLog::Active())
            repairWeighed = {{"repair_copper", static_cast<float>(repairCopper)},
                             {"lowest_durability", static_cast<float>(Planner::ReadGearWear(bot).lowestPercent)},
                             {"sellable", static_cast<float>(sellableSlots)}};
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
                               : order.reason                                   ? order.reason
                                                                                : "worth_it";
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand, tripWord, reason, tripMinutes * MINUTE, weighed);
    if (visit)
        Guilds::TellMountGold(bot, needs);
    // The trip start's riding row (PV10), for a bot whose lowest missing rank it may learn: the reason of the start's
    // funded list, ref the rank's spell; kept: what the list the trip keeps for a first stop in reach funds the riding
    // need; replaced: the start came inside a running errand trip
    if (WorldLog::Active() && visit && !needs.ranks.empty() && needs.ranks.front().eligible)
    {
        UpkeepNeeds::RidingWhy const why = UpkeepNeeds::RidingReason(needs);
        UpkeepNeeds::RidingWhy const kept = UpkeepNeeds::RidingReason(visit->needs);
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
        for (WorldTravel::Refusal const& refusal : placeRefused)
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand,
                               WorldTravel::ErrandKindName(refusal.Offer.Kind), refusal.Reason, 0.0f,
                               {{"worth", refusal.Offer.WorthCopper}});
    // The ready hand-ins the trip passes (PN5): the value the seconds passing the ender would add, the ref the quest
    if (WorldLog::Active())
        for (WorldTravel::PassedHandIn const& passed : plan.Passed)
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand,
                               WorldTravel::ErrandKindName(passed.Offer.Kind), "passed", passed.DetourMinutes * MINUTE,
                               {}, passed.Offer.Id);
    // With the bot's work known the cost holds the way back there (QS5): back_min, what it adds to the walk
    if (WorldLog::Active())
        for (WorldTravel::Refusal const& refusal : plan.Refused)
        {
            WorldLogFormat::Alternatives priced{{"worth", refusal.Offer.WorthCopper}, {"cost", refusal.CostCopper}};
            if (request.HasWork)
                priced.Add({"back_min", refusal.BackMinutes});
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand,
                               WorldTravel::ErrandKindName(refusal.Offer.Kind), refusal.Reason,
                               refusal.WalkMinutes * MINUTE, priced);
        }
    return true;
}

bool NewRpgStartErrandsAction::Execute(Event /*event*/) { return StartErrand(botAI, {}); }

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
