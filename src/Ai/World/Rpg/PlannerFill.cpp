/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "AssemblyMgr.h"
#include "Awareness.h"
#include "Bag.h"
#include "BankMailService.h"
#include "BankMailState.h"
#include "BankVisit.h"
#include "BotTraitMgr.h"
#include "BotTravel.h"
#include "BridgeKnowledgeRules.h"
#include "CharacterCache.h"
#include "ClassQuestCompletion.h"
#include "ClassQuestRules.h"
#include "CompanyJoinRules.h"
#include "CompanyWishes.h"
#include "CraftVisit.h"
#include "DBCStores.h"
#include "DisableMgr.h"
#include "DungeonAsk.h"
#include "DungeonCatalog.h"
#include "DungeonVisits.h"
#include "DungeonWishRules.h"
#include "EarnFeed.h"
#include "FailedAttemptRules.h"
#include "FarTaste.h"
#include "Formulas.h"
#include "FriendMgr.h"
#include "FriendsConfig.h"
#include "GatherLive.h"
#include "GatherRules.h"
#include "GearWorthInput.h"
#include "GoalInterface.h"
#include "GoalsJobInputs.h"
#include "Group.h"
#include "GroupPurposeMgr.h"
#include "InterludeInputs.h"
#include "InventorySlots.h"
#include "ItemUsageValue.h"
#include "Log.h"
#include "LoneKeys.h"
#include "NewRpgErrandInternal.h"
#include "NewRpgInternal.h"
#include "NewRpgOutdoorPvP.h"
#include "NewRpgTriggers.h"
#include "NodeOffers.h"
#include "ObjectMgr.h"
#include "ObjectiveBoard.h"
#include "ObjectiveCatalog.h"
#include "ObjectiveCrowd.h"
#include "ObjectiveMemory.h"
#include "ObjectiveQuests.h"
#include "ObjectiveTokens.h"
#include "ObjectiveWishRules.h"
#include "PerfMonitor.h"
#include "PlannerBotState.h"
#include "PlannerIndexViews.h"
#include "PlannerIndexes.h"
#include "PlannerInternal.h"
#include "PlannerPool.h"
#include "PlannerRecipes.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotWorldThreadProcessor.h"
#include "Playerbots.h"
#include "PvpThreat.h"
#include "QuestFailRecord.h"
#include "QuestGroupConfig.h"
#include "QuestGroupRules.h"
#include "QuestLogWalk.h"
#include "RandomPlayerbotMgr.h"
#include "ReputationMgr.h"
#include "RouteService.h"
#include "SkillPathLive.h"
#include "SpellAuras.h"
#include "StarterMgr.h"
#include "StartingHistoryRules.h"
#include "StrengthRead.h"
#include "TestConstraints.h"
#include "TestProbe.h"
#include "Timer.h"
#include "TravelGraph.h"
#include "TravelMgr.h"
#include "TravelPlaces.h"
#include "UpkeepNeedRules.h"
#include "World.h"
#include "WorldLog.h"
#include "WorldPvpConfig.h"
#include "WorldTravelConfig.h"

namespace Planner
{
namespace
{
constexpr uint32 PERCENT = 100;
constexpr uint32 STATE_ZONE_SHIFT = 8;
constexpr uint32 STATE_GROUP_BIT = 1u << 25;
constexpr uint32 STATE_SICK_BIT = 1u << 23;       // resurrection sickness; above the zone id (bits 8-22)
constexpr uint32 STATE_PURPOSE_BIT = 1u << 26;    // the bot serves a live group purpose (WS1a)
constexpr uint32 STATE_PURPOSE_STATE_SHIFT = 27;  // its state, bits 27-28
constexpr uint32 STATE_PURPOSE_STATE_MASK = 3;
constexpr uint32 STATE_PURPOSE_ASKED_BIT = 1u << 29;  // the bot asked for it

static_assert(SNAPSHOT_SKILLS ==
                  std::array<std::uint16_t, 15>{SKILL_RIDING, SKILL_FIRST_AID, SKILL_COOKING, SKILL_FISHING,
                                                SKILL_ALCHEMY, SKILL_BLACKSMITHING, SKILL_ENCHANTING, SKILL_ENGINEERING,
                                                SKILL_HERBALISM, SKILL_INSCRIPTION, SKILL_JEWELCRAFTING,
                                                SKILL_LEATHERWORKING, SKILL_MINING, SKILL_SKINNING, SKILL_TAILORING},
              "PlannerPool.h's snapshot skills are the core's SkillType ids");
}  // namespace

// Level, zone, life, group and resurrection sickness: cached fields and one aura lookup, no scan. A change bumps the
// bot's state version (the caller reads the sickness once for the status update). The sickness's end asks a plan at
// once (questing-3 QT8): a sick bot's plan holds only safe visits (Goals::RoutePlan::safeVisits) and rest
uint32 StateKey(Player* bot, bool const sick)
{
    uint32 key = bot->GetLevel() | (bot->GetZoneId() << STATE_ZONE_SHIFT);
    if (bot->IsAlive())
        key |= STATE_ALIVE_BIT;
    if (bot->GetGroup())
        key |= STATE_GROUP_BIT;
    if (sick)
        key |= STATE_SICK_BIT;
    return key;
}

// The group purpose's bits of the state key (groups and guilds WS1a), so a purpose that starts, moves or ends plans
// again. The published view is read only when its generation or the bot's group changed: one atomic load otherwise
uint32 PurposeKey(Planner::BotState& state, Player* bot)
{
    GroupPurposeMgr const& purposes = GroupPurposeMgr::Instance();
    uint32 const generation = purposes.Generation();
    Group const* group = bot->GetGroup();
    uint32 const groupId = group ? group->GetGUID().GetCounter() : 0;
    if (generation == state.purposeGeneration && groupId == state.purposeGroup)
        return state.purposeBits;

    state.purposeGeneration = generation;
    state.purposeGroup = groupId;
    state.purposeBits = 0;
    if (std::optional<GroupPurposeMgr::ViewEntry> const purpose = purposes.PurposeOf(bot))
    {
        state.purposeBits =
            STATE_PURPOSE_BIT |
            ((static_cast<uint32>(purpose->state) & STATE_PURPOSE_STATE_MASK) << STATE_PURPOSE_STATE_SHIFT) |
            (GroupPurposeRules::MembersPlayFree(purpose->kind) ? STATE_PURPOSE_KIND_BIT : 0) |
            (purpose->asker == bot->GetGUID().GetCounter() ? STATE_PURPOSE_ASKED_BIT : 0);
    }
    return state.purposeBits;
}

bool Answered(Planner::BotState const& state, uint32 asker, uint32 serial)
{
    return std::find(state.offersAnswered.begin(), state.offersAnswered.end(), std::make_pair(asker, serial)) !=
           state.offersAnswered.end();
}

// The bot's offers in the published inbox (a guid lookup); null when it holds none
std::vector<AssemblyMgr::OfferNote> const* OffersIn(AssemblyMgr::Inbox const& inbox, Player* bot)
{
    auto const it = inbox.byBot.find(bot->GetGUID().GetCounter());
    return it == inbox.byBot.end() ? nullptr : &it->second;
}

// The inbox changed the bot's offers (T5: the state key has no room for them): one atomic load while its generation
// stands; when it moved, the bot's offers are looked up, the answered ones no longer offered are forgotten, and a new
// signature plans again; the signature holds only the offers the bot reads (TestConstraints::ReadsOffer)
bool OffersChanged(Planner::BotState& state, Player* bot, TestConstraints::Set constraints, uint32 crew)
{
    uint32 const generation = AssemblyMgr::Instance().Generation();
    if (generation == state.offerGeneration)
        return false;
    state.offerGeneration = generation;
    std::shared_ptr<AssemblyMgr::Inbox const> const inbox = AssemblyMgr::Instance().CurrentInbox();
    std::vector<AssemblyMgr::OfferNote> const* const notes = OffersIn(*inbox, bot);
    constexpr uint64 SIGNATURE_PRIME = 1099511628211ull;  // FNV-1a's
    uint64 signature = 0;
    if (notes)
        for (AssemblyMgr::OfferNote const& note : *notes)
            if (TestConstraints::ReadsOffer(constraints, crew, note.crew))
                signature = (signature ^ ((static_cast<uint64>(note.asker) << 32) | note.serial)) * SIGNATURE_PRIME;
    std::erase_if(state.offersAnswered,
                  [notes](std::pair<uint32, uint32> const& answered)
                  {
                      return !notes ||
                             std::none_of(notes->begin(), notes->end(), [&answered](AssemblyMgr::OfferNote const& note)
                                          { return note.asker == answered.first && note.serial == answered.second; });
                  });
    if (signature == state.offerSignature)
        return false;
    state.offerSignature = signature;
    return true;
}

namespace
{
// Dungeons WD5d: whether the asker is a friend of the bot (the friend view's score at the friend threshold) or a mate
// of its guild (the character cache's guild of the asker)
bool FriendOrGuildMate(Player* bot, uint32 asker)
{
    std::shared_ptr<FriendRules::FriendView const> const friends = Friends::View();
    for (std::pair<uint32_t, uint32_t> const& pair : friends->Of(bot->GetGUID().GetCounter()))
        if (pair.first == asker && pair.second >= sPlayerbotAIConfig.Friends.FriendScore)
            return true;
    uint32 const guild = bot->GetGuildId();
    return guild && guild == sCharacterCache->GetCharacterGuildIdByGuid(ObjectGuid::Create<HighGuid::Player>(asker));
}

// The offers the bot has not answered, for its situation: the meeting place, the wait until the step's end (when the
// takers are seated) and the open slots; the job measures the way (Goals::FillOfferWays). A dungeon offer also reads
// here, on the map thread, what its provider may not read on a worker: the tier's disables and the asker's ties. A
// test's bot reads only its crew's offers (TestConstraints::ReadsOffer)
std::vector<Goals::JoinOffer> OffersOf(Planner::BotState const& state, Player* bot, TestConstraints::Set constraints,
                                       uint32 crew)
{
    std::vector<Goals::JoinOffer> offers;
    std::shared_ptr<AssemblyMgr::Inbox const> const inbox = AssemblyMgr::Instance().CurrentInbox();
    std::vector<AssemblyMgr::OfferNote> const* const notes = OffersIn(*inbox, bot);
    if (!notes)
        return offers;
    uint32 const now = static_cast<uint32>(GameTime::GetGameTime().count());
    for (AssemblyMgr::OfferNote const& note : *notes)
    {
        if (!TestConstraints::ReadsOffer(constraints, crew, note.crew) || Answered(state, note.asker, note.serial))
            continue;
        Goals::JoinOffer offer;
        offer.asker = note.asker;
        offer.serial = note.serial;
        offer.kind = static_cast<uint8>(note.kind);
        offer.target = note.target;
        offer.place = {note.map, note.x, note.y, note.z};
        offer.walkMinutes = std::numeric_limits<float>::quiet_NaN();
        offer.waitMinutes = note.ends > now ? static_cast<float>(note.ends - now) / MINUTE : 0.0f;
        for (AssemblyRules::Slot const& slot : note.open)
            offer.slots.push_back({static_cast<uint8>(slot.role), slot.minLevel, slot.maxLevel});
        if (offer.kind == static_cast<uint8>(GroupPurposeRules::Kind::Dungeon))
        {
            std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = DungeonCatalog::Current();
            DungeonCatalog::Entry const* const entry = catalogue ? catalogue->Find(note.target) : nullptr;
            offer.tierOpen = entry && !sDisableMgr->IsDisabledFor(DISABLE_TYPE_MAP, entry->mapId, nullptr);
            offer.friendAsker = FriendOrGuildMate(bot, note.asker);
        }
        // WS3b: an elite request's figures and the candidate's own credit, the quest in its log or one it may take
        offer.step = static_cast<uint8>(note.step);
        offer.worth = note.worth;
        offer.workMinutes = note.workMinutes;
        if (note.kind == AssemblyRules::Kind::EliteQuest && note.target)
            if (Quest const* quest = sObjectMgr->GetQuestTemplate(note.target))
            {
                QuestStatus const status = bot->GetQuestStatus(note.target);
                offer.credit = status == QUEST_STATUS_INCOMPLETE ||
                               (status == QUEST_STATUS_NONE && bot->CanTakeQuest(quest, false));
            }
        offers.push_back(std::move(offer));
    }
    return offers;
}

// Dungeons WD5e (plan section 3.4): the dungeons a bot alone, alive and without a purpose, or a questing group's asker
// at Ready (WD26), may ask a party for: the catalogue's offered entries in its level band, with its faction's facts,
// the tier by the core's disables (as OffersOf reads it), its meeting place and whether it is a first visit. The job
// fills the quests and the walks and checks the members' band (Goals::FillDungeons, DungeonPartyOf). O(catalogue) per
// snapshot. A bot under a test's constraints asks only under asks (TestConstraints::MayAskDungeon)
std::vector<Goals::DungeonCandidate> DungeonsOf(Player* bot, TestConstraints::Set constraints)
{
    std::vector<Goals::DungeonCandidate> candidates;
    if (!TestConstraints::MayAskDungeon(constraints))
        return candidates;
    // Assembly takes requests of lone random bots and of a questing group's asker through its Ready purpose, which
    // reopens as the request (AssemblyMgr::Want)
    Group const* const group = bot->GetGroup();
    std::optional<GroupPurposeMgr::ViewEntry> const purpose = GroupPurposeMgr::Instance().PurposeOf(bot);
    bool const groupAsker = group && purpose && purpose->kind == GroupPurposeRules::Kind::Questing &&
                            purpose->state == GroupPurposeRules::State::Ready &&
                            purpose->asker == bot->GetGUID().GetCounter() && !group->isRaidGroup() &&
                            group->GetMembersCount() < DungeonWish::PARTY_SIZE;
    if (((group || purpose) && !groupAsker) || !bot->IsAlive() || !sRandomPlayerbotMgr.IsRandomBot(bot))
        return candidates;
    std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = DungeonCatalog::Current();
    if (!catalogue)
        return candidates;
    uint8 const level = bot->GetLevel();
    DungeonCatalog::Team const team =
        bot->GetTeamId() == TEAM_HORDE ? DungeonCatalog::Team::Horde : DungeonCatalog::Team::Alliance;
    uint32 const guid = bot->GetGUID().GetCounter();
    // WD5e-ii: assembly's memory of the bot's failed requests, from its published view
    std::shared_ptr<AssemblyMgr::Inbox const> const inbox = AssemblyMgr::Instance().CurrentInbox();
    uint32 const now = static_cast<uint32>(GameTime::GetGameTime().count());
    for (DungeonCatalog::Entry const& entry : catalogue->entries)
    {
        if (!entry.row.offered || level < entry.askFrom || level > entry.maxLevel)
            continue;
        bool const tierOpen = !sDisableMgr->IsDisabledFor(DISABLE_TYPE_MAP, entry.mapId, nullptr);
        DungeonCatalog::Meeting const meeting = DungeonAsk::MeetingFor(bot, entry);
        Goals::DungeonCandidate candidate;
        candidate.id = entry.row.id;
        candidate.facts = DungeonCatalog::ToWish(entry, team, tierOpen, std::numeric_limits<float>::quiet_NaN());
        candidate.place = {meeting.mapId, meeting.x, meeting.y, meeting.z};
        candidate.firstVisit = !DungeonVisits::Finished(guid, entry.row.id);
        candidate.blocked = inbox->DungeonBlocked(guid, entry.row.id, now);
        candidates.push_back(std::move(candidate));
    }
    return candidates;
}

// What Player::DurabilityRepair would charge for the item, without repairing it (DurabilityRepairAll(false, ...)
// repairs for free, so the snapshot cannot call it): lost durability times the item level's multiplier for its class
// and subclass times the quality's modifier times Rate.RepairCost; no reputation discount (the vendor's faction)
uint32 RepairCost(Item const* item)
{
    if (!item)
        return 0;
    uint32 const most = item->GetUInt32Value(ITEM_FIELD_MAXDURABILITY);
    uint32 const current = item->GetUInt32Value(ITEM_FIELD_DURABILITY);
    if (!most || current >= most)
        return 0;
    ItemTemplate const* proto = item->GetTemplate();
    DurabilityCostsEntry const* costs = proto ? sDurabilityCostsStore.LookupEntry(proto->ItemLevel) : nullptr;
    DurabilityQualityEntry const* quality =
        costs ? sDurabilityQualityStore.LookupEntry((proto->Quality + 1) * 2) : nullptr;
    if (!quality)
        return 0;
    uint32 const multiplier = costs->multiplier[ItemSubClassToDurabilityMultiplierId(proto->Class, proto->SubClass)];
    uint32 const copper = uint32((most - current) * multiplier * double(quality->quality_mod));
    return std::max<uint32>(uint32(copper * sWorld->getRate(RATE_REPAIRCOST)), 1);
}

void AddRepair(RepairPrice& price, Item const* item)
{
    uint32 const copper = RepairCost(item);
    if (!copper)
        return;
    price.total += copper;
    price.cheapest = price.cheapest ? std::min(price.cheapest, copper) : copper;
}
}  // namespace

// The backpack's and the worn ordinary bags' slots: four lookups
uint32 BagSlots(Player* bot)
{
    uint32 slots = INVENTORY_SLOT_ITEM_END - INVENTORY_SLOT_ITEM_START;
    for (uint8 bagSlot = INVENTORY_SLOT_BAG_START; bagSlot < INVENTORY_SLOT_BAG_END; ++bagSlot)
    {
        Bag const* bag = bot->GetBagByPos(bagSlot);
        if (bag && bag->GetTemplate()->Class == ITEM_CLASS_CONTAINER &&
            bag->GetTemplate()->SubClass == ITEM_SUBCLASS_CONTAINER)
            slots += bag->GetBagSize();
    }
    return slots;
}

namespace
{
void FillBags(Player* bot, Snapshot& snapshot)
{
    snapshot.bagSlots = static_cast<uint16>(BagSlots(bot));
    uint32 free = 0;
    auto const count = [&free](Item const* item)
    {
        if (!item)
            ++free;
    };
    for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
        count(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot));
    for (uint8 bagSlot = INVENTORY_SLOT_BAG_START; bagSlot < INVENTORY_SLOT_BAG_END; ++bagSlot)
    {
        Bag const* bag = bot->GetBagByPos(bagSlot);
        if (!bag || bag->GetTemplate()->Class != ITEM_CLASS_CONTAINER ||
            bag->GetTemplate()->SubClass != ITEM_SUBCLASS_CONTAINER)
            continue;
        for (uint32 slot = 0; slot < bag->GetBagSize(); ++slot)
            count(bag->GetItemByPos(static_cast<uint8>(slot)));
    }
    snapshot.bagFree = static_cast<uint16>(free);
    snapshot.unarmed = !bot->GetWeaponForAttack(BASE_ATTACK);

