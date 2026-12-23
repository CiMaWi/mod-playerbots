/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PlannerService.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <utility>

#include "AiObjectContext.h"
#include "AssemblyConfig.h"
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
#include "Chat.h"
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
#include "EliteQuestRules.h"
#include "EventLog.h"
#include "FarTaste.h"
#include "Formulas.h"
#include "FriendMgr.h"
#include "FriendsConfig.h"
#include "GameTime.h"
#include "GatherLive.h"
#include "GatherRules.h"
#include "GearWorthInput.h"
#include "GoalInterface.h"
#include "GoalModelLog.h"
#include "GoalsJobInputs.h"
#include "Group.h"
#include "GroupPurposeMgr.h"
#include "InterludeInputs.h"
#include "InventorySlots.h"
#include "ItemUsageValue.h"
#include "Log.h"
#include "LoneKeys.h"
#include "NewRpgAction.h"
#include "NewRpgDoJoin.h"
#include "NewRpgErrandInternal.h"
#include "NewRpgInfo.h"
#include "NewRpgInternal.h"
#include "NewRpgOutdoorPvP.h"
#include "NewRpgQuestCamp.h"
#include "NewRpgStatusEnd.h"
#include "NewRpgTriggers.h"
#include "NodeOffers.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "ObjectiveBoard.h"
#include "ObjectiveCatalog.h"
#include "ObjectiveCrowd.h"
#include "ObjectiveMemory.h"
#include "ObjectiveQuests.h"
#include "ObjectiveTokens.h"
#include "ObjectiveWishRules.h"
#include "PerfMonitor.h"
#include "PersonInvites.h"
#include "PlannerBotState.h"
#include "PlannerIndexes.h"
#include "PlannerPool.h"
#include "PlannerPoolSelftest.h"
#include "PlannerRecipes.h"
#include "PlannerRouteCost.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotOperations.h"
#include "PlayerbotWorldThreadProcessor.h"
#include "Playerbots.h"
#include "ProfessionConfig.h"
#include "QuestFailRecord.h"
#include "QuestFieldExec.h"
#include "QuestFields.h"
#include "QuestGroupBoard.h"
#include "QuestGroupConfig.h"
#include "QuestGroupRules.h"
#include "RandomPlayerbotMgr.h"
#include "ReputationMgr.h"
#include "RouteService.h"
#include "SessionRules.h"
#include "ShareQuestAction.h"
#include "SkillPathLive.h"
#include "SpellAuras.h"
#include "StarterMgr.h"
#include "StartingHistoryRules.h"
#include "StrengthBuy.h"
#include "StrengthRead.h"
#include "StringFormat.h"
#include "TestConstraints.h"
#include "TestProbe.h"
#include "Timer.h"
#include "TravelGraph.h"
#include "TravelMgr.h"
#include "TravelPlaces.h"
#include "UpkeepNeedRules.h"
#include "World.h"
#include "WorldLog.h"
#include "WorldLogStatus.h"
#include "WorldPvpConfig.h"
#include "WorldTravelConfig.h"

namespace Planner
{
namespace
{
constexpr uint32 SPELL_HEARTHSTONE = 8690;
constexpr uint32 PERCENT = 100;
constexpr uint32 SELFTEST_BOTS_PER_THREAD = 50;
constexpr uint32 SELFTEST_FAILURES_SHOWN = 5;
constexpr uint32 STATE_ZONE_SHIFT = 8;
constexpr uint32 STATE_ALIVE_BIT = 1u << 24;
constexpr uint32 STATE_GROUP_BIT = 1u << 25;
constexpr uint32 STATE_SICK_BIT = 1u << 23;       // resurrection sickness; above the zone id (bits 8-22)
constexpr uint32 STATE_PURPOSE_BIT = 1u << 26;    // the bot serves a live group purpose (WS1a)
constexpr uint32 STATE_PURPOSE_STATE_SHIFT = 27;  // its state, bits 27-28
constexpr uint32 STATE_PURPOSE_STATE_MASK = 3;
constexpr uint32 STATE_PURPOSE_ASKED_BIT = 1u << 29;  // the bot asked for it
constexpr uint32 STATE_PURPOSE_KIND_BIT = 1u << 30;   // its kind's members play free (Questing, WS3b)
constexpr uint32 STATE_SCOPE_BIT = 1u << 31;          // in Planner::BotState::stateKey: the bot keeps its possessions
constexpr double NANOS_PER_MICRO = 1000.0;
static_assert(SNAPSHOT_SKILLS ==
                  std::array<std::uint16_t, 15>{SKILL_RIDING, SKILL_FIRST_AID, SKILL_COOKING, SKILL_FISHING,
                                                SKILL_ALCHEMY, SKILL_BLACKSMITHING, SKILL_ENCHANTING, SKILL_ENGINEERING,
                                                SKILL_HERBALISM, SKILL_INSCRIPTION, SKILL_JEWELCRAFTING,
                                                SKILL_LEATHERWORKING, SKILL_MINING, SKILL_SKINNING, SKILL_TAILORING},
              "PlannerPool.h's snapshot skills are the core's SkillType ids");

static_assert(TAXI_WORDS == TaxiMaskSize, "the snapshot's taxi mask has PlayerTaxi's layout");
static_assert(QUEST_COUNTERS == QUEST_OBJECTIVES_COUNT, "one counter per quest objective");
static_assert(QUEST_ITEMS == QUEST_ITEM_OBJECTIVES_COUNT, "one held count per item objective");
static_assert(Goals::PURPOSE_KIND_QUESTING == static_cast<std::uint8_t>(GroupPurposeRules::Kind::Questing),
              "the goal model's questing kind is GroupPurposeRules' (WS13a)");
static_assert(Goals::PURPOSE_KIND_COMPANY == static_cast<std::uint8_t>(GroupPurposeRules::Kind::Company),
              "the goal model's company kind is GroupPurposeRules' (groups-2 GR12a)");
static_assert(Goals::PURPOSE_KIND_OBJECTIVE == static_cast<std::uint8_t>(GroupPurposeRules::Kind::Objective),
              "GoalModel.h names the objective purpose kind by its number");
static_assert(Goals::PURPOSE_KIND_ELITE == static_cast<std::uint8_t>(GroupPurposeRules::Kind::EliteQuest) &&
                  Goals::PURPOSE_KIND_ELITE < Goals::OFFER_KINDS,
              "the goal model's elite kind is GroupPurposeRules' and has a provider slot (WS3b)");
static_assert(Goals::PURPOSE_READY == static_cast<std::uint8_t>(GroupPurposeRules::State::Ready),
              "the goal model's Ready is GroupPurposeRules' (WS3b)");

// Planner-4 PW1b: a test's shortbound (TestConstraints) puts the no-option bound's count and its fallback's clocks at
// seconds, so a case sees the stone home within a minute; every other bot keeps GoalApply's tuning values
std::uint8_t NoOptionBoundOf(TestConstraints::Set tests)
{
    return TestConstraints::BoundShortened(tests) ? TestConstraints::SHORT_BOUND_ANSWERS : GoalApply::NO_OPTION_BOUND;
}

std::uint32_t FallbackAskMsOf(TestConstraints::Set tests)
{
    return TestConstraints::BoundShortened(tests) ? TestConstraints::SHORT_BOUND_ASK_MS : GoalApply::FALLBACK_ASK_MS;
}

std::uint32_t FallbackStatusMsOf(TestConstraints::Set tests)
{
    return TestConstraints::BoundShortened(tests) ? TestConstraints::SHORT_BOUND_FALLBACK_MS
                                                  : GoalApply::FALLBACK_STATUS_MS;
}

std::atomic<uint64> snapshotsBuilt{0};
std::atomic<uint64> pendingLost{0};  // jobs out longer than RESULT_KEEP_MS that left no result: failed
RouteCostTotals routeCosts;          // every goals job's route cost (JobTravel)
// A job this long is counted, and nothing ends it: the nights show first what a time limit would cut
constexpr std::uint64_t SLOW_JOB_US = 1000000;
std::atomic<uint64> slowJobs{0};
// Jobs by what asked for them (Planner::AskClass), and the status-end asks whose bot went on with its goal meanwhile
constexpr std::array<char const*, static_cast<std::size_t>(AskClass::Count)> ASK_ROWS = {
    "planner ask first", "planner ask situation", "planner ask other", "planner ask status end", "planner ask stall"};
// The plan_moment row's word of a job's class (questing-4 QU35)
constexpr std::array<char const*, static_cast<std::size_t>(AskClass::Count)> ASK_WORDS = {"first", "situation", "other",
                                                                                          "status_end", "stall"};
std::array<std::atomic<uint64>, static_cast<std::size_t>(AskClass::Count)> asks{};
std::atomic<uint64> asksSpare{0};
std::atomic<uint64> asksHeld{0};  // planner PN24: status ends whose ask the route held (GoalApply::StatusEndAsks)

// A count's PerfMonitor row (its calls are the count), for the nights
void CountRow(char const* name)
{
    if (PerformanceData* row = sPerfMonitor.acquire(PERF_MON_TOTAL, name))
        row->Record(0);
}

// On a worker: PerfMonitor rows record from any thread (one shard per thread)
void RecordPerf(std::uint64_t computeUs, std::uint64_t waitUs)
{
    if (PerformanceData* row = sPerfMonitor.acquire(PERF_MON_TOTAL, "planner job"))
        row->Record(computeUs);
    if (PerformanceData* row = sPerfMonitor.acquire(PERF_MON_TOTAL, "planner queue wait"))
        row->Record(waitUs);
    if (computeUs < SLOW_JOB_US)
        return;
    slowJobs.fetch_add(1, std::memory_order_relaxed);
    if (PerformanceData* row = sPerfMonitor.acquire(PERF_MON_TOTAL, "planner job over 1 s"))
        row->Record(computeUs);
}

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

// Assembly's offers (groups and guilds WS12c, plan section 3.6). The roles the bot's spec fills, as a take names them
// (AssemblyRules::RoleBit): one, by spec; an asker's own slot the same (dungeons WD5e-ii)
using DungeonAsk::SpecRoles;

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
    // WD5e-ii: assembly's memory of the bot's failed requests and the party cap, from their published views
    bool const atCap = DungeonAsk::AtCap();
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
        candidate.capped = atCap;
        candidates.push_back(std::move(candidate));
    }
    return candidates;
}

// One answer of the bot to an offer, once per step: queued to the world thread (AssemblyMgr) and written as its
// decision:offer row (take or decline, the reason, the worth; ref the asker). A dungeon offer's row names the
// dungeon and the provider's reasons (dungeons WD5d: alternatives dungeon, quests, parts); other kinds none
void SendAnswer(PlayerbotAI* botAI, Player* bot, uint32 asker, uint32 serial, bool take, float way, char const* reason,
                float worth, Goals::OfferAnswer const* plan)
{
    botAI->planner.offersAnswered.emplace_back(asker, serial);
    AssemblyRules::Answer answer;
    answer.guid = bot->GetGUID().GetCounter();
    answer.serial = serial;
    answer.take = take;
    answer.classId = bot->getClass();
    answer.level = static_cast<uint8>(bot->GetLevel());
    answer.way = way;
    answer.roles = SpecRoles(bot);
    Planner::QuestGroupRules::Seat const seat = DungeonAsk::SeatOf(bot);
    answer.spec = seat.spec;
    answer.heals = seat.heals;
    AssemblyMgr::Instance().PushAnswer(asker, answer);
    WorldLogFormat::Alternatives alternatives;
    if (plan && plan->kind == static_cast<uint8>(GroupPurposeRules::Kind::Dungeon))
        alternatives = {{"dungeon", static_cast<float>(plan->target)},
                        {"quests", plan->reasons.quests},
                        {"parts", static_cast<float>(plan->reasons.parts)}};
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Offer, take ? "take" : "decline", reason, worth, alternatives,
                       asker);
}

// Groups-2 GR18 (GR.10): where the bot stands when a person's invitation comes (CompanyRules::Standing): a dungeon,
// elite or company purpose, a raid or a battleground holds its seat; an own need it put first is its interlude (the
// running goal's; the plan's first option is no standing: GR18b run 1, bots on a far quest trip answered busy by it);
// a group of bots is its pair
CompanyRules::Standing StandingOf(Player* bot, GoalApply::BotGoals const* goals)
{
    Group* const group = bot->GetGroup();
    if (group)
    {
        std::optional<GroupPurposeMgr::ViewEntry> const purpose = GroupPurposeMgr::Instance().PurposeOf(bot);
        if ((purpose && purpose->kind != GroupPurposeRules::Kind::Questing &&
             purpose->kind != GroupPurposeRules::Kind::Meet) ||
            group->isRaidGroup() || bot->InBattleground())
            return CompanyRules::Standing::Seated;
    }
    if (goals && Goals::IsInterlude(goals->slot.Query().kind))
        return CompanyRules::Standing::Interlude;
    return group ? CompanyRules::Standing::Paired : CompanyRules::Standing::Free;
}

// Groups-2 GR18 (GR.10, plan 3.6): the bot's plan answers a person's invitation (PersonInvites), on its map thread at
// the plan's take: the join rule's price (CompanyRules::Price) of its own plan's rate (the first ranked option's)
// against its share with the person, that rate times the share of its open quests the person holds too (GR17's
// overlap), with the person's facts the world thread noted. `ranked` null: the invitation waited past its bound and
// is declined `busy`. Written as `decision company invite` (reason the reply word; value the worth over the own rate;
// alternatives worth, bar and score; ref the person), the answer goes to the world thread (PersonInviteAnswerOperation)
void AnswerPersonInvite(Player* bot, PersonInvites::Note const& note, Goals::Ranked const* ranked,
                        GoalApply::BotGoals const* goals)
{
    CompanyRules::Invitation invitation;
    CompanyRules::Priced priced;
    if (!ranked)
        priced.reply = CompanyRules::Reply::Busy;
    else
    {
        if (ranked->ok && !ranked->options.empty())
        {
            float const rate = std::max(ranked->options.front().valuePerMinute, 0.0f);
            invitation.own = {rate * 60.0f, 60.0f, false};
            uint32 open = 0;
            uint32 common = 0;
            for (uint8 slot = 0; slot < MAX_QUEST_LOG_SIZE; ++slot)
                if (uint32 const quest = bot->GetQuestSlotQuestId(slot))
                    if (bot->GetQuestStatus(quest) == QUEST_STATUS_INCOMPLETE)
                    {
                        ++open;
                        common += std::find(note.quests.begin(), note.quests.end(), quest) != note.quests.end();
                    }
            float const overlap = open ? static_cast<float>(common) / static_cast<float>(open) : 0.0f;
            invitation.shared = {invitation.own.worth * overlap, invitation.own.minutes, false};
        }
        invitation.level = static_cast<uint8>(bot->GetLevel());
        invitation.seat = DungeonAsk::SeatOf(bot);
        invitation.personLevel = note.personLevel;
        invitation.party = note.party;
        invitation.botSeats = note.botSeats;
        invitation.score = note.score;
        invitation.standing = StandingOf(bot, goals);
        priced = CompanyRules::Price(invitation, QuestGroupConfigStorage(), CompanyConfigStorage().KnowingOf());
    }
    float const own = invitation.own.Rate();
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Company, "invite", CompanyRules::ReplyWord(priced.reply),
                       own > 0.0f ? priced.worth / own : 0.0f,
                       {{"worth", priced.worth}, {"bar", priced.bar}, {"score", static_cast<float>(note.score)}},
                       note.inviter.GetCounter());
    PlayerbotWorldThreadProcessor::instance().QueueOperation(std::make_unique<PersonInviteAnswerOperation>(
        bot->GetGUID(), note.inviter, priced.reply == CompanyRules::Reply::Take, note.grouped,
        CompanyRules::ReplyWord(priced.reply)));
}

// How long a planner goal's key stays blocked (GoalApply::BlockKey, questing WQ6b)
uint32 BlockMs() { return sPlayerbotAIConfig.WorldTravel.PlannerBlockMinutes * MINUTE * IN_MILLISECONDS; }

// Groups-guilds WS16d-1 (WS.40): a danger entry's row, `quest_field danger_mark` (written; reason the order's word) or
// `danger_clear` (reason `held`, `level`, `expired`; WS20e: `evicted`, pushed out of the MAX_DANGER); value the node,
// alternatives the fight's strength in ordinary creatures and the level it was judged at (WS20e2: the mark's own row,
// NoteDangerJudged, adds `own`)
void LogDanger(Player* bot, std::string_view choice, std::string_view reason, DangerNode const& entry)
{
    constexpr float PER_CREATURE = 1000.0f;
    WorldLog::Decision(
        bot, WorldLogFormat::DecisionKind::QuestField, choice, reason, static_cast<float>(entry.node),
        {{"strength", static_cast<float>(entry.strength) / PER_CREATURE}, {"level", static_cast<float>(entry.level)}});
}

// The bot's danger entries a level-up or the block time cleared, each with its row (GoalApply::LapseDanger), before
// the memory is read
void LapseDanger(Player* bot, GoalApply::BotGoals& goals, uint32 now)
{
    if (goals.danger.empty())
        return;
    for (GoalApply::DangerLapsed const& lapsed : GoalApply::LapseDanger(goals, bot->GetLevel(), now, BlockMs()))
        LogDanger(bot, "danger_clear", GoalApply::DangerLapseWord(lapsed.cause), lapsed.entry);
}

Place PlaceOf(Player* bot) { return {bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()}; }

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
            std::copy(std::begin(it->second.ItemCount), std::end(it->second.ItemCount), entry.items.begin());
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

std::atomic<uint64> goalsApplied{0};      // a new goal started from a plan
std::atomic<uint64> goalsContinued{0};    // the route's next order started from the same plan
std::atomic<uint64> goalsResumed{0};      // an interlude ended and the goal it interrupted went on
std::atomic<uint64> goalSwitches{0};      // a replan left the current goal
std::atomic<uint64> planWaits{0};         // idle stretches that waited for a coming plan
std::atomic<uint64> scopeRefused{0};      // a bot found out of scope right before its job
std::atomic<uint64> stalledSkips{0};      // an option not started: its key stalled (GoalApply::MayStart)
std::atomic<uint64> switchNotStarted{0};  // a switch or a fallback's plan started nothing: no executor, stall, refusal
std::atomic<uint64> retrySkips{0};        // an interlude passed over: its kind failed within the retry time (WT63c)
std::array<std::atomic<uint64>, static_cast<std::size_t>(GoalApply::Fallback::Count)> fallbacks{};

// What `planner goal <bot>` shows, published by the bot's map thread when it changes (a goal, a plan, a fallback)
struct OptionLine
{
    std::string choice;
    float valuePerMinute{0.0f};
    float minutes{0.0f};
    std::string reason;
};

struct GoalView
{
    GoalApply::Active goal;
    std::shared_ptr<Goals::GoalPlan const> plan;  // shared with the bot's BotGoals, immutable
    std::vector<OptionLine> options;
    std::string failure;
    uint32 planMs{0};
    bool jobOut{false};
    GoalApply::Fallback lastFallback{GoalApply::Fallback::None};
    uint32 lastFallbackMs{0};
    bool paused{false};
};

std::mutex viewsMutex;
std::unordered_map<uint64, GoalView> views;  // by raw guid; a bot's entry is replaced, never erased (bounded)

// A PerfMonitor row's time for one scope (the hook, a bridge order's route search): two clock reads, only while the
// monitor is on
class RowTimer
{
public:
    explicit RowTimer(char const* name) : _row(sPerfMonitor.acquire(PERF_MON_TOTAL, name))
    {
        if (_row)
            _started = std::chrono::steady_clock::now();
    }
    ~RowTimer()
    {
        if (_row)
            _row->Record(static_cast<uint64>(std::max<long long>(
                std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - _started)
                    .count(),
                0)));
    }
    RowTimer(RowTimer const&) = delete;
    RowTimer& operator=(RowTimer const&) = delete;

private:
    PerformanceData* _row;
    std::chrono::steady_clock::time_point _started;
};

// The scope right now: the bot keeps its possessions (no master at a game client)
bool InScopeNow(PlayerbotAI* botAI) { return botAI->KeepsPossessions(); }

constexpr char const* SWITCH_WORD = "switch";  // the Status row of a planner start over a running status
// Groups-guilds WS20a2 (WS.78): the Status row of an offer's Join that ends a trip or an errand's walk
constexpr char const* JOIN_REPLACES_WORD = "replaced";
constexpr char const* RESUME_WORD = "resume";  // the Status row of the goal an interlude interrupted, going on
// The same once its interludes passed the bound (GoalApply::INTERLUDE_SHIFT_MAX_MS): the excess counted against it
constexpr char const* RESUME_BOUND_WORD = "resume_bound";

// The stall EndRun or a refused start (StartActive) just recorded, if any: its one event row
void NoteStalled(Player* bot, GoalApply::BotGoals& goals)
{
    std::optional<GoalApply::StallRow> const row = std::exchange(goals.stallRow, std::nullopt);
    if (!row)
        return;
    std::string const src = row->refused  ? "refused"
                            : row->judged ? std::string(StatusEnd::Word(row->outcome)) + "/" + row->note
                                          : "none";
    EventLog::Emit(bot, EventLog::EventType::GoalStalled, src.c_str(), static_cast<uint32>(row->kind), row->node);
    // A case bot's trace (WT63e)
    if (PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot); botAI && TestProbe::On(botAI->testConstraints))
        LOG_INFO("playerbots", "[Probe] {} stalled kind {} last {}", bot->GetName(), static_cast<int>(row->kind), src);
}

// A switch that started nothing ended nothing: counted, and one event row. A refused start names its path (planner-4
// PW1: refused_<path>, the amount its executor)
void NoteNotStarted(Player* bot, GoalApply::StartResult result, Goals::GoalKind kind,
                    GoalApply::NotStarted const& why = {})
{
    switchNotStarted.fetch_add(1, std::memory_order_relaxed);
    bool const refused = kind != Goals::GoalKind::None && result == GoalApply::StartResult::Refused;
    EventLog::Emit(bot, EventLog::EventType::SwitchNotStarted, GoalApply::NotStartedWord(result, kind, why.path),
                   static_cast<uint32>(kind), refused ? static_cast<int64>(why.executor) : 0);
}

// An interlude ended and the goal it interrupted could not go on: why (no executor, refused) and its kind; the amount
// is 0 (it was 1 for a goal of another circuit than the newest plan's, before questing-3 QT6b)
void NoteResumeNotStarted(Player* bot, GoalApply::Active const& goal, GoalApply::Executor executor)
{
    char const* const word = executor == GoalApply::Executor::None ? "no_executor" : "refused";
    EventLog::Emit(bot, EventLog::EventType::ResumeNotStarted, word, static_cast<uint32>(goal.kind), 0);
}

std::string ChoiceOf(GoalApply::Active const& goal)
{
    Goals::Option option;
    option.kind = goal.kind;
    option.target = goal.target;
    option.targetType = goal.targetType;
    return Goals::ChoiceWord(option);
}

void Publish(Player* bot, GoalApply::BotGoals& goals)
{
    GoalApply::MarkPublished(goals);
    GoalView view;
    view.goal = goals.slot.Query();
    view.plan = goals.plan;
    if (goals.plan)
    {
        Goals::Ranked const& ranked = goals.plan->ranked;
        for (Goals::Option const& option : ranked.options)
            view.options.push_back({Goals::ChoiceWord(option), option.valuePerMinute, option.minutes, option.reason});
        view.failure = ranked.ok ? std::string() : ranked.failure;
    }
    view.planMs = goals.planMs;
    view.jobOut = goals.jobOut;
    view.lastFallback = goals.lastFallback;
    view.lastFallbackMs = goals.lastFallbackMs;
    view.paused = goals.paused;
    std::lock_guard<std::mutex> lock(viewsMutex);
    views[bot->GetGUID().GetRawValue()] = std::move(view);
}

GoalApply::BotGoals& GoalsOf(PlayerbotAI* botAI, Player* bot)
{
    std::shared_ptr<GoalApply::BotGoals>& goals = botAI->planner.goals;
    if (!goals)
    {
        goals = std::make_shared<GoalApply::BotGoals>();
        // The bag edge's first look is the goals' birth: a capacity first seen by the errand trigger (every 30 s)
        // after a change would be taken as the start and the change never reach the planner (WT63c, lab14 seed
        // 75779019: the bags lost 22 s after a test's release went unseen for five minutes)
        goals->bagSlotsSeen = static_cast<uint16>(BagSlots(bot));
        Publish(bot, *goals);
    }
    return *goals;
}

WorldPosition PositionOf(Place const& place) { return WorldPosition(place.map, place.x, place.y, place.z); }

bool Placed(Player* bot, Place const& place, bool sameMap)
{
    return Goals::Finite(place) && (place.x != 0.0f || place.y != 0.0f) && (!sameMap || place.map == bot->GetMapId());
}

// WS20b2 (WS.80): where an elite ask is made, once at the goal's start. Awareness refuses any trip whose goal lies in
// deadly ground (DangerRules::Refuses), and a weak bot's elite usually stands in such ground, so the place is the
// offer's node when its ground is not deadly, else the nearest point toward the bot within earshot of the node (the
// core's yell range, the one AssemblyRules' earshot step uses) whose ground is not deadly: the straight line from the
// node to the bot, at most ASK_PLACE_STEPS steps of a danger cell, each point's height the ground's. None within
// earshot: no ask (a request made where no bot that works at the elite hears it helps nobody). Groups-2 GR6 (GR.15):
// the ground is judged at the band's floor, the weakest member the ask would call (EliteQuest::AskLine), not at the
// bot's own level; a bot below the floor is judged at the floor too
std::optional<WorldPosition> AskPlace(Player* bot, Place const& node, uint8 level, uint8 gap)
{
    Map* const map = bot->GetMap();
    TeamId const team = bot->GetTeamId();
    std::optional<Planner::EliteQuest::AskPoint> const point = Planner::EliteQuest::AskLine(
        {node.x, node.y, node.z}, {bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()},
        sWorld->getFloatConfig(CONFIG_LISTEN_RANGE_YELL), static_cast<float>(DangerRules::CELL_YARDS), level, gap,
        [&node, team](float x, float y, float z, uint8 judged)
        { return Awareness::GroundAt(node.map, x, y, z, judged, team) == DangerRules::Ground::Deadly; },
        [bot, map](float x, float y, float z) -> std::optional<float>
        {
            float const ground = map->GetHeight(bot->GetPhaseMask(), x, y, z + 5.0f);
            return ground > INVALID_HEIGHT ? std::optional<float>(ground) : std::nullopt;
        });
    if (!point)
        return std::nullopt;
    return WorldPosition(node.map, point->x, point->y, point->z);
}

// The bot's log quests a delivery may start DO_QUEST on: complete ones to turn in
struct QuestTests
{
    std::function<bool(uint32)> turnIn;
};

QuestTests TestsOf(Player* bot, std::function<bool(uint32)> const& workable)
{
    return {[bot, &workable](uint32 quest)
            { return bot->GetQuestStatus(quest) == QUEST_STATUS_COMPLETE && workable(quest); }};
}