    GearWear const wear = ReadGearWear(bot);
    snapshot.durabilityPercent = wear.durabilityPercent;
    snapshot.lowestDurabilityPercent = wear.lowestPercent;
    snapshot.brokenItems = wear.broken;
    auto const repairPrice = PriceRepair(bot);
    snapshot.repairCost = repairPrice.total;
    snapshot.repairCheapest = static_cast<std::uint32_t>(repairPrice.cheapest);
}
}  // namespace

void FillSlots(Player* bot, std::vector<QuestSlot>& quests)
{
    QuestStatusMap const& statuses = bot->getQuestStatusMap();
    for (uint16 slot = 0; slot < bot->GetQuestLogSize(); ++slot)
    {
        uint32 const quest = bot->GetQuestSlotQuestId(slot);
        if (!quest)
            continue;
        QuestSlot entry;
        entry.quest = quest;
        entry.state = bot->GetQuestSlotState(slot);
        for (uint8 counter = 0; counter < QUEST_OBJECTIVES_COUNT; ++counter)
            entry.counters[counter] = bot->GetQuestSlotCounter(slot, counter);
        auto const it = statuses.find(quest);
        if (it != statuses.end())
        {
            std::copy(std::begin(it->second.ItemCount), std::end(it->second.ItemCount), entry.items.begin());
            entry.explored = it->second.Explored;
        }
        quests.push_back(entry);
    }
}

bool Usable(Player const* bot, uint32 factionTemplate, uint32 zoneId)
{
    return FarTaste::HomeService(zoneId, bot->getRace(), bot->GetLevel()) &&
           bot->GetFactionReactionTo(sFactionTemplateStore.LookupEntry(factionTemplate), bot) > REP_UNFRIENDLY;
}

namespace
{
void FillQuests(Player* bot, Snapshot& snapshot)
{
    FillSlots(bot, snapshot.quests);
    snapshot.noLogLimit = bot->HasUnlimitedQuestLog();
    RewardedQuestSet const& rewarded = bot->getRewardedQuests();
    snapshot.rewardedQuests.assign(rewarded.begin(), rewarded.end());
    std::sort(snapshot.rewardedQuests.begin(), snapshot.rewardedQuests.end());
}

// Mail list read: the bot's own map thread or the world thread only (FillSnapshot's callers; BankMailState.h)
void FillBankMail(Player* bot, Snapshot& snapshot)
{
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI)
        return;
    BankMail::BotBankMail& known = botAI->bankMail;
    BankMail::RefreshMailKnowledge(bot, known.mail);
    BankMail::DueTotal const due = BankMail::DueAt(known.bank.kept, bot->GetLevel());
    snapshot.mailWaiting = known.mail.waiting;
    snapshot.mailSeenCopper = known.mail.seenCopper;
    snapshot.mailExpectedCopper = known.mail.expectedCopper;
    snapshot.bankKeptCount = static_cast<uint32>(known.bank.kept.size());
    snapshot.bankDueCount = due.count;
    snapshot.bankDueWorth = due.worth;
    snapshot.bankFreeSlots = known.bank.freeSlots;
}

void AnswerTakes(Player* bot, Snapshot& snapshot, GoalApply::BotGoals& goals);
void AnswerUpgrades(Player* bot, Snapshot& snapshot, GoalApply::BotGoals& goals);

// World PvP WP68: the grounds the bot gave up because of a player, but for one a person takes along
void FillLeftAreas(Player* bot, Snapshot& snapshot)
{
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI)
        return;
    snapshot.leftAreas = FailedAttempts::LiveAreas(botAI->GetTravel().Failures(), getMSTime());
    if (!snapshot.leftAreas.empty() && !WorldPvp::PicksItsPlaces(botAI))
        snapshot.leftAreas.clear();
}

// The quest route's nodes within them give nothing (GoalBuilder::InLeftArea for every other option)
void ShutLeftAreas(std::vector<WorldTravel::SightPoint> const& areas, NodeMemory& memory)
{
    constexpr std::size_t AREA_NODES = 256;  // more than the densest town has within AREA_YARDS
    TravelGraph const& graph = TravelGraph::Instance();
    if (areas.empty() || !graph.IsReady())
        return;
    for (WorldTravel::SightPoint const& area : areas)
        for (uint32 const index : graph.NearestNodes(area.MapId, area.X, area.Y, area.Z, AREA_NODES))
        {
            TravelGraphNode const& node = graph.GetNode(index);
            if (!FailedAttempts::InAnyArea({area}, {node.mapId, node.x, node.y, node.z}))
                break;  // nearest first
            memory.shut.push_back(node.id);
        }
    std::sort(memory.shut.begin(), memory.shut.end());
    memory.shut.erase(std::unique(memory.shut.begin(), memory.shut.end()), memory.shut.end());
}