// The quest log and level now (GoalApply::LogSignature): at most 25 slots and their item counts, read once per plan
// applied and when a goal ends
uint64 LogNow(Player* bot)
{
    std::vector<QuestSlot> quests;
    quests.reserve(bot->GetQuestLogSize());
    FillSlots(bot, quests);
    std::vector<uint16> items;
    items.reserve(quests.size() * QUEST_ITEMS);
    for (QuestSlot const& slot : quests)
        items.insert(items.end(), slot.items.begin(), slot.items.end());
    return GoalApply::LogSignature(quests, bot->GetLevel(), items);
}

GoalApply::BotSpot SpotOf(Player* bot) { return {bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY()}; }

// Planner-3 PV3 (PV.1): whether a live entry of the failed attempts refuses a start where the bot stands (GoTo's step
// 2 and a trip's first ask read the same); a bounded scan of the bot's record
bool StartRefusedHere(PlayerbotAI* botAI, Player* bot)
{
    return ::FailedAttempts::RefusesStartAt(
        botAI->GetTravel().Failures(), {bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()},
        getMSTime());
}

// The level and XP as one number that grows with every XP gained (GoalApply::EndRun's grind and gather progress)
uint64 XpNow(Player* bot) { return (static_cast<uint64>(bot->GetLevel()) << 32) | bot->GetUInt32Value(PLAYER_XP); }

// What a gather or money goal takes (professions WR20c, GoalApply::GainIsProgress): the bot's copper plus the count of
// the items in its bags; an objective's: the bot's count of its visits' results (WOP14). Read at a goal's start and
// end only
uint64 GainNow(Player* bot, Goals::GoalKind kind)
{
    if (kind == Goals::GoalKind::Objective)
    {
        PlayerbotAI const* const botAI = GET_PLAYERBOT_AI(bot);
        return botAI ? botAI->objectiveMemory.results : 0;
    }
    uint64 items = 0;
    for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
        if (Item const* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
            items += item->GetCount();
    for (uint8 bagSlot = INVENTORY_SLOT_BAG_START; bagSlot < INVENTORY_SLOT_BAG_END; ++bagSlot)
        if (Bag const* bag = bot->GetBagByPos(bagSlot))
            for (uint32 slot = 0; slot < bag->GetBagSize(); ++slot)
                if (Item const* item = bag->GetItemByPos(static_cast<uint8>(slot)))
                    items += item->GetCount();
    return static_cast<uint64>(bot->GetMoney()) + items;
}

// Where the goal's place and quest are for the bot (GoalApply::ExecutorFor). A delivery on the bot's map passes the
// turn-in test: no reward POI here or a turn-in that failed there (low priority) does not start
GoalApply::Reach ReachOf(Player* bot, GoalApply::Active const& goal, QuestTests const& tests)
{
    GoalApply::Reach reach;
    reach.sameMap = goal.place.map == bot->GetMapId();
    if (goal.targetType == Goals::TargetType::Quest)
        reach.deliverable =
            reach.sameMap ? tests.turnIn(goal.target) : bot->GetQuestStatus(goal.target) == QUEST_STATUS_COMPLETE;
    reach.there =
        Placed(bot, goal.place, true) && bot->GetDistance2d(goal.place.x, goal.place.y) <= GoalApply::GIVER_YARDS;
    return reach;
}

// The route goal's next order (questing WQ18b; GoalApply::NextOrder over the newest plan's route) to DO_QUEST in
// order mode. An order its executor did not end (an interlude, a status ended from outside) is given again; an order
// of another map than the bot's is passed over. False when the route has no order left (the goal ends and the plan
// starts nothing more: GoalApply::AdvanceRoute) or the executor refuses (the quest index is building), which gives
// the order again at the next start. A far goal (target: its far node; questing-3 QT3b) is StartFar's
bool StartFar(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals, uint32 node, NodeMemory const& memory,
              uint64 log, uint32 now, char const* word);

void WriteRouteRow(Player* bot, GoalApply::BotGoals& goals);

// Groups-guilds WS18g (WS.65): the member's share of its group's service stop began: `QuestGroup service` (id the
// vendor or trainer, amount the member's errand bits there, 0: it waits). The `stop` row keeps its node id
void WriteServiceRow(Player* bot, QuestOrder const& order)
{
    EventLog::Emit(bot, EventLog::EventType::QuestGroup, "service", order.serviceEntry,
                   static_cast<int64>(order.services));
}

// WS18g: the member's service order with errands of its own ended: done (the trip did an errand) or not (refused,
// failed, or nothing done). Either way the route goes on to its next order and is not given again; a failed one
// leaves its place out of the group's next plans (QuestGroupBoard::NoteServiceFailed), so the group does not send it
// back at once. As an errand's end (GoalApply::EndChangesPlans), the plans taken before it are old
void EndService(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals, QuestOrder const& order, bool done)
{
    if (!GoalApply::IsRouteOrder(goals, order))
        return;
    GoalApply::EndRouteOrder(goals, order, done ? QuestOrderEnd::Done : QuestOrderEnd::Arrived, LogNow(bot),
                             getMSTime(), BlockMs(), true);
    ++botAI->planner.stateVersion;
    if (!done && bot->GetGroup())
        QuestGroupBoard::Instance().NoteServiceFailed(bot->GetGUID().GetRawValue(), order.serviceEntry);
}

// WS18g: a member's share of its group's service stop with errands of its own there is its errand trip at that place
// (a trainer for training and riding, else the vendor), started as the planner's errand order. A blocked start
// (ErrandBlocked: combat, death, a visit) is no failure: the order is given again. A refused one ends it (EndService)
bool StartService(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals, QuestOrder const& order,
                  std::optional<QuestOrder> const& before, bool moved, char const* word, uint64 log)
{
    if (NewRpgInternal::ErrandBlocked(botAI))
    {
        GoalApply::OrderNotStarted(goals);
        return false;
    }
    QuestOrder const service = order;  // `order` is the held plan's, the trip's start may take another
    NewRpgInternal::ErrandOrder errand{.order = true, .word = word};
    if (service.services &
        (Goals::ErrandBit(WorldTravel::ErrandKind::Train) | Goals::ErrandBit(WorldTravel::ErrandKind::Ride)))
    {
        errand.trainer = service.serviceEntry;
        errand.trainerPlace = WorldPosition(service.mapId, service.x, service.y, service.z);
    }
    else
        errand.vendor = service.serviceEntry;
    if (NewRpgInternal::StartErrand(botAI, errand))
    {
        GoalApply::NoteRouteStart(goals, SpotOf(bot), log);
        WriteRouteRow(bot, goals);
        Planner::BotState const& state = botAI->planner;
        GoalApply::NoteOrderBegun(goals.route, before && SameOrder(*before, service),
                                  state.snapshotDue || state.pending, moved);
        WriteServiceRow(bot, service);
        return true;
    }
    EndService(botAI, bot, goals, service, false);
    return false;
}

// Groups and guilds WS18h (WS.66): a questing member's share at its group's far stop (GoalApply::NextFarStop): the
// trip there (TripTo, refused as a lone bot's far trip is), on arrival the order itself with the `quest_field move
// arrived` row (value the trips, ref the node) and a plan asked, as a lone bot's arrival. A trip that failed ends the
// order unreached (its node remembered, as a lone bot's) and the group's stop `failed`
// (QuestGroupBoard::NoteOrderFailed), so the idle step does not give the trip again until the hold's bound
bool StartFarStop(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals, QuestOrder const& held,
                  std::optional<QuestOrder> const& before, bool moved, char const* word, uint64 log, uint32 now)
{
    QuestOrder const order = held;  // `held` is the held plan's, an end or a start may take another
    bool const arrived =
        order.mapId == bot->GetMapId() && bot->GetDistance2d(order.x, order.y) <= GoalApply::FAR_ARRIVED_YARDS;
    GoalApply::FarStopNext const next = GoalApply::NextFarStop(goals, order, arrived);
    if (next.step == GoalApply::FarStopStep::Failed)
    {
        if (GoalApply::EndRouteOrder(goals, order, QuestOrderEnd::Time, log, now, BlockMs(), false))
            NoteStalled(bot, goals);  // the remembered node's row
        if (bot->GetGroup())
            QuestGroupBoard::Instance().NoteOrderFailed(bot->GetGUID().GetRawValue(), order.node);
        return false;
    }
    if (next.step == GoalApply::FarStopStep::Trip)
    {
        Place const place{order.mapId, order.x, order.y, order.z};
        if (!Placed(bot, place, false) || !bot->IsAlive() || bot->IsInFlight() || bot->GetMap()->Instanceable())
        {
            GoalApply::FarStopTripNotStarted(goals);
            GoalApply::OrderNotStarted(goals);
            return false;
        }
        RpgStatus::Start(botAI, RpgStatus::TripTo(PositionOf(place)), word);
        GoalApply::NoteRouteStart(goals, SpotOf(bot), log);
        WriteRouteRow(bot, goals);
        Planner::BotState const& state = botAI->planner;
        GoalApply::NoteOrderBegun(goals.route, before && SameOrder(*before, order), state.snapshotDue || state.pending,
                                  moved);
        return true;
    }
    if (!NewRpgInternal::StartRouteOrder(botAI, bot, order, word))
    {
        GoalApply::OrderNotStarted(goals);
        return false;
    }
    GoalApply::NoteRouteStart(goals, SpotOf(bot), log);
    WriteRouteRow(bot, goals);
    Planner::BotState const& state = botAI->planner;
    GoalApply::NoteOrderBegun(goals.route, before && SameOrder(*before, order), state.snapshotDue || state.pending,
                              moved);
    if (next.arrivedNow)
    {
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField, "move", "arrived",
                           static_cast<float>(next.trips), {}, order.node);
        botAI->planner.AskPlan(ASK_OTHER);
    }
    return true;
}

bool StartRoute(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals, uint32 target,
                char const* word = WorldLog::STATUS_REASON_OTHER)
{
    uint64 const log = LogNow(bot);
    uint32 const now = getMSTime();
    LapseDanger(bot, goals, now);
    // WS16d-1: a danger entry newer than the held plan shuts its node for that plan (GoalApply::HeldPlanMemory)
    NodeMemory const memory = GoalApply::HeldPlanMemory(goals, GoalApply::RememberedNodes(goals, log, now, BlockMs()));
    if (target)
        return StartFar(botAI, bot, goals, target, memory, log, now, word);
    std::function<bool(QuestOrderNeed const&)> const open = NewRpgInternal::OrderNeedOpen(botAI, bot);
    std::optional<QuestOrder> const before = goals.route.replaced ? std::nullopt : goals.route.running;
    GoalApply::RouteNext const next =
        GoalApply::NextOrderOnMap(goals, open, memory, bot->GetMapId(), !bot->GetMap()->Instanceable());
    // Planner-4 PW1: a refusal names the step that refused (NoteNotStarted)
    goals.notStarted.path = GoalApply::Refusal::RouteDone;
    if (next.step == GoalApply::RouteStep::Done)
        return false;
    bool const moved = GoalApply::MovedFrom(goals.route.left, SpotOf(bot));  // questing-4 QU35, review note 1
    goals.notStarted.path = GoalApply::Refusal::Service;
    if (next.order->stop == QuestStopKind::Service && next.order->services)
        return StartService(botAI, bot, goals, *next.order, before, moved, word, log);
    goals.notStarted.path = GoalApply::Refusal::FarStop;
    if (next.order->stop == QuestStopKind::Far)
        return StartFarStop(botAI, bot, goals, *next.order, before, moved, word, log, now);
    goals.notStarted.path = GoalApply::Refusal::RouteOrder;
    if (NewRpgInternal::StartRouteOrder(botAI, bot, *next.order, word))
    {
        GoalApply::NoteRouteStart(goals, SpotOf(bot), log);
        WriteRouteRow(bot, goals);
        Planner::BotState const& state = botAI->planner;
        GoalApply::NoteOrderBegun(goals.route, before && SameOrder(*before, *next.order),
                                  state.snapshotDue || state.pending, moved);
        if (next.order->stop == QuestStopKind::Service)  // WS18g: a member that waits at the stop
            WriteServiceRow(bot, *next.order);
        return true;
    }
    GoalApply::OrderNotStarted(goals);
    return false;
}

// Questing-3 QT3b (PLAN 4 point 2): the far goal's step (GoalApply::NextFar): the trip to its order's place (TripTo,
// over ships and zeppelins as any trip; refused as ApplyTravelOrder refuses), else on arrival its order, and the
// arrival asks for a plan, which decides on the new zone's own route; from then on the goal is the near route's
// (questing-3 QT5a, GoalApply::ArrivedAsNear). A failed trip's remembered node writes its row.
// Planner-2 PT4 (PT.1): first the hand-ins that pay, each a stop (GoalApply::NextFar); one its executor refuses, or of
// another map, is passed over for the next stop or the trip. The move's rows are written at its first start
// (LogFarMove), and a stop is no arrival: it writes no `move arrived` row and asks no plan here
void LogFarMove(Player* bot, Goals::RoutePlan const* route, uint32 node);

bool StartFar(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals, uint32 node, NodeMemory const& memory,
              uint64 log, uint32 now, char const* word)
{
    auto const arrived = [bot](QuestOrder const& order)
    { return order.mapId == bot->GetMapId() && bot->GetDistance2d(order.x, order.y) <= GoalApply::FAR_ARRIVED_YARDS; };
    bool const fresh = !goals.route.farOrder;
    GoalApply::RouteNext next = GoalApply::NextFar(goals, node, memory, arrived, log, now, BlockMs());
    if (fresh && goals.route.farOrder)
        LogFarMove(bot, GoalApply::FarRouteOf(goals.plan.get(), node), node);
    NoteStalled(bot, goals);
    while (next.step == GoalApply::RouteStep::Stop)
    {
        if (next.order->mapId == bot->GetMapId() && NewRpgInternal::StartRouteOrder(botAI, bot, *next.order, word))
        {
            GoalApply::NoteRouteStart(goals, SpotOf(bot), log);
            WriteRouteRow(bot, goals);
            return true;
        }
        goals.route.running.reset();
        next = GoalApply::NextFar(goals, node, memory, arrived, log, now, BlockMs());
    }
    if (next.step == GoalApply::RouteStep::Trip)
    {
        Place const place{next.order->mapId, next.order->x, next.order->y, next.order->z};
        if (!Placed(bot, place, false) || !bot->IsAlive() || bot->IsInFlight() || bot->GetMap()->Instanceable())
        {
            GoalApply::FarTripNotStarted(goals);
            goals.notStarted.path = GoalApply::Refusal::Trip;  // planner-4 PW1
            return false;
        }
        RpgStatus::Start(botAI, RpgStatus::TripTo(PositionOf(place)), word);
        WriteRouteRow(bot, goals);
        return true;
    }
    if (next.step != GoalApply::RouteStep::Order)
    {
        goals.notStarted.path = GoalApply::Refusal::RouteDone;
        return false;
    }
    if (!NewRpgInternal::StartRouteOrder(botAI, bot, *next.order, word))
    {
        goals.route.running.reset();
        goals.notStarted.path = GoalApply::Refusal::RouteOrder;
        return false;
    }
    GoalApply::NoteRouteStart(goals, SpotOf(bot), log);
    WriteRouteRow(bot, goals);
    // Questing-3 QT3c: a move that reached its place (the night checks count the moves that did not)
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField, "move", "arrived",
                       static_cast<float>(goals.route.farTrips), {}, node);
    botAI->planner.AskPlan(ASK_OTHER);
    return true;
}

// Planner-2 PT4 (PT.1): a far move's ready hand-ins, once at its goal's first start: `move leaves`, value the move's
// worth per minute, alternatives the hand-ins taken (stops before the trip), left, and left though they would pay
// (worth at least the minutes' worth at the move's rate: 0 by the rule; night check
// far_moves_leaving_paying_hand_ins), ref the far node. Then one `move taken` or `move left` row per hand-in: value
// its worth, alternatives the minutes its stop adds, their worth at the move's rate and 1 when its ender went
// unsearched (the minutes then only the least), ref the quest
void LogFarMove(Player* bot, Goals::RoutePlan const* route, uint32 node)
{
    if (!route)
        return;
    float const rate = route->move.perMinute;
    float taken = 0.0f;
    float left = 0.0f;
    float pays = 0.0f;
    for (FarHandIn const& handIn : route->handIns)
    {
        taken += handIn.taken ? 1.0f : 0.0f;
        left += handIn.taken ? 0.0f : 1.0f;
        pays += !handIn.taken && !handIn.unpriced && handIn.worth >= rate * handIn.minutes ? 1.0f : 0.0f;
    }
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField, "move", "leaves", rate,
                       {{"taken", taken}, {"left", left}, {"left_pays", pays}}, node);
    for (FarHandIn const& handIn : route->handIns)
    {
        char const* const reason = handIn.taken ? "taken" : "left";
        float const unpriced = handIn.unpriced ? 1.0f : 0.0f;
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField, "move", reason, handIn.worth,
                           {{"minutes", handIn.minutes}, {"cost", rate * handIn.minutes}, {"unpriced", unpriced}},
                           handIn.quest);
    }
}

// The plan's estimate of a gather circuit or fishing trip, written beside its start row (professions WR25a): value the
// minutes the plan gave it (a circuit: its laps' minutes; a trip: the walk and its time at the water), alternatives the
// takes expected in them (a node harvested, a creature killed, a fish caught), the units those give and the fight
// minutes of the kills; ref the goal's target as the start row's. A session then holds plan and outcome side by side.
// The takes' name says the rate's source (WPC13b): `takes_observed` when the minutes per take were observed, else
// `takes` (the static rule)
void NoteEstimate(Player* bot, Professions::Reason way, GoalApply::Active const& goal)
{
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Profession,
                       Professions::ChoiceWord(Professions::Choice::Estimate), Professions::ReasonWord(way),
                       goal.minutes,
                       {{goal.observed ? "takes_observed" : "takes", goal.takes},
                        {"units", goal.units},
                        {"fight_minutes", goal.fightMinutes}},
                       goal.target);
}

// Outdoor-pvp-objectives WOP22: the request for a party for an area, as an elite quest's (Executor::Ask): the bot walks
// to its side's camp, asks there for members of any role from LEVELS_BELOW its own level up, and waits for them
bool AskObjectiveParty(PlayerbotAI* botAI, Player* bot, Objectives::AreaRow const& row, GoalApply::Active const& goal,
                       char const* word)
{
    constexpr uint8 LEVELS_BELOW = 5;
    if (!bot->IsAlive() || bot->GetMap()->Instanceable() || !Placed(bot, goal.place, true) || bot->GetGroup() ||
        GroupPurposeMgr::Instance().PurposeOf(bot))
        return false;
    uint8 const level = static_cast<uint8>(bot->GetLevel());
    uint8 const low = std::max<uint8>(row.minLevel, level > LEVELS_BELOW ? level - LEVELS_BELOW : 1);
    uint8 const top = static_cast<uint8>(std::min<uint32>(sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL), UINT8_MAX));
    AssemblyRules::WantOrder order =
        AssemblyRules::ObjectiveWant(row.zone, goal.slots, low, std::max(top, level), bot->GetMapId(),
                                     bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
    order.worth = goal.valuePerMinute * goal.minutes;
    order.workMinutes = goal.workMinutes;
    NewRpgInfo::DoJoin join;
    join.asker = bot->GetGUID().GetCounter();
    join.walk = PositionOf(goal.place);
    join.want = std::make_shared<AssemblyRules::WantOrder const>(std::move(order));
    join.deadline = static_cast<uint32>(GameTime::GetGameTime().count()) + sPlayerbotAIConfig.Assembly.DeadlineSeconds +
                    NewRpgDoJoinAction::JOIN_GRACE_SECONDS;
    RpgStatus::Start(botAI, std::move(join), word);
    return true;
}

// Today's statuses are the executors (GoalApply::ExecutorFor). False when the goal cannot start here, having ended
// nothing. `word` is the Status row's word; a running status ends as interrupted
bool StartGoal(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals, GoalApply::Active const& goal,
               GoalApply::Executor executor, QuestTests const& tests, char const* word = WorldLog::STATUS_REASON_OTHER)
{
    NewRpgInfo& info = botAI->rpgInfo;
    switch (executor)
    {
        case GoalApply::Executor::Route:
            return StartRoute(botAI, bot, goals, goal.target, word);
        case GoalApply::Executor::Deliver:
            if (Quest const* quest = sObjectMgr->GetQuestTemplate(goal.target))
            {
                RpgStatus::Start(botAI, NewRpgInfo::DoQuest{quest, goal.target}, word);
                return true;
            }
            return false;
        case GoalApply::Executor::Grind:
            if (!Placed(bot, goal.place, true))
                return false;
            RpgStatus::Start(botAI, NewRpgInfo::GoGrind{PositionOf(goal.place)}, word);
            return true;
        case GoalApply::Executor::Gather:
        {
            // The plan's circuit when the goal is its first stop (professions WR13b); else the nearest live node.
            // Strength SG8: an earning walks the plan's earn circuit, resumed after an interlude its own (a later
            // plan holds none), lap after lap: its end is the earning's (EarnEnded), not the laps' or the
            // profession's, so it writes no profession rows and counts in no rate span
            NewRpgInfo::DoGather gather;
            Goals::GoalPlan const* plan = goals.plan.get();
            if (goal.kind == Goals::GoalKind::Money)
            {
                std::vector<uint32_t> const* stops = plan ? &plan->earnStops : nullptr;
                if ((!stops || stops->empty()) && goals.strengthRun && goals.strengthRun->earn)
                    stops = &goals.strengthRun->earn->stops;
                if (!stops || stops->empty() || stops->front() != goal.target)
                    return false;
                gather.circuit.assign(stops->begin(), stops->end());
                RpgStatus::Start(botAI, std::move(gather), word);
                return true;
            }
            bool const circuit = plan && !plan->gatherStops.empty() && plan->gatherStops.front() == goal.target;
            uint32 creatures = 0;
            if (circuit)
            {
                gather.circuit.assign(plan->gatherStops.begin(), plan->gatherStops.end());
                gather.laps = std::max<uint32>(plan->gatherLaps, 1);
                creatures = static_cast<uint32>(
                    std::count_if(plan->gatherStops.begin(), plan->gatherStops.end(), Gather::IsCreatureStop));
                // The span the observed rate counts (WPC13b): its zone and way as the circuit row names them
                gather.spanStartMs = std::max<uint32>(getMSTime(), 1);
                gather.span.zone = bot->GetZoneId();
                gather.span.way =
                    GatherRate::WayOf(static_cast<uint32>(plan->gatherStops.size()), plan->gatherHerbStops, creatures);
            }
            RpgStatus::Start(botAI, std::move(gather), word);
            if (circuit)
                WorldLog::Decision(
                    bot, WorldLogFormat::DecisionKind::Profession, Professions::ChoiceWord(Professions::Choice::Gather),
                    Professions::ReasonWord(Professions::Reason::Circuit), static_cast<float>(plan->gatherStops.size()),
                    {{"laps", static_cast<float>(std::max<uint32>(plan->gatherLaps, 1))},
                     {"herbs", static_cast<float>(plan->gatherHerbStops)},
                     {"creatures", static_cast<float>(creatures)}},
                    goal.target);
            if (circuit)
                NoteEstimate(bot, Professions::Reason::Circuit, goal);
            return true;
        }
        case GoalApply::Executor::Fish:
        {
            // The trip to the water's place (professions WR16b): the executor probes a pool or open water there
            if (!Placed(bot, goal.place, true))
                return false;
            NewRpgInfo::DoFish fish;
            fish.shore = PositionOf(goal.place);
            RpgStatus::Start(botAI, std::move(fish), word);
            Professions::Reason const reason = goal.reason == "skill_up"   ? Professions::Reason::Access
                                               : goal.reason == "interest" ? Professions::Reason::Interest
                                               : goal.reason == "use_soon" ? Professions::Reason::UseSoon
                                                                           : Professions::Reason::Income;
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Profession,
                               Professions::ChoiceWord(Professions::Choice::Fish), Professions::ReasonWord(reason),
                               goal.minutes, {}, goal.target);
            NoteEstimate(bot, Professions::Reason::Trip, goal);
            return true;
        }
        case GoalApply::Executor::Objective:
        {
            Objectives::AreaRow const* const row = Objectives::RowOfZone(goal.target);
            if (!row || !sPlayerbotAIConfig.WorldPvp.Enable || !ObjectiveCatalog::Usable(row->area))
                return false;
            if (goal.slots)
                return AskObjectiveParty(botAI, bot, *row, goal, word);
            std::optional<TraitRules::BotTraits> const traits =
                BotTraitMgr::instance().Find(bot->GetGUID().GetCounter());
            float const drive = traits ? TraitRules::Unit(*traits, TraitRules::Trait::Drive) : 0.0f;
            NewRpgInfo::OutdoorPvP visit;
            visit.area = row->area;
            visit.quests = goal.reason == Objectives::REASON_QUEST;
            float const stay = Objectives::StayMinutes(drive);
            visit.stayMs = static_cast<uint32>(stay * MINUTE * IN_MILLISECONDS);
            visit.wayMs = Objectives::WayMs(goal.minutes - stay);
            if (goal.reason == Objectives::REASON_PARTY)
            {
                std::optional<GroupPurposeMgr::ViewEntry> const purpose = GroupPurposeMgr::Instance().PurposeOf(bot);
                if (!purpose || !GroupPurposeRules::RunsObjective(purpose->kind, purpose->state) ||
                    purpose->target != goal.target)
                    return false;
                visit.party = purpose->asker;
                // The asker's visit is the party's: the others stay as long
                if (purpose->asker != bot->GetGUID().GetCounter())
                    visit.stayMs = 0;
            }
            RpgStatus::Start(botAI, std::move(visit), word);
            return true;
        }
        case GoalApply::Executor::Dungeon:
        {
            // Dungeons WD5e-ii: the bot's own request, queued to the world thread (DungeonAsk::Request); DO_JOIN as
            // its asker waits for the purpose (a refused one never comes: the grace ends the wait), then walks with
            // it. The figures ride to the decision:dungeon row: the worth in units, the quests in takes. Dungeons-2
            // WE9: the goal's reason is the request's, `quests` or strength's `gear` (AddStrengthDungeon)
            static_assert(std::string_view(Goals::DUNGEON_GEAR_REASON) == std::string_view(DungeonAsk::REASON_GEAR) &&
                          std::string_view(Goals::DUNGEON_QUESTS_REASON) ==
                              std::string_view(DungeonAsk::REASON_QUESTS));
            if (!DungeonAsk::Request(bot, goal.target, goal.reason, {goal.units, goal.takes, goal.minutes}).empty())
                return false;
            NewRpgInfo::DoJoin join;
            join.asker = bot->GetGUID().GetCounter();
            join.deadline =
                static_cast<uint32>(GameTime::GetGameTime().count()) + NewRpgDoJoinAction::JOIN_GRACE_SECONDS;
            RpgStatus::Start(botAI, std::move(join), word);
            return true;
        }
        case GoalApply::Executor::Join:
        {
            // Its own purpose's way (groups and guilds WS12d): a bot whose purpose gathers, the asker or a member,
            // walks to the meeting place; no offer stands behind it, so nothing is answered
            if (std::optional<GroupPurposeMgr::ViewEntry> const purpose = GroupPurposeMgr::Instance().PurposeOf(bot);
                purpose && purpose->asker == goal.target)
            {
                // The asker's step city (WS12e): the same status walks to the capital the plan picked
                bool const city = purpose->asker == bot->GetGUID().GetCounter() &&
                                  purpose->state == GroupPurposeRules::State::Assembling &&
                                  purpose->step == static_cast<uint8>(AssemblyRules::Step::City);
                // Dungeons WD6a: a set-out party's member on its way in takes the same status again
                if (!GroupPurposeRules::StillMeeting(purpose->kind, purpose->state, purpose->step) &&
                    !GroupPurposeMgr::GoesIn(*purpose, bot) && (!city || !Placed(bot, goal.place, false)))
                    return false;
                NewRpgInfo::DoJoin join;
                if (city)
                    join.city = PositionOf(goal.place);
                join.asker = purpose->asker;
                join.deadline = purpose->deadline + NewRpgDoJoinAction::JOIN_GRACE_SECONDS;
                join.joined = true;
                RpgStatus::Start(botAI, std::move(join), word);
                return true;
            }
            // The take (groups and guilds WS12c): the asker's offer still in the bot's inbox and not answered yet; the
            // world thread seats the takers at the step's end and joins them, DO_JOIN waits for that. The way the
            // take names is the yards to the meeting place (shorter is seated first); another map is farthest
            std::shared_ptr<AssemblyMgr::Inbox const> const inbox = AssemblyMgr::Instance().CurrentInbox();
            std::vector<AssemblyMgr::OfferNote> const* const notes = OffersIn(*inbox, bot);
            AssemblyMgr::OfferNote const* note = nullptr;
            for (std::size_t index = 0; notes && !note && index < notes->size(); ++index)
                if ((*notes)[index].asker == goal.target)
                    note = &(*notes)[index];
            if (!note || Answered(botAI->planner, note->asker, note->serial))
                return false;
            float const way = note->map == bot->GetMapId() ? bot->GetExactDist(note->x, note->y, note->z)
                                                           : std::numeric_limits<float>::max();
            NewRpgInfo::DoJoin join;
            join.asker = note->asker;
            join.serial = note->serial;
            join.deadline = note->ends + NewRpgDoJoinAction::JOIN_GRACE_SECONDS;
            Goals::OfferAnswer const* answer = nullptr;
            if (goals.plan)
                for (Goals::OfferAnswer const& planned : goals.plan->ranked.offerAnswers)
                    if (planned.asker == note->asker && planned.serial == note->serial)
                        answer = &planned;
            SendAnswer(botAI, bot, note->asker, note->serial, true, way, goal.reason.c_str(),
                       goal.valuePerMinute * goal.minutes, answer);
            RpgStatus::Start(botAI, std::move(join), word);
            return true;
        }
        case GoalApply::Executor::Ask:
        {
            // An elite quest's request (groups and guilds WS3b): the want goes to the world thread (AssemblyMgr::Want,
            // which refuses what does not hold there), for the members the goal lacks, any role; WS20b (WS.80): the
            // band the quest groups' level gap below and above the party's level, its floor the level the slots were
            // counted at (EliteQuest::BandFloor). WS20b2 (WS.80): the goal walks to the ask's place first (AskPlace:
            // the offer's node, its target's on the bot's map, or the nearest ground within earshot of it that is not
            // deadly for the bot; none: no ask) and queues the want on arrival, the place it then stands at the
            // meeting place (NewRpgDoJoinAction::WalkToAsk); the deadline is the family's.
            // Assembly's memory, which the planner reads (Goals::EliteAskedOf), keeps a failed ask from being made
            // again. The bot waits as its own asker (DO_JOIN) until its purpose assembles, then while it does
            if (!goal.slots || !goal.target || !bot->IsAlive() || bot->GetMap()->Instanceable() ||
                !Placed(bot, goal.place, true))
                return false;
            uint8 const level = goal.bandLevel ? goal.bandLevel : static_cast<uint8>(bot->GetLevel());
            uint8 const gap = static_cast<uint8>(std::min<uint32>(QuestGroupConfigStorage().LevelGap, UINT8_MAX));
            std::optional<WorldPosition> const place = AskPlace(bot, goal.place, level, gap);
            if (!place)
                return false;
            uint32 const now = static_cast<uint32>(GameTime::GetGameTime().count());
            uint8 const top =
                static_cast<uint8>(std::min<uint32>(sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL), UINT8_MAX));
            AssemblyRules::WantOrder order =
                AssemblyRules::EliteWant(goal.target, goal.slots, Planner::EliteQuest::BandFloor(level, gap),
                                         Planner::EliteQuest::BandTop(level, gap, top), bot->GetMapId(),
                                         bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
            order.worth = goal.valuePerMinute * goal.minutes;
            order.workMinutes = goal.workMinutes;
            NewRpgInfo::DoJoin join;
            join.asker = bot->GetGUID().GetCounter();
            join.walk = *place;
            join.want = std::make_shared<AssemblyRules::WantOrder const>(std::move(order));
            // The walk is bounded by the offer's reach (the ask's bound), well within the family's deadline
            join.deadline = now + sPlayerbotAIConfig.Assembly.DeadlineSeconds + NewRpgDoJoinAction::JOIN_GRACE_SECONDS;
            RpgStatus::Start(botAI, std::move(join), word);
            return true;
        }
        case GoalApply::Executor::Travel:
            // ApplyTravelOrder's refusals: the route follower starts alive, on the ground and in the open world
            if (!Placed(bot, goal.place, false) || !bot->IsAlive() || bot->IsInFlight() ||
                bot->GetMap()->Instanceable())
                return false;
            RpgStatus::Start(botAI, RpgStatus::TripTo(PositionOf(goal.place)), word);
            return true;
        case GoalApply::Executor::Wait:
            RpgStatus::Start(botAI, NewRpgInfo::Rest{}, word);
            bot->SetStandState(UNIT_STAND_STATE_SIT);
            return true;
        case GoalApply::Executor::Bind:
        {
            // The planner's order names its innkeeper (the hearth goal's target); the bridge's set-hearth names none:
            // the entry picks
            NewRpgInternal::BindOrder order{.word = word};
            if (goal.source == GoalApply::Source::Planner)
            {
                order.innkeeper = goal.target;
                order.innRating = goal.innRating;
                order.homeRating = goal.homeRating;
            }
            return NewRpgInternal::StartBind(botAI, order);
        }
        case GoalApply::Executor::Errand:
        {
            // A sick bot with no errand in reach goes by its hearthstone (NR3); its errand at the inn comes next. A bot
            // at the no-option bound goes home the same way (planner-4 PW1)
            if (goal.source == GoalApply::Source::Planner && Goals::HearthErrandReason(goal.reason))
            {
                goals.notStarted.path = GoalApply::Refusal::Stone;
                return NewRpgInternal::StartSickHearth(botAI, word, goal.reason == Goals::BOUND_HEARTH_REASON);
            }
            // The planner's order names its vendor (for a bag the nearest that sells it); the bridge's names none
            NewRpgInternal::ErrandOrder order{.order = true, .word = word};
            if (goal.source == GoalApply::Source::Planner)
            {
                order.reason = goal.reason.c_str();
                // A stop of its own (NR14) names a trainer key, a mount vendor or a beast: the trip plans it as the
                // due need it is, not as an ordered vendor
                if (!Goals::OwnStopReason(goal.reason))
                    order.vendor = goal.target;
                else if (goal.reason == Goals::TRAINING_REASON && goal.trainerEntry)
                {
                    order.trainer = goal.trainerEntry;
                    order.trainerPlace = PositionOf(goal.place);
                }
                order.strengthGear = goal.reason == Goals::STRENGTH_GEAR_REASON;  // strength SG7: the buy trip
                if (goal.kind == Goals::GoalKind::BuyBag)
                {
                    std::shared_ptr<PlannerIndexes const> const indexes = IndexesReady() ? Indexes() : nullptr;
                    order.item = goal.target;
                    order.vendor = indexes ? NewRpgInternal::BagVendorOf(botAI, *indexes, goal.target) : 0;
                }
            }
            return NewRpgInternal::StartErrand(botAI, order);
        }
        default:
            return false;
    }
}

// The goal row, then one `quest_field option` row per route option of the ranking (questing-3 QT3c). A variation
// (questing-4 QU37c) writes its own goal row, with the draw's seed
void LogGoal(Player* bot, Goals::Ranked const& ranked, Goals::RoutePlan const& route,
             Goals::Option const* variation = nullptr, uint32 seed = 0)
{
    if (!WorldLog::Active())
        return;
    // Planner-4 PW8: one goal row per bot and update (GoalApply::TakeGoalRow); the doubled start's second row is none
    if (PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot);
        botAI && botAI->planner.goals && !GoalApply::TakeGoalRow(*botAI->planner.goals, WorldLog::NowMs()))
        return;
    for (GoalLog::Row const& row : variation ? GoalLog::VariationRows(ranked, *variation, seed) : GoalLog::Rows(ranked))
    {
        WorldLogFormat::Alternatives alternatives;
        for (GoalLog::Alt const& alt : row.alternatives)
            alternatives.Add({alt.choice, alt.value});
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Goal, row.choice, row.reason, row.value, alternatives,
                           row.ref);
    }
    for (GoalLog::OptionRow const& row : GoalLog::RouteOptionRows(ranked, route, bot->getRace(), bot->GetLevel()))
    {
        WorldLogFormat::Alternatives figures;
        for (GoalLog::Alt const& figure : row.figures)
            figures.Add({figure.choice, figure.value});
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField, "option", row.word, row.value, figures,
                           row.zone);
    }
}

// Strength (SG6, PLAN 3.3): the checkpoint's choice, one row by the plan that decides at the checkpoint (a Keep leaves
// the moment and the row to the next plan; SG7: a plan asked before the checkpoint made no choice, writes none and
// leaves the strength flag to the next plan). Choice the remedy or none, reason holds or why none (fine, no_remedy,
// bound, not_again), value the sum; the part with its lag, its level word with its price, and the minutes the earning
// or the way takes (Dungeons-2 WE9: for the choice `dungeon` the party's minutes), or for a trainer or riding visit
// (SG7, the SG6 review's note 2) `offered` 1 when the plan marked a trip for it, 0 when the needs made none due
void LogStrength(Player* bot, GoalApply::BotGoals const& goals)
{
    if (!goals.strengthDue || !goals.plan || !goals.plan->strengthAsked || !goals.plan->ranked.strength ||
        !WorldLog::Active())
        return;
    Goals::StrengthPlan const& plan = *goals.plan->ranked.strength;
    Strength::Choice const& choice = plan.choice;
    WorldLogFormat::Alternatives alternatives;
    if (choice.part)
    {
        alternatives.Add({Strength::PartWord(*choice.part), choice.lag});
        alternatives.Add(
            {Strength::LevelWord(Strength::LevelOf(*choice.part, plan.parts)), static_cast<float>(choice.cost)});
        if (choice.remedy == Strength::Remedy::Train || choice.remedy == Strength::Remedy::Ride)
        {
            std::vector<Goals::Option> const& options = goals.plan->ranked.options;
            bool const offered = std::any_of(options.begin(), options.end(),
                                             [](Goals::Option const& option) { return option.strength; });
            alternatives.Add({"offered", offered ? 1.0f : 0.0f});
        }
        else
            alternatives.Add({"minutes", choice.minutes});
    }
    // SG8 (SG.9): an earning without a circuit is not started; the row says so in place of holds
    std::string_view const reason = choice.remedy == Strength::Remedy::Earn && goals.plan->earnStops.empty()
                                        ? Strength::EarnEndWord(Strength::EarnEnd::NoCircuit)
                                        : Strength::ReasonWord(choice.reason);
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Strength, Strength::RemedyWord(choice.remedy), reason,
                       static_cast<float>(choice.sum), alternatives);
}

// Profession coverage WPC29 (WPC.22): the session's rows, `profession` `session`. At a checkpoint's decision without
// a session (a bot holding a profession): reason why none (SessionRules::ReasonWord), value the largest lag,
// alternatives that line's skill and reference, ref its skill line (WPC29f). At its
// start: reason lag or due, value the lag, alternatives the skill, its reference, the minutes it may run (working time
// and walk) and its kind (lap, fish or craft) with the walk's minutes, and for a catch-up trip (economy EC6b) its
// `zone` (the lap's walk is then the trip's travel minutes); ref the skill line. At its end: reason the end
// (GoalApply::SessionEndWord), value the skill points gained, alternatives the minutes it ran and the lag it was for;
// ref the skill line
constexpr char const* SESSION_WORD = "session";

double SessionMinutes(GoalApply::SessionRun const& run)
{
    return static_cast<double>(getMSTimeDiff(run.startedMs, getMSTime())) /
           static_cast<double>(MINUTE * IN_MILLISECONDS);
}

void LogSession(Player* bot, GoalApply::BotGoals const& goals)
{
    if (!goals.sessionDue || !goals.plan || !goals.plan->sessionAsked || !goals.plan->ranked.session ||
        !WorldLog::Active())
        return;
    Goals::SessionPlan const& plan = *goals.plan->ranked.session;
    if (plan.verdict.chosen || !plan.held)
        return;
    // WPC29f: the row's line is the held profession with the largest lag (the first held at none), with its skill and
    // reference from the plan's path, so a report reads a reference for every holder
    SessionRules::SkillState const* about = nullptr;
    if (goals.path)
        for (SessionRules::SkillState const& state : goals.path->session)
            if (!about ||
                SessionRules::Lag(state.reference, state.value) > SessionRules::Lag(about->reference, about->value))
                about = &state;
    WorldLogFormat::Alternatives alternatives;
    if (about)
    {
        alternatives.Add({"skill", static_cast<float>(about->value)});
        alternatives.Add({"reference", static_cast<float>(about->reference)});
    }
    // EC2: with no session possible or none giving a point, per kind the cause code (SessionRules::Cause)
    if (plan.verdict.reason == SessionRules::Reason::NothingPossible ||
        plan.verdict.reason == SessionRules::Reason::NoPoint)
        for (std::size_t kind = 0; kind < SessionRules::KIND_COUNT; ++kind)
            alternatives.Add({SessionRules::KindWord(static_cast<SessionRules::SessionKind>(kind)),
                              static_cast<float>(plan.verdict.cause[kind])});
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Profession, SESSION_WORD,
                       SessionRules::ReasonWord(plan.verdict.reason), static_cast<float>(plan.verdict.lag),
                       alternatives, about ? about->skill : 0);
}

void LogSessionStart(Player* bot, GoalApply::SessionRun const& run, Goals::SessionPlan const& plan)
{
    if (!WorldLog::Active())
        return;
    WorldLogFormat::Alternatives alternatives;
    alternatives.Add({"skill", static_cast<float>(run.startValue)});
    alternatives.Add({"reference", static_cast<float>(run.reference)});
    alternatives.Add({"minutes", static_cast<float>(run.minutes)});
    alternatives.Add({SessionRules::KindWord(run.kind), static_cast<float>(plan.chosen.walkMinutes)});
    if (plan.chosen.zone)
        alternatives.Add({"zone", static_cast<float>(plan.chosen.zone)});
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Profession, SESSION_WORD,
                       SessionRules::ReasonWord(plan.verdict.reason), static_cast<float>(plan.verdict.lag),
                       alternatives, run.skill);
}

void LogSessionEnd(PlayerbotAI* botAI, GoalApply::SessionRun const& run, GoalApply::SessionEnd end)
{
    if (!WorldLog::Active())
        return;
    Player* bot = botAI->GetBot();
    uint32 const value = bot->GetSkillValue(run.skill);
    WorldLogFormat::Alternatives alternatives;
    alternatives.Add({"minutes", static_cast<float>(SessionMinutes(run))});
    alternatives.Add({"lag", static_cast<float>(SessionRules::Lag(run.reference, run.startValue))});
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Profession, SESSION_WORD, GoalApply::SessionEndWord(end),
                       value > run.startValue ? static_cast<float>(value - run.startValue) : 0.0f, alternatives,
                       run.skill);
}

// A plan decides (a Take, a Replan, the idle step's full choice): its moments are spent, and the strength flag when
// the plan made the checkpoint's choice; a plan asked before the checkpoint asks the next one, which makes it (SG7).
// The session's flag the same way (WPC29), its no-session row written by the plan that decides
void SpendPlanMoments(PlayerbotAI* botAI, GoalApply::BotGoals& goals)
{
    GoalApply::SpendMoments(goals);
    if (GoalApply::SpendStrength(goals))
        botAI->planner.AskPlan(ASK_SITUATION);
    LogSession(botAI->GetBot(), goals);
    if (GoalApply::SpendSession(goals))
        botAI->planner.AskPlan(ASK_SITUATION);
}

// Strength SG8 (PLAN 3.6): the minutes an earning has run (its scope's clock: the start 0, a test's age before it)
double EarnMinutes(GoalApply::StrengthRun const& run)
{
    return static_cast<double>(getMSTimeDiff(run.startedMs, getMSTime())) /
           static_cast<double>(MINUTE * IN_MILLISECONDS);
}

// The earning's progress now (PLAN 3.6): the purse its part pays from, and what the goods the bot would sell fetch
// (its item usage: an auction good at the better of a vendor's price and a listing's proceeds, a vendor good at the
// vendor's price). Map thread; one pass over the bags, no query: at a lap's end and the earning's end only
double EarnProgress(PlayerbotAI* botAI, GoalApply::EarnRun const& earn)
{
    Player* bot = botAI->GetBot();
    AiObjectContext* context = botAI->GetAiObjectContext();
    Market::View const market = MarketView();
    double goods = 0.0;
    for (ItemUsage const usage : {ITEM_USAGE_VENDOR, ITEM_USAGE_AH})
        for (Item* item :
             AI_VALUE2(std::vector<Item*>, "inventory items", "usage " + std::to_string(static_cast<uint32>(usage))))
        {
            ItemTemplate const* proto = item ? item->GetTemplate() : nullptr;
            if (!proto || !WorldTravel::InGeneralSlot(bot, item))
                continue;
            double const each = usage == ITEM_USAGE_AH ? market.SaleOf(proto->ItemId, proto->SellPrice)
                                                       : static_cast<double>(proto->SellPrice);
            goods += each * item->GetCount();
        }
    return Strength::Progress(Strength::EarnPurse(earn.scope, bot->GetMoney(), earn.reserve), goods);
}

// The earning that holds the slot and has no end yet; nullptr for any other goal
GoalApply::StrengthRun* RunningEarn(PlayerbotAI* botAI)
{
    GoalApply::BotGoals* goals = botAI->planner.goals.get();
    if (!goals || !goals->strengthRun || !goals->strengthRun->earn ||
        goals->slot.Query().startedMs != goals->strengthRun->startedMs ||
        goals->strengthRun->earn->end != Strength::EarnEnd::Running)
        return nullptr;
    return &*goals->strengthRun;
}

// Dungeons-2 WE9: the reason of a dungeon's end row (LogStrengthEnd), however the request or the party ended
constexpr std::string_view STRENGTH_DUNGEON_END = "ended";

// Strength SG7 (PLAN 3.4): a buy trip's end, before its memory (GoalApply::NoteStrengthEnd), however it ended: one
// strength row, choice buy, reason bought, no_offer or ended (Strength::BuyEndOf), value the copper its gear purchases
// cost; the slots bought and the lag it was for. The trip's state ends with any strength goal. SG8: an earning's end
// the same way, choice earn, reason reached, short or ended (Strength::EarnEndWord), value the copper gained (purse
// and goods now, less at its start); the minutes it ran and the lag it was for. Dungeons-2 WE9: a dungeon's end (the
// request refused, the join's grace passed, the party done or left), choice dungeon, reason ended, value the minutes
// the goal ran since its start (EarnMinutes reads any strength run's clock); the lag it was for. `behind`: the strength
// goal waited behind an interlude and a new goal replaces it
void LogStrengthEnd(PlayerbotAI* botAI, GoalApply::BotGoals const& goals, bool behind = false)
{
    if (!goals.strengthRun || (!behind && goals.slot.Query().startedMs != goals.strengthRun->startedMs))
        return;
    BankMail::StrengthTrip& trip = botAI->bankMail.strengthTrip;
    Strength::Choice const& choice = goals.strengthRun->choice;
    if (choice.remedy == Strength::Remedy::Earn && goals.strengthRun->earn && WorldLog::Active())
    {
        GoalApply::EarnRun const& earn = *goals.strengthRun->earn;
        WorldLogFormat::Alternatives alternatives;
        alternatives.Add({"minutes", static_cast<float>(EarnMinutes(*goals.strengthRun) - earn.scope.startMinutes)});
        alternatives.Add({"lag", choice.lag});
        WorldLog::Decision(botAI->GetBot(), WorldLogFormat::DecisionKind::Strength,
                           Strength::RemedyWord(Strength::Remedy::Earn), Strength::EarnEndWord(earn.end),
                           static_cast<float>(EarnProgress(botAI, earn) - earn.startProgress), alternatives);
    }
    if (choice.remedy == Strength::Remedy::Buy && WorldLog::Active())
    {
        WorldLogFormat::Alternatives alternatives;
        alternatives.Add({"slots", static_cast<float>(trip.purchases)});
        alternatives.Add({"lag", choice.lag});
        WorldLog::Decision(botAI->GetBot(), WorldLogFormat::DecisionKind::Strength,
                           Strength::RemedyWord(Strength::Remedy::Buy),
                           Strength::BuyEndWord(Strength::BuyEndOf(trip.reached, trip.purchases)),
                           static_cast<float>(trip.spent), alternatives);
    }
    if (choice.remedy == Strength::Remedy::Dungeon && WorldLog::Active())
    {
        WorldLogFormat::Alternatives alternatives;
        alternatives.Add({"lag", choice.lag});
        WorldLog::Decision(botAI->GetBot(), WorldLogFormat::DecisionKind::Strength,
                           Strength::RemedyWord(Strength::Remedy::Dungeon), STRENGTH_DUNGEON_END,
                           static_cast<float>(EarnMinutes(*goals.strengthRun)), alternatives);
    }
    trip = BankMail::StrengthTrip{};
}

// The route goal's row again, for the route a new plan gave the running goal (questing WQ18b part 3), so the log shows
// which goal the bot follows after a pickup's plan: due once the plan's switch is done, only where the route goal
// still holds the slot (questing-3 QT13, GoalApply::RouteRowDue), written when the new route's first order starts
// (planner-2 PT9, WriteRouteRow), so it names a goal the bot holds. A plan that keeps the running order writes no goal
// row (its `quest_field kept_*` row says so, MarkOrderKept): the goal's last row still names what the bot does. The
// option is the held goal's, near or far (questing-3 QT3b, GoalApply::RouteOptionOf)
void LogRouteGoal(Player* bot, Goals::GoalPlan const& plan, uint32 target)
{
    Goals::Ranked const& ranked = plan.ranked;
    std::size_t const index = GoalApply::RouteOptionOf(ranked, target);
    if (index < ranked.options.size())
        LogGoal(bot, GoalApply::ChosenFirst(ranked, index), plan.route);
}

// Planner-2 PT9: the route's goal row, where the new route's first order or step starts (StartRoute, StartFar): once,
// from the plan the bot holds now (a later plan took the flag with its route)
void WriteRouteRow(Player* bot, GoalApply::BotGoals& goals)
{
    if (GoalApply::TakeRouteRow(goals) && goals.plan)
        LogRouteGoal(bot, *goals.plan, goals.slot.Query().target);
}

// The quest places a plan left out because awareness calls their ground deadly for the bot (questing-2 QS16b): one
// row for the fields with their count, at most once a minute per bot (the hubs' and camps' row went with the circuit,
// questing-3 QT6b)
constexpr uint32 DANGER_ROW_MS = 60 * IN_MILLISECONDS;

void LogDangerLeft(Player* bot, GoalApply::BotGoals& goals, Goals::GoalPlan const& plan)
{
    std::uint32_t const fields = plan.route.deadlyFields;
    if (!fields)
        return;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    if (goals.dangerLoggedMs && getMSTimeDiff(goals.dangerLoggedMs, now) < DANGER_ROW_MS)
        return;
    goals.dangerLoggedMs = now;
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField, "field", "danger", static_cast<float>(fields));
}

// Questing-2 QS24c: the quest route on nodes as an applied plan built it, one `route` row per plan whose build
// searched: reason (Goals::RouteWord, the first that holds) `no_way` (the first search failed), `cut_short` (QS24d: a
// later step's search failed, the route holds the stops before it), `unreached` (open needs no node holds: QS24b's
// gap, also a need whose objective has no known place at all) or `ok`; value the count unreached; alternatives the
// first order's node and up to two unreached quests; ref what the tie decided of the first stop (questing-3 QT34,
// NodeRoute::TieWord: 0 nothing, 1 work at hand, 2 yellow hand-ins, 3 the shorter walk, 4 the stop under way, QT37,
// 5 a begun quest, 6 the draw among equal new starts in the bot's zone, QU48).
// A tie of 7 (a wanted need) writes a second row, `tie_service`, with the service it counted on: reason its errand
// kind, value its yards from the stop's point, alternatives its creature entry and the first order's node.
// A plan whose first order is a hand-in, take or field stop other than the running one also writes `first_hand_in`,
// `first_take` or `first_field` (planner PN4, PN.11): reason the tie's word, a need tie's `need_<errand kind>`; value
// 0; alternatives the stop's quest and node; ref the tie. The watch says it (WatchWords.h). Not while an interlude
// (an errand) holds the goal slot (PW10)
// Planner-3 PV8: a plan that compared routes for its first stop (NodeRoute::ComparedRoutes, the best first stops'
// whole routes) writes one `compared` row per route after `route`: reason its first stop's word (QuestOrderWordName),
// value its worth at the common time (the shortest route's minutes), alternatives its first node, minutes, worth and
// next two nodes (0: none); ref 1 for the route taken
// With the node targets final but not published (no dataset, refused, failed; the server log holds the cause) every
// plan writes reason `no_nodes`: no route is built and no field order given
constexpr std::size_t ROUTE_ROW_QUESTS = 2;

void LogFirstStop(Player* bot, GoalApply::RouteGoal const& held, Goals::RoutePlan const& route, bool interlude)
{
    // An errand holds the slot (PW10): the plan is only the quest goal's candidate and the order is planned again at
    // the errand's end, so its first stop is no route taken
    if (interlude || route.orders.empty() || held.farOrder)
        return;
    QuestOrder const& first = route.orders.front();
    if (first.word == QuestOrderWord::Way || first.expected.empty() ||
        (held.running && SameOrder(first, *held.running)))
        return;
    QuestOrderNeed need = first.expected.front();
    char const* choice = need.objective == ORDER_HAND_IN ? "first_hand_in" : "first_take";
    if (first.word == QuestOrderWord::Field)
    {
        choice = "first_field";
        for (QuestOrderNeed const& work : first.expected)
            if (work.objective != ORDER_HAND_IN && work.objective != ORDER_TAKE)
            {
                need = work;
                break;
            }
    }
    std::string reason = NodeRoute::TIE_WORDS[route.tie];
    if (route.tieService)
        reason = std::string("need_") + WorldTravel::ErrandKindName(route.tieService->Kind);
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField, choice, reason, 0.0f,
                       {{"quest", static_cast<float>(need.quest)}, {"node", static_cast<float>(first.node)}},
                       route.tie);
}