// FillSnapshot and the game's answer about takes with its PerfMonitor row (map-thread microseconds per snapshot; rows
// `planner take key` and `planner take set` are the answer's share, `planner upgrades` the reward items' scoring)
Snapshot TimedSnapshot(Player* bot, uint32 stateVersion, GoalApply::BotGoals& goals)
{
    auto const started = std::chrono::steady_clock::now();
    Snapshot snapshot = FillSnapshot(bot, stateVersion);
    AnswerTakes(bot, snapshot, goals);
    AnswerUpgrades(bot, snapshot, goals);
    auto const us =
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count();
    if (PerformanceData* row = sPerfMonitor.acquire(PERF_MON_TOTAL, "planner snapshot"))
        row->Record(static_cast<uint64>(std::max<long long>(us, 0)));
    snapshotsBuilt.fetch_add(1, std::memory_order_relaxed);
    return snapshot;
}

constexpr std::size_t VENDORS_SEEN = 8;      // the nearest vendors the live Situation weighs
constexpr std::size_t BAG_VENDORS_SEEN = 4;  // the nearest bag vendors, each with its largest bag

static_assert(REP_HOSTILE == Upkeep::HUB_HOSTILE_RANK, "the hub's hostile rank is the core's REP_HOSTILE");

bool HubHolds(Hub const& hub, uint32 mapId, float x, float y)
{
    return hub.mapId == mapId && std::hypot(hub.x - x, hub.y - y) <= hub.radius;
}
}  // namespace

// NR3: a hub is safe for the bot (Upkeep::HubSafe): its home's town; else not the other side's, a flight master or an
// innkeeper, no creature member that attacks hostile to the bot by its reputation. Map thread: the reactions read the
// bot's reputation
bool HubSafeFor(Player* bot, PlannerIndexes const& indexes, Hub const& hub)
{
    bool const home = HubHolds(hub, bot->m_homebindMapId, bot->m_homebindX, bot->m_homebindY);
    PlaceSide const other = bot->GetTeamId() == TEAM_ALLIANCE ? PlaceSide::Horde : PlaceSide::Alliance;
    bool const otherSide = hub.side == other;
    bool const flightOrInn = hub.Has(ServiceKind::FlightMaster) || hub.Has(ServiceKind::Innkeeper);
    bool const hostile =
        !home && !otherSide && flightOrInn &&
        std::any_of(
            hub.members.begin(), hub.members.end(),
            [bot, &indexes](uint32_t member)
            {
                Service const& service = indexes.services[member];
                FactionTemplateEntry const* faction = service.mailbox || service.focus
                                                          ? nullptr
                                                          : sFactionTemplateStore.LookupEntry(service.factionTemplate);
                return faction && Upkeep::HostileMember(service.civilian,
                                                        static_cast<int32>(bot->GetFactionReactionTo(faction, bot)));
            });
    return Upkeep::HubSafe(home, otherSide, flightOrInn, hostile);
}

namespace
{
// NQ1: the town a point lies in: of the nearest hub centres, the first whose circle holds it; NO_HUB outside every one
constexpr std::size_t HUB_AT_CANDIDATES = 3;
}  // namespace

uint32 HubAt(PlannerIndexes const& indexes, Place const& at)
{
    for (Nearby const& found : indexes.NearestHubs(at.map, at.x, at.y, at.z, HUB_AT_CANDIDATES))
        if (HubHolds(indexes.hubs[found.index], at.map, at.x, at.y))
            return found.index;
    return NO_HUB;
}

namespace
{
// The bot's facts a point's safe areas read besides the point (NR3): its side. Plain values, so the
// planner job judges a point among known hubs without the Player (questing-3 QT8)
struct SafeFacts
{
    bool alliance{false};
};

SafeFacts SafeFactsOf(Player* bot) { return {bot->GetTeamId() == TEAM_ALLIANCE}; }

// The city a point lies in, and with `among` the hubs of that list whose circle holds it. Any thread:
// the area store and the indexes are read only
Upkeep::SafeAreas SafeAreasAmong(SafeFacts const& facts, PlannerIndexes const& indexes, uint32 mapId, float x, float y,
                                 uint32 zoneId, uint32 areaId, std::vector<uint32_t> const* among)
{
    Upkeep::SafeAreas areas;
    AreaTableEntry const* zone = zoneId ? sAreaTableStore.LookupEntry(zoneId) : nullptr;
    AreaTableEntry const* area = areaId ? sAreaTableStore.LookupEntry(areaId) : nullptr;
    areas.city = Upkeep::SafeCity(zoneId, areaId, PlayerbotBridge::Knowledge::IsOwnCapital(zoneId, facts.alliance),
                                  zone && zone->IsSanctuary(), area && area->IsSanctuary());
    if (among)
        for (uint32_t const hub : *among)
            if (HubHolds(indexes.hubs[hub], mapId, x, y))
                areas.hubs.push_back(hub);
    return areas;
}
}  // namespace

// NR3 (NR.4, Upkeep::SafeAreas): the safe areas a point lies in for this bot. The city from the
// point's zone and area; the hubs: every hub circle of the map that holds the point and is safe for the bot
// (HubSafeFor), or with `among` only the hubs of that list (a stop's, against the bot's own). Only for a sick bot,
// once per situation and stop; map thread: the reactions read the bot's reputation
Upkeep::SafeAreas SafeAreasAt(Player* bot, PlannerIndexes const& indexes, uint32 mapId, float x, float y, uint32 zoneId,
                              uint32 areaId, std::vector<uint32_t> const* among)
{
    Upkeep::SafeAreas areas = SafeAreasAmong(SafeFactsOf(bot), indexes, mapId, x, y, zoneId, areaId, among);
    if (among)
        return areas;
    for (std::size_t i = 0; i < indexes.hubs.size(); ++i)
        if (HubHolds(indexes.hubs[i], mapId, x, y) && HubSafeFor(bot, indexes, indexes.hubs[i]))
            areas.hubs.push_back(static_cast<uint32_t>(i));
    return areas;
}

namespace
{
// NR3: the walk from a sick bot (its safe areas `here`) to a point stays in one safe area (Upkeep::SafeLeg on foot);
// the point is judged against the bot's hubs and the hubs its roads reach (awareness AW38c). Any thread
// (SafeAreasAmong)
bool SafeWalk(SafeFacts const& facts, PlannerIndexes const& indexes, Upkeep::SafeAreas const& here, uint32 mapId,
              float x, float y, uint32 zoneId, uint32 areaId)
{
    std::vector<uint32_t> among = here.hubs;
    among.insert(among.end(), here.roads.begin(), here.roads.end());
    return Upkeep::SafeLeg(Upkeep::SafeLegKind::Foot, here,
                           SafeAreasAmong(facts, indexes, mapId, x, y, zoneId, areaId, &among));
}
}  // namespace

bool SafeWalk(Player* bot, PlannerIndexes const& indexes, Upkeep::SafeAreas const& here, uint32 mapId, float x, float y,
              uint32 zoneId, uint32 areaId)
{
    return SafeWalk(SafeFactsOf(bot), indexes, here, mapId, x, y, zoneId, areaId);
}

bool SafeWalk(Player* bot, PlannerIndexes const& indexes, Upkeep::SafeAreas const& here, Service const& stop)
{
    return SafeWalk(bot, indexes, here, stop.mapId, stop.x, stop.y, stop.zoneId, stop.areaId);
}

namespace
{
// The errand inputs (WT63c, InterludeInputs.h) within the errand walk: the nearest vendors, the nearest repairer and
// each near bag vendor's bags (the cheapest of each size), from the indexes and the vendor lists in memory;
// the sellable stacks and the minutes to the next vendor stop as the errand start counts them. A sick bot's (`sick`,
// its safe areas, NR3) vendors, repairer and station are only those its walk reaches inside its safe area
void FillErrandSeen(PlayerbotAI* botAI, Player* bot, PlannerIndexes const& indexes, Goals::Situation& situation,
                    Upkeep::SafeAreas const* sick, bool questing)
{
    // NQ21: the caps below count only the services the bot may use, or a neighbour town's would hide the home ones
    auto const trades = [bot](Service const& service) { return Usable(bot, service.factionTemplate, service.zoneId); };
    auto const safe = [&](Service const& service) { return !sick || SafeWalk(bot, indexes, *sick, service); };
    // NQ20: a refused place would be dropped by the trip at once; the next one is priced by its own distance
    auto const refused = [botAI](Service const& service) { return NewRpgInternal::SpawnRefused(botAI, service); };
    float const runSpeed = bot->GetSpeed(MOVE_RUN);
    float const reach = WorldTravel::ERRAND_MAX_WALK_MINUTES * MINUTE * runSpeed;
    uint32 const mapId = bot->GetMapId();
    float const x = bot->GetPositionX();
    float const y = bot->GetPositionY();
    float const z = bot->GetPositionZ();
    uint32 const sellable = NewRpgInternal::SellableSlots(botAI);
    // NQ32 (NQ.18): the places that serve the bot's wanted needs (Goals::Situation::wantedServices): each vendor seen
    // for the sale while the bags are wanted and something sells, the repairers while the repair is, the vendors of
    // the stock kinds the last plan found wanted. The bags and the repair at their live levels, as the pressure trigger
    // reads them (InventoryPressureTrigger); a sick bot's stops are its safe ones (none here)
    GoalApply::BotGoals const* goals = botAI->planner.goals.get();
    Goals::GoalPlan const* const lastPlan = goals ? goals->plan.get() : nullptr;
    bool sellWanted = false;
    bool repairWanted = false;
    std::vector<uint32> stockVendors;
    if (!sick)
    {
        Snapshot traits;
        traits.traits = BotTraitMgr::instance().Find(bot->GetGUID().GetCounter());
        uint8 const bagSpace = botAI->GetAiObjectContext()->GetValue<uint8>("bag space")->Get();
        sellWanted =
            sellable && WorldTravel::BagsLevel(bagSpace, Goals::ErrandPressurePercent(Goals::FromTraits(traits))) >=
                            WorldTravel::NeedLevel::Wanted;
        repairWanted = WorldTravel::RepairLevelOf(bot) >= WorldTravel::NeedLevel::Wanted;
        std::shared_ptr<UpkeepIndex const> const index =
            lastPlan && lastPlan->stockWanted && UpkeepIndexReady() ? CurrentUpkeepIndex() : nullptr;
        for (std::size_t slot = 0; index && slot < UPKEEP_STOCK_COUNT; ++slot)
            if (lastPlan->stockWanted & StockBit(static_cast<UpkeepStock>(slot)))
                for (VendorOffer const& offer : index->Offers(static_cast<UpkeepStock>(slot)))
                    stockVendors.push_back(offer.vendorEntry);
        std::sort(stockVendors.begin(), stockVendors.end());
        stockVendors.erase(std::unique(stockVendors.begin(), stockVendors.end()), stockVendors.end());
    }
    auto const want = [&](Service const& spawn, bool sells, bool repairs)
    {
        if (sick || refused(spawn))
            return;
        WorldTravel::ErrandPlace const place{spawn.mapId, spawn.x, spawn.y, spawn.z};
        // Groups-guilds WS18g (WS.65): a questing group's member's places that serve it (Situation::servicePlaces),
        // whatever is due: the group's plan picks its service stop from them by the members' due errands
        if (questing)
        {
            if (sells)
                situation.servicePlaces.push_back({WorldTravel::ErrandKind::Sell, place, spawn.entry});
            if (repairs)
                situation.servicePlaces.push_back({WorldTravel::ErrandKind::Repair, place, spawn.entry});
            if (sells && std::binary_search(stockVendors.begin(), stockVendors.end(), spawn.entry))
                situation.servicePlaces.push_back({WorldTravel::ErrandKind::Shop, place, spawn.entry});
        }
        if (sells && sellWanted)
            situation.wantedServices.push_back({WorldTravel::ErrandKind::Sell, place, spawn.entry});
        if (repairs && repairWanted)
            situation.wantedServices.push_back({WorldTravel::ErrandKind::Repair, place, spawn.entry});
        if (sells && std::binary_search(stockVendors.begin(), stockVendors.end(), spawn.entry))
            situation.wantedServices.push_back({WorldTravel::ErrandKind::Shop, place, spawn.entry});
    };
    std::vector<Goals::VendorSeen> vendors;
    for (Nearby const& found : indexes.NearestWhere(ServiceKind::Vendor, mapId, x, y, z, VENDORS_SEEN, trades, reach))
        if (Service const& vendor = indexes.services[found.index]; safe(vendor))
        {
            bool const repairs = (vendor.npcFlags & UNIT_NPC_FLAG_REPAIR) != 0;
            vendors.push_back({vendor.entry, found.distance, repairs, sick != nullptr, refused(vendor)});
            want(vendor, true, repairs);
        }
    for (Nearby const& found : indexes.NearestWhere(ServiceKind::Repairer, mapId, x, y, z, VENDORS_SEEN, trades, reach))
        if (Service const& repairer = indexes.services[found.index]; safe(repairer))
        {
            want(repairer, false, true);
            Goals::VendorSeen const seen{repairer.entry, found.distance, true, sick != nullptr, refused(repairer)};
            vendors.insert(std::upper_bound(vendors.begin(), vendors.end(), seen,
                                            [](Goals::VendorSeen const& a, Goals::VendorSeen const& b)
                                            { return a.yards < b.yards; }),
                           seen);
        }
    std::vector<Goals::BagSeen> bags;
    for (Nearby const& found :
         indexes.NearestWhere(ServiceKind::BagVendor, mapId, x, y, z, BAG_VENDORS_SEEN, trades, reach))
    {
        Service const& vendor = indexes.services[found.index];
        VendorItemData const* items = !refused(vendor) ? sObjectMgr->GetNpcVendorItemList(vendor.entry) : nullptr;
        if (!items)
            continue;
        // Each size's cheapest bag: the largest alone hid the smaller bags a bot can afford (WT63c run 2)
        std::size_t const first = bags.size();
        for (VendorItem const* item : items->m_items)
        {
            ItemTemplate const* proto = item ? sObjectMgr->GetItemTemplate(item->item) : nullptr;
            if (!proto || proto->Class != ITEM_CLASS_CONTAINER || proto->SubClass != ITEM_SUBCLASS_CONTAINER)
                continue;
            uint32 const price = static_cast<uint32>(std::max<int32>(proto->BuyPrice, 0));
            Goals::BagSeen const seen{proto->ItemId, vendor.entry, found.distance, price, proto->ContainerSlots};
            auto const same = std::find_if(bags.begin() + first, bags.end(),
                                           [&seen](Goals::BagSeen const& bag) { return bag.slots == seen.slots; });
            if (same == bags.end())
                bags.push_back(seen);
            else if (price < same->price)
                *same = seen;
        }
    }
    Goals::FillErrandInputs(situation, vendors, bags, runSpeed, ItemUsageValue::SmallestBagSize(bot));
    situation.bags.sellableSlots = sellable;
    situation.bags.earningHeld =
        EarnRuns(botAI) && Gather::NoSlotFree(botAI->GetAiObjectContext()->GetValue<uint8>("bag space")->Get());
    situation.bags.minutesToNextStop = static_cast<float>(sPlayerbotAIConfig.WorldTravel.ErrandNextStopMinutes);
    // The bot's own slot rates, which the errand trip prices its stops by: the planner offers no sale the trip refuses.
    // An income hour no money change closed closes at this read (economy EC38)
    EarnFeed::OnRateRead(bot);
    situation.bags.ratesSet = true;
    situation.bags.rates = WorldTravel::CurrentRates(
        botAI->GetAiObjectContext()->GetValue<WorldTravel::SlotMeasure>("slot measure")->RefGet(),
        sPlayerbotAIConfig.WorldTravel.SlotBands[WorldTravel::LevelBand(bot->GetLevel())]);

    // Economy EC42 (EC.12): a lagging line's town run, so the lag opens its trip itself: the errand start's own view of
    // the run (TownRunSnapshot) and its rule (CraftTownOf, in Goals::CraftRunOf). In memory at the plan's fill, the
    // trip start's reads and no more (the path, the recipe, the buy list and the market's offers per reagent, the
    // nearest supply vendors, stations, mailboxes, bankers and auctioneers); a bot without a lagging line stops at the
    // path's stretch. None for a sick bot or under a test's noprofession (the errand start drops the run's offers)
    if (!sick && TestConstraints::ProfessionErrandsOffered(botAI->testConstraints))
    {
        WorldTravel::ErrandSnapshot run;
        run.Rates = situation.bags.rates;
        run.FreeSlots = WorldTravel::FreeGeneralSlots(bot);
        run.SellableSlots = sellable;
        if (NewRpgInternal::TownRunSnapshot(botAI, bot, indexes, reach, run))
            situation.craftRun = Goals::CraftRunOf(run, {mapId, x, y, z}, runSpeed);
    }

    // The craft queue (professions WR14b): the kept path's first doable queued craft at a station and the nearest
    // station of its focus within the errand walk. A craft without a station brings the errand trip nothing (it joins
    // a trip made anyway, or a lagging line's town run takes it: economy EC15a); no session crafts (economy EC42)
    float worthCopper = 0.0f;
    std::optional<BankMail::CraftOrder> const craft = BankMail::QueuedStationCraft(botAI, worthCopper);
    if (!goals || !goals->path || !craft || !NewRpgInternal::QueuedCraftFindsRoom(botAI, *craft))
        return;
    auto const station = [&](Service const& spot)
    { return spot.focus == craft->focus && FarTaste::HomeService(spot.zoneId, bot->getRace(), bot->GetLevel()); };
    std::vector<Nearby> const stations = indexes.NearestWhere(ServiceKind::Station, mapId, x, y, z, 1, station, reach);
    if (stations.empty())
        return;
    situation.stationCraft.walkMinutes = WorldTravel::WalkMinutes(stations.front().distance, runSpeed);
    situation.stationCraft.safe = sick && SafeWalk(bot, indexes, *sick, indexes.services[stations.front().index]);
    std::shared_ptr<Recipes::RecipeIndex const> const recipes = CurrentRecipeIndex();
    Recipes::Recipe const* recipe = recipes ? recipes->RecipeOf(craft->spell) : nullptr;
    situation.stationCraft.worth = static_cast<float>(SkillPath::QueueWorth(*goals->path));
    situation.stationCraft.minutes =
        recipe ? static_cast<float>(craft->casts * recipe->castMs) / static_cast<float>(MINUTE * IN_MILLISECONDS)
               : 0.0f;
}

// Strength SG7 (PLAN 3.3 rule 3): the walk in minutes to the nearest auctioneer of the bot's side within the errand
// walk limit (the trip's own reach, NewRpgErrandStart AddBankMail), as the own stops' walks are read; infinite when
// none is known or a test's noauction holds. The bot's map thread, once per plan asked at a checkpoint with gear far
// behind
float AuctioneerWalkMinutes(PlayerbotAI* botAI, Player* bot)
{
    std::shared_ptr<PlannerIndexes const> const indexes = IndexesReady() ? Indexes() : nullptr;
    if (!indexes || !TestConstraints::AuctionStopsOffered(botAI->testConstraints))
        return std::numeric_limits<float>::infinity();
    float const runSpeed = bot->GetSpeed(MOVE_RUN);
    auto const keep = [bot](Service const& spawn) { return Usable(bot, spawn.factionTemplate, spawn.zoneId); };
    for (Nearby const& found :
         indexes->NearestWhere(ServiceKind::Auctioneer, bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(),
                               bot->GetPositionZ(), 1, keep, WorldTravel::ERRAND_MAX_WALK_MINUTES * MINUTE * runSpeed))
        return WorldTravel::WalkMinutes(found.distance, runSpeed);
    return std::numeric_limits<float>::infinity();
}

// NR14: the stops of the planner's errands of their own within the errand walk that trade with the bot, nearest
// first, as the errand start finds them (TrainerSpawns, its mount vendors in reach): the riding trainers, the vendors
// that sell a mount for gold; a sick bot's (`sick`, NR3) safe when its walk stays in its safe area. NQ7 (NQ.20): the
// class trainers of the bot's class with no walk cut, on every map with a trainer: the bot's map first (from where it
// stands), the bind's next (from the bind), then the others; each map's STOPS_SEEN nearest the bot may use, the job
// prices the journey (NeedBridge::PlaceOwnStops). A sick bot's only on its own map, in reach and safe as before. Only
// the lists the last plan wants (GoalPlan::trainersWanted, mountVendorsWanted; both before a bot's first plan): the job
// finds the due needs, so a plan that finds a stop due whose list was skipped asks for the next plan at once
// (GoalPlan::ownStopsSkipped), whose snapshot seeks it. A pass over the trainers or the mount offers and a ring search
// that stops at STOPS_SEEN kept spawns per list; the job's NeedBridge::PlaceOwnStops picks the due stop's walk from
// them
void FillOwnStopsSeen(Player* bot, PlannerIndexes const& indexes, Goals::GoalPlan const* lastPlan,
                      Goals::Situation& situation, Upkeep::SafeAreas const* sick)
{
    bool const trainersWanted = !lastPlan || lastPlan->trainersWanted;
    bool const vendorsWanted = !lastPlan || lastPlan->mountVendorsWanted;
    situation.trainersSkipped = !trainersWanted;
    situation.mountVendorsSkipped = !vendorsWanted;
    // NQ32 (NQ.18): wanted training (GoalPlan::trainingWanted) seeks the class trainers in reach on the bot's map, the
    // places that serve it (Situation::wantedServices); a sick bot's stops are its safe ones (none here)
    bool const trainingWanted = !sick && lastPlan && lastPlan->trainingWanted;
    if (!trainersWanted && !vendorsWanted && !trainingWanted)
        return;
    std::shared_ptr<UpkeepIndex const> const index = UpkeepIndexReady() ? CurrentUpkeepIndex() : nullptr;
    if (!index)
        return;
    constexpr std::size_t STOPS_SEEN = 16;
    float const runSpeed = bot->GetSpeed(MOVE_RUN);
    float const reach = WorldTravel::ERRAND_MAX_WALK_MINUTES * MINUTE * runSpeed;
    auto const seen = [&](ServiceKind kind, auto const& serves, std::vector<Goals::StopSeen>& out)
    {
        auto const keep = [&](Service const& spawn)
        { return serves(spawn.entry) && Usable(bot, spawn.factionTemplate, spawn.zoneId); };
        for (Nearby const& found : indexes.NearestWhere(kind, bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(),
                                                        bot->GetPositionZ(), STOPS_SEEN, keep, reach))
        {
            Service const& spawn = indexes.services[found.index];
            out.push_back({spawn.entry, WorldTravel::WalkMinutes(found.distance, runSpeed),
                           sick && SafeWalk(bot, indexes, *sick, spawn),
                           Place{spawn.mapId, spawn.x, spawn.y, spawn.z}});
        }
    };
    if (trainersWanted || trainingWanted)
    {
        std::vector<UpkeepTrainer const*> riding;
        std::vector<UpkeepTrainer const*> classTrainers;
        for (UpkeepTrainer const& trainer : index->trainers)
            if (trainer.kind == TrainerKind::Mount)
                riding.push_back(&trainer);
            else if (trainer.kind == TrainerKind::Class && trainer.requirement == bot->getClass())
                classTrainers.push_back(&trainer);
        auto const taughtBy = [](std::vector<UpkeepTrainer const*> const& trainers)
        {
            return [&trainers](uint32 entry)
            {
                return std::any_of(
                    trainers.begin(), trainers.end(), [entry](UpkeepTrainer const* trainer)
                    { return std::binary_search(trainer->entries.begin(), trainer->entries.end(), entry); });
            };
        };
        if (trainersWanted)
            seen(ServiceKind::Trainer, taughtBy(riding), situation.trainersSeen);
        auto const classTrainer = taughtBy(classTrainers);
        auto const keep = [&](Service const& spawn)
        { return classTrainer(spawn.entry) && Usable(bot, spawn.factionTemplate, spawn.zoneId); };
        uint32 const here = bot->GetMapId();
        if (trainingWanted)
            for (Nearby const& found :
                 indexes.NearestWhere(ServiceKind::Trainer, here, bot->GetPositionX(), bot->GetPositionY(),
                                      bot->GetPositionZ(), STOPS_SEEN, keep, reach))
            {
                Service const& spawn = indexes.services[found.index];
                situation.wantedServices.push_back(
                    {WorldTravel::ErrandKind::Train, {spawn.mapId, spawn.x, spawn.y, spawn.z}, spawn.entry});
            }
        std::vector<uint32> maps;
        if (trainersWanted)
            maps.push_back(here);
        if (trainersWanted && !sick)
        {
            if (bot->m_homebindMapId != here)
                maps.push_back(bot->m_homebindMapId);
            for (uint32 const map : indexes.MapsWith(ServiceKind::Trainer))
                if (map != here && map != bot->m_homebindMapId)
                    maps.push_back(map);
        }
        for (uint32 const map : maps)
        {
            bool const atBind = map != here;
            float const x = atBind ? bot->m_homebindX : bot->GetPositionX();
            float const y = atBind ? bot->m_homebindY : bot->GetPositionY();
            float const z = atBind ? bot->m_homebindZ : bot->GetPositionZ();
            for (Nearby const& found :
                 indexes.NearestWhere(ServiceKind::Trainer, map, x, y, z, STOPS_SEEN, keep, sick ? reach : 0.0f))
            {
                Service const& spawn = indexes.services[found.index];
                situation.classTrainersSeen.push_back(
                    {spawn.entry, map == here ? WorldTravel::WalkMinutes(found.distance, runSpeed) : -1.0f,
                     sick && SafeWalk(bot, indexes, *sick, spawn), Place{spawn.mapId, spawn.x, spawn.y, spawn.z}});
            }
        }
    }
    if (!vendorsWanted)
        return;
    std::vector<uint32> mountVendors;
    for (VendorOffer const& offer : index->Offers(UpkeepStock::Mount))
        if (offer.GoldOnly())
            mountVendors.push_back(offer.vendorEntry);
    std::sort(mountVendors.begin(), mountVendors.end());
    mountVendors.erase(std::unique(mountVendors.begin(), mountVendors.end()), mountVendors.end());
    if (!mountVendors.empty())
        seen(
            ServiceKind::Vendor, [&mountVendors](uint32 entry)
            { return std::binary_search(mountVendors.begin(), mountVendors.end(), entry); },
            situation.mountVendorsSeen);
}

// NQ1: a bind this near an innkeeper's spot is a bind at his inn (a bind takes 12-17 yd off the spot, NE3): the home
// is rated at the inn, so the home and its inn rate alike (no bind back at an inn whose rating its bind spot missed)
constexpr float INN_HOME_YARDS = 30.0f;

// The inns of the town the bot stands in (NQ1, plan 3.2), only once it did something there (NoteBusiness) and while the
// bind is far: the planner rates them against its home (GoalModel RateInns, AddHearth); the home is the innkeeper's
// spot within INN_HOME_YARDS of the bind, else the bind. A town the bot left forgets its business. A sick bot's
// (`sick`, NR3) inn is safe when its walk there stays in its safe area
void FillInnSeen(PlayerbotAI* botAI, Player* bot, PlannerIndexes const& indexes, Goals::Situation& situation,
                 Upkeep::SafeAreas const* sick)
{
    bool const sameMap = bot->m_homebindMapId == bot->GetMapId();
    float const yards = sameMap ? bot->GetExactDist(bot->m_homebindX, bot->m_homebindY, bot->m_homebindZ) : 0.0f;
    bool const bindFar = WorldTravel::BindIsFar(sameMap, yards);
    GoalApply::BotGoals* const goals = botAI->planner.goals.get();
    if (!goals)
        return;
    Place const here = PlaceOf(bot);
    uint32 const now = getMSTime();
    if (goals->businessHub == NO_HUB)
        return;
    uint32 const hub = HubAt(indexes, here);
    if (!Goals::BusinessHere(goals->businessHub, hub) || !bindFar)
        return;
    std::vector<Goals::InnSeen> const seen = InnsNear(bot, indexes, here, 2.0f * indexes.hubs[hub].radius, hub);
    Place const bind{bot->m_homebindMapId, bot->m_homebindX, bot->m_homebindY, bot->m_homebindZ};
    FailedAttempts::Record const& record = botAI->GetTravel().Failures();
    std::vector<FailedAttempts::Entry> const live = FailedAttempts::LiveEntries(record, now);
    situation.inns = Goals::InnInputs(seen, bind, live);
    if (!situation.inns.empty())
    {
        std::vector<Goals::InnSeen> const atHome = InnsNear(bot, indexes, bind, INN_HOME_YARDS);
        situation.homeInn = atHome.empty() ? bind : atHome.front().place;
        if (!atHome.empty())
            situation.homeCapital = atHome.front().capital;
        else if (AreaTableEntry const* area = sAreaTableStore.LookupEntry(bot->m_homebindAreaId))
            situation.homeCapital = PlayerbotBridge::Knowledge::IsOwnCapital(area->zone ? area->zone : area->ID,
                                                                             bot->GetTeamId() == TEAM_ALLIANCE);
    }
    if (sick)
        for (Goals::Inn& inn : situation.inns)
        {
            auto const it = std::find_if(seen.begin(), seen.end(),
                                         [&inn](Goals::InnSeen const& candidate) { return candidate.entry == inn.id; });
            inn.safe = it != seen.end() &&
                       SafeWalk(bot, indexes, *sick, inn.place.map, inn.place.x, inn.place.y, it->zoneId, 0);
        }
    if (!TestProbe::On(botAI->testConstraints))
        return;
    // A test bot's trace (WT63d); per seen inn (NE3, the inn list's causes B and C): usual, the refusing entry's cause,
    // the nearest live place entry's yards and cause (-1 none) and the record's entry count (full at MAX_ENTRIES)
    LOG_INFO("playerbots", "[Probe] {} inns seen {} weighed {} first {} town {} home capital {}", bot->GetName(),
             seen.size(), situation.inns.size(), situation.inns.empty() ? 0 : situation.inns.front().id, hub,
             situation.homeCapital ? 1 : 0);
    for (Goals::InnSeen const& inn : seen)
    {
        float nearest = -1.0f;
        std::string_view nearestCause = "none";
        for (FailedAttempts::Entry const& entry : live)
        {
            if (entry.key.kind != FailedAttempts::Kind::Place || entry.key.from.MapId != inn.place.map)
                continue;
            float const yards = std::sqrt((entry.key.from.X - inn.place.x) * (entry.key.from.X - inn.place.x) +
                                          (entry.key.from.Y - inn.place.y) * (entry.key.from.Y - inn.place.y) +
                                          (entry.key.from.Z - inn.place.z) * (entry.key.from.Z - inn.place.z));
            if (nearest < 0.0f || yards < nearest)
            {
                nearest = yards;
                nearestCause = entry.cause;
            }
        }
        FailedAttempts::Entry const* refusal = Goals::InnRefusal(live, inn.place);
        LOG_INFO("playerbots", "[Probe] {} inn {} usual {} refused {} nearest {:.1f} {} record {}", bot->GetName(),
                 inn.entry, Goals::UsualInn(bind, inn.place) ? 1 : 0, refusal ? refusal->cause : "none", nearest,
                 nearestCause, record.count);
    }
}
}  // namespace