void LogRoute(Player* bot, GoalApply::RouteGoal const& held, Goals::GoalPlan const& plan, bool interlude)
{
    Goals::RoutePlan const& route = plan.route;
    if (!route.walkCalls)
    {
        if (!Nodes())
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField, "route", "no_nodes", 0.0f);
        return;
    }
    WorldLogFormat::Alternatives alternatives;
    alternatives.Add({"node", route.orders.empty() ? 0.0f : static_cast<float>(route.orders.front().node)});
    std::vector<std::uint32_t> quests;
    for (QuestOrderNeed const& need : route.unreached)
        if (quests.size() < ROUTE_ROW_QUESTS && std::find(quests.begin(), quests.end(), need.quest) == quests.end())
            quests.push_back(need.quest);
    for (std::uint32_t const quest : quests)
        alternatives.Add({"quest", static_cast<float>(quest)});
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField, "route", Goals::RouteWord(route),
                       static_cast<float>(route.unreached.size()), alternatives, route.tie);
    for (Goals::RouteCompared const& compared : route.compared)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField, "compared", QuestOrderWordName(compared.word),
                           compared.worthAtCommon,
                           {{"node", static_cast<float>(compared.node)},
                            {"minutes", compared.minutes},
                            {"worth", compared.worth},
                            {"next", static_cast<float>(compared.next)},
                            {"next2", static_cast<float>(compared.next2)}},
                           compared.taken ? 1 : 0);
    if (route.tieService)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField, "tie_service",
                           WorldTravel::ErrandKindName(route.tieService->Kind), route.tieServiceYards,
                           {{"entry", static_cast<float>(route.tieService->Entry)},
                            {"node", route.orders.empty() ? 0.0f : static_cast<float>(route.orders.front().node)}});
    LogFirstStop(bot, held, route, interlude);
}

// The published data a goals job needs: the indexes, the quest index and the node targets once they are final
// (questing-2 QS24c: the job waits for them as for the indexes; until then the bot takes the fallback's pick)
bool GoalsDataReady() { return IndexesReady() && QuestsReady() && !NodeTargetsPending(); }

// The share of each quest's work the bot has left (QuestFields::WorkLeft), from its log and the shared index; a quest
// the bot does not hold, or an index still building, counts as all its work left
std::function<float(uint32)> WorkLeftOf(Player* bot)
{
    std::shared_ptr<QuestIndex const> quests = QuestsReady() ? Quests() : nullptr;
    std::vector<QuestSlot> slots;
    FillSlots(bot, slots);
    return [quests = std::move(quests), slots = std::move(slots)](uint32 quest)
    {
        QuestRecord const* record = quests ? quests->Find(quest) : nullptr;
        auto const slot =
            std::find_if(slots.begin(), slots.end(), [quest](QuestSlot const& held) { return held.quest == quest; });
        return record && slot != slots.end() ? QuestFields::WorkLeft(*record, *slot) : 1.0f;
    };
}

// One option started as the bot's goal (GoalApply::StartActive); its row shows the ranking with it first. A goal (no
// interlude) starts its run anew, and does not start while its key stalled (log: the
// signature at this plan). An interlude keeps the run and progress of the goal it interrupts
GoalApply::StartResult StartOption(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals,
                                   Goals::Option const& option, std::size_t index, uint32 now, uint64 log,
                                   QuestTests const& tests, char const* word,
                                   std::optional<uint32> variationSeed = std::nullopt)
{
    GoalApply::Active goal = GoalApply::FromOption(option, GoalApply::Source::Planner, now);
    if (!GoalApply::MayReplace(goals.slot.Query(), goal.source))
    {
        goals.notStarted = {GoalApply::Refusal::Replace, GoalApply::Executor::None};  // planner-4 PW1
        return GoalApply::StartResult::Refused;
    }
    if (GoalApply::RetryWaits(goals, goal.kind, now) ||
        GoalApply::MissedWaits(goals, goal, bot->GetLevel(), now, bot->GetMoney()))
    {
        retrySkips.fetch_add(1, std::memory_order_relaxed);
        return GoalApply::StartResult::Retry;
    }
    // NQ29: a pressing or blocking need over an order under way ends it (GoalApply::NoteReplan); the work its quests
    // had left goes on the need row below
    bool const endsOrder = option.level >= Goals::NeedLevel::Pressing && GoalApply::OrderUnderWay(goals);
    float const workLeft = endsOrder ? GoalApply::MostWorkLeft(*goals.route.running, WorkLeftOf(bot)) : 0.0f;
    GoalApply::Executor const executor = GoalApply::ExecutorFor(goal, ReachOf(bot, goal, tests));
    uint64 const key = GoalApply::GoalKey(goal, executor);
    goals.notStarted = {GoalApply::Refusal::Start, executor};  // planner-4 PW1: StartGoal's steps narrow the path
    // NQ5: an errand or bind that cannot start this second is no refusal: nothing is waited for or blocked
    char const* const blocked = executor == GoalApply::Executor::Errand || executor == GoalApply::Executor::Bind
                                    ? NewRpgInternal::ErrandBlocked(botAI)
                                    : nullptr;
    if (blocked)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "not_yet", blocked,
                           static_cast<float>(goal.kind));
    // Planner-3 PV3 (PV.1): the route cannot start while a live entry refuses a start where the bot stands (its
    // order's walk would be refused at once, SpotEnd::Refused): no failure and no block, the next plan tries again
    bool const startRefused = executor == GoalApply::Executor::Route && StartRefusedHere(botAI, bot);
    // Strength SG8 (PLAN 3.6): an interlude keeps the strength goal it interrupts (the needs' trip does not end an
    // earning): its run is set aside while the goal's status hands over and given back once the interlude holds
    std::optional<GoalApply::StrengthRun> aside = GoalApply::SetStrengthAside(goals, goal.kind);
    GoalApply::StartResult const result = GoalApply::StartActive(
        goals, goal.kind, executor,
        {key, log, XpNow(bot), true, now, BlockMs(), GainNow(bot, goal.kind), blocked != nullptr || startRefused},
        [&] { return StartGoal(botAI, bot, goals, goal, executor, tests, word); });
    if (result != GoalApply::StartResult::Started && aside)
        goals.strengthRun = std::move(aside);
    NoteStalled(bot, goals);
    if (result == GoalApply::StartResult::Stalled)
        stalledSkips.fetch_add(1, std::memory_order_relaxed);
    if (result == GoalApply::StartResult::Refused)
        GoalApply::NoteRefused(goals, goal, bot->GetLevel(), now);
    if (result != GoalApply::StartResult::Started)
        return result;
    // NQ29: the need row (world-log upkeep need_<level>): an option a need made started, the option's reason, the most
    // work a quest of the order it ended had left (ref 1; 0 and ref 0 when it ended none)
    if (option.level != Goals::NeedLevel::None)
        WorldLog::Decision(
            bot, WorldLogFormat::DecisionKind::Upkeep, std::string("need_") + WorldTravel::NeedLevelWord(option.level),
            Goals::LogWord(option.reason.empty() ? "none" : option.reason), workLeft, {}, endsOrder ? 1 : 0);
    goals.bagBought = false;  // a new order buys its own bag (OrderedBag)
    goals.ownStopDone = false;
    goals.sold = false;
    if (!aside && !Goals::IsInterlude(goal.kind))  // strength SG8: one that waited behind an interlude, replaced
        LogStrengthEnd(botAI, goals, true);
    goals.slot.Set(std::move(goal));
    // Strength SG6: its end remembers the choice; SG8: the progress an earning starts from
    if (GoalApply::StartStrength(goals, option, now, std::move(aside)))
        goals.strengthRun->earn->startProgress = EarnProgress(botAI, *goals.strengthRun->earn);
    // Profession coverage WPC29: the session under way goes on, ends (its end row) or a checkpoint's begins
    GoalApply::SessionStart const session = GoalApply::StartSession(goals, option, now);
    if (session.ended)
        LogSessionEnd(botAI, *session.ended, session.end);
    if (session.began && goals.sessionRun && goals.plan && goals.plan->ranked.session)
        LogSessionStart(bot, *goals.sessionRun, *goals.plan->ranked.session);
    GoalApply::ArrivedAsNear(goals, option.target);  // questing-3 QT5a: a far goal started at its place
    if (goals.plan && variationSeed)
        LogGoal(bot, goals.plan->ranked, goals.plan->route, &option, *variationSeed);
    else if (goals.plan)
        LogGoal(bot, GoalApply::ChosenFirst(goals.plan->ranked, index), goals.plan->route);
    return result;
}

// What the plan's best option met when nothing started (NoteNotStarted); kind None: the plan had no option
struct FirstRefusal
{
    GoalApply::StartResult result{GoalApply::StartResult::Refused};
    Goals::GoalKind kind{Goals::GoalKind::None};
    std::size_t options{0};     // the plan's ranked options (WT63e: GoalApply::NotStartedReason)
    bool stalled{false};        // an option met its stalled key
    GoalApply::NotStarted why;  // planner-4 PW1: the path that refused the best option
};

// Assembly's offers the plan answered and the bot has not (groups and guilds WS12c): declined with the plan's reason,
// or for a ranked Join that did not start with Goals::UntakenWord's. A ranked Join waits while the plan is still to be
// applied (waitForApply: the idle step applies it after TakeGoals; answered there it could not start)
void DeclineOffers(PlayerbotAI* botAI, Player* bot, Goals::Ranked const& ranked, bool waitForApply,
                   bool targetInHand = false)
{
    for (Goals::OfferAnswer const& offer : ranked.offerAnswers)
        if (!(waitForApply && offer.reason.empty()) && !Answered(botAI->planner, offer.asker, offer.serial))
            SendAnswer(
                botAI, bot, offer.asker, offer.serial, false, 0.0f,
                offer.reason.empty() ? Goals::UntakenWord(ranked, offer.asker, targetInHand) : offer.reason.c_str(),
                offer.worth, &offer);
}

// The plan's best option that can start; a plan starts at most one new goal
bool ApplyPlan(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals, uint32 now, QuestTests const& tests,
               char const* word = WorldLog::STATUS_REASON_OTHER, FirstRefusal* first = nullptr)
{
    if (!goals.plan)
        return false;
    goals.planUsed = true;
    Goals::Ranked const& ranked = goals.plan->ranked;
    if (!ranked.ok)
        return false;
    uint64 const log = LogNow(bot);
    if (first)
        first->options = ranked.options.size();
    for (std::size_t i = 0; i < ranked.options.size(); ++i)
    {
        GoalApply::StartResult const result =
            StartOption(botAI, bot, goals, ranked.options[i], i, now, log, tests, word);
        if (result == GoalApply::StartResult::Started)
        {
            DeclineOffers(botAI, bot, ranked, false);
            return true;
        }
        if (!first)
            continue;
        if (!i)
        {
            first->result = result;
            first->kind = ranked.options[i].kind;
            first->why = goals.notStarted;
        }
        first->stalled = first->stalled || result == GoalApply::StartResult::Stalled;
    }
    DeclineOffers(botAI, bot, ranked, false);
    return false;
}

// The executor holds a target of the running order: a creature it fights, loot, an object it uses
bool TargetInHand(PlayerbotAI* botAI, GoalApply::BotGoals const& goals)
{
    NewRpgInfo::DoQuest const* doing = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data);
    return goals.route.running && doing && doing->order && !doing->targetGuid.IsEmpty() &&
           SameOrder(doing->order->order, *goals.route.running);
}

// Groups-guilds WS20a2 (WS.78): the running status against the fresh plan (GoalApply::YieldAtPlan) with its inputs: an
// offer's Join that leads, a transport under the bot, an errand at its stop (its vendor or trainer in hand)
GoalApply::StatusYield YieldOf(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals const& goals)
{
    GoalApply::StatusAtPlan at;
    at.status = static_cast<uint32>(botAI->rpgInfo.GetStatus());
    at.joinLeads = goals.plan && goals.plan->ranked.ok && Goals::OfferJoinLeads(goals.plan->ranked);
    at.aboard = bot->GetTransport() != nullptr;
    NewRpgInfo::Errands const* errands = std::get_if<NewRpgInfo::Errands>(&botAI->rpgInfo.data);
    at.targetInHand = errands && errands->arrived;
    // Groups-2 GR16 (GR.9): a company member's own need whose wish went leads the fresh plan and is not running yet;
    // the board is read for a company member only (U2: a bot whose company ended keeps an inert entry)
    Group const* group = bot->GetGroup();
    if (group && CompanyWishes::Board::Instance().Any() && goals.plan && goals.plan->ranked.ok &&
        !goals.plan->ranked.options.empty())
        if (std::optional<GroupPurposeMgr::ViewEntry> const purpose = GroupPurposeMgr::Instance().PurposeOf(bot);
            purpose && purpose->kind == GroupPurposeRules::Kind::Company)
        {
            CompanyWishes::Errand const going =
                CompanyWishes::Board::Instance().Going(bot->GetGUID().GetRawValue(), group->GetGUID().GetCounter());
            Goals::Option const& first = goals.plan->ranked.options.front();
            GoalApply::Active const& running = goals.slot.Query();
            at.wishGoes = going.kind && static_cast<uint8>(first.kind) == going.kind && first.reason == going.reason &&
                          !(running.kind == first.kind && running.reason == first.reason);
        }
    return GoalApply::YieldAtPlan(at);
}

// What the plan's switch weighs (Goals::ReplanDecision): the current goal, the held plan, the moments, the bot's
// weights, the order under way and the variation's draw
Goals::ReplanInput ReplanInputOf(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals const& goals,
                                 Goals::Delta const& moments)
{
    GoalApply::Active const& current = goals.slot.Query();
    Goals::ReplanInput in;
    in.current = {current.kind, current.target, current.valuePerMinute, false, false, current.targetType};
    in.fresh = &goals.plan->ranked;
    in.delta = moments;
    // NQ8, NQ32: the plan's errand for a need at hand is the opportunity the replan picks up (a plan holds one errand)
    for (Goals::Option const& option : goals.plan->ranked.options)
        if (option.kind == Goals::GoalKind::Errand)
        {
            in.delta.needAtHand = Goals::NeedAtHand(option, bot->GetSpeed(MOVE_RUN));
            break;
        }
    Snapshot traits;
    traits.traits = BotTraitMgr::instance().Find(bot->GetGUID().GetCounter());
    in.weights = Goals::FromTraits(traits);
    // Questing-4 QU34: the order under way and the work its quests have left, from the bot's log and the shared index;
    // a quest the bot does not hold, or an index still building, counts as all its work left
    in.orderRuns = GoalApply::OrderUnderWay(goals);
    if (in.orderRuns)
    {
        in.finishFirst = GoalApply::FinishesFirst(*goals.route.running, WorkLeftOf(bot));
        in.targetInHand = TargetInHand(botAI, goals);
    }
    // Questing-4 QU37c: the variation's draw
    in.botKey = bot->GetGUID().GetCounter();
    in.ordersDone = goals.ordersDone;
    in.variationTaken = goals.variationTaken;
    return in;
}

// A switch's chosen option starts (ConsiderSwitch, StartHeldVariation): a plan starts at most one new goal
GoalApply::StartResult StartReplan(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals,
                                   Goals::Replan const& replan, uint32 now, QuestTests const& tests)
{
    Goals::Ranked const& ranked = goals.plan->ranked;
    std::size_t index = 0;
    while (index < ranked.options.size() && !Goals::SameTarget(ranked.options[index], *replan.chosen))
        ++index;
    GoalApply::StartResult const result = StartOption(botAI, bot, goals, *replan.chosen, index, now, LogNow(bot), tests,
                                                      SWITCH_WORD, replan.variationSeed);
    GoalApply::NoteReplan(goals, replan, result == GoalApply::StartResult::Started);
    if (result != GoalApply::StartResult::Started)
    {
        NoteNotStarted(bot, result, replan.chosen->kind, goals.notStarted);
        return result;
    }
    goals.variationTaken = goals.variationTaken || replan.variationSeed.has_value();
    goals.planUsed = true;
    goalSwitches.fetch_add(1, std::memory_order_relaxed);
    return result;
}

// Planner PN24 (PN.32): a checkpoint whose ask the route held reads the held plan: its variation draw (Goals::
// HeldVariation), before the route's next order. True: the variation started. The moments stay for the next plan,
// which draws the same at the same checkpoint
bool StartHeldVariation(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals, uint32 now,
                        QuestTests const& tests)
{
    if (!goals.plan)
        return false;
    std::optional<Goals::Replan> const replan =
        Goals::HeldVariation(ReplanInputOf(botAI, bot, goals, GoalApply::MomentsOf(goals)));
    return replan && replan->chosen &&
           StartReplan(botAI, bot, goals, *replan, now, tests) == GoalApply::StartResult::Started;
}

// Planner-4 PW4: a sickness rest's fresh plan, one row per plan while the bot's own status rests it out (upkeep
// sick_answer): the answer word, the sickness seconds left; alternatives the plan's first option's kind (value: the
// options), the slot's goal kind before the plan (value 1: held), why (the replan's reason or the start's word; value
// its number) and the slot's goal kind after the plan (value 1: the plan adopted the rest, GoalApply::AdoptsSickRest)
void WriteSickAnswer(Player* bot, GoalApply::BotGoals const& goals, std::string_view answer, char const* before,
                     std::string_view why, int whyValue, bool adopted)
{
    if (!WorldLog::Active())
        return;
    Aura const* sickness = bot->GetAura(Upkeep::SPELL_RESURRECTION_SICKNESS);
    float const seconds =
        sickness ? static_cast<float>(std::max<int32>(sickness->GetDuration(), 0)) / IN_MILLISECONDS : 0.0f;
    std::vector<Goals::Option> const* options = goals.plan ? &goals.plan->ranked.options : nullptr;
    bool const any = options && !options->empty();
    GoalApply::Active const& after = goals.slot.Query();
    bool const held = std::string_view(before) != "none";
    WorldLog::Decision(
        bot, WorldLogFormat::DecisionKind::Upkeep, "sick_answer", answer, seconds,
        {{any ? Goals::KindWord(options->front().kind) : "none", options ? static_cast<float>(options->size()) : 0.0f},
         {before, held ? 1.0f : 0.0f},
         {why.empty() ? std::string_view("none") : why, static_cast<float>(whyValue)},
         {after.Is() ? Goals::KindWord(after.kind) : "none", adopted ? 1.0f : 0.0f}});
}

// A fresh plan (GoalApply::OnFreshPlan): for a planner goal ReplanDecision says stay, switch or pick up, and a switch
// starts the chosen option at once; during a fallback status the plan's best option starts the same way. The start
// ends the running status as interrupted; an option that cannot start ends nothing (counted). A sickness rest the
// bot's own status started is adopted: the SickWait goal and its row, the status runs on; also after a plan that
// started nothing else (planner-4 PW4: a first option that cannot start, a replan that stays over the goal the sickness
// interrupted). `orderReplacedNow`: this plan replaced the running order (planner PN7: the walk goes on, no stop for an
// errand)
void ConsiderSwitch(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals, uint32 now, QuestTests const& tests,
                    bool orderReplacedNow)
{
    // Questing-4 QU35 (review note 2): the moments since the last plan that decided; a Keep leaves them to the next
    Goals::Delta const moments = GoalApply::MomentsOf(goals);
    NewRpgStatus const status = botAI->rpgInfo.GetStatus();
    bool const sickRest = status == RPG_REST && bot->HasAura(Upkeep::SPELL_RESURRECTION_SICKNESS);
    // Groups-guilds WS20a: the status rule (YieldAtPlan)
    bool const breaks = YieldOf(botAI, bot, goals) == GoalApply::StatusYield::Breaks;
    // WS20a2 (WS.78): a trip or an errand's walk breaks only for a leading offer's Join, which starts now whoever
    // started the trip (the planner, a fallback, an order); the status ends `replaced`. A start that is refused (a
    // bridge goal) answers busy below
    bool const joinEnds = breaks && GoalApply::STATUS_BREAKS[status] == GoalApply::StatusBreak::Join;
    GoalApply::FreshPlan const fresh = GoalApply::OnFreshPlan(goals, breaks, sickRest);
    char const* const before = goals.slot.Query().Is() ? Goals::KindWord(goals.slot.Query().kind) : "none";
    // Planner-4 PW4: the sickness rest becomes the plan's SickWait goal (GoalApply::AdoptSickRest) with its goal row
    auto const adoptRest = [&](bool started) -> bool
    {
        if (!GoalApply::AdoptSickRest(goals, breaks, sickRest, started, now))
            return false;
        Goals::Ranked const& ranked = goals.plan->ranked;
        LogGoal(bot, GoalApply::ChosenFirst(ranked, GoalApply::SickWaitIndex(ranked)), goals.plan->route);
        goalsApplied.fetch_add(1, std::memory_order_relaxed);
        return true;
    };
    // A test bot's trace (WT63c): what the fresh plan did; verdict -1 = no replan, result -1 = no start tried
    auto const probe = [&](int verdict, std::string const& reason, Goals::Option const* chosen, int result)
    {
        if (TestProbe::On(botAI->testConstraints))
            LOG_INFO("playerbots",
                     "[Probe] {} switch fresh {} status {} situation {} verdict {} reason {} chosen {}:{} "
                     "result {}",
                     bot->GetName(), static_cast<int>(fresh), static_cast<int>(status), moments.situation, verdict,
                     reason, chosen ? static_cast<int>(chosen->kind) : -1, chosen ? chosen->target : 0, result);
    };
    if (joinEnds)
    {
        // Only the leading Join: a refused start keeps the trip, it never starts another option in its place
        Goals::Option const& join = goals.plan->ranked.options.front();
        LogStrength(bot, goals);
        goals.planUsed = true;
        GoalApply::StartResult const result =
            StartOption(botAI, bot, goals, join, 0, now, LogNow(bot), tests, JOIN_REPLACES_WORD);
        SpendPlanMoments(botAI, goals);
        if (result == GoalApply::StartResult::Started)
            goalSwitches.fetch_add(1, std::memory_order_relaxed);
        else
            NoteNotStarted(bot, result, join.kind);
        probe(-1, JOIN_REPLACES_WORD, &join, static_cast<int>(result));
        return;
    }
    if (fresh == GoalApply::FreshPlan::Take)
    {
        FirstRefusal first;
        LogStrength(bot, goals);
        bool const started = ApplyPlan(botAI, bot, goals, now, tests, SWITCH_WORD, &first);
        SpendPlanMoments(botAI, goals);
        if (started)
            goalsApplied.fetch_add(1, std::memory_order_relaxed);
        else
        {
            // Planner-4 PW1 (PW.1): a fallback's plan that started nothing counts toward the no-option bound, as the
            // idle step's does (each plan is applied once: ApplyPlan marks it used); its row names the refusal
            GoalApply::BoundNoOption(goals, GoalApply::NotStartedReason(first.options, first.stalled),
                                     NoOptionBoundOf(botAI->testConstraints));
            NoteNotStarted(bot, first.result, first.kind, first.why);
        }
        bool const adopted = adoptRest(started);
        if (sickRest)
            WriteSickAnswer(bot, goals, "take", before,
                            started ? "started" : GoalApply::NotStartedWord(first.result, first.kind, first.why.path),
                            started ? 0 : static_cast<int>(first.kind), adopted);
        probe(-1, "take", nullptr, started ? 0 : static_cast<int>(first.result));
        return;
    }
    if (fresh == GoalApply::FreshPlan::Adopt)
    {
        // What a started SickWait records, without a start: the rest is already under way
        LogStrength(bot, goals);
        adoptRest(false);
        DeclineOffers(botAI, bot, goals.plan->ranked, false);
        SpendPlanMoments(botAI, goals);
        WriteSickAnswer(bot, goals, "adopt", before, "", 0, true);
        probe(-1, "adopt", &goals.plan->ranked.options[GoalApply::SickWaitIndex(goals.plan->ranked)], 0);
        return;
    }
    if (fresh != GoalApply::FreshPlan::Replan)
    {
        if (sickRest)
            WriteSickAnswer(bot, goals, "keep", before,
                            !breaks                                 ? "not_preemptible"
                            : goals.slot.HasExternal()              ? "external"
                            : !goals.plan || !goals.plan->ranked.ok ? "plan_not_ok"
                                                                    : "",
                            0, false);
        probe(-1, "keep", nullptr, -1);
        return;
    }
    Goals::ReplanInput in = ReplanInputOf(botAI, bot, goals, moments);
    in.orderReplacedNow = orderReplacedNow;
    Goals::Replan const replan = Goals::ReplanDecision(in);
    LogStrength(bot, goals);
    SpendPlanMoments(botAI, goals);
    if (replan.verdict == Goals::ReplanVerdict::Stay || !replan.chosen)
    {
        GoalApply::NoteReplan(goals, replan, false);
        bool const adopted = adoptRest(false);
        if (sickRest)
            WriteSickAnswer(bot, goals, "replan", before, replan.reason, static_cast<int>(replan.verdict), adopted);
        probe(static_cast<int>(replan.verdict), replan.reason, replan.chosen ? &*replan.chosen : nullptr, -1);
        return;
    }
    GoalApply::StartResult const result = StartReplan(botAI, bot, goals, replan, now, tests);
    bool const adopted = adoptRest(result == GoalApply::StartResult::Started);
    if (sickRest)
        WriteSickAnswer(bot, goals, "replan", before, replan.reason, static_cast<int>(replan.verdict), adopted);
    probe(static_cast<int>(replan.verdict), replan.reason, &*replan.chosen, static_cast<int>(result));
}