// Questing-3 QT3b (design 3): the zones the bot has seen, sorted, for its far places' pick and taste: the zone of each
// area whose explore bit it holds (PLAYER_EXPLORED_ZONES_1 on, AreaTableEntry::exploreFlag; an area that is a zone
// counts itself). The bits' zones are read from the area table once (thread-safe static init, the table immutable)
std::vector<uint32> SeenZones(Player* bot)
{
    constexpr uint32 BITS = 32;
    static std::vector<uint32> const zoneOfBit = []
    {
        std::vector<uint32> zones(PLAYER_EXPLORED_ZONES_SIZE * BITS, 0);
        for (uint32 id = 0; id < sAreaTableStore.GetNumRows(); ++id)
            if (AreaTableEntry const* area = sAreaTableStore.LookupEntry(id))
                if (area->exploreFlag < zones.size())
                    zones[area->exploreFlag] = area->zone ? area->zone : area->ID;
        return zones;
    }();
    std::vector<uint32> seen;
    for (uint32 word = 0; word < PLAYER_EXPLORED_ZONES_SIZE; ++word)
        for (uint32 bits = bot->GetUInt32Value(PLAYER_EXPLORED_ZONES_1 + word); bits; bits &= bits - 1)
            if (uint32 const zone = zoneOfBit[word * BITS + static_cast<uint32>(std::countr_zero(bits))])
                seen.push_back(zone);
    std::sort(seen.begin(), seen.end());
    seen.erase(std::unique(seen.begin(), seen.end()), seen.end());
    return seen;
}

// Outdoor-pvp-objectives WOP14: the outdoor PvP areas of the bot's map with what the bot knows of them; none while
// world PvP is off, and none for a bot that raises no flag. Another map is no pastime's trip (a quest's way there is
// the quest route's). O(areas), and O(group) once
std::vector<Goals::ObjectiveCandidate> ObjectivesOf(PlayerbotAI* botAI, Player* bot)
{
    std::vector<Goals::ObjectiveCandidate> candidates;
    if (!sPlayerbotAIConfig.WorldPvp.Enable || !botAI->IsPersistentBot())
        return candidates;
    uint8 const side = bot->GetTeamId() == TEAM_HORDE ? Objectives::SIDE_HORDE : Objectives::SIDE_ALLIANCE;
    uint32 const now = getMSTime();
    auto const minutesAgo = [now](uint32 since) -> std::optional<float>
    {
        if (!since)
            return std::nullopt;
        return static_cast<float>(getMSTimeDiff(since, now)) / (MINUTE * IN_MILLISECONDS);
    };
    bool const grouped = NewRpgOutdoorPvpAction::WithUnflaggedPerson(bot);
    auto const* const visit = std::get_if<NewRpgInfo::OutdoorPvP>(&botAI->rpgInfo.data);
    for (Objectives::AreaRow const& row : Objectives::AREAS)
    {
        if (row.map != bot->GetMapId())
            continue;
        Goals::ObjectiveCandidate candidate;
        candidate.area = row.area;
        candidate.place = {row.map, row.depots[side].x, row.depots[side].y, row.depots[side].z};
        float nearest = std::numeric_limits<float>::max();
        for (Objectives::Point const& point : row.points)
            if (float const yards = bot->GetExactDist2d(point.x, point.y); yards < nearest)
            {
                nearest = yards;
                candidate.place = {row.map, point.FootX(), point.FootY(), point.FootZ()};
            }
        candidate.walkMinutes = std::numeric_limits<float>::quiet_NaN();
        candidate.crowding = Objectives::Crowding(row, side, visit && visit->area == row.area);
        Objectives::WishFacts& facts = candidate.facts;
        facts.usable = ObjectiveCatalog::Usable(row.area);
        facts.open = ContentLocks::Open(row.map, row.zone);
        facts.fit = bot->IsAlive() && !bot->HasAura(Upkeep::SPELL_RESURRECTION_SICKNESS);
        facts.grouped = grouped;
        facts.known = ObjectiveBoard::See(botAI, row.area);
        Objectives::AreaMemory const& memory = botAI->objectiveMemory.Of(row.area);
        facts.knownMinutesAgo = static_cast<uint32>(minutesAgo(memory.seenMs).value_or(0.0f));
        facts.leftMinutesAgo = minutesAgo(memory.leftMs);
        facts.failedMinutesAgo = minutesAgo(memory.failedMs);
        facts.askedMinutesAgo = minutesAgo(memory.askedMs);
        facts.side = side;
        ObjectiveQuests::Errand const errand =
            ObjectiveQuests::Of(botAI, row, Objectives::Fresh(facts) ? facts.known : std::nullopt);
        facts.questWorth = errand.worth;
        if (facts.usable && bot->GetLevel() >= row.minLevel)
            facts.currencyMinutes = ObjectiveTokens::MinutesOf(botAI, row, errand.quests);
        if (Objectives::NeedsParty(row, facts))
            candidate.place = {row.map, row.camps[side].x, row.camps[side].y, row.camps[side].z};
        if (errand.giver)  // a quest not taken yet: the visit's first way
            candidate.place = {errand.giver->mapId, errand.giver->x, errand.giver->y, errand.giver->z};
        candidates.push_back(std::move(candidate));
    }
    return candidates;
}

namespace
{
// `questing`: the bot's snapshot is a questing group's member's (Situation::servicePlaces is filled, WS18g)
Goals::Situation SituationOf(PlayerbotAI* botAI, Player* bot, bool questing = false)
{
    Goals::Situation situation;
    // Questing-3 QT3b: the far route is the way on once the nodes' zones are published (index and node targets: the
    // job sets Situation::routeMoves from its data); its pick reads the zones the bot has seen
    situation.seenZones = SeenZones(bot);
    // Class quests (upkeep WU20a): a governed bot's (one that keeps its possessions) facts for the unlock bonus; the
    // job adds the trainer's spells
    situation.questsHeld = !TestConstraints::QuestChoicesAllowed(botAI->testConstraints);  // a test's noquest
    situation.fightsHeld = !TestConstraints::StartsFights(botAI->testConstraints);         // a test's nofight
    situation.questingOnly = sPlayerbotAIConfig.Lone.TestQuestingOnly;  // the questing test's setting (WQ37)
    situation.governed = botAI->KeepsPossessions();
    // Assembly's offers (groups and guilds WS12c): the ones not answered yet, with the candidate's own facts for its
    // check (Goals::OfferRefusal); a test's joins takes every one it may take
    situation.offers =
        OffersOf(botAI->planner, bot, botAI->testConstraints, botAI->testCrew.load(std::memory_order_relaxed));
    situation.dungeons = DungeonsOf(bot, botAI->testConstraints);  // dungeons WD5e: the asker's candidates
    {
        PerfMonitorOperation* pmo = sPerfMonitor.start(PERF_MON_TOTAL, "planner objectives");
        situation.objectives = ObjectivesOf(botAI, bot);
        if (pmo)
            pmo->finish();
    }
    situation.dead = !bot->IsAlive();
    situation.joinsForced = TestConstraints::JoinsForced(botAI->testConstraints);
    situation.noDraw = TestConstraints::DrawHeld(botAI->testConstraints);
    situation.noZoneDraw = TestConstraints::ZoneDrawHeld(botAI->testConstraints);
    situation.nearSpent = TestConstraints::NearSpent(botAI->testConstraints);
    if (!situation.offers.empty() || !situation.dungeons.empty())
        situation.specRoles = SpecRoles(bot);
    // Groups and guilds WS3b: the job copies the route's elite offers (Goals::CopyEliteOffers) but not the quests
    // assembly's memory refuses the bot (WS20b, WS.80: one memory, its published blocks, Goals::EliteAskedOf); the
    // expected wait for the members they lack; the band's gap, the join rule's
    {
        uint32 const now = static_cast<uint32>(GameTime::GetGameTime().count());
        if (std::shared_ptr<AssemblyMgr::Inbox const> const inbox = AssemblyMgr::Instance().CurrentInbox())
            situation.eliteAsked = Goals::EliteAskedOf(inbox->EliteBlocksOf(bot->GetGUID().GetCounter()), now);
        situation.eliteLive = true;
        situation.eliteFillMinutes = static_cast<float>(QuestGroupConfigStorage().EliteFillSeconds) / MINUTE;
        situation.eliteGap = static_cast<uint8>(std::min<uint32>(QuestGroupConfigStorage().LevelGap, UINT8_MAX));
    }
    if (situation.governed)
        situation.knownClassQuestSpells = ClassQuestCompletion::KnownSpells(bot);
    // WQ34: as the log's accept reads it (a failed hand-in too): a held given-up quest gives no need
    situation.givenUpQuests = QuestLog::Read(QuestFailRecord::RowsOf(bot->GetGUID().GetCounter())).givenUp;
    if (std::shared_ptr<PlannerIndexes const> const indexes = IndexesReady() ? Indexes() : nullptr)
    {
        // NR3 (NR.4): a sick bot's safe areas where it stands
        std::optional<Upkeep::SafeAreas> sick;
        if (bot->HasAura(Upkeep::SPELL_RESURRECTION_SICKNESS))
        {
            sick = SafeAreasHere(bot, *indexes);
            // Questing-3 QT8: the route's test of a giver or ender, on the job with the facts copied (SafeWalk's)
            situation.sickSafePlace = [indexes, here = *sick, facts = SafeFactsOf(bot)](
                                          uint32_t mapId, float x, float y, uint32_t zoneId, uint32_t areaId)
            { return SafeWalk(facts, *indexes, here, mapId, x, y, zoneId, areaId); };
        }
        FillErrandSeen(botAI, bot, *indexes, situation, sick ? &*sick : nullptr, questing);
        GoalApply::BotGoals const* const goals = botAI->planner.goals.get();
        FillOwnStopsSeen(bot, *indexes, goals ? goals->plan.get() : nullptr, situation, sick ? &*sick : nullptr);
        // WS18g: its class trainers on its map within the errand walk and its riding trainers in reach, as services
        if (questing && !sick)
        {
            auto const serve = [&situation](WorldTravel::ErrandKind kind, Goals::StopSeen const& seen) {
                situation.servicePlaces.push_back(
                    {kind, {seen.place.map, seen.place.x, seen.place.y, seen.place.z}, seen.entry});
            };
            for (Goals::StopSeen const& seen : situation.classTrainersSeen)
                if (seen.walkMinutes >= 0.0f && seen.walkMinutes <= WorldTravel::ERRAND_MAX_WALK_MINUTES)
                    serve(WorldTravel::ErrandKind::Train, seen);
            for (Goals::StopSeen const& seen : situation.trainersSeen)
                serve(WorldTravel::ErrandKind::Ride, seen);
        }
        FillInnSeen(botAI, bot, *indexes, situation, sick ? &*sick : nullptr);
    }
    return situation;
}
}  // namespace

Goals::Situation LiveSituation(PlayerbotAI* botAI, Player* bot) { return SituationOf(botAI, bot); }

GoalsInputs GoalsInputsOf(PlayerbotAI* botAI, Player* bot, uint32 stateVersion, uint32 now)
{
    GoalApply::BotGoals& goals = GoalsOf(botAI, bot);
    GoalsInputs inputs;
    inputs.snapshot = TimedSnapshot(bot, stateVersion, goals);
    // A test keeping the hearth off: no hearth or inn goal either (GoalModel AddHearth)
    if (!TestConstraints::HearthAllowed(botAI->testConstraints))
        inputs.snapshot.hasHearthstone = false;
    GoalApply::Active const& current = goals.slot.Query();
    inputs.snapshot.currentGoal = {static_cast<uint32>(current.kind), current.target, current.startedMs};
    // The needs rates read the bot's slot measure here; the job computes the needs list from them (upkeep WU16)
    // Item use's answer is a map-thread cache: the path's share of it is copied into the job here (WR11)
    {
        RowTimer const situationTimer("planner situation");  // logic cost LG4: the situation's own share of a submit
        inputs.situation =
            SituationOf(botAI, bot,
                        inputs.snapshot.purpose && (inputs.snapshot.purposeKind == Goals::PURPOSE_KIND_QUESTING ||
                                                    inputs.snapshot.purposeKind == Goals::PURPOSE_KIND_COMPANY));
    }
    // Groups-2 GR26b (GR.19): a bot on a trip of its own to another continent takes no request of a questing group here
    for (Goals::JoinOffer& offer : inputs.situation.offers)
        offer.apart = offer.kind == Goals::PURPOSE_KIND_ELITE &&
                      QuestGroupRules::Apart(QuestGroupRules::OwnTripMap(current), offer.place.map);
    // Groups-2 GR16 (GR.9): a company member's own need whose wish is going passes the company gate (LeftToCompany)
    if (Group const* group = bot->GetGroup();
        group && inputs.snapshot.purpose && inputs.snapshot.purposeKind == Goals::PURPOSE_KIND_COMPANY)
        if (CompanyWishes::Errand going =
                CompanyWishes::Board::Instance().Going(bot->GetGUID().GetRawValue(), group->GetGUID().GetCounter());
            going.kind)
            inputs.situation.wishGoing = {static_cast<Goals::GoalKind>(going.kind), std::move(going.reason)};
    // planner-4 PW1: the job offers the stone home
    inputs.situation.bound = GoalApply::AtBound(goals, NoOptionBoundOf(botAI->testConstraints));
    // The nodes the bot's failed orders keep it from (questing-3 QT25): its route leaves them out by their cause; and
    // its danger entries (groups-guilds WS16d-1), those a level-up or the block time cleared gone first
    LapseDanger(bot, goals, now);
    inputs.situation.remembered = GoalApply::RememberedNodes(goals, LogNow(bot), now, BlockMs());
    ShutLeftAreas(inputs.snapshot.leftAreas, inputs.situation.remembered);
    // Questing-4 QU36: the quests set aside, less those a level, a credit or the log's change brought back
    inputs.situation.setAsideQuests = QuestAside::Returns(
        goals.aside, bot->GetLevel(),
        [bot](uint32 quest) -> std::optional<uint32>
        {
            if (!InLog(bot, quest))
                return std::nullopt;
            return NewRpgInternal::QuestProgress(bot, quest);
        },
        GameTime::GetGameTime().count() * 1000ULL);
    // Planner PT5 and planner-3 PV6: the quests whose ender was away or whose targets are dead, held out of the route
    // until the respawn time (game time, ms)
    std::vector<uint32> const awayHeld = QuestAway::Held(goals.away, GameTime::GetGameTime().count() * 1000ULL,
                                                         [bot](uint32 quest) { return InLog(bot, quest); });
    std::vector<uint32> const spawnHeld =
        QuestAside::Held(goals.aside, GameTime::GetGameTime().count() * 1000ULL,
                         [bot](uint32 quest) { return NewRpgInternal::QuestProgress(bot, quest); });
    inputs.situation.awayQuests.clear();
    std::set_union(awayHeld.begin(), awayHeld.end(), spawnHeld.begin(), spawnHeld.end(),
                   std::back_inserter(inputs.situation.awayQuests));
    // The stop the bot is walking to (questing-3 QT37, QT.25): the running order, while its executor has not arrived
    // and is not working; within the tie's margin the route goes on with it
    GoalApply::OrderWalk walk;
    if (goals.route.running)
    {
        std::optional<bool> const arrived = NewRpgInternal::OrderArrived(botAI, *goals.route.running);
        walk.runs = arrived.has_value();
        walk.arrived = arrived.value_or(false);
        walk.working = walk.runs && NewRpgInternal::OrderWorking(botAI, *goals.route.running);
    }
    inputs.situation.underWay = GoalApply::UnderWayOf(goals, walk);
    // Strength (SG6): asked at a checkpoint only, with the bot's memory; the job reads the parts and prices. SG7: the
    // checkpoint's own flag (a plan asked before it leaves it set), and with gear far behind the auctioneer's walk
    inputs.situation.strengthAsked = goals.strengthDue;
    inputs.situation.strength.memory = goals.strength;
    if (goals.strengthDue &&
        Strength::LevelOf(Strength::Part::Gear, inputs.snapshot.strength) == Strength::PartLevel::FarBehind)
        inputs.situation.strength.gearWayMinutes = AuctioneerWalkMinutes(botAI, bot);
    // Dungeons-2 WE9: gear's dungeon figure is the job's (Goals::FillStrengthDungeon): its walks are the job's search
    // Profession coverage WPC29 (WPC.22): the checkpoint's own session flag, the quest orders since the last session
    // and the session under way, which every plan keeps marked
    inputs.situation.sessionAsked = goals.sessionDue;
    inputs.situation.session.ordersSinceSession = GoalApply::OrdersSinceSession(goals);
    inputs.situation.sessionGoal = GoalApply::SessionGoalOf(goals);
    inputs.situation.fieldOrderNode = GoalApply::FieldOrderNode(goals);
    inputs.rates = BotNeedRates(botAI, inputs.snapshot);
    inputs.pathInputs = PathInputsOf(botAI);
    return inputs;
}