// A checked answer of the job the bot waited for: kept as its plan (in scope only)
void TakeGoals(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals, Result const& result, uint32 now,
               std::function<bool(uint32)> const& workable)
{
    GoalsAnswer const* answer = std::get_if<GoalsAnswer>(&result.payload);
    // A test's noplan row (WT63e) drops the answer as failed: the bot falls back
    if (!answer || !answer->plan || !TestConstraints::PlansTaken(botAI->testConstraints))
    {
        goals.lastFailed = true;  // a failed job answers without a plan (GoalsCompute)
        goals.lastRejected = false;
        Publish(bot, goals);
        return;
    }
    if (!InScopeNow(botAI))
    {
        scopeRefused.fetch_add(1, std::memory_order_relaxed);
        goals.lastRejected = true;
        goals.lastFailed = false;
        return;
    }
    bool const wasReplaced = GoalApply::OrderReplaced(goals);
    std::shared_ptr<Goals::GoalPlan const> const lastPlan = goals.plan;
    // Questing-4 QU34: the breaking moments since the last plan taken. A plan taken answers the bot's state version, so
    // the first one after a node seen empty, a death or a stall was asked after it (NodeSeenEmpty, PlannerHook and the
    // stall net move the version on). A stall is a moment of the plan's switch too (QU35)
    GoalApply::OrderAtPlan at;
    at.emptied = std::exchange(botAI->planner.emptied, false);
    at.died = std::exchange(botAI->planner.died, false);
    at.stalled = std::exchange(botAI->planner.stalled, false);
    goals.stall = goals.stall || at.stalled;
    // Groups and guilds WS17c (WS.48): a questing group's share replaces a running order at another stop at once, or
    // at the end of the target the executor holds for it (RefreshRoute; TargetEnded in the planner's tick); an order
    // at the share's first stop goes on. A help order is no exception any more: it too finishes its target first
    at.share = (botAI->planner.purposeBits & STATE_PURPOSE_KIND_BIT) &&
               QuestGroupBoard::Instance().ReadShare(bot->GetGUID().GetRawValue());
    if (at.share)
        at.targetInHand = TargetInHand(botAI, goals);
    GoalApply::TakePlan(goals, answer->plan, result.takenMs, at);
    goals.planVersion = result.stateVersion;
    // NQ32: the repair's level, the needs list's wanted stock and training rise at the plan that first finds them: the
    // rise row, as the pressure trigger writes it for the bags (WorldTravel::LogLevelRose). The repair's here too: a
    // repair picked up at hand was done before the trigger's next look
    if (answer->plan->repairLevel > (lastPlan ? lastPlan->repairLevel : WorldTravel::NeedLevel::None))
        WorldTravel::LogLevelRose(bot, "repair", answer->plan->repairLevel);
    if (answer->plan->stockWanted & ~(lastPlan ? lastPlan->stockWanted : 0))
        WorldTravel::LogLevelRose(bot, "stock", WorldTravel::NeedLevel::Wanted);
    if (answer->plan->trainingWanted && !(lastPlan && lastPlan->trainingWanted))
        WorldTravel::LogLevelRose(bot, "training", WorldTravel::NeedLevel::Wanted);
    // A plan with no option starts no goal, so no start writes its row: written here, so every plan taken that ranked
    // nothing shows in the log (none:0)
    if (answer->plan->ranked.options.empty())
        LogGoal(bot, answer->plan->ranked, answer->plan->route);
    // A route goal's running order (questing WQ18b): its executor learns whether the new route replaces it
    // (RefreshRoute). If so, its next tick ends the order as replaced and the new route's first order follows; the
    // goal's row is written again for the new route, once, after the switch (part 3; questing-3 QT13)
    bool const replaced = GoalApply::OrderReplaced(goals);
    std::uint32_t const changesAtPlan = goals.slot.Changes();
    if (goals.route.running)
    {
        NewRpgInternal::MarkOrderReplaced(botAI, *goals.route.running, replaced);
        NewRpgInternal::MarkOrderNeeds(botAI, *goals.route.running);  // questing-3 QT46
        // Questing-3 QT13: a plan that keeps it says how, once per order and way
        if (GoalApply::OrderKept const kept = GoalApply::KeptBy(goals); kept != GoalApply::OrderKept::None)
            NewRpgInternal::MarkOrderKept(botAI, *goals.route.running, kept == GoalApply::OrderKept::Working);
        // Questing-3 QT30: a route that begins with the running order keeps it; where that order had reported its
        // node as seen empty, it waits there for the time this plan prices the stay at
        if (std::optional<float> const minutes = GoalApply::KeptMinutes(goals))
            NewRpgInternal::MarkOrderWaits(botAI, *goals.route.running, *minutes);
    }
    // A wanted material only creatures too far above the bot give (professions WR20c): one skip row per change
    Goals::GoalPlan const& taken = *answer->plan;
    // A due stop of its own whose list this plan's snapshot left out (NR14c): the next snapshot seeks it
    if (taken.ownStopsSkipped)
        botAI->planner.AskPlan(ASK_OTHER);
    if (taken.gatherRefusedItem && WorldLog::Active() &&
        (!lastPlan || lastPlan->gatherRefusedItem != taken.gatherRefusedItem))
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Profession,
                           Professions::ChoiceWord(Professions::Choice::Skip),
                           Professions::ReasonWord(Professions::Reason::TooDangerous), taken.gatherRefusedLevels, {},
                           taken.gatherRefusedItem);
    // Bags above the gather status's limit refused the circuit (professions WPC9): one skip row per change
    if (taken.gatherBagsFull && WorldLog::Active() && (!lastPlan || !lastPlan->gatherBagsFull))
        WorldLog::Decision(
            bot, WorldLogFormat::DecisionKind::Profession, Professions::ChoiceWord(Professions::Choice::Skip),
            Professions::ReasonWord(Professions::Reason::BagsFull), static_cast<float>(taken.gatherBagsFull));
    // A bot without a weapon was refused creature stops (professions WPC10): one skip row per change
    if (taken.gatherUnarmed && WorldLog::Active() && (!lastPlan || !lastPlan->gatherUnarmed))
        WorldLog::Decision(
            bot, WorldLogFormat::DecisionKind::Profession, Professions::ChoiceWord(Professions::Choice::Skip),
            Professions::ReasonWord(Professions::Reason::Unarmed), static_cast<float>(taken.gatherUnarmed));
    // A doable class quest the plan found failed (no way to its giver): completed here, on the bot's map thread (WU21a)
    if (!answer->plan->classFailed.empty())
        ClassQuestCompletion::CompleteFailed(bot, answer->plan->classFailed);
    std::shared_ptr<SkillPath::Path const> const before = std::exchange(goals.path, answer->path);  // WR11
    goals.pathMs = answer->path ? result.takenMs : 0;
    goals.gatherRates = answer->gatherRates;  // WR13c: the pass-by gate's rates
    if (goals.path)
        TakeSecondChoice(botAI, bot, before.get(), *goals.path);
    // A recipe item the bot can use is learned at once (professions WR14c, PLAN 3.9): each plan taken looks at the
    // bags, out of a fight, so a looted, bought or mailed recipe enters the next plan's path
    if (botAI->KeepsPossessions() && bot->IsAlive() && !bot->IsInCombat())
        botAI->DoSpecificAction("use random recipe", Event(), true);
    if (WorldLog::Active())
    {
        for (GapRow const& row : RouteGapRows(answer->plan->routeGaps))
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::RouteGap, row.choice, row.reason, row.value);
        LogDangerLeft(bot, goals, *answer->plan);
        LogRoute(bot, goals.route, *answer->plan, Goals::IsInterlude(goals.slot.Query().kind));
    }
    Goals::Ranked const& ranked = answer->plan->ranked;
    switch (GoalApply::NoteShort(goals, ranked.shortfallCopper, ranked.shortKind))
    {
        case GoalApply::ShortChange::Begin:
            EventLog::Emit(bot, EventLog::EventType::NeedShort, goals.shortKind.c_str(), 1,
                           static_cast<int64>(ranked.shortfallCopper));
            break;
        case GoalApply::ShortChange::End:
            EventLog::Emit(bot, EventLog::EventType::NeedShort, goals.shortKind.c_str(), 0, 0);
            break;
        default:
            break;
    }
    ConsiderSwitch(botAI, bot, goals, now, TestsOf(bot, workable), replaced && !wasReplaced);
    if (GoalApply::RouteRowDue(replaced, wasReplaced, changesAtPlan, goals.slot))
        goals.route.rowDue = true;  // planner-2 PT9: written when the new route's first order starts (WriteRouteRow)
    // Assembly's offers (groups and guilds WS12c): a take started its Join goal above; every other offer the plan
    // answered is declined now (DeclineOffers). A bot in a status the plan does not break answers so too: late is
    // declined. An idle bot's unused plan is applied by the idle step next (ApplyPlan), which takes or declines its
    // ranked Joins then (lab11 run 2: declined here, each Join's start was refused there as already answered). A trip
    // aboard or an errand at its stop keeps its status: `target` (WS20a2, YieldOf)
    DeclineOffers(botAI, bot, ranked, !goals.planUsed && botAI->rpgInfo.GetStatus() == RPG_IDLE,
                  TargetInHand(botAI, goals) || YieldOf(botAI, bot, goals) == GoalApply::StatusYield::KeepsTarget);
    // Groups-2 GR18: a person's invitation is answered by the plan taken after it came (one atomic load while none)
    if (PersonInvites::Instance().Any())
        if (std::optional<PersonInvites::Note> const note = PersonInvites::Instance().Take(bot->GetGUID().GetCounter()))
            AnswerPersonInvite(bot, *note, &ranked, &goals);
    Publish(bot, goals);
}

constexpr std::size_t VENDORS_SEEN = 8;      // the nearest vendors the live Situation weighs
constexpr std::size_t BAG_VENDORS_SEEN = 4;  // the nearest bag vendors, each with its largest bag

static_assert(REP_HOSTILE == Upkeep::HUB_HOSTILE_RANK, "the hub's hostile rank is the core's REP_HOSTILE");

bool HubHolds(Hub const& hub, uint32 mapId, float x, float y)
{
    return hub.mapId == mapId && std::hypot(hub.x - x, hub.y - y) <= hub.radius;
}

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

// NQ1: the town a point lies in: of the nearest hub centres, the first whose circle holds it; NO_HUB outside every one
constexpr std::size_t HUB_AT_CANDIDATES = 3;
uint32 HubAt(PlannerIndexes const& indexes, Place const& at)
{
    for (Nearby const& found : indexes.NearestHubs(at.map, at.x, at.y, at.z, HUB_AT_CANDIDATES))
        if (HubHolds(indexes.hubs[found.index], at.map, at.x, at.y))
            return found.index;
    return NO_HUB;
}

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

bool SafeWalk(Player* bot, PlannerIndexes const& indexes, Upkeep::SafeAreas const& here, uint32 mapId, float x, float y,
              uint32 zoneId, uint32 areaId)
{
    return SafeWalk(SafeFactsOf(bot), indexes, here, mapId, x, y, zoneId, areaId);
}

bool SafeWalk(Player* bot, PlannerIndexes const& indexes, Upkeep::SafeAreas const& here, Service const& stop)
{
    return SafeWalk(bot, indexes, here, stop.mapId, stop.x, stop.y, stop.zoneId, stop.areaId);
}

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
                candidate.place = {row.map, point.x, point.y, point.FootZ()};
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
    situation.objectives = ObjectivesOf(botAI, bot);
    situation.dead = !bot->IsAlive();
    situation.joinsForced = TestConstraints::JoinsForced(botAI->testConstraints);
    situation.noDraw = TestConstraints::DrawHeld(botAI->testConstraints);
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
            auto const serve = [&situation](WorldTravel::ErrandKind kind, Goals::StopSeen const& seen)
            {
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

// The upkeep row sick_area at recover's hand-over of a sick bot (NR3): the safe area it stands in, the sickness left,
// and the stone's word as its alternative (Goals::SickStoneWord), from the facts the plan reads
void WriteSickArea(PlayerbotAI* botAI, Snapshot const& snapshot)
{
    if (!WorldLog::Active())
        return;
    Player* bot = botAI->GetBot();
    std::shared_ptr<PlannerIndexes const> const indexes = IndexesReady() ? Indexes() : nullptr;
    Aura const* sickness = bot->GetAura(Upkeep::SPELL_RESURRECTION_SICKNESS);
    float const seconds =
        sickness ? static_cast<float>(std::max<int32>(sickness->GetDuration(), 0)) / IN_MILLISECONDS : 0.0f;
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "sick_area",
                       indexes ? Upkeep::SafeAreaWord(SafeAreasHere(bot, *indexes)) : "unknown", seconds,
                       {{Goals::SickStoneWord(snapshot, Goals::FromTraits(snapshot)), 0.0f}});
}

// Groups and guilds WS13b: a questing group's online members by guid (the board's roster order) and who of them is
// away as the bot can judge it on its map thread: dead or a ghost, on an errand trip, or with an interlude goal
// (QuestGroupRules::Classify). A member on another map is not judged here: its own view judges it
struct AwayView
{
    std::array<uint64, 8> roster{};
    uint32 count = 0;
    uint8 known = 0;
    uint8 away = 0;
};

bool AwayNow(Player* member) { return !member->IsAlive() || QuestGroupBoard::InInterlude(member); }

AwayView AwayViewOf(Player* bot, Group* group)
{
    std::array<std::pair<uint64, Player*>, 8> found{};
    uint32 count = 0;
    for (GroupReference* ref = group->GetFirstMember(); ref && count < found.size(); ref = ref->next())
        if (Player* member = ref->GetSource())
            found[count++] = {member->GetGUID().GetRawValue(), member};
    std::sort(found.begin(), found.begin() + count, [](auto const& a, auto const& b) { return a.first < b.first; });
    AwayView view;
    view.count = count;
    for (uint32 i = 0; i < count; ++i)
    {
        view.roster[i] = found[i].first;
        Player* member = found[i].second;
        if (member != bot && (!member->IsInWorld() || member->GetMap() != bot->GetMap()))
            continue;
        view.known |= static_cast<uint8>(1u << i);
        if (AwayNow(member))
            view.away |= static_cast<uint8>(1u << i);
    }
    return view;
}

// Groups and guilds WS13a: a member of a questing group writes its inputs to the board (QuestGroupBoard::Write) and
// gets its share of the group's published plan, set as the inputs' route; null for any other bot. The roster is every
// online member, from every member's side the same; WS13b: with the bot's view of who is away; WS13c: `atBreak`, its
// planner's checkpoint not yet planned (the one rule's natural break). Groups-2 GR14 (GR.7): a company's member too,
// its share near its person. GR16d (plan 3.4(c)): it is reviewed at its breaks and at its join (`reviews`: a test's
// noleave asks none), and its stay rule reads the review as its wish (NoteCompanyWish), never as a leave of the board
std::shared_ptr<Goals::RoutePlan const> QuestShare(Player* bot, GoalsInputs& inputs, bool atBreak, bool reviews)
{
    if (!inputs.snapshot.purpose || (inputs.snapshot.purposeKind != Goals::PURPOSE_KIND_QUESTING &&
                                     inputs.snapshot.purposeKind != Goals::PURPOSE_KIND_COMPANY))
        return nullptr;
    bool const company = inputs.snapshot.purposeKind == Goals::PURPOSE_KIND_COMPANY;
    Group* group = bot->GetGroup();
    if (!group)
        return nullptr;
    AwayView const view = AwayViewOf(bot, group);
    std::vector<uint64> roster(view.roster.begin(), view.roster.begin() + view.count);
    // WS20f2 (WS.84): the purpose asker, whose map the group's plan is made for at a tie
    std::optional<GroupPurposeMgr::ViewEntry> const purpose = GroupPurposeMgr::Instance().PurposeOf(bot);
    QuestGroupBoard::Share const share = QuestGroupBoard::Instance().Write(
        group->GetGUID().GetCounter(), bot->GetGUID().GetRawValue(), std::move(roster), view.known, view.away,
        atBreak && reviews, inputs.snapshot, inputs.situation, purpose ? purpose->asker : 0, false, company && reviews);
    inputs.situation.route = share.route.get();
    return share.route;
}

// Groups and guilds WS13a: a questing member's plan taken; one made from a newer share writes `QuestGroup stop` (id
// its first stop's node, amount the share's version), so every member's row names the group's stop
void NoteShareTaken(Player* bot, GoalApply::BotGoals const& goals)
{
    if (goals.lastRejected || goals.lastFailed || !goals.plan)
        return;
    uint32 const node = goals.plan->route.orders.empty() ? 0 : goals.plan->route.orders.front().node;
    QuestGroupBoard::Took const took = QuestGroupBoard::Instance().Taken(bot->GetGUID().GetRawValue(), node);
    if (!took.version)
        return;
    // WS13b: the first plan of a wait (id its stop, amount the members waited for) and the plan that moved on
    // WS17c: the group's held stop over since its last take (id the stop, amount StopEnd's code)
    if (took.stopOverCode)
        EventLog::Emit(bot, EventLog::EventType::QuestGroup, "stop_over", took.stopOverNode,
                       static_cast<int64>(took.stopOverCode));
    if (took.wait)
        EventLog::Emit(bot, EventLog::EventType::QuestGroup, "wait", took.waitNode, static_cast<int64>(took.wait));
    EventLog::Emit(bot, EventLog::EventType::QuestGroup, "stop", took.node, static_cast<int64>(took.version));
    if (took.moved)
        EventLog::Emit(bot, EventLog::EventType::QuestGroup, "moved", took.node, static_cast<int64>(took.version));
}

// Groups-2 GR16: a company's person on the member's map (null: none there) and whether the member is the voice that
// says the group's choices (CompanyRules::Voice over the bot members; no gains yet, so the lowest guid)
struct CompanySide
{
    Player* person = nullptr;
    bool voice = false;
};

CompanySide CompanySideOf(Player* bot, Group* group)
{
    CompanySide side;
    std::vector<CompanyRules::Seat> seats;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();
        if (!member)
            continue;
        if (IsPersonPlayer(member))
        {
            if (!side.person && member->IsInWorld() && member->GetMap() == bot->GetMap())
                side.person = member;
            continue;
        }
        seats.push_back({member->GetGUID().GetCounter(), 0.0f});
    }
    side.voice = CompanyRules::Voice(seats) == bot->GetGUID().GetCounter();
    return side;
}

// Groups-2 GR16: a quest of the member's log, under way, that it may share and its person (on its map) lacks and may
// take: the voice's suggestion (CompanyRules::FreePlan::share); 0: none. O(log size)
uint32 QuestToSuggest(Player* bot, Player* person)
{
    for (uint16 slot = 0; slot < bot->GetQuestLogSize(); ++slot)
    {
        uint32 const id = bot->GetQuestSlotQuestId(slot);
        if (!id || bot->GetQuestStatus(id) != QUEST_STATUS_INCOMPLETE || !bot->CanShareQuest(id))
            continue;
        Quest const* quest = sObjectMgr->GetQuestTemplate(id);
        if (quest && person->GetQuestStatus(id) == QUEST_STATUS_NONE && person->CanTakeQuest(quest, false) &&
            person->CanAddQuest(quest, false))
            return id;
    }
    return 0;
}

// Groups-2 GR16 (GR.9, plan 3.5): the wish a company member's plan gives, as it takes the plan (CompanyRules::WishOf):
// the plan's wish (Goals::Ranked::wish: WantOf, its need level the urgency); the stay rule at its person (WS.36 with
// the person a member): GR16d, the board's review of the member (QuestGroupBoard::CompanyReview: its share at the
// person beside its own route, by the one rule), a new one written as `decision company stay` (yes or no, value the
// shared rate over its own, alternatives both rates and the margin); the voice's suggestion, a quest to share. A going
// own need still kept in the plan or running stays itself (CompanyWishes::Board::NotePlan)
void NoteCompanyWish(Player* bot, GoalApply::BotGoals const& goals)
{
    if (!goals.plan || !goals.plan->ranked.ok)
        return;
    Group* group = bot->GetGroup();
    std::optional<GroupPurposeMgr::ViewEntry> const purpose =
        group ? GroupPurposeMgr::Instance().PurposeOf(bot) : std::nullopt;
    if (!purpose || purpose->kind != GroupPurposeRules::Kind::Company)
        return;
    uint64 const guid = bot->GetGUID().GetRawValue();
    uint32 const company = group->GetGUID().GetCounter();
    CompanyWishes::Board& board = CompanyWishes::Board::Instance();
    Goals::Ranked const& ranked = goals.plan->ranked;
    Goals::Option const* top = ranked.wish ? &*ranked.wish : nullptr;
    CompanyRules::WishInput input;
    input.top = top ? Goals::WantOf(*top) : CompanyRules::Want::None;
    input.urgency = top ? static_cast<uint8>(top->level) : 0;
    QuestGroupBoard::Review const review = QuestGroupBoard::Instance().CompanyReview(guid);
    if (review.reviewed)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Company, "stay", review.stays ? "yes" : "no",
                           review.alone > 0.0f ? review.shared / review.alone : 0.0f,
                           {{"alone", review.alone}, {"shared", review.shared}, {"margin", review.margin}}, company);
    // GR20: an elite quest the company aims at keeps the member that still holds it open (CompanyRules::StaysFor)
    std::optional<GroupPurposeMgr::ViewEntry> const aimView = GroupPurposeMgr::Instance().PurposeOf(bot);
    uint32 const aimQuest = aimView && aimView->kind == GroupPurposeRules::Kind::Company ? aimView->target : 0;
    input.stays = CompanyRules::StaysFor(review.stays, aimQuest,
                                         aimQuest && bot->GetQuestStatus(aimQuest) == QUEST_STATUS_INCOMPLETE);
    CompanySide const side = CompanySideOf(bot, group);
    input.voice = side.voice;
    if (side.voice && side.person)
        if (uint32 const quest = QuestToSuggest(bot, side.person))
        {
            input.free.share = true;
            input.free.shareQuest = quest;
        }
    CompanyWishes::Errand const going = board.Going(guid, company);
    GoalApply::Active const& running = goals.slot.Query();
    auto const isGoing = [&going](Goals::GoalKind kind, std::string const& reason)
    { return going.kind && static_cast<uint8>(kind) == going.kind && reason == going.reason; };
    bool const runs = isGoing(running.kind, running.reason) ||
                      std::any_of(ranked.options.begin(), ranked.options.end(), [&isGoing](Goals::Option const& option)
                                  { return isGoing(option.kind, option.reason); });
    CompanyWishes::Errand errand;
    if (top)
        errand = {static_cast<uint8>(top->kind), top->reason};
    board.NotePlan(guid, company, CompanyRules::WishOf(input), std::move(errand), runs);
}

// Groups-2 GR16 (GR.9, plan 3.5): a company member's wish step at its planner tick (CompanyWishes::Board::Tick). Rows:
// `decision company wish` at a say (with its starter, StarterMgr::OnWish: wish, or suggest for a group's choice) and
// `decision company wish_state` at each change. Acts at going: an own need asks the plan (its errand passes the gate,
// Situation::wishGoing, and the running status yields, StatusAtPlan::wishGoes; the errand is the member's interlude,
// its plan's company share the way back); a leave is the member's (GroupLeave wish); a share offers the quest to the
// party (ShareQuestAction); another group's choice is only agreed now. True: the member leaves
bool CompanyWishStep(PlayerbotAI* botAI, Player* bot, Group* group, bool& asks)
{
    CompanyWishes::Board& board = CompanyWishes::Board::Instance();
    if (!board.Any())
        return false;
    uint64 const guid = bot->GetGUID().GetRawValue();
    CompanySide const side = CompanySideOf(bot, group);
    bool const back = side.person && bot->GetDistance(side.person) <= CompanyWishes::BACK_YARDS;
    uint32 const id = group->GetGUID().GetCounter();
    CompanyWishes::Ticked const step = board.Tick(guid, id, getMSTime(), back, CompanyConfigStorage());
    CompanyRules::Wish const& wish = step.wish;
    std::string_view const kind = CompanyRules::WishKindWord(wish.kind);
    CompanyRules::WishClass const cls = CompanyRules::ClassOf(wish.kind);
    if (step.say)
    {
        std::string_view const reason = step.errand.reason.empty() ? kind : std::string_view(step.errand.reason);
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Company, "wish", kind, wish.urgency,
                           {{CompanyRules::WishClassWord(cls), 0.0f}, {reason, 0.0f}}, id);
        StarterMgr::Instance().OnWish(
            bot, cls == CompanyRules::WishClass::GroupChoice ? StarterRules::Kind::Suggest : StarterRules::Kind::Wish,
            kind);
    }
    if (step.before != wish.state)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Company, "wish_state",
                           CompanyRules::WishStateWord(wish.state), wish.urgency, {{kind, 0.0f}}, id);
    if (wish.state != CompanyRules::WishState::Going || step.before == CompanyRules::WishState::Going)
        return false;
    switch (cls)
    {
        case CompanyRules::WishClass::OwnNeed:
            asks = true;
            return false;
        case CompanyRules::WishClass::Leaving:
            if (char const* cause = GoalApply::CompanyLeaveCause(wish))
            {
                LOG_INFO("playerbots", "Company: {} leaves {} ({} {})", bot->GetName(), id, cause, kind);
                board.Forget(guid);
                botAI->LeaveOrDisbandGroup(cause);
                return true;
            }
            return false;
        case CompanyRules::WishClass::GroupChoice:
            if (wish.kind == CompanyRules::WishKind::Share && side.person)
            {
                ShareQuestAction share(botAI);
                share.Execute(Event("wish", std::to_string(wish.target), side.person));
            }
            board.Acted(guid);
            return false;
        default:
            return false;
    }
}

// Groups and guilds WS13c (WS.36): a questing member's verdict (QuestGroupBoard::Leaving). Its chosen goal by questing
// 4's kinds: an activity (the class quest, grind, a zone move or a trip elsewhere, an interest, an offer of another
// purpose) leaves at once; an interlude keeps it up to AwaySeconds; the quest goal stays while the one rule holds at
// its breaks; groups-2 GR26b: its own trip to another continent than the group's stop leaves `apart` (the class quest
// here, the stone home before its cast: StartSickHearth). Writes `decision:qgroup` (stay or leave, the cause; value the
// shared rate over its own, alternatives both rates and the margin; ref the group) and, on a leave, the GroupLeave row
// with the cause as it leaves. True: it leaves
bool QuestGroupLeave(PlayerbotAI* botAI, Player* bot, Group* group, GoalApply::BotGoals const* goals, bool& asks)
{
    // Groups-2 GR14 (GR.7): a company's member stays by no verdict of the board; GR16: its leave is its wish's (GR16d:
    // the board's review is its stay rule, NoteCompanyWish)
    if (std::optional<GroupPurposeMgr::ViewEntry> const own = GroupPurposeMgr::Instance().PurposeOf(bot);
        own && own->kind == GroupPurposeRules::Kind::Company)
        return CompanyWishStep(botAI, bot, group, asks);
    bool activity = false;
    uint32 started = 0;
    std::optional<uint32> ownTrip;
    char const* kind = Goals::KindWord(Goals::GoalKind::None);
    if (goals)
    {
        GoalApply::Active const& goal = goals->slot.Query();
        bool const classQuest = QuestGroupRules::IsClassQuest(goal);
        // WS3b: a Join to its own purpose's asker is the way to its own group's meeting place (an elite request)
        std::optional<GroupPurposeMgr::ViewEntry> const purpose =
            goal.kind == Goals::GoalKind::Join ? GroupPurposeMgr::Instance().PurposeOf(bot) : std::nullopt;
        bool const ownPurpose = purpose && purpose->asker == goal.target;
        // WS20a2 (WS.77): a Join to another asker is an activity, but its leave is the take's (AssemblyMgr::Join,
        // GroupLeave offer), on the world thread once the seat is still there: a refused take keeps the group
        bool const offerJoin = goal.kind == Goals::GoalKind::Join && !ownPurpose;
        activity = !offerJoin && QuestGroupRules::Classify(goal.kind, classQuest, false, ownPurpose) ==
                                     QuestGroupRules::Use::Activity;
        started = goal.startedMs;
        ownTrip = QuestGroupRules::OwnTripMap(goal);
        kind = Goals::KindWord(goal.kind);
    }
    QuestGroupBoard::Leave const leave =
        QuestGroupBoard::Instance().Leaving(bot->GetGUID().GetRawValue(), activity, started, ownTrip);
    if (!leave.word && !leave.reviewed)
        return false;

    uint32 const id = group->GetGUID().GetCounter();
    std::string_view const cause = leave.word ? leave.word : "rule";
    if (leave.reviewed)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QGroup, leave.word ? "leave" : "stay", cause,
                           leave.alone > 0.0f ? leave.shared / leave.alone : 0.0f,
                           {{"alone", leave.alone}, {"shared", leave.shared}, {"margin", leave.margin}}, id);
    else if (leave.awaySeconds)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QGroup, "leave", cause,
                           static_cast<float>(leave.awaySeconds), {}, id);
    else
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QGroup, "leave", cause, 0.0f, {{kind, 0.0f}}, id);
    if (!leave.word)
        return false;
    LOG_INFO("playerbots", "Quest group: {} leaves {} ({})", bot->GetName(), id, leave.word);
    botAI->LeaveOrDisbandGroup(leave.word);
    return true;
}