static_assert(NO_HUB == std::numeric_limits<std::uint32_t>::max(), "InnsNear's default onlyHub is NO_HUB");

std::vector<Goals::InnSeen> InnsNear(Player* bot, PlannerIndexes const& indexes, Place const& at, float maxYards,
                                     std::uint32_t onlyHub)
{
    std::vector<Goals::InnSeen> inns;
    uint32 const level = bot->GetLevel();
    bool const alliance = bot->GetTeamId() == TEAM_ALLIANCE;
    for (Nearby const& found : indexes.NearestAll(ServiceKind::Innkeeper, at.map, at.x, at.y, at.z, maxYards))
    {
        Service const& innkeeper = indexes.services[found.index];
        if ((onlyHub != NO_HUB && innkeeper.hub != onlyHub) ||
            !Usable(bot, innkeeper.factionTemplate, innkeeper.zoneId))
            continue;
        // His own place: the bind trip walks to him and stands where its way brings it (NQ34, questing 4 QU.16)
        Place const spot{innkeeper.mapId, innkeeper.x, innkeeper.y, innkeeper.z};
        ZoneRecord const* zone = indexes.FindZone(innkeeper.zoneId);
        float const dx = spot.x - at.x;
        float const dy = spot.y - at.y;
        float const dz = spot.z - at.z;
        inns.push_back({innkeeper.entry, spot, std::sqrt(dx * dx + dy * dy + dz * dz),
                        zone && StartingHistory::BracketFits(level, {zone->low, zone->high}), innkeeper.zoneId,
                        PlayerbotBridge::Knowledge::IsOwnCapital(innkeeper.zoneId, alliance)});
    }
    return inns;
}