// The goals job: the snapshot with the current goal, the plan's kept quests and the log quests' ages
void SubmitGoals(PlayerbotAI* botAI, Player* bot, Planner::BotState& state, uint32 now)
{
    GoalsInputs inputs = GoalsInputsOf(botAI, bot, state.stateVersion, now);
    GoalApply::BotGoals& goals = GoalsOf(botAI, bot);
    // Groups and guilds WS13a (WS.26, WS.34): a questing member's inputs go to its group's board, which asks the
    // group's job when its plan is older; the job plans with the member's share of the group's plan as its route,
    // which the compute holds (Situation::route is not owned)
    // (a test's `noleave` row: its breaks ask no review, so it never leaves by the one rule)
    std::shared_ptr<Goals::RoutePlan const> const share =
        QuestShare(bot, inputs, goals.checkpoint, !TestConstraints::KeepsQuestGroup(botAI->testConstraints));
    // Groups and guilds WS13c, trigger 2 (WS.34): at the bot's moment, a friend online in its zone within the level gap
    // is asked about
    QuestGroupBoard::Instance().AtMoment(bot, inputs);
    // NR3c: the job plans from the snapshot's hand-over (the sick gate), so the edge is the snapshot's as much as the
    // errand trigger's (NoteSickOpen): an edge seen here writes its row only, the job is the plan; a hand-over this
    // snapshot found closed is the trigger's edge again (run 1: a plan that rested on a closed snapshot after the
    // trigger had seen it open waited 290 s for another change; an errand begun on the snapshot's hand-over wrote its
    // row only at its end)
    if (inputs.snapshot.sickMs && GoalApply::SickOpenChanged(goals, inputs.snapshot.sickErrandOpen))
        WriteSickArea(botAI, inputs.snapshot);
    Compute compute = GoalsCompute(inputs.situation, inputs.rates, std::move(inputs.pathInputs));
    if (share)
        compute = [inner = std::move(compute), share](Snapshot const& taken) { return inner(taken); };
    // A test's slowplan row: the worker waits before the job, so the plan comes late (a worker a bot; tests only)
    if (TestConstraints::PlansSlowed(botAI->testConstraints))
        compute = [inner = std::move(compute)](Snapshot const& taken)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(TestConstraints::SLOW_PLAN_MS));
            return inner(taken);
        };
    Job job{JobKind::Goals, std::move(inputs.snapshot), std::move(compute)};
    state.jobClass = AskClassOf(!state.lastSnapshotMs, state.dueWhy);
    asks[static_cast<std::size_t>(state.jobClass)].fetch_add(1, std::memory_order_relaxed);
    CountRow(ASK_ROWS[static_cast<std::size_t>(state.jobClass)]);
    // Questing-4 QU35: one row a job, its moment and the seconds since the bot's previous job, so the nights count
    // plans by moment
    if (WorldLog::Active())
        WorldLog::Decision(
            bot, WorldLogFormat::DecisionKind::PlanMoment, ASK_WORDS[static_cast<std::size_t>(state.jobClass)],
            Goals::KindWord(goals.slot.Query().kind),
            state.lastSnapshotMs ? static_cast<float>(getMSTimeDiff(state.lastSnapshotMs, now)) / IN_MILLISECONDS
                                 : 0.0f);
    // A count noted while this job was only due (OnIdle) is this job's; one noted for a job that was out is not
    state.spareNoted = state.spareNoted && !state.pending;
    state.lastSnapshotMs = std::max<uint32>(now, 1);
    state.snapshotDue = false;
    state.dueWhy = 0;
    state.jobVersion = state.stateVersion;
    goals.jobOut = Pool().Submit(bot->GetGUID().GetRawValue(), std::move(job));
    state.pending = goals.jobOut;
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
    // Questing-4 QU36: the quests set aside, less those a level, a credit or the log's change brought back
    inputs.situation.setAsideQuests = QuestAside::Returns(
        goals.aside, bot->GetLevel(),
        [bot](uint32 quest) -> std::optional<uint32>
        {
            if (bot->FindQuestSlot(quest) >= MAX_QUEST_LOG_SIZE)
                return std::nullopt;
            return NewRpgInternal::QuestProgress(bot, quest);
        },
        GameTime::GetGameTime().count() * 1000ULL);
    // Planner PT5 and planner-3 PV6: the quests whose ender was away or whose targets are dead, held out of the route
    // until the respawn time (game time, ms)
    std::vector<uint32> const awayHeld =
        QuestAway::Held(goals.away, GameTime::GetGameTime().count() * 1000ULL,
                        [bot](uint32 quest) { return bot->FindQuestSlot(quest) < MAX_QUEST_LOG_SIZE; });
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

PlannerPool& Pool()
{
    static PlannerPool pool;
    return pool;
}

void StartPlanner()
{
    // Groups and guilds WS3b: what joining an elite request is worth (before any planner job runs)
    Goals::OfferWorths()[Goals::PURPOSE_KIND_ELITE] = &Goals::EliteJoinOffer;
    Pool().Start(sPlayerbotAIConfig.WorldTravel.PlannerThreads, RecordPerf);
    LOG_INFO("server.loading", "Planner pool started: {} worker thread(s)", Pool().Stats().threads);
}

void StopPlanner() { Pool().Stop(); }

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

namespace
{
// GR14: how often a person's inputs are looked at, and the longest a written person goes without a write (the board
// entry and the away view stay fresh); the place's cell for the change key (a quarter of the default pin reach)
constexpr uint32 PERSON_LOOK_MS = 2000;
constexpr uint32 PERSON_REFRESH_MS = 30000;
constexpr float PERSON_CELL_YARDS = 25.0f;

struct PersonMark
{
    uint32 lookedMs = 0;
    uint32 writtenMs = 0;
    uint64 key = 0;
};

uint64 Mix(uint64 key, uint64 value) { return (key ^ value) * 0x100000001b3ull; }

// What the board's plan reads of a person, cheaply: level, map, the place's cell and the quest log's slots
uint64 PersonKey(Player* person)
{
    uint64 key = 0xcbf29ce484222325ull;
    key = Mix(key, person->GetLevel());
    key = Mix(key, person->GetMapId());
    key = Mix(key, static_cast<uint64>(static_cast<int64>(std::floor(person->GetPositionX() / PERSON_CELL_YARDS))));
    key = Mix(key, static_cast<uint64>(static_cast<int64>(std::floor(person->GetPositionY() / PERSON_CELL_YARDS))));
    key = Mix(key, person->IsAlive() ? 1 : 0);
    for (uint16 slot = 0; slot < person->GetQuestLogSize(); ++slot)
        if (uint32 const quest = person->GetQuestSlotQuestId(slot))
        {
            key = Mix(key, quest);
            key = Mix(key, person->GetQuestSlotState(slot));
            for (uint8 counter = 0; counter < QUEST_OBJECTIVES_COUNT; ++counter)
                key = Mix(key, person->GetQuestSlotCounter(slot, counter));
        }
    return key;
}
}  // namespace

void PersonWrite(Player* person)
{
    Group* const group = person->GetGroup();
    if (!group)
        return;
    // Per map thread: a person that changes threads is looked at anew once (a write more, no harm)
    thread_local std::unordered_map<uint64, PersonMark> marks;
    uint64 const guid = person->GetGUID().GetRawValue();
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    PersonMark& mark = marks[guid];
    if (mark.lookedMs && getMSTimeDiff(mark.lookedMs, now) < PERSON_LOOK_MS)
        return;
    mark.lookedMs = now;
    std::optional<GroupPurposeMgr::ViewEntry> const purpose = GroupPurposeMgr::Instance().PurposeOf(person);
    if (!purpose || purpose->kind != GroupPurposeRules::Kind::Company ||
        purpose->group != group->GetGUID().GetCounter() || group->isRaidGroup())
        return;
    uint64 const key = PersonKey(person);
    if (mark.writtenMs && key == mark.key && getMSTimeDiff(mark.writtenMs, now) < PERSON_REFRESH_MS)
        return;
    PerfMonitorScope const row(
        PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "planner company person write") : nullptr);
    mark.key = key;
    mark.writtenMs = now;
    // No planner state exists for a person: its inputs carry no errands, no danger memory and no taste (plan 3.4)
    Snapshot const snapshot = FillSnapshot(person, 0);
    Goals::Situation situation;
    situation.seenZones = SeenZones(person);
    situation.dead = !person->IsAlive();
    AwayView const view = AwayViewOf(person, group);
    std::vector<uint64> roster(view.roster.begin(), view.roster.begin() + view.count);
    QuestGroupBoard::Instance().Write(group->GetGUID().GetCounter(), guid, std::move(roster), view.known, view.away,
                                      false, snapshot, situation, purpose->asker, true);
}

RouteCostInputs RouteCostInputsNow()
{
    RouteCostInputs inputs;
    inputs.stuck = TravelRoute::StuckBook::Instance().Current();
    inputs.params = TravelRoute::ConfiguredParams();
    // A fly leg is priced by its straight bound, not flown: no flight search in a job, so its searches stay short
    inputs.params.flightMaps = nullptr;
    return inputs;
}

TravelCost JobTravel(RouteCostInputs const& inputs, TravelRoute::Snapshot const& bot, uint32 cap)
{
    if (!TravelGraph::Instance().IsReady())
        return {};
    auto const record = [](RouteCostCounts const& counts)
    {
        routeCosts.Add(counts);
        if (counts.searches)
            if (PerformanceData* row = sPerfMonitor.acquire(PERF_MON_TOTAL, "planner route cost"))
                row->Record(counts.micros);
    };
    return RouteCost::Hook(std::make_shared<RouteCost>(TravelGraph::Instance(), bot, inputs, cap, record));
}

void OnStatusEnd(PlayerbotAI* botAI, StatusEnd::Outcome outcome, bool toIdle, char const* note)
{
    Planner::BotState& state = botAI->planner;
    // Planner PN24 (PN.32): a goal ended; an order's own end while the route holds orders asks none
    // (GoalApply::AsksAtStatusEnd), and the idle step asks it if the route gives no order (OwesAsk)
    bool const asks = state.goals ? GoalApply::StatusEndAsks(*state.goals, outcome, toIdle) : toIdle;
    if (asks)
        state.AskPlan(ASK_STATUS_END);
    else if (toIdle)
    {
        asksHeld.fetch_add(1, std::memory_order_relaxed);
        CountRow("planner status end held");
    }
    if (state.goals)
    {
        GoalApply::NoteStatusEnd(*state.goals, outcome, toIdle, note);
        // The interlude that holds the slot ended: a failure stamps its kind's retry time (3.19 (6)); an errand that
        // finished reads whether its repair is still due (the gear once, only at that end)
        Goals::GoalKind const kind = state.goals->slot.Query().kind;
        // NQL4a: a trip's end changed what the plans before it priced; the held plan and a job still out are not used
        if (toIdle && GoalApply::EndChangesPlans(kind))
            ++state.stateVersion;
        bool const repairDue = kind == Goals::GoalKind::Errand && outcome == StatusEnd::Outcome::Finished &&
                               WorldTravel::RepairLevelOf(botAI->GetBot()) >= WorldTravel::NeedLevel::Pressing;
        GoalApply::NoteInterludeEnd(*state.goals, kind, outcome, getMSTime(), repairDue, botAI->GetBot()->GetLevel(),
                                    note);
        LogStrengthEnd(botAI, *state.goals);       // strength SG7: a buy trip's end row
        GoalApply::NoteStrengthEnd(*state.goals);  // strength SG6: a strength goal's end, however it ends
        // WPC29: the session's goal ended by its executor; the next plan, without its mark, goes on with the quests
        if (std::optional<GoalApply::SessionRun> const ended = GoalApply::NoteSessionEnd(*state.goals, toIdle))
        {
            LogSessionEnd(botAI, *ended, GoalApply::SessionEnd::LastStop);
            SituationChanged(botAI);
        }
    }
}

namespace
{
// Questing-4 QU36: the quests the order expects a field objective of, each once
std::vector<uint32> FieldQuests(QuestOrder const& order)
{
    std::vector<uint32> quests;
    for (QuestOrderNeed const& need : order.expected)
        if (need.objective != ORDER_HAND_IN && need.objective != ORDER_TAKE)
            quests.push_back(need.quest);
    std::sort(quests.begin(), quests.end());
    quests.erase(std::unique(quests.begin(), quests.end()), quests.end());
    return quests;
}

// The nodes of the quest's open objectives as the route lists them (QuestFields::Needs over its one slot,
// NodeRoute::NodesOfNeed); none while the indexes build. Read at a report, once per set-aside round
std::vector<uint32> ListedNodes(Player* bot, uint32 questId)
{
    std::shared_ptr<QuestIndex const> const index = Quests();
    std::shared_ptr<NodeTargets const> const targets = Nodes();
    if (!index || !targets)
        return {};
    std::vector<QuestSlot> slots;
    FillSlots(bot, slots);
    std::erase_if(slots, [questId](QuestSlot const& slot) { return slot.quest != questId; });
    Group const* const group = bot->GetGroup();
    uint32 const groupSize = group ? group->GetMembersCount() : 1;
    uint8 const team = bot->GetTeamId() == TEAM_HORDE ? 1 : 0;
    std::vector<uint32> listed;
    for (QuestFields::Need const& need : QuestFields::Needs(*index, slots, team, QuestFields::Pricing{}, groupSize))
    {
        if (need.objective == QuestFields::HAND_IN || need.objective == QuestFields::TAKE)
            continue;
        std::vector<uint32> const nodes = NodeRoute::NodesOfNeed(*targets, need).nodes;
        listed.insert(listed.end(), nodes.begin(), nodes.end());
    }
    return listed;
}

// Planner-3 PVL1: whether the spawn's creature (object) stands alive (spawned) on the map
// (map-chunks MC16: the map's spawn-id lookups, copied under its lock; in the bot's chunk task they leave out the ones
// beyond its reach)
bool LiveCreature(Map* map, uint32 spawn)
{
    std::vector<Creature*> creatures;
    map->GetCreaturesBySpawnId(spawn, creatures);
    return std::any_of(creatures.begin(), creatures.end(),
                       [](Creature const* creature) { return creature->IsAlive(); });
}

bool SpawnedObject(Map* map, uint32 spawn)
{
    std::vector<GameObject*> objects;
    map->GetGameObjectsBySpawnId(spawn, objects);
    return std::any_of(objects.begin(), objects.end(), [](GameObject const* object) { return object->isSpawned(); });
}

// Planner-3 PV6 (PV.2): the soonest return of the spawns that give the open objectives of the quest at its listed
// nodes; none when no such spawn has a respawn time. Read once a look saw every listed node empty
std::optional<QuestAside::Respawn> ListedRespawn(Player* bot, uint32 questId, std::vector<uint32> const& listed)
{
    std::shared_ptr<QuestIndex const> const index = Quests();
    std::shared_ptr<NodeTargets const> const targets = Nodes();
    if (!index || !targets)
        return std::nullopt;
    std::vector<QuestSlot> slots;
    FillSlots(bot, slots);
    std::erase_if(slots, [questId](QuestSlot const& slot) { return slot.quest != questId; });
    Group const* const group = bot->GetGroup();
    uint32 const groupSize = group ? group->GetMembersCount() : 1;
    uint8 const team = bot->GetTeamId() == TEAM_HORDE ? 1 : 0;
    std::vector<QuestFields::NeedSource> sources;
    for (QuestFields::Need const& need : QuestFields::Needs(*index, slots, team, QuestFields::Pricing{}, groupSize))
        if (need.objective != QuestFields::HAND_IN && need.objective != QuestFields::TAKE)
            sources.insert(sources.end(), need.sources.begin(), need.sources.end());
    time_t const now = GameTime::GetGameTime().count();
    std::optional<QuestAside::Respawn> best;
    for (uint32 const node : listed)
        for (NodeMember const& member : targets->MembersOf(node))
        {
            if (std::none_of(sources.begin(), sources.end(), [&member](QuestFields::NeedSource const& source)
                             { return NodeKindOf(source.kind) == member.kind && source.entry == member.entry; }))
                continue;
            uint32 const spawn = static_cast<uint32>(member.key);
            bool const isObject = member.kind == NodeTargetKind::Object;
            uint32 full = 0;
            uint32 mapId = 0;
            if (isObject)
            {
                GameObjectData const* const data = sObjectMgr->GetGameObjectData(spawn);
                if (!data || data->spawntimesecs <= 0)
                    continue;
                full = static_cast<uint32>(data->spawntimesecs);
                mapId = data->mapid;
            }
            else
            {
                CreatureData const* const data = sObjectMgr->GetCreatureData(spawn);
                if (!data || !data->spawntimesecs)
                    continue;
                full = data->spawntimesecs;
                mapId = data->mapid;
            }
            time_t at = 0;
            bool alive = false;
            if (mapId == bot->GetMapId())
            {
                Map* const map = bot->GetMap();
                at = isObject ? map->GetGORespawnTime(spawn) : map->GetCreatureRespawnTime(spawn);
                alive = isObject ? SpawnedObject(map, spawn) : LiveCreature(map, spawn);
            }
            std::optional<QuestAside::Respawn> const one = QuestAside::SpawnReturn(alive, at, now, full);
            if (one && (!best || one->pendingMs < best->pendingMs))
                best = one;
        }
    return best;
}

// Planner PN34 (PN.50): the nodes of the order's field needs a look from where the bot stands covers, nearest first;
// none while the indexes or the graph build. Read at a report, once per emptiness
std::vector<uint32> NodesSeenByLook(Player* bot, QuestOrder const& order)
{
    std::shared_ptr<QuestIndex const> const index = Quests();
    std::shared_ptr<NodeTargets const> const targets = Nodes();
    TravelGraph const& graph = TravelGraph::Instance();
    if (!index || !targets || !graph.IsReady())
        return {};
    std::vector<uint32> const quests = FieldQuests(order);
    std::vector<QuestSlot> slots;
    FillSlots(bot, slots);
    std::erase_if(slots, [&quests](QuestSlot const& slot)
                  { return !std::binary_search(quests.begin(), quests.end(), slot.quest); });
    Group const* const group = bot->GetGroup();
    uint32 const groupSize = group ? group->GetMembersCount() : 1;
    uint8 const team = bot->GetTeamId() == TEAM_HORDE ? 1 : 0;
    std::vector<QuestFields::Need> needs = QuestFields::Needs(*index, slots, team, QuestFields::Pricing{}, groupSize);
    std::erase_if(needs,
                  [&order](QuestFields::Need const& need)
                  {
                      return need.objective == QuestFields::HAND_IN || need.objective == QuestFields::TAKE ||
                             std::none_of(order.expected.begin(), order.expected.end(),
                                          [&need](QuestOrderNeed const& one)
                                          { return one.quest == need.quest && one.objective == need.objective; });
                  });
    return NodeRoute::NeedNodesInSight(*targets, graph, needs, bot->GetMapId(), bot->GetPositionX(),
                                       bot->GetPositionY(), QuestFieldExec::REACH_YARDS,
                                       [bot](float x, float y, float z) { return bot->IsWithinLOS(x, y, z); });
}

// The set-aside's row: quest_field set_aside, its cause, the listed nodes or the stall ends, the quest
void NoteAside(Player* bot, std::optional<QuestAside::Aside> const& aside)
{
    if (!aside || !WorldLog::Active())
        return;
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField, "set_aside", QuestAside::CauseName(aside->cause),
                       static_cast<float>(aside->count), {}, aside->quest);
}

// Planner-3 PV3 (PV.1): how the route's running order's end at the bot's spot is answered (GoalApply::SpotEnd), read
// before its node's memory: a refused start and a same danger leave the node alone, and the same danger sets each
// quest the order expects anything of aside (its node is remembered only when none was new: the bound of the answer)
struct SpotAnswer
{
    GoalApply::SpotEnd end{GoalApply::SpotEnd::Counted};
    bool remember{true};
};

SpotAnswer AnswerSpot(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals, QuestOrder const& order,
                      GoalApply::OrderFail cause, uint64 log, bool judged)
{
    bool const refused = cause == GoalApply::OrderFail::Unreached && StartRefusedHere(botAI, bot);
    std::uint64_t const nowMs = GameTime::GetGameTime().count() * 1000ULL;  // Planner-4 PW2: the lapse's clock
    GoalApply::SpotEnd const end = GoalApply::SpotEndOf(goals, cause, refused, SpotOf(bot), log, nowMs);
    bool newAside = false;
    if (end == GoalApply::SpotEnd::SameDanger)
        for (QuestOrderNeed const& need : order.expected)
        {
            std::optional<QuestAside::Aside> const aside = QuestAside::NoteDangerEnd(
                goals.aside, need.quest, bot->GetLevel(), NewRpgInternal::QuestProgress(bot, need.quest), nowMs);
            NoteAside(bot, aside);
            newAside = newAside || aside.has_value();
        }
    return {end, GoalApply::RemembersNode(end, newAside, judged)};
}

// Planner-3 PV3: after the node's memory: an end that counts goes to the count of ends in place, a refused start and
// a same danger end the route's run with its key free, and the same danger asks the plan without the quests it set
// aside
void EndAtSpot(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals, GoalApply::SpotEnd end, uint64 log,
               uint32 now)
{
    if (GoalApply::CountsInPlace(end))
    {
        if (GoalApply::EndInPlace(goals, SpotOf(bot), log, now, BlockMs()))
            NoteStalled(bot, goals);  // the route goal's row
        return;
    }
    if (!GoalApply::EndsRunHere(end))
        return;
    GoalApply::EndRunHere(goals);
    if (end == GoalApply::SpotEnd::SameDanger)
        botAI->planner.AskPlan(ASK_SITUATION);
}
}  // namespace

uint32 StopPlace(Player* bot, QuestOrderRun const& run, uint32 left, std::vector<QuestFieldExec::PlaceNode>& place)
{
    // A node of the place is one the group could reach within the stop; a farther one is the planner's to choose
    constexpr float PLACE_YARDS = 200.0f;
    constexpr std::uint64_t MAX_NOTE_MS = 60 * 60 * 1000;  // a note outlives no stop (getMSTime's clock wraps)
    place.clear();
    std::optional<std::uint64_t> backMs;
    TravelGraph const& graph = TravelGraph::Instance();
    if (graph.IsReady())
        for (uint32 const quest : FieldQuests(run.order))
        {
            std::vector<uint32> const listed = ListedNodes(bot, quest);
            for (uint32 const id : listed)
            {
                auto const known = [id](QuestFieldExec::PlaceNode const& one) { return one.node == id; };
                uint32 const index = graph.IndexOfId(id);
                if (index == TravelGraph::NO_NODE || std::any_of(place.begin(), place.end(), known))
                    continue;
                TravelGraphNode const& at = graph.GetNode(index);
                if (at.mapId == bot->GetMapId() && std::hypot(at.x - run.order.x, at.y - run.order.y) <= PLACE_YARDS)
                    place.push_back({id, at.x, at.y, at.z, true});
            }
            if (!left || std::find(listed.begin(), listed.end(), left) == listed.end())
                continue;
            if (std::optional<QuestAside::Respawn> const back = ListedRespawn(bot, quest, {left});
                back && (!backMs || back->pendingMs < *backMs))
                backMs = back->pendingMs;
        }
    std::uint64_t const noteMs =
        backMs ? *backMs + QuestAside::RESPAWN_MARGIN_MS : QuestFieldExec::QuickMs(run, QuestFieldExec::LOOK_MS);
    return getMSTime() + static_cast<uint32>(std::min(noteMs, MAX_NOTE_MS));
}

void OnOrderEnd(PlayerbotAI* botAI, QuestOrder const& order, QuestOrderEnd end, bool reached, bool judged)
{
    Planner::BotState& state = botAI->planner;
    Player* const bot = botAI->GetBot();
    if (!state.goals || !bot)
        return;
    GoalApply::BotGoals& goals = *state.goals;
    // Groups and guilds WS17f (WS.49): a member whose order ended left its stop: its busy mark on the spot lapses
    if (bot->GetGroup())
        QuestGroupBoard::Instance().NoteSpotRelease(bot->GetGUID().GetRawValue());
    bool const route = GoalApply::IsRouteOrder(goals, order);
    uint64 const log = LogNow(bot);
    uint32 const now = getMSTime();
    SpotAnswer const spot =
        route ? AnswerSpot(botAI, bot, goals, order, GoalApply::FailOfEnd(end, reached), log, judged) : SpotAnswer{};
    if (GoalApply::EndRouteOrder(goals, order, end, log, now, BlockMs(), reached, spot.remember))
        NoteStalled(bot, goals);  // the remembered node's row
    // Groups and guilds WS17c (WS.48): a questing member's route order that ended without success (dry, time, danger,
    // unreached, a stall) at its group's held stop ends that stop (`failed`). A help order (no own need of the bot's
    // there) ends by its stay or its quiet, never done: its end is no failure of the stop, whose work is the members'
    // own (`done` once none is left)
    if (route && (state.purposeBits & STATE_PURPOSE_KIND_BIT) && !QuestFieldExec::HelpOnly(order) &&
        (end == QuestOrderEnd::Time || end == QuestOrderEnd::Dry || end == QuestOrderEnd::Danger ||
         end == QuestOrderEnd::Stall))
        QuestGroupBoard::Instance().NoteOrderFailed(bot->GetGUID().GetRawValue(), order.node);
    if (route)
        EndAtSpot(botAI, bot, goals, spot.end, log, now);
    // Questing-4 QU36: a field quest the stall net ended ASIDE_STALLS orders of in one round is set aside
    if (route && end == QuestOrderEnd::Stall)
        for (uint32 const quest : FieldQuests(order))
            NoteAside(bot, QuestAside::NoteStallEnd(goals.aside, quest, bot->GetLevel(),
                                                    NewRpgInternal::QuestProgress(bot, quest)));
}

void OnServiceEnd(PlayerbotAI* botAI, StatusEnd::Outcome outcome, bool visited)
{
    Planner::BotState& state = botAI->planner;
    Player* const bot = botAI->GetBot();
    if (!state.goals || !bot)
        return;
    GoalApply::BotGoals& goals = *state.goals;
    std::optional<QuestOrder> const& running = goals.route.running;
    if (!running || running->stop != QuestStopKind::Service || !running->services)
        return;
    QuestOrder const order = *running;
    if (outcome == StatusEnd::Outcome::Finished)
        EndService(botAI, bot, goals, order, visited);
    else if (GoalApply::FailsOrder(outcome))
        EndService(botAI, bot, goals, order, false);
    else
        GoalApply::NoteOrderLeft(goals, order, outcome, SpotOf(bot));  // a take-over: the trip is given again
}