GearWear ReadGearWear(Player* bot)
{
    uint64 durability = 0;
    uint64 maxDurability = 0;
    uint64 lowest = PERCENT;
    uint32 broken = 0;
    for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
        if (Item const* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
        {
            uint32 const current = item->GetUInt32Value(ITEM_FIELD_DURABILITY);
            uint32 const most = item->GetUInt32Value(ITEM_FIELD_MAXDURABILITY);
            durability += current;
            maxDurability += most;
            if (!most)
                continue;  // never wears
            lowest = std::min<uint64>(lowest, static_cast<uint64>(current) * PERCENT / most);
            if (!current)
                ++broken;
        }
    GearWear wear;
    wear.durabilityPercent =
        static_cast<uint8>(maxDurability ? std::min<uint64>(durability * PERCENT / maxDurability, PERCENT) : PERCENT);
    wear.lowestPercent = static_cast<uint8>(lowest);
    wear.broken = static_cast<uint8>(broken);
    return wear;
}

// The items DurabilityRepairAll repairs: equipped, the backpack, the bags themselves and the items in them
RepairPrice PriceRepair(Player* bot)
{
    RepairPrice price;
    for (uint8 slot = EQUIPMENT_SLOT_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
        AddRepair(price, bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot));
    for (uint8 bagSlot = INVENTORY_SLOT_BAG_START; bagSlot < INVENTORY_SLOT_BAG_END; ++bagSlot)
        if (Bag const* bag = bot->GetBagByPos(bagSlot))
            for (uint32 slot = 0; slot < bag->GetBagSize(); ++slot)
                AddRepair(price, bag->GetItemByPos(static_cast<uint8>(slot)));
    return price;
}

// The game's answer (questing WQ41a, decision WQ.47): the planner reads it at any distance, on every map. The filter
// before the ask only saves work: the core refuses a quest of the other side or below its minimum level itself, and
// a quest at or below GetGrayLevel is grey to Take::IsGrey too (one line since WQ34). A quest whose availability reads
// the world's events or states is not asked (QuestRecord::worldState, CONTRACT C3); the index walks in id order, so the
// answer is sorted. questing-4 QU5: the record's race mask is not the core's own where the index narrowed a class
// quest version to its home's races, so that test (QuestRecord::AllowsRaces, as the accept's) decides; it covers the
// side
void FillTakeable(Player* bot, Snapshot& snapshot)
{
    if (PlannerPool::IsWorkerThread())
        LOG_ERROR("playerbots", "Thread check: planner take set built on a worker");
    RowTimer const timer("planner take set");
    snapshot.takeable.clear();
    std::shared_ptr<QuestIndex const> const quests = QuestsReady() ? Quests() : nullptr;
    if (!quests)
        return;
    std::uint8_t const level = bot->GetLevel();
    std::int32_t const grey = Acore::XP::GetGrayLevel(level);
    std::uint32_t const races = bot->getRaceMask();
    for (QuestRecord const& record : quests->quests)
    {
        if (record.minLevel > level || record.worldState || !record.AllowsRaces(races))
            continue;
        if (record.level > 0 && record.level <= grey)
            continue;
        if (Quest const* quest = sObjectMgr->GetQuestTemplate(record.id); quest && bot->CanTakeQuest(quest, false))
            snapshot.takeable.push_back(record.id);
    }
}

// questing-2 QS5 (d), strength SG9 (SG.5): the lag a reward item closes on its slot (Strength::ClosedLag, in tenths of
// a weighted level; the slot is the gear worth reader's, the item's level its template's, an heirloom's the reference),
// read for the reward items of the log's quests and the takeable ones (a red or grey quest is worth nothing); per
// quest its best item, fixed or chosen, as the reward choice takes one. An item the bot may wear once it has the level
// counts: the quest is done later. questing-4 QU12: also the best item further down each one's chain
// (Take::ChainUpgrade). The worn gear is read once per fill, and each quest's items once
void FillUpgrades(Player* bot, Snapshot& snapshot)
{
    if (PlannerPool::IsWorkerThread())
        LOG_ERROR("playerbots", "Thread check: planner upgrades read on a worker");
    RowTimer const timer("planner upgrades");
    snapshot.upgrades.clear();
    snapshot.chainUpgrades.clear();
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    std::shared_ptr<QuestIndex const> const quests = QuestsReady() ? Quests() : nullptr;
    if (!botAI || !quests)
        return;
    std::vector<std::uint32_t> asked = snapshot.takeable;
    for (QuestSlot const& slot : snapshot.quests)
        if (slot.quest)
            asked.push_back(slot.quest);
    std::sort(asked.begin(), asked.end());
    asked.erase(std::unique(asked.begin(), asked.end()), asked.end());
    std::optional<GearWorth::InputReader> reader;  // set up at the first item with an equipment slot
    Strength::GearReading const worn = Strength::ReadGear(bot);
    std::vector<std::pair<std::uint32_t, std::uint32_t>>
        scored;  // (quest, the lag its best item closes, in tenths): chains share quests
    auto const lagOf = [&](QuestRecord const& record) -> std::uint32_t
    {
        for (auto const& [id, tenths] : scored)
            if (id == record.id)
                return tenths;
        Quest const* quest = sObjectMgr->GetQuestTemplate(record.id);
        if (!quest)
            return 0;
        std::uint32_t best = 0;
        auto const read = [&](uint32 item)
        {
            ItemTemplate const* proto = item ? sObjectMgr->GetItemTemplate(item) : nullptr;
            if (!proto || proto->InventoryType == INVTYPE_NON_EQUIP)
                return;
            InventoryResult const use = bot->CanUseItem(proto);
            if (use != EQUIP_ERR_OK && use != EQUIP_ERR_CANT_EQUIP_LEVEL_I)
                return;
            if (!reader)
                reader.emplace(botAI);
            if (std::optional<GearWorth::LiveInput> const input = reader->Read(proto, 0))
            {
                std::uint32_t const itemLevel =
                    proto->ScalingStatDistribution ? Strength::ReferenceItemLevel(worn.gear.level) : proto->ItemLevel;
                float const closed = Strength::ClosedLag(worn.gear, input->slot, itemLevel);
                best = std::max(best, static_cast<std::uint32_t>(std::lround(closed * Take::LAG_UNITS)));
            }
        };
        for (uint32 const item : quest->RewardItemId)
            read(item);
        for (uint32 const item : quest->RewardChoiceItemId)
            read(item);
        scored.emplace_back(record.id, best);
        return best;
    };
    for (std::uint32_t const id : asked)
    {
        QuestRecord const* record = quests->Find(id);
        if (!record || !(Take::ColourShare(Take::ColourOf(*record, snapshot.level)) > 0.0f))
            continue;
        if (std::uint32_t const tenths = lagOf(*record))
            snapshot.upgrades.emplace_back(id, tenths);
        if (std::uint32_t const tenths =
                Take::ChainUpgrade(*quests, *record, snapshot.level, snapshot.race, snapshot.cls, lagOf))
            snapshot.chainUpgrades.emplace_back(id, tenths);
    }
}

namespace
{
// What the game's answer depends on, as the plan text names it (WQ41a): the level, the log (its quests and their
// states), the rewarded quests, the skills (every skill a quest asks for is a snapshot skill) and the standings, and
// the index it walks. The full pass costs more than the snapshot's other gathers together (lab13, run
// scenario-1795758758745: 628 of 839 us per snapshot), so it runs only when this key changed. What else the game
// reads (items, auras, the bot's zone or area, spells, achievements, the daily and weekly resets) waits for the next
// change, at most TAKE_ANSWER_MS (WQ41b: every answer has an exit), or an order's end at a giver (AskTakesAgain); the
// accept at the giver stays the authority
constexpr uint32 TAKE_ANSWER_MS = 5 * MINUTE * IN_MILLISECONDS;

std::uint64_t TakeKey(Player* bot, Snapshot const& snapshot, QuestIndex const* quests)
{
    std::uint64_t key = 14695981039346656037ull;  // FNV-1a over 64-bit words
    auto const mix = [&key](std::uint64_t value)
    {
        key ^= value;
        key *= 1099511628211ull;
    };
    mix(reinterpret_cast<std::uintptr_t>(quests));
    mix(snapshot.level);
    for (QuestSlot const& slot : snapshot.quests)
        mix((static_cast<std::uint64_t>(slot.quest) << 32) | slot.state);
    mix(snapshot.rewardedQuests.size());
    for (std::uint32_t const quest : snapshot.rewardedQuests)
        mix(quest);
    for (Skill const& skill : snapshot.skills)
        mix((static_cast<std::uint64_t>(skill.id) << 16) | skill.value);
    for (auto const& [listId, faction] : bot->GetReputationMgr().GetStateList())
        mix((static_cast<std::uint64_t>(faction.ID) << 32) | static_cast<std::uint32_t>(faction.Standing));
    return key;
}

void AnswerTakes(Player* bot, Snapshot& snapshot, GoalApply::BotGoals& goals)
{
    std::shared_ptr<QuestIndex const> const quests = QuestsReady() ? Quests() : nullptr;
    std::uint64_t key = 0;
    {
        RowTimer const timer("planner take key");
        key = TakeKey(bot, snapshot, quests.get());
    }
    uint32 const nowMs = getMSTime();
    if (key == goals.takeKey && getMSTimeDiff(goals.takeMs, nowMs) < TAKE_ANSWER_MS)
    {
        snapshot.takeable = goals.takeable;
        return;
    }
    FillTakeable(bot, snapshot);
    goals.takeKey = key;
    goals.takeMs = nowMs;
    goals.takeable = snapshot.takeable;
}

// What the reward upgrades depend on: the level, the worn items, the quests asked (the log's and the takeable). The
// earn rate and the proficiencies wait for the next change, at most TAKE_ANSWER_MS
std::uint64_t UpgradeKey(Player* bot, Snapshot const& snapshot)
{
    std::uint64_t key = 14695981039346656037ull;  // FNV-1a over 64-bit words
    auto const mix = [&key](std::uint64_t value)
    {
        key ^= value;
        key *= 1099511628211ull;
    };
    mix(snapshot.level);
    for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
    {
        Item const* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
        mix(item ? (static_cast<std::uint64_t>(item->GetEntry()) << 32) |
                       static_cast<std::uint32_t>(item->GetInt32Value(ITEM_FIELD_RANDOM_PROPERTIES_ID))
                 : 0);
    }
    for (QuestSlot const& slot : snapshot.quests)
        mix(slot.quest);
    mix(snapshot.takeable.size());
    for (std::uint32_t const quest : snapshot.takeable)
        mix(quest);
    return key;
}

void AnswerUpgrades(Player* bot, Snapshot& snapshot, GoalApply::BotGoals& goals)
{
    std::uint64_t const key = UpgradeKey(bot, snapshot);
    uint32 const nowMs = getMSTime();
    if (key == goals.upgradeKey && getMSTimeDiff(goals.upgradeMs, nowMs) < TAKE_ANSWER_MS)
    {
        snapshot.upgrades = goals.upgrades;
        snapshot.chainUpgrades = goals.chainUpgrades;
        return;
    }
    FillUpgrades(bot, snapshot);
    goals.upgradeKey = key;
    goals.upgradeMs = nowMs;
    goals.upgrades = snapshot.upgrades;
    goals.chainUpgrades = snapshot.chainUpgrades;
}
}  // namespace

void AskTakesAgain(PlayerbotAI* botAI)
{
    if (botAI && botAI->planner.goals)
        botAI->planner.goals->takeKey = 0;
}

Snapshot FillSnapshot(Player* bot, std::uint32_t stateVersion)
{
    if (PlannerPool::IsWorkerThread())
        LOG_ERROR("playerbots", "Thread check: planner snapshot built on a worker");

    Snapshot snapshot;
    snapshot.bot = bot->GetGUID().GetRawValue();
    snapshot.stateVersion = stateVersion;
    snapshot.takenMs = getMSTime();
    snapshot.level = bot->GetLevel();
    snapshot.race = bot->getRace(true);
    snapshot.cls = bot->getClass();
    snapshot.team = bot->GetTeamId() == TEAM_HORDE ? 1 : 0;
    snapshot.xp = bot->GetUInt32Value(PLAYER_XP);
    snapshot.position = PlaceOf(bot);
    snapshot.zone = bot->GetZoneId();
    snapshot.area = bot->GetAreaId();
    snapshot.money = bot->GetMoney();
    FillBags(bot, snapshot);
    FillBankMail(bot, snapshot);
    for (std::uint16_t const skill : SNAPSHOT_SKILLS)
        if (uint16 const value = bot->GetPureSkillValue(skill))
            snapshot.skills.push_back(
                {static_cast<uint16>(skill), value, static_cast<uint16>(bot->GetPureMaxSkillValue(skill))});
    FillGatherSight(bot, snapshot);
    FillLeftAreas(bot, snapshot);
    FillQuests(bot, snapshot);
    snapshot.hasHearthstone = bot->HasItemCount(StartingHistory::ITEM_HEARTHSTONE, 1);
    snapshot.hearth = {bot->m_homebindMapId, bot->m_homebindX, bot->m_homebindY, bot->m_homebindZ};
    snapshot.hearthCooldownMs = bot->GetSpellHistory()->GetRemainingCooldown(SPELL_HEARTHSTONE);
    for (uint32 node = 1; node <= TAXI_WORDS * 32; ++node)
        if (bot->m_taxi.IsTaximaskNodeKnown(node))
            snapshot.taxiMask[(node - 1) / 32] |= 1u << ((node - 1) % 32);
    snapshot.traits = BotTraitMgr::instance().Find(bot->GetGUID().GetCounter());
    snapshot.runSpeed = bot->GetSpeed(MOVE_RUN);
    snapshot.mounted = bot->IsMounted();
    // Resurrection sickness: the planner ranks Rest first until it ends (upkeep WU16), or once recover has handed the
    // bot over a goal its sick gate passes (NR3). The rest is at a clear point: the bot's own, else the one recover
    // walks it to (FindSafePoint around the bot within RISE_YARDS, as ReviveFromCorpseAction asks it)
    if (Aura const* sickness = bot->GetAura(Upkeep::SPELL_RESURRECTION_SICKNESS))
    {
        snapshot.sickMs = static_cast<std::uint32_t>(std::max<int32>(sickness->GetDuration(), 0));
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
        snapshot.sickErrandOpen = botAI && WorldTravel::SickErrandOpen(botAI);
        if (botAI && !snapshot.sickErrandOpen && !Awareness::JudgePoint(botAI, *bot).clear)
        {
            AwarenessRules::SafePoint const safe = Awareness::FindSafePoint(botAI, *bot, AwarenessRules::RISE_YARDS);
            if (safe.found && safe.clear)
                snapshot.sickRest = Place{bot->GetMapId(), safe.x, safe.y, safe.z};
        }
    }
    if (Group const* group = bot->GetGroup())
    {
        snapshot.groupSize = static_cast<uint8>(group->GetMembersCount());
    }
    // Groups and guilds WS3a: the fight strength's inputs, on the bot's thread
    if (PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot))
        snapshot.worthHundredths = Awareness::WorthHundredths(botAI);
    snapshot.healthPct = static_cast<uint8>(std::clamp(std::lround(bot->GetHealthPct()), 0L, 100L));
    if (std::optional<GroupPurposeMgr::ViewEntry> const purpose = GroupPurposeMgr::Instance().PurposeOf(bot))
    {
        snapshot.purpose = true;
        snapshot.purposeKind = static_cast<uint8>(purpose->kind);
        // A dungeon party waiting to set out still meets (dungeons WD5f), and a set-out party's member goes in
        // (WD6a): the model's Join sees both as gathering, the way in at the dungeon's entrance; a finder row's member
        // (WD6c) stays at the meeting place, where the finder's teleport takes it
        bool const goesIn = GroupPurposeMgr::GoesIn(*purpose, bot);
        snapshot.purposeState = goesIn || GroupPurposeRules::StillMeeting(purpose->kind, purpose->state, purpose->step)
                                    ? static_cast<uint8>(GroupPurposeRules::State::Gathering)
                                    : static_cast<uint8>(purpose->state);
        snapshot.purposeAsked = purpose->asker == bot->GetGUID().GetCounter();
        snapshot.purposeAsker = purpose->asker;
        snapshot.purposeTarget = purpose->target;
        snapshot.purposePlace = Place{purpose->map, purpose->x, purpose->y, purpose->z};
        std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = goesIn ? DungeonCatalog::Current() : nullptr;
        DungeonCatalog::Team const team =
            bot->GetTeamId() == TEAM_HORDE ? DungeonCatalog::Team::Horde : DungeonCatalog::Team::Alliance;
        if (DungeonCatalog::Entry const* entry = catalogue ? catalogue->Find(purpose->target) : nullptr;
            entry && entry->ReachOf(team) != DungeonCatalog::Reach::Finder)
            snapshot.purposePlace = Place{entry->outsideMapId, entry->x, entry->y, entry->z};
        if (snapshot.purposeAsked && purpose->state == GroupPurposeRules::State::Assembling &&
            purpose->step == static_cast<uint8>(AssemblyRules::Step::City))
            for (WorldLocation const& spot : sTravelMgr.CapitalSpots(bot->GetTeamId()))
                snapshot.cities.push_back(
                    Place{spot.GetMapId(), spot.GetPositionX(), spot.GetPositionY(), spot.GetPositionZ()});
    }
    FillUpkeep(bot, snapshot);
    // Strength SG3: the gear part of the bot's lag (19 slots); training and riding come from the needs list
    Strength::GearReading const gear = Strength::ReadGear(bot);
    snapshot.strength.level = snapshot.level;
    snapshot.strength.gearLag = gear.lag.lag;
    snapshot.strengthSlots = static_cast<std::uint8_t>(gear.lag.slotsCounted);
    // The route search's view as a trip asks it (NewRpgTravelAction::RequestRoute): transports on, the hearthstone
    // while it is held, a test's constraints. The trip's freeride is a request field, not priced here (WN1a)
    snapshot.route = TravelRoute::FillSnapshot(bot, 0);
    snapshot.route.allowTransport = true;
    if (PlayerbotAI const* botAI = GET_PLAYERBOT_AI(bot))
    {
        if (!TestConstraints::HearthAllowed(botAI->testConstraints))
        {
            snapshot.route.hasHearthstone = false;
            snapshot.route.teleports.clear();
        }
        if (!TestConstraints::TaxiAllowed(botAI->testConstraints))
            snapshot.route.knownTaxi.fill(0);
        if (!TestConstraints::OwnFlyingAllowed(botAI->testConstraints))
            snapshot.route.flyOutland = snapshot.route.flyNorthrend = false;
    }
    return snapshot;
}
}  // namespace Planner