void OnOrderFailed(PlayerbotAI* botAI, QuestOrder const& order, StatusEnd::Outcome outcome, char const* note,
                   bool judged)
{
    Planner::BotState& state = botAI->planner;
    Player* const bot = botAI->GetBot();
    if (!state.goals || !bot)
        return;
    GoalApply::BotGoals& goals = *state.goals;
    GoalApply::NoteOrderLeft(goals, order, outcome, SpotOf(bot));  // a take-over: where the bot left its order
    if (bot->GetGroup())
        QuestGroupBoard::Instance().NoteSpotRelease(bot->GetGUID().GetRawValue());  // WS17f: as OnOrderEnd
    if (!GoalApply::FailsOrder(outcome))
        return;
    bool const route = GoalApply::IsRouteOrder(goals, order);
    uint64 const log = LogNow(bot);
    uint32 const now = getMSTime();
    SpotAnswer const spot =
        route ? AnswerSpot(botAI, bot, goals, order, GoalApply::FailOfOutcome(outcome), log, judged) : SpotAnswer{};
    if (GoalApply::FailRouteOrder(goals, order, outcome, note, log, now, BlockMs(), spot.remember))
        NoteStalled(bot, goals);  // the remembered node's row
    // WS17c: as an order's own failed end; a help order's fails no stop (OnOrderEnd)
    if (route && (state.purposeBits & STATE_PURPOSE_KIND_BIT) && !QuestFieldExec::HelpOnly(order))
        QuestGroupBoard::Instance().NoteOrderFailed(bot->GetGUID().GetRawValue(), order.node);
    if (route)
        EndAtSpot(botAI, bot, goals, spot.end, log, now);
}

namespace
{
// A test's memory (RememberNode): the order's own end that remembers each cause (GoalApply::FailOfEnd)
struct RememberEnd
{
    std::string_view cause;
    QuestOrderEnd end;
    bool reached;
};
constexpr std::array<RememberEnd, 3> REMEMBER_ENDS{{{"dry", QuestOrderEnd::Dry, true},
                                                    {"danger", QuestOrderEnd::Danger, true},
                                                    {"unreached", QuestOrderEnd::Time, false}}};

constexpr std::string_view REMEMBER_EMPTY = "empty";  // questing-3 QT30: seen empty now, which no order's end says

RememberEnd const* RememberEndOf(std::string_view cause)
{
    auto const found = std::find_if(REMEMBER_ENDS.begin(), REMEMBER_ENDS.end(),
                                    [&](RememberEnd const& row) { return row.cause == cause; });
    return found == REMEMBER_ENDS.end() ? nullptr : &*found;
}
}  // namespace

void NoteDangerJudged(PlayerbotAI* botAI, QuestOrder const& order, DangerNode const& left, std::uint32_t own)
{
    Planner::BotState& state = botAI->planner;
    Player* const bot = botAI->GetBot();
    if (!state.goals || !bot || left.node != order.node)
        return;
    GoalApply::DangerWritten const written = GoalApply::NoteDanger(*state.goals, left, getMSTime());
    if (!written)
        return;
    if (written.evicted)  // groups-guilds WS20e (WS.83): the oldest entry pushed out of the MAX_DANGER
        LogDanger(bot, "danger_clear", "evicted", *written.evicted);
    // WS20e2: LogDanger's row with the unhurt side's strength beside the fight's (`own`, ordinary creatures)
    constexpr float PER_CREATURE = 1000.0f;
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField, "danger_mark", QuestOrderWordName(order.word),
                       static_cast<float>(left.node),
                       {{"strength", static_cast<float>(left.strength) / PER_CREATURE},
                        {"level", static_cast<float>(left.level)},
                        {"own", static_cast<float>(own) / PER_CREATURE}});
    ++state.stateVersion;  // a job out from before the entry would list the node for the bot alone
}

bool NoteDangerHeld(PlayerbotAI* botAI, DangerNode const& taken)
{
    Planner::BotState& state = botAI->planner;
    Player* const bot = botAI->GetBot();
    if (!state.goals || !bot || state.goals->danger.empty())
        return false;
    std::optional<DangerNode> const cleared = GoalApply::ClearHeld(*state.goals, taken);
    if (!cleared)
        return false;
    LogDanger(bot, "danger_clear", "held", *cleared);
    ++state.stateVersion;  // a plan out from before it would leave the node out
    return true;
}

bool IsRememberCause(std::string_view cause) { return cause == REMEMBER_EMPTY || RememberEndOf(cause) != nullptr; }

bool RememberNode(PlayerbotAI* botAI, std::uint32_t node, std::string_view cause)
{
    RememberEnd const* const row = RememberEndOf(cause);
    Player* const bot = botAI->GetBot();
    if (!IsRememberCause(cause) || !node || !bot)
        return false;
    GoalApply::BotGoals& goals = GoalsOf(botAI, bot);
    QuestOrder order;
    order.node = node;
    if (!row)
        GoalApply::NoteEmpty(goals, node, getMSTime());
    else if (GoalApply::RememberOrder(goals, order, GoalApply::FailOfEnd(row->end, row->reached),
                                      StatusEnd::Outcome::TimedOut, QuestOrderEndName(row->end), LogNow(bot),
                                      getMSTime(), BlockMs()))
        NoteStalled(bot, goals);
    ++botAI->planner.stateVersion;
    botAI->planner.AskPlan(ASK_OTHER);
    return true;
}

bool Owns(PlayerbotAI* botAI)
{
    return GoalApply::Owns(botAI->KeepsPossessions(), TestConstraints::GateOf(botAI->testConstraints).planner);
}

void QuestTurnedReady(PlayerbotAI* botAI)
{
    Planner::BotState& state = botAI->planner;
    ++state.stateVersion;  // a job out from before the completion would answer the log without it
    state.AskPlan(ASK_OTHER);
}

bool NodeSeenEmpty(PlayerbotAI* botAI, QuestOrderRun& run)
{
    QuestOrder const& order = run.order;
    Planner::BotState& state = botAI->planner;
    if (!state.goals || !GoalApply::IsRouteOrder(*state.goals, order))
        return false;
    // PN34: the order's other need nodes in sight are empty as of now too (NoteSeenEmpty)
    Player* const looking = botAI->GetBot();
    std::vector<uint32> const inSight = looking ? NodesSeenByLook(looking, order) : std::vector<uint32>{};
    GoalApply::NoteSeenEmpty(*state.goals, order.node, inSight, getMSTime());
    // Questing-4 QU36, planner-3 PV6: a field quest whose every listed node the bot saw empty in one round waits for
    // its target's respawn, is held to a farther one, or after two respawn times is set aside
    if (Player* const bot = botAI->GetBot())
        for (uint32 const quest : FieldQuests(order))
        {
            QuestAside::EmptyAnswer answer;
            NoteAside(bot,
                      QuestAside::NoteEmptyNode(
                          state.goals->aside, quest, order.node, [bot, quest]() { return ListedNodes(bot, quest); },
                          [bot, quest](std::vector<uint32> const& listed) { return ListedRespawn(bot, quest, listed); },
                          QuestFieldExec::QuickMs(run, QuestFieldExec::MinutesMs(Route::STAY_MINUTES)),
                          GameTime::GetGameTime().count() * 1000ULL, bot->GetLevel(),
                          NewRpgInternal::QuestProgress(bot, quest), answer));
            if (answer.waitMs)
            {
                uint32 const wait = static_cast<uint32>(answer.waitMs);
                run.respawnMs = run.respawnMs ? std::min(run.respawnMs, wait) : wait;
            }
            if (WorldLog::Active() && (answer.waitMs || answer.holdMs))
                WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField,
                                   answer.waitMs ? "spawn_wait" : "spawn_hold", "field",
                                   static_cast<float>(answer.waitMs + answer.holdMs) / IN_MILLISECONDS, {}, quest);
        }
    ++state.stateVersion;  // a job out from before the look would price the node as full
    state.AskPlan(ASK_OTHER);
    state.emptied = true;
    return true;
}

void NoteProgress(PlayerbotAI* botAI) { RestartStall(botAI->planner.stallNet); }

void SituationChanged(PlayerbotAI* botAI)
{
    Planner::BotState& state = botAI->planner;
    ++state.stateVersion;  // a job out from before the change would answer the old situation and spend the flag
    state.AskPlan(ASK_SITUATION);
    if (state.goals)
        state.goals->situationChanged = true;
}

void StrengthCheckpoint(PlayerbotAI* botAI)
{
    GoalsOf(botAI, botAI->GetBot()).strengthDue = true;
    SituationChanged(botAI);
}

bool EarnRuns(PlayerbotAI* botAI) { return RunningEarn(botAI) != nullptr; }

void SessionCheckpoint(PlayerbotAI* botAI)
{
    GoalsOf(botAI, botAI->GetBot()).sessionDue = true;
    SituationChanged(botAI);
}

char const* SessionEnded(PlayerbotAI* botAI)
{
    GoalApply::BotGoals* goals = botAI->planner.goals.get();
    if (!goals || !goals->sessionRun)
        return nullptr;
    GoalApply::SessionRun const& run = *goals->sessionRun;
    GoalApply::Active const& current = goals->slot.Query();
    if (!current.Is() || current.kind != run.goal.kind || current.target != run.goal.target)
        return nullptr;
    GoalApply::SessionEnd const end =
        GoalApply::SessionEndOf(run, SessionMinutes(run), botAI->GetBot()->GetSkillValue(run.skill));
    if (end == GoalApply::SessionEnd::Running)
        return nullptr;
    std::optional<GoalApply::SessionRun> const ended = GoalApply::EndSession(*goals);
    LogSessionEnd(botAI, *ended, end);
    SituationChanged(botAI);
    return end == GoalApply::SessionEnd::Closed ? "session_closed" : "session_time";
}

char const* EarnEnded(PlayerbotAI* botAI, bool lap)
{
    GoalApply::StrengthRun* run = RunningEarn(botAI);
    if (!run)
        return nullptr;
    GoalApply::EarnRun& earn = *run->earn;
    double const minutes = EarnMinutes(*run);
    if (!lap && !Strength::BoundPassed(earn.scope, minutes))
        return nullptr;
    earn.end = Strength::EndOf(earn.scope, EarnProgress(botAI, earn), true, minutes);
    return Strength::EarnStatusWord(earn.end);
}

bool StrengthAge(PlayerbotAI* botAI, float minutes)
{
    GoalApply::StrengthRun* run = RunningEarn(botAI);
    if (!run)
        return false;
    run->earn->scope.startMinutes -= minutes;
    return true;
}

Upkeep::SafeAreas SafeAreasHere(Player* bot, PlannerIndexes const& indexes)
{
    uint32 const mapId = bot->GetMapId();
    float const x = bot->GetPositionX();
    float const y = bot->GetPositionY();
    Upkeep::SafeAreas areas = SafeAreasAt(bot, indexes, mapId, x, y, bot->GetZoneId(), bot->GetAreaId(), nullptr);
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI)
        return areas;
    // Awareness AW38c: the roads. The hubs Upkeep::RoadAsked passes, nearest first (by their circle's edge), at most
    // SICK_ROAD_HUBS of them asked, by one search each (Awareness::QuietWalk, to the member nearest the bot); a hub's
    // safety, which reads reputations, only for the hubs the other facts pass
    float const reach = WorldTravel::ERRAND_MAX_WALK_MINUTES * MINUTE * bot->GetSpeed(MOVE_RUN);
    std::vector<std::pair<float, uint32_t>> nearest;
    for (std::size_t i = 0; i < indexes.hubs.size(); ++i)
    {
        Hub const& hub = indexes.hubs[i];
        if (hub.mapId != mapId)
            continue;
        float const edge = std::hypot(hub.x - x, hub.y - y) - hub.radius;
        bool const inOwnArea = areas.city && (hub.zoneId == areas.city || hub.areaId == areas.city);
        if (Upkeep::RoadAsked(true, edge <= 0.0f, inOwnArea, edge <= reach))
            nearest.emplace_back(edge, static_cast<uint32_t>(i));
    }
    std::sort(nearest.begin(), nearest.end());
    uint32_t asked = 0;
    for (std::pair<float, uint32_t> const& entry : nearest)
    {
        if (asked >= Upkeep::SICK_ROAD_HUBS)
            break;
        uint32_t const index = entry.second;
        Hub const& hub = indexes.hubs[index];
        if (!Upkeep::RoadAsked(HubSafeFor(bot, indexes, hub), false, false, true))
            continue;
        Service const* goal = nullptr;
        float goalYards = 0.0f;
        for (uint32_t const member : hub.members)
        {
            Service const& service = indexes.services[member];
            float const yards = std::hypot(service.x - x, service.y - y);
            if (service.mapId == mapId && (!goal || yards < goalYards))
            {
                goal = &service;
                goalYards = yards;
            }
        }
        if (!goal)
            continue;
        ++asked;
        if (Awareness::QuietWalk(botAI, {mapId, goal->x, goal->y, goal->z}))
            areas.roads.push_back(index);
    }
    return areas;
}

bool SafeWalkTo(Player* bot, PlannerIndexes const& indexes, Upkeep::SafeAreas const& here, std::uint32_t mapId, float x,
                float y, float z)
{
    if (mapId != bot->GetMapId())
        return false;
    uint32 zoneId = 0;
    uint32 areaId = 0;
    bot->GetMap()->GetZoneAndAreaId(bot->GetPhaseMask(), zoneId, areaId, x, y, z);
    return SafeWalk(bot, indexes, here, mapId, x, y, zoneId, areaId);
}

void NoteSickOpen(PlayerbotAI* botAI, bool open)
{
    Planner::BotState& state = botAI->planner;
    if (!state.goals || !GoalApply::SickOpenChanged(*state.goals, open))
        return;
    SituationChanged(botAI);
    if (!WorldLog::Active())
        return;
    Snapshot snapshot = FillSnapshot(botAI->GetBot(), state.stateVersion);
    // As the job's inputs (GoalsInputsOf): a test keeping the hearth off holds no stone
    if (!TestConstraints::HearthAllowed(botAI->testConstraints))
        snapshot.hasHearthstone = false;
    WriteSickArea(botAI, snapshot);
}

bool SafeRouteRuns(PlayerbotAI* botAI)
{
    GoalApply::BotGoals const* const goals = botAI->planner.goals.get();
    return goals && goals->plan && goals->plan->route.safeVisits && GoalApply::RunsRoute(goals->slot.Query()) &&
           !GoalApply::IsFarRoute(goals->slot.Query());
}

bool SafeGatherRuns(PlayerbotAI* botAI)
{
    GoalApply::BotGoals const* const goals = botAI->planner.goals.get();
    if (!goals || !goals->plan || !goals->plan->ranked.sickGoal)
        return false;
    Goals::GoalKind const kind = goals->slot.Query().kind;
    return kind == Goals::GoalKind::Gather || kind == Goals::GoalKind::Fish;
}

QuestFailRows::Sums& QuestStallsOf(PlayerbotAI* botAI, Player* bot) { return GoalsOf(botAI, bot).questStalls; }

void ResetPlanner(PlayerbotAI* botAI, StatusEnd::ResetList const& list)
{
    // The path is the bot's profession plan, neither its place nor its AI state: dropped with the goals, it took the
    // keep of every material with it, and a due material withdrawn from the bank was sold at the next vendor (NR15a)
    GoalApply::BotGoals const* const goals = botAI->planner.goals.get();
    std::shared_ptr<SkillPath::Path const> path =
        goals && list.skillPath == StatusEnd::ResetEffect::Kept ? goals->path : nullptr;
    uint32 const pathMs = goals ? goals->pathMs : 0;
    StatusEnd::ApplyReset(list.planner, botAI->planner);
    Player* const bot = botAI->GetBot();
    if (!path || !bot)
        return;
    GoalApply::BotGoals& fresh = GoalsOf(botAI, bot);
    fresh.path = std::move(path);
    fresh.pathMs = pathMs;
}

void NotePickup(PlayerbotAI* botAI, bool accepted, bool giverStillOffers)
{
    Planner::BotState& state = botAI->planner;
    if (!state.goals || !Owns(botAI))
        return;
    QuestLog::Round& round = state.goals->pickups;
    uint32 const now = getMSTime();
    if (accepted)
        QuestLog::NoteAccept(round, now);
    if (!QuestLog::PlanDue(round, now, giverStillOffers))
        return;
    round = {};
    SituationChanged(botAI);
}

void NoteBagSlots(PlayerbotAI* botAI)
{
    Planner::BotState& state = botAI->planner;
    if (!state.goals)
        return;
    uint16 const seen = state.goals->bagSlotsSeen;
    uint16 const slots = static_cast<uint16>(BagSlots(botAI->GetBot()));
    bool const changed = GoalApply::BagSlotsChanged(*state.goals, slots);
    if (TestProbe::On(botAI->testConstraints) && seen != slots)  // a test bot's trace (WT63c)
        LOG_INFO("playerbots", "[Probe] {} bag slots {} -> {} edge {}", botAI->GetBot()->GetName(), seen, slots,
                 changed);
    if (changed)
        SituationChanged(botAI);
}

uint32 OrderedBag(PlayerbotAI* botAI)
{
    // A bot whose planner a test holds keeps its goals from before the hold: its errands are the trigger's
    GoalApply::BotGoals const* goals = botAI->planner.goals.get();
    return goals && Owns(botAI) ? GoalApply::OrderedBagOf(*goals) : 0;
}

void NoteBagBought(PlayerbotAI* botAI)
{
    if (GoalApply::BotGoals* goals = botAI->planner.goals.get())
        goals->bagBought = true;
}

void NoteOwnStopDone(PlayerbotAI* botAI)
{
    if (GoalApply::BotGoals* goals = botAI->planner.goals.get())
        goals->ownStopDone = true;
}

void NoteSold(PlayerbotAI* botAI)
{
    if (GoalApply::BotGoals* goals = botAI->planner.goals.get())
        goals->sold = true;
}

void NoteBusiness(PlayerbotAI* botAI)
{
    GoalApply::BotGoals* const goals = botAI->planner.goals.get();
    std::shared_ptr<PlannerIndexes const> const indexes = goals && IndexesReady() ? Indexes() : nullptr;
    if (!indexes || !Owns(botAI))
        return;
    Player* bot = botAI->GetBot();
    uint32 const hub = HubAt(*indexes, PlaceOf(bot));
    if (!Goals::BusinessBegins(goals->businessHub, hub) || !indexes->hubs[hub].Has(ServiceKind::Innkeeper))
        return;
    bool const sameMap = bot->m_homebindMapId == bot->GetMapId();
    float const yards = sameMap ? bot->GetExactDist(bot->m_homebindX, bot->m_homebindY, bot->m_homebindZ) : 0.0f;
    if (!WorldTravel::BindIsFar(sameMap, yards))
        return;
    if (TestProbe::On(botAI->testConstraints))  // a test bot's trace (NQ1)
        LOG_INFO("playerbots", "[Probe] {} business in town {}", bot->GetName(), hub);
    SituationChanged(botAI);
}

bool StatusOver(PlayerbotAI* botAI, uint32 status, bool timerOver, bool sick)
{
    Player* bot = botAI->GetBot();
    GoalApply::BotGoals const* goals = botAI->planner.goals.get();
    GoalApply::PlannedAnswer answer;
    if (goals &&
        (goals->inFallback || (goals->slot.Query().source == GoalApply::Source::Planner && goals->slot.Query().Is())))
    {
        GoalApply::PlannedFacts facts;
        facts.status = status;
        facts.nowMs = getMSTime();
        facts.owns = Owns(botAI);
        facts.inFallback = goals->inFallback;
        facts.sick = sick;
        facts.statusMs = GetMSTimeDiffToNow(botAI->rpgInfo.startT);
        facts.fallbackMs = FallbackStatusMsOf(botAI->testConstraints);
        constexpr float AT_BIND_YARDS = 10.0f;  // the stone sets the bot down at its bind
        facts.atBind = bot->GetMapId() == bot->m_homebindMapId &&
                       bot->GetExactDist(bot->m_homebindX, bot->m_homebindY, bot->m_homebindZ) <= AT_BIND_YARDS;
        answer = GoalApply::PlannedEnd(goals->slot.Query(), facts);
    }
    if (answer.planned ? !answer.ends : !timerOver)
        return false;
    if (TestProbe::On(botAI->testConstraints))  // a test bot's trace (WT63e): what ended the status
        LOG_INFO("playerbots", "[Probe] {} status {} end {} after {} ms", bot->GetName(), status,
                 answer.planned ? answer.word : "timer", GetMSTimeDiffToNow(botAI->rpgInfo.startT));
    if (answer.planned)
    {
        RpgStatus::End(botAI, answer.outcome, {answer.word});
        // The stone moved the bot (NR3: a sick bot's hearth_bind): the next plan is made from its new place
        if (answer.outcome == StatusEnd::Outcome::Arrived)
            SituationChanged(botAI);
    }
    else
        RpgStatus::End(botAI, StatusEnd::Outcome::TimedOut);
    return true;
}

namespace
{
// Questing-4 QU35 (3.6 rule 3): the stall net's tick (StallNet.h). Watched: a planner goal of a kind without a hard end
// of its own while its run and the status that carries it out run and the bot lives. A full window without progress
// asks once (ASK_STALL, a breaking moment: OrderAtPlan) and ends the status as the order's own ends do, stall_net: a
// route order's end remembers its node (GoalApply::FailOfEnd), any other run ends timed out and EndRun judges it. The
// bot's progress is read at a window's start and end only
void StepStallNet(PlayerbotAI* botAI, Player* bot, Planner::BotState& state, uint32 now)
{
    GoalApply::BotGoals const& goals = *state.goals;
    GoalApply::Active const& goal = goals.slot.Query();
    uint32 const status = static_cast<uint32>(botAI->rpgInfo.GetStatus());
    bool const watched = goal.source == GoalApply::Source::Planner && goals.run.running && bot->IsAlive() &&
                         GoalApply::StallWatched(goal.kind, status);
    // QU35a: held where the bot does not work the goal: flight, a transport, a quest order's way or its respawn wait
    Planner::QuestOrderRun const* order = nullptr;
    if (NewRpgInfo::DoQuest const* quest = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data))
        order = quest->order ? &*quest->order : nullptr;
    bool const held = watched && GoalApply::StallHeld(status, bot->IsInFlight() || bot->GetTransport(),
                                                      order && !order->arrivedAt, order && order->sitting);
    StallStep const step = StepStall(state.stallNet, watched, held, bot->IsInCombat(), now);
    if (step == StallStep::None)
        return;
    ProgressMark const mark{LogNow(bot), XpNow(bot), goals.run.gainCounts ? GainNow(bot, goals.run.kind) : 0};
    if (step == StallStep::Begin)
    {
        state.stallNet.mark = mark;
        return;
    }
    if (!JudgeStall(state.stallNet, mark, goals.run.xpCounts, goals.run.gainCounts, now))
        return;
    ++state.stateVersion;  // a job out from before the stall would answer for the order it ends
    state.AskPlan(ASK_STALL);
    state.stalled = true;
    RpgStatus::End(botAI, StatusEnd::Outcome::TimedOut, {.word = QuestOrderEndName(QuestOrderEnd::Stall)});
}
}  // namespace

void PlannerHook(PlayerbotAI* botAI, Player* bot, bool const sick, std::function<bool(uint32)> const& workable)
{
    RowTimer const timer("planner hook");
    // The scope (KeepsPossessions: two flags and the master) is compared on every update, beside the state key, so a
    // master that changes nothing in the key still takes the bot out of scope. Bit 31 keeps the verdict
    Planner::BotState& state = botAI->planner;
    uint32 const key =
        StateKey(bot, sick) | PurposeKey(botAI->planner, bot) | (botAI->KeepsPossessions() ? STATE_SCOPE_BIT : 0);
    if (key != state.stateKey)
    {
        if ((state.stateKey & STATE_ALIVE_BIT) && !(key & STATE_ALIVE_BIT))
            state.died = true;  // questing-4 QU34: a breaking moment for the running order (OrderAtPlan)
        state.stateKey = key;
        ++state.stateVersion;
        state.AskPlan(ASK_SITUATION);
        if (state.goals)
            state.goals->situationChanged = true;
    }
    // Groups-2 GR18: a person's invitation no plan answered within its bound is declined `busy` (one atomic load while
    // none is held)
    if (PersonInvites::Instance().Any())
        if (std::optional<PersonInvites::Note> const late =
                PersonInvites::Instance().TakeLate(bot->GetGUID().GetCounter(), getMSTime()))
            AnswerPersonInvite(bot, *late, nullptr, nullptr);
    if (!(state.stateKey & STATE_SCOPE_BIT))
        return;
    // A test's hold on the planner (TestConstraints): no jobs, no goals taken
    if (!TestConstraints::GateOf(botAI->testConstraints).planner)
        return;
    // A change of the bot's assembly offers plans again (groups and guilds WS12c); looked at only while the planner
    // runs, so a hold's release still sees the change
    if (OffersChanged(state, bot, botAI->testConstraints, botAI->testCrew.load(std::memory_order_relaxed)))
    {
        state.AskPlan(ASK_SITUATION);
        if (state.goals)
            state.goals->situationChanged = true;
    }
    // Groups and guilds WS13a (WS.34): a questing member's group published a newer plan than its last job read; its
    // share is a moment, taken at the end of its running order as any new route (one atomic load while no questing
    // group has a board entry); WS13b: so is a change of who is away by the bot's view, and the end of a wait
    if (state.purposeBits & STATE_PURPOSE_KIND_BIT)
        if (Group* group = bot->GetGroup())
        {
            AwayView const view = AwayViewOf(bot, group);
            if (QuestGroupBoard::Instance().ShareWaiting(bot->GetGUID().GetRawValue(), view.known, view.away))
                state.AskPlan(ASK_SITUATION);
            // WS13c (WS.36): the one rule at a break, an activity, an interlude too long: the member leaves; groups-2
            // GR16: a company member's wish steps (a going own need asks its plan)
            bool asks = false;
            if (QuestGroupLeave(botAI, bot, group, state.goals.get(), asks))
                return;
            if (asks)
                state.AskPlan(ASK_SITUATION);
        }
    // Groups and guilds WS17c (WS.48): a running order a share replaces once the executor's target ends
    // (GoalApply::RefreshRoute's toTargetEnd) is replaced when the executor holds no target any more
    if (state.goals && state.goals->route.toTargetEnd)
    {
        NewRpgInfo::DoQuest const* doing = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data);
        if ((!doing || doing->targetGuid.IsEmpty()) && GoalApply::TargetEnded(state.goals->route))
            NewRpgInternal::MarkOrderReplaced(botAI, *state.goals->route.running, true);
    }

    uint32 const now = getMSTime();
    if (state.goals)
    {
        StepStallNet(botAI, bot, state, now);
        // Planner-3 PV6: a hold for a respawn ended: its nodes are no longer known empty, and a plan is asked
        std::vector<uint32> const back =
            QuestAside::HoldsEnded(state.goals->aside, GameTime::GetGameTime().count() * 1000ULL);
        if (!back.empty())
        {
            std::erase_if(state.goals->emptied, [&back](auto const& seen)
                          { return std::find(back.begin(), back.end(), seen.node) != back.end(); });
            ++state.stateVersion;
            state.AskPlan(ASK_OTHER);
        }
    }

    if (state.pending)
    {
        GoalApply::BotGoals* const goals = state.goals.get();
        if (std::optional<Result> const result = Pool().TryTake(bot->GetGUID().GetRawValue()))
        {
            // The pool keeps only the newest job's result (Submit), so this is the job the bot waits for; after a
            // reset of the AI (no job out) it is taken and counted but applied to nothing
            state.pending = false;
            state.spareNoted = false;
            Verdict const verdict = Recheck(*result, {bot->IsAlive(), state.stateVersion});
            Pool().CountVerdict(verdict);
            if (TestProbe::On(botAI->testConstraints))  // a test bot's trace (WT63c): a result not used is no plan
                LOG_INFO("playerbots", "[Probe] {} plan result verdict {}", bot->GetName(), static_cast<int>(verdict));
            if (goals && goals->jobOut)
            {
                goals->jobOut = false;
                if (verdict == Verdict::Use)
                {
                    TakeGoals(botAI, bot, *goals, *result, now, workable);
                    NoteShareTaken(bot, *goals);
                    NoteCompanyWish(bot, *goals);
                }
                else
                {
                    goals->lastRejected = true;
                    goals->lastFailed = false;
                }
            }
        }
        // A job that still waits or runs is waited for however long the queue is: only one that left no result
        // (failed, or its result expired untaken) is lost
        else if (getMSTimeDiff(state.lastSnapshotMs, now) > RESULT_KEEP_MS &&
                 !Pool().Outstanding(bot->GetGUID().GetRawValue()))
        {
            state.pending = false;  // the bot keeps today's pick and asks again (questing-4 QU35: no clock would)
            state.spareNoted = false;
            state.AskPlan(ASK_OTHER);
            if (goals)
            {
                goals->jobOut = false;
                goals->lastFailed = true;  // a lost job (failed, or waiting at Stop)
                goals->lastRejected = false;
            }
            // An expired result is counted by the pool already: lost counts only jobs that left none
            if (!Pool().ForgetExpired(bot->GetGUID().GetRawValue()))
                pendingLost.fetch_add(1, std::memory_order_relaxed);
        }
    }
    // The job out answers the bot's situation: its result is waited for. One asked before the situation changed would
    // be refused (Recheck), so the next goes out without waiting for it: the pool puts it in the old one's place in
    // the queue and keeps no result of the old one
    if (state.pending && state.jobVersion == state.stateVersion)
        return;

    uint32 const sinceSnapshot = getMSTimeDiff(state.lastSnapshotMs, now);
    bool const first = !state.lastSnapshotMs;
    // Questing-4 QU35: a plan is asked for at moments (AskPlan), with one clock since planner-3 PV3 (PV.1): a bot in a
    // fallback status asks every FALLBACK_ASK_MS, so its idling ends at the first plan with an option that can start
    if (!first && state.goals &&
        GoalApply::FallbackAskDue(state.goals->inFallback, sinceSnapshot, FallbackAskMsOf(botAI->testConstraints)))
        state.AskPlan(ASK_OTHER);
    bool const due = first || state.snapshotDue;
    if (GoalsDataReady())
    {
        if (!due || (!first && sinceSnapshot < GoalApply::MIN_SNAPSHOT_MS))
            return;
        if (TestProbe::On(botAI->testConstraints))  // a test bot's trace (WT63c): why a job goes out
            LOG_INFO("playerbots", "[Probe] {} snapshot submitted flag {} since {} key {:x}", bot->GetName(),
                     state.snapshotDue, sinceSnapshot / IN_MILLISECONDS, state.stateKey);
        RowTimer const submitTimer("planner submit");  // logic cost LG4
        SubmitGoals(botAI, bot, state, now);
        return;
    }
}

IdleStep OnIdle(PlayerbotAI* botAI, Player* bot, std::function<bool(uint32)> const& workable)
{
    Planner::BotState& state = botAI->planner;
    if (!(state.stateKey & STATE_SCOPE_BIT))
        return {};
    uint32 const now = getMSTime();
    GoalApply::BotGoals& goals = GoalsOf(botAI, bot);
    QuestTests const tests = TestsOf(bot, workable);

    // A plan the bridge paused: the bot stands idle until resumed (GoalApply::StillPaused)
    if (GoalApply::StillPaused(goals, now))
        return {false, true, "paused"};
    // Planner PN24: the own end whose ask the status end held (GoalApply::StatusEndAsks), spent at this step: the route
    // goes on, or the ask is made below (OwesAsk)
    std::optional<QuestOrderEnd> const heldAsk = std::exchange(goals.heldAsk, std::nullopt);

    // The current goal goes on: the route's next order (questing WQ18b: StartRoute
    // gives the order again when its executor did not end it), or the goal an interlude interrupted. A goal whose
    // executor ended ends its run (GoalApply::EndRun): its key stalls for the block time (BlockMs) when the log is as
    // it was at its start, unless its status was ended from outside (GoalApply::NoteStatusEnd); its executor starting
    // again clears that mark
    if (goals.slot.Query().Is())
    {
        GoalApply::Active const current = goals.slot.Query();
        bool const routeRuns = goals.run.running && GoalApply::RunsRoute(current);
        // Planner PN24 (PN.32): the checkpoint of a held ask reads the held plan: its variation, before the next order.
        // A job out or due draws it from the fresh plan instead (ConsiderSwitch)
        if (routeRuns && heldAsk == QuestOrderEnd::Done && !state.pending && !state.snapshotDue &&
            StartHeldVariation(botAI, bot, goals, now, tests))
        {
            Publish(bot, goals);
            return {true, false, nullptr};
        }
        bool const goesOn = routeRuns && StartRoute(botAI, bot, goals, current.target);
        if (goesOn)
        {
            // The bot holds its next order, and an order's own end the route went on from alone asked for a plan
            // (PN24: the guard of AsksAtStatusEnd; a failure end asks, and is not counted): once a job
            AskClass const asked = state.pending       ? state.jobClass
                                   : state.snapshotDue ? AskClassOf(!state.lastSnapshotMs, state.dueWhy)
                                                       : AskClass::Count;
            if (asked == AskClass::StatusEnd && goals.ownEndAsked && !std::exchange(state.spareNoted, true))
            {
                asksSpare.fetch_add(1, std::memory_order_relaxed);
                CountRow("planner ask spare");
            }
            GoalApply::ContinueRun(goals);
            goalsContinued.fetch_add(1, std::memory_order_relaxed);
            Publish(bot, goals);
            return {true, false, nullptr};
        }
        // Questing-3 QT5a: a far goal that arrived is the near route's; its arrival's order ended before the plan it
        // asked for came: the goal waits for that plan while one is coming (a job out or due), so the plan's switch
        // weighs a move against it by the bot's margin. No job coming: it ends as any goal
        if (goals.run.running && GoalApply::RunsRoute(current) && GoalApply::AwaitsPlan(goals) &&
            (state.pending || state.snapshotDue))
            return {false, true, "awaits_plan"};
        if (goals.run.running && !Goals::IsInterlude(current.kind))
            GoalApply::EndRun(goals, LogNow(bot), XpNow(bot), now, BlockMs(), GainNow(bot, goals.run.kind));
        NoteStalled(bot, goals);
        std::uint32_t const behindMs = goals.slot.PreviousStartedMs();
        if (goals.slot.End(now))
        {
            GoalApply::FollowStrength(goals, behindMs);  // strength SG8: an earning goes on after the needs' trip
            GoalApply::Active const resumed = goals.slot.Query();
            if (TestProbe::On(botAI->testConstraints))  // a test bot's trace (WT63e): the clock without the interlude
                LOG_INFO("playerbots", "[Probe] {} resumes kind {}: its order counts {:.1f} of {:.1f} min{}",
                         bot->GetName(), static_cast<int>(resumed.kind), goals.slot.MinutesSince(now), resumed.minutes,
                         goals.slot.Bounded() ? " (interludes over the bound)" : "");
            GoalApply::Executor const executor = GoalApply::ExecutorFor(resumed, ReachOf(bot, resumed, tests));
            if (StartGoal(botAI, bot, goals, resumed, executor, tests,
                          goals.slot.Bounded() ? RESUME_BOUND_WORD : RESUME_WORD))
            {
                GoalApply::ContinueRun(goals);
                goalsResumed.fetch_add(1, std::memory_order_relaxed);
                Publish(bot, goals);
                return {true, false, nullptr};
            }
            NoteResumeNotStarted(bot, resumed, executor);
            LogStrengthEnd(botAI, goals);  // strength SG8: a strength goal that cannot go on ends here
            GoalApply::NoteStrengthEnd(goals);
            if (std::optional<GoalApply::SessionRun> const ended = GoalApply::NoteSessionEnd(goals, true))  // WPC29
            {
                LogSessionEnd(botAI, *ended, GoalApply::SessionEnd::LastStop);
                SituationChanged(botAI);
            }
            if (goals.run.running)
                GoalApply::EndRun(goals, LogNow(bot), XpNow(bot), now, BlockMs(), GainNow(bot, goals.run.kind));
            NoteStalled(bot, goals);
            goals.slot.End(now);
        }
    }

    // A goal's or a pause's end above shows now: a bot that waits below publishes nothing until its job's answer
    if (GoalApply::ViewStale(goals))
        Publish(bot, goals);
    // Planner PN24: a held ask whose route gave no order (a remembered or refused order, none on the map, the goal
    // ended) is asked now, unless a job is out or due: no bot stays without an order and without a plan coming
    if (GoalApply::OwesAsk(heldAsk.has_value(), state.pending || state.snapshotDue))
        state.AskPlan(ASK_STATUS_END);

    GoalApply::IdleInput in;
    in.ready = GoalsDataReady();
    // An unused plan is the bot's next step whatever its age; one from before a change of its situation is not (as
    // Recheck refuses a result), and the plan asked for at the change is waited for
    in.freshPlan = goals.plan && !goals.planUsed && goals.planVersion == state.stateVersion;
    in.jobComing = state.pending || state.snapshotDue;
    if (!goals.idleSinceMs)
        goals.idleSinceMs = std::max<uint32>(now, 1);
    in.idleForMs = getMSTimeDiff(goals.idleSinceMs, now);
    in.lastRejected = goals.lastRejected;
    in.lastFailed = goals.lastFailed;
    GoalApply::IdleDecision const decision = GoalApply::DecideIdle(in);
    if (decision.action == GoalApply::IdleAction::Wait)
    {
        if (!goals.waitCounted)
            planWaits.fetch_add(1, std::memory_order_relaxed);
        goals.waitCounted = true;
        return {false, true, "plan_wait"};
    }
    goals.idleSinceMs = 0;
    goals.waitCounted = false;

    GoalApply::Fallback reason = decision.reason;
    FirstRefusal first;
    if (decision.action == GoalApply::IdleAction::Apply)
    {
        LogStrength(bot, goals);
        SpendPlanMoments(botAI, goals);  // questing-4 QU35: the idle step's full choice decides
        if (ApplyPlan(botAI, bot, goals, now, tests, WorldLog::STATUS_REASON_OTHER, &first))
        {
            goalsApplied.fetch_add(1, std::memory_order_relaxed);
            Publish(bot, goals);
            return {true, false, nullptr};
        }
        reason = goals.plan && !goals.plan->ranked.ok ? GoalApply::Fallback::Failed
                                                      : GoalApply::NotStartedReason(first.options, first.stalled);
        // Groups and guilds WS20f2 (WS.84): a questing member's no-option answer asks its group's plan anew, once per
        // inputs; a plan that gives no member on its map an order ends the group
        if (reason == GoalApply::Fallback::NoOption && goals.plan && bot->GetGroup() &&
            (botAI->planner.purposeBits & STATE_PURPOSE_KIND_BIT) &&
            QuestGroupBoard::Instance().NoteNoOptions(bot->GetGUID().GetRawValue()))
            botAI->planner.AskPlan(ASK_SITUATION);
    }
    // A fallback the plan did not go through (groups and guilds WS12d): its offers are answered here, as ApplyPlan
    // would, so no asker waits out the step for a bot that will not come
    else if (goals.plan)
        DeclineOffers(botAI, bot, goals.plan->ranked, false);
    // The no-option loop's bound (WN4, planner-4 PW1): no option, refused and stalled answers count; from the
    // NO_OPTION_BOUND-th in a row the plan offers the stone home and the fallback leaves out rest unless it cools
    GoalApply::Fallback const unstarted = reason;
    reason = GoalApply::BoundNoOption(goals, reason, NoOptionBoundOf(botAI->testConstraints));
    bool const noted = unstarted == GoalApply::Fallback::CannotStart || unstarted == GoalApply::Fallback::Stalled;
    uint32 const note = noted ? static_cast<uint32>(first.kind) : 0;
    if (TestProbe::On(botAI->testConstraints))  // a test bot's trace (WT63e): why the plan started nothing
        LOG_INFO("playerbots", "[Probe] {} fallback {} options {} stalled {} first {}:{}", bot->GetName(),
                 GoalApply::FallbackWord(reason), first.options, first.stalled, static_cast<int>(first.kind),
                 static_cast<int>(first.result));
    fallbacks[static_cast<std::size_t>(reason)].fetch_add(1, std::memory_order_relaxed);
    GoalApply::NoteFallback(goals, reason, now);
    Publish(bot, goals);
    // Planner-4 PW1: a held stone on cooldown keeps rest in the list past the bound (only read there)
    bool const stoneCooling = reason == GoalApply::Fallback::NoOptionStuck &&
                              TestConstraints::HearthAllowed(botAI->testConstraints) &&
                              bot->GetSpellHistory()->HasCooldown(SPELL_HEARTHSTONE) &&
                              bot->HasItemCount(StartingHistory::ITEM_HEARTHSTONE, 1);
    return {false, false, GoalApply::FallbackWord(reason), true, note, GoalApply::BoundMoves(reason, stoneCooling)};
}

std::vector<NewRpgStatus> IdleStatuses(IdleStep const& step)
{
    std::vector<NewRpgStatus> statuses;
    for (uint32 const status :
         GoalApply::IdleList(step.fallback, step.moving, sPlayerbotAIConfig.Lone.TestQuestingOnly, step.purpose))
        statuses.push_back(static_cast<NewRpgStatus>(status));
    return statuses;
}

bool HasExternalGoal(uint64 bot)
{
    std::lock_guard<std::mutex> lock(viewsMutex);
    auto const view = views.find(bot);
    return view != views.end() &&
           (view->second.paused || (view->second.goal.Is() && GoalApply::IsExternal(view->second.goal.source)));
}

GoalApply::BridgeAnswer BridgeGoal(PlayerbotAI* botAI, Player* bot, GoalApply::BridgeOrder order,
                                   std::string const& place, uint32 quest)
{
    using GoalApply::BridgeAnswer;
    using GoalApply::BridgeOrder;
    Planner::BotState& state = botAI->planner;
    GoalApply::BridgeFacts facts;
    // The planner's scope as OnIdle sees it: only there does the goal go on and end
    facts.inScope = (state.stateKey & STATE_SCOPE_BIT) && InScopeNow(botAI);
    if (facts.inScope && state.goals)
        facts.current = state.goals->slot.Query();
    bool const trip = order == BridgeOrder::GoTo || order == BridgeOrder::MeetAt;
    std::optional<TravelRoute::Point> const at = trip ? TravelPlaces::Resolve(place) : std::nullopt;
    facts.placeKnown = at.has_value();
    facts.there = at && at->mapId == bot->GetMapId() && bot->GetDistance2d(at->x, at->y) <= GoalApply::GIVER_YARDS;
    facts.openWorld = !bot->GetMap()->Instanceable();
    QuestStatus const status = quest ? bot->GetQuestStatus(quest) : QUEST_STATUS_NONE;
    facts.questInLog = status == QUEST_STATUS_INCOMPLETE || status == QUEST_STATUS_COMPLETE;
    facts.canGrind = !bot->HasPlayerFlag(PLAYER_FLAGS_RESTING);
    facts.canGather = botAI->HasSkill(SKILL_HERBALISM) || botAI->HasSkill(SKILL_MINING);
    // One search on this thread, as the route topic runs it; its PerfMonitor row is "bridge route order"
    facts.route = [bot, &at]
    {
        RowTimer const timer("bridge route order");
        TravelRoute::Request const request(TravelRoute::FillSnapshot(bot, 0), *at);
        std::shared_ptr<TravelRoute::StuckEdges const> const stuck = TravelRoute::StuckBook::Instance().Current();
        // Without flight maps a flyer's fly legs are priced, not flown: no flight search on a map thread (contract C3)
        TravelRoute::Params params = TravelRoute::ConfiguredParams();
        params.flightMaps = nullptr;
        return TravelRoute::Search(TravelGraph::Instance(), request, *stuck, params).ok;
    };
    BridgeAnswer const answer = GoalApply::BridgeCheck(order, facts);
    if (answer != BridgeAnswer::Done)
        return answer;

    uint32 const now = getMSTime();
    GoalApply::BotGoals& goals = GoalsOf(botAI, bot);
    if (order == BridgeOrder::Pause || order == BridgeOrder::Resume)
    {
        // An ordered end: a trip writes its abort rows (abort:order, the status core's trip arm)
        if (GoalApply::BridgePause(goals, order == BridgeOrder::Pause, now))
            RpgStatus::End(botAI, StatusEnd::Outcome::Ordered);
        if (order == BridgeOrder::Resume)
            state.AskPlan(ASK_OTHER);
        Publish(bot, goals);
        return BridgeAnswer::Done;
    }

    Place const here = PlaceOf(bot);
    GoalApply::Active goal =
        GoalApply::BridgeGoalFor(order, here, at ? Place{at->mapId, at->x, at->y, at->z} : here, quest, now);
    // The bridge's order is the partner's wish: no stall check (GoalApply::MayStart), but its run is judged at its end.
    // Its errands and its set-hearth go through their entries as an order, an interlude that keeps the interrupted
    // goal's run; one the entry refuses finds nothing to do here
    QuestTests const tests{[](uint32) { return false; }};
    GoalApply::Reach reach;
    reach.sameMap = true;
    reach.deliverable = status == QUEST_STATUS_COMPLETE;
    reach.workable = status == QUEST_STATUS_INCOMPLETE;
    GoalApply::Executor const executor = GoalApply::ExecutorFor(goal, reach);
    char const* const word = order == BridgeOrder::Errands     ? "errand"
                             : order == BridgeOrder::SetHearth ? "inn"
                                                               : WorldLog::STATUS_REASON_OTHER;
    GoalApply::StartResult const result =
        GoalApply::StartActive(goals, goal.kind, executor,
                               {GoalApply::GoalKey(goal, executor), LogNow(bot), XpNow(bot), false, now, BlockMs()},
                               [&] { return StartGoal(botAI, bot, goals, goal, executor, tests, word); });
    NoteStalled(bot, goals);
    if (result != GoalApply::StartResult::Started)
        return GoalApply::BridgeRefused(order);
    GoalApply::TakeBridgeGoal(goals, std::move(goal));
    Publish(bot, goals);
    return BridgeAnswer::Done;
}

bool PublishedPlan(uint64 bot, GoalApply::PlanView& out)
{
    std::lock_guard<std::mutex> lock(viewsMutex);
    auto const view = views.find(bot);
    if (view == views.end())
        return false;
    out.goal = view->second.goal;
    out.plan = view->second.plan;
    out.planMs = view->second.planMs;
    out.jobOut = view->second.jobOut;
    out.lastFallback = view->second.lastFallback;
    out.paused = view->second.paused;
    return true;
}

bool HandleGoalCommand(ChatHandler* handler, char const* args)
{
    std::istringstream in(args ? args : "");
    std::string word;
    in >> word;
    std::string name = word;
    Player* player = !name.empty() && normalizePlayerName(name) ? ObjectAccessor::FindPlayerByName(name) : nullptr;
    if (word.empty())
    {
        handler->SendErrorMessage("Usage: playerbots planner goal <bot name>");
        return false;
    }
    if (!player || !player->IsInWorld())
    {
        handler->SendErrorMessage("PLANNER goal: no player {} online", word);
        return false;
    }
    GoalView view;
    bool found = false;
    {
        std::lock_guard<std::mutex> lock(viewsMutex);
        auto const it = views.find(player->GetGUID().GetRawValue());
        if (it != views.end())
        {
            view = it->second;
            found = true;
        }
    }
    if (!found)
    {
        handler->PSendSysMessage("GOAL {}: not seen by the planner (no persistent bot in scope yet)",
                                 player->GetName());
        return true;
    }
    uint32 const now = getMSTime();
    auto const seconds = [now](uint32 ms) { return static_cast<float>(getMSTimeDiff(ms, now)) / IN_MILLISECONDS; };
    GoalApply::Active const& goal = view.goal;
    if (goal.Is())
        handler->PSendSysMessage("GOAL {}: goal {} from {} ({}), {:.1f} min in, {:.3f}/min over {:.1f} min",
                                 player->GetName(), ChoiceOf(goal), GoalApply::SourceWord(goal.source), goal.reason,
                                 seconds(goal.startedMs) / MINUTE, goal.valuePerMinute, goal.minutes);
    else
        handler->PSendSysMessage("GOAL {}: no goal", player->GetName());
    if (view.planMs)
        handler->PSendSysMessage("  plan {:.0f} s old, {} options{}{}{}", seconds(view.planMs), view.options.size(),
                                 view.failure.empty() ? "" : ", no ranking: ", view.failure,
                                 view.jobOut ? "; a job is out" : "");
    else
        handler->PSendSysMessage("  no plan yet{}", view.jobOut ? "; a job is out" : "");
    if (view.plan && !view.plan->ranked.shortText.empty())
        handler->PSendSysMessage("  {}", view.plan->ranked.shortText);
    for (OptionLine const& option : view.options)
        handler->PSendSysMessage("  {} {:.3f}/min over {:.1f} min: {}", option.choice, option.valuePerMinute,
                                 option.minutes, option.reason);
    if (view.lastFallbackMs)
        handler->PSendSysMessage("  last fallback {} {:.0f} s ago", GoalApply::FallbackWord(view.lastFallback),
                                 seconds(view.lastFallbackMs));
    return true;
}

std::vector<std::string> PlannerStatus()
{
    PoolStats const stats = Pool().Stats();
    double const busy = stats.threads && stats.uptimeNs ? 100.0 * static_cast<double>(stats.busyNs) /
                                                              (static_cast<double>(stats.threads) * stats.uptimeNs)
                                                        : 0.0;
    auto const us = [](std::uint64_t ns) { return static_cast<double>(ns) / NANOS_PER_MICRO; };
    auto const verdict = [&stats](Verdict v) { return stats.verdicts[static_cast<std::size_t>(v)]; };
    std::vector<std::string> lines = {
        Acore::StringFormat("PLANNER pool: {} worker(s), busy {:.4f}%, jobs {} submitted, {} replaced, {} dropped, {} "
                            "run, {} failed, {} waiting (peak {}), compute p50/p95 {:.2f}/{:.2f} us, mean {:.2f} us, "
                            "queue wait p50/p95 {:.2f}/{:.2f} us, tasks {} posted, {} run",
                            stats.threads, busy, stats.submitted, stats.replaced, stats.dropped, stats.run,
                            stats.failures, stats.waiting, stats.peakWaiting, us(stats.computeP50Ns),
                            us(stats.computeP95Ns), stats.run ? us(stats.computeNs) / stats.run : 0.0,
                            us(stats.waitP50Ns), us(stats.waitP95Ns), stats.posted, stats.tasksRun),
        Acore::StringFormat("PLANNER results: {} made, {} taken ({} used; rejected {} dead, {} version), {} "
                            "expired, {} superseded, {} waiting; {} snapshots built, {} lost (no result: failed)",
                            stats.made, stats.taken, verdict(Verdict::Use), verdict(Verdict::Dead),
                            verdict(Verdict::Version), stats.expired, stats.superseded, stats.results,
                            snapshotsBuilt.load(std::memory_order_relaxed),
                            pendingLost.load(std::memory_order_relaxed)),
    };
    auto const asked = [](AskClass c) { return asks[static_cast<std::size_t>(c)].load(std::memory_order_relaxed); };
    lines.push_back(
        Acore::StringFormat("PLANNER asks: jobs asked for by first {}, situation {}, status end {} ({} while the "
                            "goal went on; {} held for the route's next order), other {}, stall {}; {} jobs over 1 s",
                            asked(AskClass::First), asked(AskClass::Situation), asked(AskClass::StatusEnd),
                            asksSpare.load(std::memory_order_relaxed), asksHeld.load(std::memory_order_relaxed),
                            asked(AskClass::Other), asked(AskClass::Stall), slowJobs.load(std::memory_order_relaxed)));
    std::size_t plannerBots = 0;
    {
        std::lock_guard<std::mutex> lock(viewsMutex);
        plannerBots = views.size();
    }
    auto const fallback = [](GoalApply::Fallback reason)
    { return fallbacks[static_cast<std::size_t>(reason)].load(std::memory_order_relaxed); };
    auto const count = [](std::atomic<uint64> const& counter) { return counter.load(std::memory_order_relaxed); };
    lines.push_back(Acore::StringFormat(
        "PLANNER goals: bots {} planner; goals {} applied, {} continued, {} resumed, {} switched; {} "
        "waits; fallbacks not_ready {}, failed {}, late {}, rejected {}, no_option {}, cannot_start {}, stalled {}, "
        "no_option_stuck {}; {} out of scope, {} stalled goals skipped, {} switches started nothing, {} interludes "
        "passed over for their "
        "retry",
        plannerBots, count(goalsApplied), count(goalsContinued), count(goalsResumed), count(goalSwitches),
        count(planWaits), fallback(GoalApply::Fallback::NotReady), fallback(GoalApply::Fallback::Failed),
        fallback(GoalApply::Fallback::Late), fallback(GoalApply::Fallback::Rejected),
        fallback(GoalApply::Fallback::NoOption), fallback(GoalApply::Fallback::CannotStart),
        fallback(GoalApply::Fallback::Stalled), fallback(GoalApply::Fallback::NoOptionStuck), count(scopeRefused),
        count(stalledSkips), count(switchNotStarted), count(retrySkips)));
    uint64 const routeJobs = count(routeCosts.jobs);
    uint64 const routeSearches = count(routeCosts.searches);
    lines.push_back(
        Acore::StringFormat("PLANNER route cost: {} jobs, {} ways asked, {} searches ({:.1f} a job, cap {}), "
                            "{} without a route, {} capped",
                            routeJobs, count(routeCosts.asked), routeSearches,
                            routeJobs ? static_cast<double>(routeSearches) / routeJobs : 0.0, ROUTE_SEARCHES_PER_JOB,
                            count(routeCosts.noRoute), count(routeCosts.capped)));
    for (std::string& line : IndexStatus())
        lines.push_back(std::move(line));
    return lines;
}

bool HandleStatusCommand(ChatHandler* handler, char const* /*args*/)
{
    for (std::string const& line : PlannerStatus())
        handler->PSendSysMessage("{}", line);
    return true;
}

bool HandleSelftestCommand(ChatHandler* handler, char const* /*args*/)
{
    std::vector<std::string> failures;
    std::vector<std::string> notes;
    uint32 const checks = PoolSelftest(failures, notes, SELFTEST_BOTS_PER_THREAD);
    handler->PSendSysMessage("PLANNER selftest: {}, {} checks, {} failed", failures.empty() ? "PASS" : "FAIL", checks,
                             failures.size());
    for (std::string const& note : notes)
        handler->PSendSysMessage("  {}", note);
    for (std::size_t i = 0; i < failures.size() && i < SELFTEST_FAILURES_SHOWN; ++i)
        handler->PSendSysMessage("FAIL: {}", failures[i]);
    return true;
}
}  // namespace Planner
