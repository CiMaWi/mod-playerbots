/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <cmath>
#include <limits>
#include <list>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "Awareness.h"
#include "BotTravel.h"
#include "BroadcastHelper.h"
#include "ChatHelper.h"
#include "CheckMountStateAction.h"
#include "ClassQuestCompletion.h"
#include "Creature.h"
#include "EventLog.h"
#include "Formulas.h"
#include "G3D/Vector2.h"
#include "GameObject.h"
#include "GameTime.h"
#include "GoalInterface.h"
#include "GossipDef.h"
#include "GridTerrainData.h"
#include "Group.h"
#include "KillValues.h"
#include "Log.h"
#include "LootObjectStack.h"
#include "Map.h"
#include "NewRpgAction.h"
#include "NewRpgBaseAction.h"
#include "NewRpgHelpers.h"
#include "NewRpgInfo.h"
#include "NewRpgInternal.h"
#include "NewRpgQuestGuard.h"
#include "NewRpgStatusEnd.h"
#include "NodeOffers.h"
#include "ObjectAccessor.h"
#include "ObjectDefines.h"
#include "ObjectGuid.h"
#include "ObjectMgr.h"
#include "PathGenerator.h"
#include "PerfMonitor.h"
#include "PlannerBotState.h"
#include "PlannerIndexViews.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotTextMgr.h"
#include "Playerbots.h"
#include "PursuitRules.h"
#include "QuestAway.h"
#include "QuestDef.h"
#include "QuestExecRules.h"
#include "QuestFailRecord.h"
#include "QuestFailRows.h"
#include "QuestFieldExec.h"
#include "QuestFields.h"
#include "QuestGiveUp.h"
#include "QuestLogRules.h"
#include "QuestPackets.h"
#include "QuestPlaceGate.h"
#include "QuestPlaceRules.h"
#include "QuestRoute.h"
#include "QuestingConfig.h"
#include "Random.h"
#include "RpgMemos.h"
#include "Steering.h"
#include "TestConstraints.h"
#include "TestProbe.h"
#include "Timer.h"
#include "TravelGraph.h"
#include "TravelMgr.h"
#include "World.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"
#include "WorldLogStatus.h"
#include "WorldPacket.h"
#include "WorldSession.h"

void NewRpgInternal::KeepKillValues(PlayerbotAI* botAI, std::vector<Planner::QuestFields::Need> const& needs)
{
    if (botAI)
        botAI->planner.killValues = std::make_shared<Planner::QuestFields::KillValues const>(needs);
}

uint32 NewRpgInternal::QuestProgress(Player* bot, uint32 questId)
{
    auto const it = bot->getQuestStatusMap().find(questId);
    if (it == bot->getQuestStatusMap().end())
        return 0;
    QuestStatusData const& progress = it->second;
    uint32 sum = progress.Explored ? 1 : 0;
    for (uint8 i = 0; i < QUEST_OBJECTIVES_COUNT; ++i)
        sum += progress.CreatureOrGOCount[i];
    for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
        sum += progress.ItemCount[i];
    return sum;
}

using NewRpgInternal::QuestProgress;

namespace
{
// The order's run stamp: one per order run and bot (the clock tells a new run from the one before by it)
uint32 PursuitRun(PlayerbotAI* botAI, NewRpgInfo::DoQuest& data)
{
    if (!data.run)
        data.run = ++botAI->pursuitClocks.uses;
    return data.run;
}

// The order's give-up clock, ticked once per executor tick (PursuitRules.h): the cause the order is given up for,
// nullptr while it goes on. A quest no longer in the log (done, dropped) forgets its clock
char const* TickPursuit(PlayerbotAI* botAI, Player* bot, NewRpgInfo::DoQuest& data)
{
    Pursuit::Key const key{Pursuit::Kind::Quest, data.questId};
    QuestStatus const status = bot->GetQuestStatus(data.questId);
    if (status != QUEST_STATUS_INCOMPLETE && status != QUEST_STATUS_COMPLETE)
    {
        Pursuit::Forget(botAI->pursuitClocks, key);
        return nullptr;
    }
    Pursuit::Clock& clock = Pursuit::Take(botAI->pursuitClocks, key);
    uint32 const run = PursuitRun(botAI, data);
    uint32 const now = getMSTime();
    uint32 const since = data.pursuitTick ? getMSTimeDiff(data.pursuitTick, now) : 0;
    data.pursuitTick = now;
    Pursuit::Tick(clock, true, run, since, QuestProgress(bot, data.questId));
    uint32 const limit = Pursuit::LimitMs(sPlayerbotAIConfig.Questing.GiveUpMinutes,
                                          TestConstraints::GiveUpShortened(botAI->testConstraints));
    // At the ender the log no longer moves: the limit passed there is no ender the bot can use
    return Pursuit::Decide(clock, limit, nullptr,
                           status == QUEST_STATUS_COMPLETE ? Pursuit::NO_ENDER : Pursuit::TIMEOUT);
}

// questing WQ19a: the open needs of the bot's log (QuestFields::Needs over its slots, at neutral prices; the slots
// carry the items held, so an item need counts what is left). WQ38: as the bot's group sees them (a lone bot works the
// elite quests its strength holds, PX13). WQ34: a given-up quest gives none
std::vector<Planner::QuestFields::Need> SlotNeeds(Player* bot, Planner::QuestIndex const& index,
                                                  std::vector<Planner::QuestSlot> const& slots,
                                                  std::vector<uint32> const& givenUp)
{
    Planner::QuestFields::Pricing pricing{};
    pricing.level = bot->GetLevel();  // a quest that is red for the bot gives no need (questing-2 QS.6)
    pricing.craftQuest = Planner::CraftQuestOf(bot);
    Group const* group = bot->GetGroup();
    if (!group)
        pricing.party = Planner::LoneParty(bot);
    return Planner::QuestFields::Needs(index, slots, static_cast<uint8>(bot->GetTeamId()), pricing,
                                       group ? group->GetMembersCount() : 1, givenUp);
}

std::vector<Planner::QuestSlot> LogSlots(Player* bot)
{
    std::vector<Planner::QuestSlot> slots;
    slots.reserve(bot->GetQuestLogSize());
    Planner::FillSlots(bot, slots);
    return slots;
}

std::vector<Planner::QuestFields::Need> LogNeeds(Player* bot, Planner::QuestIndex const& index)
{
    std::shared_ptr<Planner::QuestLog::Record const> const record =
        NewRpgHelpers::OrderRecord(GET_PLAYERBOT_AI(bot), bot);
    return SlotNeeds(bot, index, LogSlots(bot), record->givenUp);
}

// Whether the bot can still take a quest an order expects it to take (questing WQ18b): not in its log, not handed
// in, and not given up (QuestLogRules' Read)
bool Takeable(Player* bot, Planner::QuestLog::Record const& record, uint32 questId)
{
    return bot->GetQuestStatus(questId) == QUEST_STATUS_NONE && !bot->GetQuestRewardStatus(questId) &&
           !std::binary_search(record.givenUp.begin(), record.givenUp.end(), questId);
}

// Groups-guilds WS13b: the creatures a help need seeks (the executor's SeekTarget over the same objective): a kill
// objective's KillEntries, an item objective's droppers; none for any other work (each member uses, talks or opens
// for itself)
std::vector<uint32> HelpEntries(Player* bot, Planner::QuestIndex const& index, uint32 questId, uint32 objective)
{
    Planner::QuestRecord const* record = index.Find(questId);
    if (!record || objective >= Planner::QuestExec::ObjectiveCount(*record))
        return {};
    Planner::QuestObjective const& work = Planner::QuestExec::ObjectiveAt(*record, objective);
    switch (Planner::QuestExec::WorkOf(work, static_cast<uint8>(bot->GetTeamId())))
    {
        case Planner::QuestExec::Work::Kill:
            return Planner::QuestExec::KillEntries(work);
        case Planner::QuestExec::Work::Loot:
            return work.seek;
        default:
            return {};
    }
}

// WS13b: the order's help needs: those its share no longer expects close (QuestFieldExec::KeepHelps), new ones are
// appended to its count with their seeks (OpenHelps)
void AddHelps(Player* bot, Planner::QuestOrderRun& run)
{
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    if (!index)
        return;
    Planner::QuestFieldExec::KeepHelps(run.open, run.order);
    std::size_t const from = run.open.size();
    Planner::QuestFieldExec::OpenHelps(run.open, run.order, [&](uint32 questId, uint32 objective)
                                       { return !HelpEntries(bot, *index, questId, objective).empty(); });
    for (std::size_t at = from; at < run.open.size(); ++at)
        for (uint32 const entry : HelpEntries(bot, *index, run.open[at].quest, run.open[at].objective))
            run.seeks.push_back({entry, static_cast<uint32>(at), false});
}

// The order's count of the log (at its start and after each credit): the open needs, and what the looks seek for
// them: every source of an objective's need (hand-ins and takes are steps WQ19b's and WQ31's)
void CountOrder(Player* bot, Planner::QuestOrderRun& run, std::vector<Planner::QuestFields::Need> const& needs)
{
    std::vector<Planner::QuestOrderOpen> const before = std::move(run.open);
    run.open = Planner::QuestFieldExec::Open(needs);
    run.fetchMark = Planner::FetchMark(bot, run.open);
    // The takes the order expects (questing WQ18b), after the log's needs: the seeks index those
    std::shared_ptr<Planner::QuestLog::Record const> const record = NewRpgHelpers::OrderRecord(bot, run);
    Planner::QuestFieldExec::OpenTakes(run.open, run.order,
                                       [&](uint32 questId) { return Takeable(bot, *record, questId); });
    NewRpgInternal::KeepKillValues(GET_PLAYERBOT_AI(bot), needs);  // questing-2 QS25b: the pick's values
    run.seeks.clear();
    uint32 at = 0;
    for (Planner::QuestFields::Need const& need : needs)
    {
        if (!need.left)
            continue;
        if (need.objective != Planner::QuestFields::HAND_IN && need.objective != Planner::QuestFields::TAKE)
            for (Planner::QuestFields::NeedSource const& source : need.sources)
                run.seeks.push_back({source.entry, at, source.kind == Planner::FieldKind::Object});
        ++at;
    }
    AddHelps(bot, run);  // groups-guilds WS13b: after the takes, with their seeks
    // questing WQ33: a need's refused stand points stay counted until it gains a credit
    Planner::QuestFieldExec::CarryRefusals(before, run.open);
    Planner::QuestFieldExec::NoteCounted(run, getMSTime());
}

// questing WQ18b part 3: the spots of an order's expected hand-ins and takes on the order's map: the enders and givers
// the quest index has for them that the bot can use (EnderUsable)
std::vector<Planner::QuestFieldExec::NpcSpot> OrderSpots(Player* bot, Planner::QuestOrder const& order,
                                                         Planner::QuestIndex const& index)
{
    std::vector<Planner::QuestFieldExec::NpcSpot> spots;
    uint8 const team = static_cast<uint8>(bot->GetTeamId());
    for (Planner::QuestOrderNeed const& need : order.expected)
    {
        bool const handIn = need.objective == Planner::QuestFields::HAND_IN;
        Planner::QuestRecord const* const record = index.Find(need.quest);
        if (!record || (!handIn && need.objective != Planner::QuestFields::TAKE))
            continue;
        for (uint32 const at : handIn ? record->enders : record->givers)
        {
            if (at >= index.places.size())
                continue;
            Planner::QuestPlace const& place = index.places[at];
            if (place.mapId == order.mapId && Planner::EnderUsable(place, team) &&
                Planner::PlaceGate::OpenFor(bot, place))
                spots.push_back({need.quest, need.objective, place.x, place.y, place.z, place.spawn, place.isObject});
        }
    }
    return spots;
}

constexpr float ORDER_FIELD_ROAM_YARDS = 40.0f;  // round the place as round an objective's widest area
constexpr float ORDER_NPC_ROAM_YARDS = 5.0f;     // at its NPC the bot stays beside it

// questing WQ18b parts 3 and 4: an order walks to the NPC of an expected hand-in or take that is open
// (QuestFieldExec::AimOf: hand-ins first, the nearest), whatever its word, and a field order with none to its place:
// the giver search reaches less far than a field is wide. Asked at the order's start and after each count of the log,
// so the bot goes from one NPC to the next and then to the field. A new aim is a new walk: the arrival is taken again
// there, by the straight walk to it. Pathing-2 PB16a: on another map than the order's the nearest is its point's, and
// the walk's minutes stay the plan's
void AimOrder(Player* bot, NewRpgInfo::DoQuest& data)
{
    constexpr float SAME_SPOT_YARDS = 1.0f;  // the aim the order already walks to
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    if (!index || !data.order)
        return;
    Planner::QuestOrderRun& run = *data.order;
    std::vector<Planner::QuestFieldExec::NpcSpot> const spots = OrderSpots(bot, run.order, *index);
    std::shared_ptr<Planner::NodeTargets const> const nodes = Planner::Nodes();
    Planner::QuestFieldExec::NodeView const view = Planner::QuestFieldExec::ViewOf(nodes.get());
    bool const onMap = run.order.mapId == bot->GetMapId();
    std::optional<Planner::QuestFieldExec::OrderAim> const aim =
        Planner::QuestFieldExec::AimOf(run.order, view, run.open, spots, onMap ? bot->GetPositionX() : run.order.x,
                                       onMap ? bot->GetPositionY() : run.order.y);
    if (!aim)
        return;
    data.roam = aim->npc ? ORDER_NPC_ROAM_YARDS : ORDER_FIELD_ROAM_YARDS;
    // Questing-2 QS25a: a node's point is arrived at from its reach plus 50 yd, an NPC at the NPC
    run.aimNpc = aim->npc;
    run.arriveYards = Planner::QuestFieldExec::ArriveYards(run.order, view, aim->npc);
    if (data.pos.GetMapId() == run.order.mapId && data.pos.GetExactDist2d(aim->x, aim->y) <= SAME_SPOT_YARDS)
        return;
    data.pos = aim->npc ? WorldPosition(run.order.mapId, aim->x, aim->y, aim->z)
                        : WorldPosition(run.order.mapId, run.order.x, run.order.y, run.order.z);
    Planner::QuestFieldExec::NewAim(run);
    if (onMap)
        run.order.walkMinutes = bot->GetExactDist2d(aim->x, aim->y) / std::max(bot->GetSpeed(MOVE_RUN), 1.0f) / 60.0f;
}

// Every quest of the log at its progress (QuestFieldExec::Note): the credits since the marks were last taken, and
// whether a quest came into the log
uint32 NoteLog(Player* bot, std::vector<Planner::QuestOrderMark>& marks, bool& added)
{
    uint32 rise = 0;
    for (uint16 slot = 0; slot < bot->GetQuestLogSize(); ++slot)
        if (uint32 const questId = bot->GetQuestSlotQuestId(slot))
        {
            std::size_t const before = marks.size();
            rise += Planner::QuestFieldExec::Note(marks, questId, QuestProgress(bot, questId));
            added = added || marks.size() != before;
        }
    return rise;
}

// The order's tick before anything else (Execute; questing WQ19a): its credits since the last tick (place or way, by
// the arrival), which restart the dry clock. A credit, a quest new in the log or one that left it counts the log
// again; a quest whose objectives that count finds met (or already handed in) writes its QuestReady row here, as the
// one-quest executor does when it finds its quest complete, and asks for a plan (questing-3 QT29, QT.15: a hand-in at
// hand is weighed at once)
void NoteOrderCredits(PlayerbotAI* botAI, Player* bot, NewRpgInfo::DoQuest& data)
{
    Planner::QuestOrderRun& run = *data.order;
    bool changed = false;
    std::size_t const known = run.marks.size();
    uint32 const rise = NoteLog(bot, run.marks, changed);
    if (rise)
    {
        (run.arrivedAt ? run.placeCredits : run.wayCredits) += rise;
        run.lastFound = Planner::QuestFieldExec::Stamp(getMSTime());
        // Groups-guilds WS16d-1 (WS.40): a credit at the place after a fight begun alone: a fight held there
        if (run.arrivedAt &&
            Planner::NoteCreditAt(botAI, run.order.node, bot->GetGroup() ? Planner::DangerNode{} : run.taken))
            run.left = {};  // WS16d-3: a fight left there after it writes the entry anew
    }
    // A quest taken on the order (questing WQ31, WQ18b): the place gave something, so the dry clock restarts; its
    // take need closes at the count below
    if (changed)
    {
        run.takes = static_cast<uint16>(std::min<std::size_t>(run.takes + (run.marks.size() - known), 0xFFFF));
        run.lastFound = Planner::QuestFieldExec::Stamp(getMSTime());
    }
    // A ready quest handed in on the order (the giver search, questing WQ19b): its hand-in need closes, the dry clock
    // restarts and the log is counted again
    auto const rewarded = [bot](uint32 questId) { return bot->GetQuestRewardStatus(questId); };
    changed = Planner::QuestFieldExec::NoteHandIns(run, getMSTime(), rewarded) > 0 || changed;
    // A quest worked turned complete or left the log; a ready quest to hand in left it without its reward (WQ43, L2)
    auto const worked = [bot](uint32 questId)
    {
        QuestStatus const status = bot->GetQuestStatus(questId);
        return status != QUEST_STATUS_INCOMPLETE && status != QUEST_STATUS_FAILED;
    };
    auto const gone = [bot](uint32 questId) { return bot->GetQuestStatus(questId) == QUEST_STATUS_NONE; };
    changed = changed || Planner::QuestFieldExec::CountAgain(run.open, worked, gone);
    // Questing-coverage: an item a use waited for came, or the last one went with its use
    if (Planner::FetchMark(bot, run.open) != run.fetchMark)
    {
        changed = true;
        run.lastFound = Planner::QuestFieldExec::Stamp(getMSTime());
    }
    if (!rise && !changed)
        return;
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    if (!index)
        return;
    // The quests ready now, of those worked at the last count: the count below drops them, so each is named once
    std::vector<uint32> const ready = Planner::QuestFieldExec::TurnedReady(
        run.open, [bot](uint32 questId)
        { return bot->GetQuestStatus(questId) == QUEST_STATUS_COMPLETE || bot->GetQuestRewardStatus(questId); });
    CountOrder(bot, run, LogNeeds(bot, *index));
    AimOrder(bot, data);  // an order at NPCs: on to its next NPC with something open
    for (uint32 const questId : ready)
    {
        if (Quest const* quest = sObjectMgr->GetQuestTemplate(questId))
            BroadcastHelper::BroadcastQuestUpdateComplete(botAI, bot, quest);
        botAI->RecordQuestCompleted(questId);
        EventLog::Emit(bot, EventLog::EventType::QuestReady, "executor", questId, 0);
    }
    if (!ready.empty())
        Planner::QuestTurnedReady(botAI);
}

// questing WQ38: the stall sum (QuestFailRows.h) of each quest the order expects an open objective of, once per quest
// and tick, after the tick's credits are noted. The sums live with the bot's goals, so they outlive the order; a quest
// gone from the log is forgotten. A sum that reaches 10 minutes (2 under shortgiveup) writes QuestStall: src the
// order's word, id the quest, amount the minutes and the order's cell (QuestFieldExec::StallRowAmount). O(expected
// needs x open needs)
void TickStall(PlayerbotAI* botAI, Player* bot, Planner::QuestOrderRun const& run)
{
    std::vector<uint32> worked;
    for (Planner::QuestOrderNeed const& need : run.order.expected)
        if (need.objective != Planner::QuestFields::HAND_IN && need.objective != Planner::QuestFields::TAKE &&
            std::any_of(
                run.open.begin(), run.open.end(), [&need](Planner::QuestOrderOpen const& open)
                { return open.quest == need.quest && open.objective == need.objective && open.left && !open.help; }))
            worked.push_back(need.quest);
    Planner::QuestFailRows::Sums& sums = Planner::QuestStallsOf(botAI, bot);
    if (worked.empty() && sums.quests.empty())
        return;
    Planner::QuestFailRows::KeepLogged(
        sums, [bot](uint32 questId) { return bot->FindQuestSlot(questId) < bot->GetQuestLogSize(); });
    std::sort(worked.begin(), worked.end());
    worked.erase(std::unique(worked.begin(), worked.end()), worked.end());
    uint32 const now = getMSTime();
    uint32 const limit = Planner::QuestFailRows::LimitMs(TestConstraints::GiveUpShortened(botAI->testConstraints));
    for (uint32 const questId : worked)
    {
        if (bot->GetQuestStatus(questId) != QUEST_STATUS_INCOMPLETE)
            continue;
        if (std::optional<Planner::QuestFailRows::Row> const row =
                Planner::QuestFailRows::Tick(sums, questId, QuestProgress(bot, questId), now, limit))
            EventLog::Emit(bot, EventLog::EventType::QuestStall, Planner::QuestOrderWordName(run.order.word), questId,
                           Planner::QuestFieldExec::StallRowAmount(row->minutes, run.order.cell));
    }
}
}  // namespace

void NewRpgHelpers::KeepLogKillValues(PlayerbotAI* botAI, Player* bot, std::uint64_t& log)
{
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    if (!botAI || !bot || !index)
        return;
    std::vector<Planner::QuestSlot> const slots = LogSlots(bot);
    std::vector<uint16> items;
    items.reserve(slots.size() * (Planner::QUEST_ITEMS + Planner::QUEST_FETCHES));
    for (Planner::QuestSlot const& slot : slots)
        items.insert(items.end(), slot.items.begin(), slot.items.end());
    std::shared_ptr<Planner::QuestLog::Record const> const record = NewRpgHelpers::OrderRecord(botAI, bot);
    Group const* group = bot->GetGroup();
    // LogNeeds also reads the group's size, a lone bot's strength (its worth) and the given-up quests
    constexpr std::uint64_t MIX_PRIME = 1099511628211ULL;  // FNV-1a's, as LogSignature's
    std::uint64_t now = Planner::GoalApply::LogSignature(slots, bot->GetLevel(), items);
    now = (now ^ (group ? group->GetMembersCount() : 1)) * MIX_PRIME;
    now = (now ^ (group ? 0 : Awareness::WorthHundredths(botAI))) * MIX_PRIME;
    for (uint32 const quest : record->givenUp)
        now = (now ^ quest) * MIX_PRIME;
    if (now == log && botAI->planner.killValues)
        return;
    log = now;
    NewRpgInternal::KeepKillValues(botAI, SlotNeeds(bot, *index, slots, record->givenUp));
}

void QuestGiveUp::Noted(PlayerbotAI* botAI, NewRpgInfo::DoQuest const& data, char const* cause)
{
    Player* const bot = botAI->GetBot();
    if (!bot)
        return;
    // An order gives up its failed hand-ins (no_ender, questing WQ19b): one row for each expected ready quest still in
    // the log, none for one handed in; and, when a use really failed (WQ19a: the item missing, the use refused), the
    // quest of the need it worked. Pursuit::WritesFailure lets no other end of an order in
    if (data.order)
    {
        std::vector<uint32> quests;
        if (cause && std::string_view(cause) == Pursuit::NO_ENDER)
            quests = Planner::QuestFieldExec::NoEnderQuests(*data.order);
        else if (data.questId)
            quests.push_back(data.questId);
        for (uint32 const questId : quests)
        {
            NewRpgInfo::DoQuest one;
            one.questId = questId;
            Noted(botAI, one, cause);
        }
        return;
    }
    if (!data.questId)
        return;
    Pursuit::Clock& clock = Pursuit::Take(botAI->pursuitClocks, {Pursuit::Kind::Quest, data.questId});
    uint32 run = data.run;
    if (!run)
    {
        // Given up before the executor's first tick (the start's refusal): the run's clock starts here, at zero
        run = ++botAI->pursuitClocks.uses;
        Pursuit::Tick(clock, true, run, 0, QuestProgress(bot, data.questId));
    }
    if (!Pursuit::Report(clock, run))
        return;
    uint32 const minutes = Pursuit::Minutes(clock);
    EventLog::Emit(bot, EventLog::EventType::QuestFail, cause, data.questId, minutes);
    QuestFailRecord::Note(bot, data.questId, cause, minutes);
    // A take the game refused (cannot_take) was never in the log: no abandon in the quest statistics (WQ43, L8)
    Pursuit::AbandonCount const counted = Pursuit::AbandonOf(cause);
    if (counted != Pursuit::AbandonCount::None)
        botAI->RecordQuestAbandoned(data.questId, counted == Pursuit::AbandonCount::CannotTurnIn
                                                      ? QuestAbandonReason::CannotTurnIn
                                                      : QuestAbandonReason::NoProgress);
    LOG_DEBUG("playerbots", "[Quest] {} gives quest {} up: {} after {} min", bot->GetName(), data.questId, cause,
              minutes);
    // Given up twice, a doable class quest or a step of its chain is failed: completed now (upkeep WU21a, WU.29)
    Planner::ClassQuestCompletion::Request(bot, Planner::ClassQuests::When::Check);
}

bool NewRpgDoQuestAction::Execute(Event /*event*/)
{
    NewRpgInfo& info = botAI->rpgInfo;
    if (auto* ordered = std::get_if<NewRpgInfo::DoQuest>(&info.data); ordered && ordered->ordered)
    {
        // How long after the order the executor first ran (what ran before it shows in the rows between)
        ordered->ordered = false;
        uint32 const ms = GetMSTimeDiffToNow(info.startT);
        LOG_INFO("playerbots", "[Quest] {} quest {} first tick {} ms after the order", bot->GetName(), ordered->questId,
                 ms);
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestExec, "first_tick", "order", ms / 1000.0f, {},
                           ordered->questId);
    }

    // The order's give-up clock runs while its executor runs (questing WT35c). An order (questing WQ19a) has none:
    // it counts its credits instead, before the giver search can hand a quest in
    if (auto* doing = std::get_if<NewRpgInfo::DoQuest>(&info.data))
    {
        // Planner PN46: the executor's parts are PerfMonitor rows of their own, so a [Stall] names the part it sat in
        // (the longest row begun inside it, StallRecord.h); DoOrder's rows follow this one, none nests in another
        PerfMonitorScope const row(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "quest exec credits")
                                                            : nullptr);
        if (doing->order)
        {
            NoteOrderCredits(botAI, bot, *doing);
            // AimOrder may have ended the status: the order is read again. A held trip's yielded looks count nothing
            // toward the stall, its turned-aside engage counts (PN48 fix, QuestFailRows::Counts)
            HeldTrip const* const trip = botAI->GetTravel().Trip();
            if (auto* still = std::get_if<NewRpgInfo::DoQuest>(&info.data);
                still && still->order && Planner::QuestFailRows::Counts(trip != nullptr, trip && trip->aside))
                TickStall(botAI, bot, *still->order);
        }
        else if (char const* const cause = TickPursuit(botAI, bot, *doing))
        {
            RpgStatus::End(botAI, StatusEnd::Outcome::Abandoned, {.word = cause});
            return true;
        }
    }

    if (auto* working = std::get_if<NewRpgInfo::DoQuest>(&info.data))
        CreditTriggersHere(*working);

    bool giver = false;
    {
        PerfMonitorScope const row(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "quest exec giver")
                                                            : nullptr);
        giver = SearchQuestGiverAndAcceptOrReward();
    }
    if (giver)
    {
        // A giver in reach ends the order's quiet wait (QS7a)
        NewRpgHelpers::StandFromOrderWait(botAI, "giver");
        return true;
    }

    auto* dataPtr = std::get_if<NewRpgInfo::DoQuest>(&info.data);
    if (!dataPtr)
        return false;
    auto& data = *dataPtr;
    if (data.order)
        return DoOrder(data);
    // Awareness AS18c (AS.33): a walk of the status without an order (a quest's place, exploring) found no way round a
    // creature (Steering::TakeBlocked): the status ends with the danger outcome
    if (!bot->IsInCombat() && !botAI->GetTravel().Trip() && Steering::TakeBlocked(botAI))
    {
        Awareness::RaiseWalkDanger(botAI);
        RpgStatus::End(botAI, StatusEnd::Outcome::Danger, {.word = "way_blocked"});
        return true;
    }
    uint32 questId = data.questId;
    uint8 questStatus = bot->GetQuestStatus(questId);
    switch (questStatus)
    {
        case QUEST_STATUS_INCOMPLETE:
            return DoIncompleteQuest(data);
        case QUEST_STATUS_COMPLETE:
            return DoCompletedQuest(data);
        default:
            break;
    }
    RpgStatus::End(botAI, StatusEnd::Outcome::Finished);
    return true;
}

namespace
{
// The world log's word of the one drop's reason (questing WQ34): grey is upstream's trivial
QuestDropReason DropReasonOf(Planner::QuestLog::Drop drop)
{
    switch (drop)
    {
        case Planner::QuestLog::Drop::Grey:
            return QuestDropReason::Trivial;
        case Planner::QuestLog::Drop::HolidayEnded:
            return QuestDropReason::HolidayEnded;
        case Planner::QuestLog::Drop::GreenBesideYellow:
            return QuestDropReason::GreenBesideYellow;
        default:
            return QuestDropReason::Failed;
    }
}

// Questing-4 QU25: the QuestAbandon word of a beaten giver's restart (RestartQuest), which is no drop of the quest
constexpr char const* QUEST_RESTART_WORD = "restart";

// The log's drop of a quest slot through the abandon packet, as a player would; its QuestAbandon row names the reason
void DropQuestSlot(Player* bot, uint16 slot, char const* reason)
{
    // The packet names its slot in 8 bits: a quest in a later slot of a log without a limit changes places first
    if (slot > std::numeric_limits<uint8>::max())
    {
        bot->SwapQuestSlot(slot, 0);
        slot = 0;
    }
    WorldPacket packet(CMSG_QUESTLOG_REMOVE_QUEST);
    packet << static_cast<uint8>(slot);
    WorldPackets::Quest::QuestLogRemoveQuest removeQuest(std::move(packet));
    removeQuest.Read();
    WorldLog::QuestDropWord const word(reason, bot, bot->GetQuestSlotQuestId(slot));
    bot->GetSession()->HandleQuestLogRemoveQuest(removeQuest);
}

// A bot the log's rule covers (NewRpgHelpers::KeepsLogRule) abandons only what QuestLogRules' Abandon says: a quest
// that is not complete and grey by the game's line, whose holiday has ended, that the game marks failed or that is
// green beside yellow (planner PN22); never for a give-up, for what the executor cannot do, for a failed hand-in or for
// room (questing WQ34, WQ.46 item 4). A failed quest's drop notes a give-up (QuestLogRules' GiveUpWord). Runs at every
// tick of the giver search: one pass over the log, no database
bool OrganizeLogByRule(PlayerbotAI* botAI, Player* bot)
{
    int32 const grayLevel = Acore::XP::GetGrayLevel(bot->GetLevel());
    bool dropped = false;
    bool gaveUp = false;  // a drop the log rule counts as a give-up (failed)
    // The log's slots for the green rule, read once while nothing in the log changes (logic-cost LG7)
    NewRpgHelpers::HeldSlots kept;
    for (uint16 i = 0; i < bot->GetQuestLogSize(); ++i)
    {
        uint32 const questId = bot->GetQuestSlotQuestId(i);
        Quest const* quest = questId ? sObjectMgr->GetQuestTemplate(questId) : nullptr;
        if (!quest)
            continue;
        Planner::QuestLog::Drop const drop =
            Planner::QuestLog::Abandon(NewRpgHelpers::LogHeld(bot, quest, kept), grayLevel);
        if (drop == Planner::QuestLog::Drop::Keep)
            continue;
        QuestDropReason const reason = DropReasonOf(drop);
        LOG_DEBUG("playerbots", "[New RPG] {} drops quest {}: {}", bot->GetName(), questId,
                  Planner::QuestLog::Word(drop));
        DropQuestSlot(bot, i, QuestDropReasonName(reason));
        kept.filled = false;  // the drop changed the log: the next green quest reads it again
        botAI->RecordQuestDropped(questId, reason);
        if (char const* cause = Planner::QuestLog::GiveUpWord(drop))
        {
            QuestFailRecord::Note(bot, questId, cause, 0);
            gaveUp = true;
        }
        dropped = true;
    }
    // As QuestGiveUp::Noted: given up twice, a doable class quest or a step of its chain is failed and completed now
    if (gaveUp)
        Planner::ClassQuestCompletion::Request(bot, Planner::ClassQuests::When::Check);
    return dropped;
}
}  // namespace

/// @TODO: Fix redundant code
/// Quest related method refer to TalkToQuestGiverAction.h
bool NewRpgBaseAction::InteractWithNpcOrGameObjectForQuest(ObjectGuid guid)
{
    WorldObject* object = ObjectAccessor::GetWorldObject(*bot, guid);
    if (!object || !bot->CanInteractWithQuestGiver(object))
        return false;

    // Creature* creature = bot->GetNPCIfCanInteractWith(guid, UNIT_NPC_FLAG_NONE);
    // if (creature)
    // {
    //     WorldPacket packet(CMSG_GOSSIP_HELLO);
    //     packet << guid;
    //     bot->GetSession()->HandleGossipHelloOpcode(packet);
    // }

    // A bot the log's rule covers takes what the one accept allows (questing WQ34). A planned take it refuses stays
    // open, and the order's end at this giver gives it up (QuestGiveUp::OrderEnded, WQ18c)
    bool const onOrder = NewRpgHelpers::OnOrder(botAI);
    bool const byRule = NewRpgHelpers::KeepsLogRule(botAI);
    NewRpgHelpers::LogAccept take(bot);
    // One talk takes and hands in everything the giver has for the bot. A reward rebuilds the quest menu, so each pass
    // works through a copy of the menu's quest ids and reads a quest's status at its turn; a pass that rewarded
    // something builds the menu again (a reward may offer a follow-up) and the talk stops at the first pass that
    // rewards nothing. Each rewarding pass hands in a quest of the log, so the passes are bounded
    for (;;)
    {
        bot->PrepareQuestMenu(guid);
        QuestMenu const& menu = bot->PlayerTalkClass->GetQuestMenu();
        if (menu.Empty())
            break;
        std::vector<uint32> questIds;
        questIds.reserve(menu.GetMenuItemCount());
        for (uint8 idx = 0; idx < menu.GetMenuItemCount(); idx++)
            questIds.push_back(menu.GetItem(idx).QuestId);

        bool rewarded = false;
        for (uint32 const questId : questIds)
        {
            Quest const* quest = sObjectMgr->GetQuestTemplate(questId);
            if (!quest)
                continue;

            QuestStatus const status = bot->GetQuestStatus(questId);
            bool accept = false;
            if (status == QUEST_STATUS_NONE && TestConstraints::QuestChoicesAllowed(botAI->testConstraints))
            {
                if (!byRule)
                    accept = NewRpgHelpers::FreeBotTakes(bot, quest);
                else  // the accept asks the core's CanTakeQuest (WQ41); CanAddQuest has the last word
                    accept = take.Allows(quest) && bot->CanAddQuest(quest, false);
            }
            if (accept)
            {
                AcceptQuest(quest, guid);
                Planner::NoteBusiness(botAI);
                if (bot->GetQuestStatus(questId) != QUEST_STATUS_NONE)
                    Planner::NoteGiverDone(botAI, guid);
                if (onOrder)
                    Planner::NotePickup(botAI, true, true);
                if (botAI->GetMaster())
                    botAI->TellMasterNoFacing(PlayerbotTextMgr::instance().GetBotTextOrDefault(
                        "new_rpg_quest_accepted", "Quest accepted %quest",
                        {{"%quest", ChatHelper::FormatQuest(quest)}}));
                BroadcastHelper::BroadcastQuestAccepted(botAI, bot, quest);
                botAI->RecordQuestAccepted(quest->GetQuestId());
                LOG_DEBUG("playerbots", "[New RPG] {} accept quest {}", bot->GetName(), quest->GetQuestId());
            }
            else if (status == QUEST_STATUS_COMPLETE)
            {
                HandInQuest(quest, guid);
                if (bot->GetQuestStatus(questId) != QUEST_STATUS_COMPLETE)
                    rewarded = true;
            }
        }
        if (!rewarded)
            break;
    }
    return true;
}

bool NewRpgBaseAction::HandInQuest(Quest const* quest, ObjectGuid guid)
{
    if (!MakeRoomForHandIn(quest))
        return false;
    // The first reward of a talk may take the ender away: the game then refuses the next one
    if (!TurnInQuest(quest, guid) || bot->GetQuestStatus(quest->GetQuestId()) == QUEST_STATUS_COMPLETE)
        return false;
    Planner::NoteBusiness(botAI);
    Planner::NoteGiverDone(botAI, guid);
    if (botAI->GetMaster())
        botAI->TellMasterNoFacing(PlayerbotTextMgr::instance().GetBotTextOrDefault(
            "new_rpg_quest_rewarded", "Quest rewarded %quest", {{"%quest", ChatHelper::FormatQuest(quest)}}));
    BroadcastHelper::BroadcastQuestTurnedIn(botAI, bot, quest);
    botAI->RecordQuestRewarded(quest->GetQuestId());
    LOG_DEBUG("playerbots", "[New RPG] {} turned in quest {}", bot->GetName(), quest->GetQuestId());
    return true;
}

uint32 NewRpgBaseAction::HandInAt(PlayerbotAI* botAI, ObjectGuid guid)
{
    Player* const bot = botAI->GetBot();
    auto* const rpg = dynamic_cast<NewRpgBaseAction*>(botAI->GetAiObjectContext()->GetAction("new rpg status update"));
    WorldObject* const object = ObjectAccessor::GetWorldObject(*bot, guid);
    if (!rpg || !object || !bot->CanInteractWithQuestGiver(object))
        return 0;

    // The ids first: a reward can send the next quest of a chain, which makes the menu again
    bot->PrepareQuestMenu(guid);
    QuestMenu const& menu = bot->PlayerTalkClass->GetQuestMenu();
    std::vector<uint32> ids;
    for (uint8 idx = 0; idx < menu.GetMenuItemCount(); ++idx)
        ids.push_back(menu.GetItem(idx).QuestId);

    uint32 handedIn = 0;
    for (uint32 const id : ids)
    {
        Quest const* quest = sObjectMgr->GetQuestTemplate(id);
        if (quest && bot->GetQuestStatus(id) == QUEST_STATUS_COMPLETE && rpg->HandInQuest(quest, guid))
            ++handedIn;
    }
    return handedIn;
}

bool NewRpgBaseAction::IsWithinInteractionDist(Object* questGiver)
{
    // This is a variant of Player::CanInteractWithQuestGiver
    // that only keep the distance check
    switch (questGiver->GetTypeId())
    {
        case TYPEID_UNIT:
        {
            ObjectGuid guid = questGiver->GetGUID();
            // unit checks
            if (!guid)
                return false;

            // exist (we need look pets also for some interaction (quest/etc)
            Creature* creature = ObjectAccessor::GetCreatureOrPetOrVehicle(*bot, guid);
            if (!creature)
                return false;

            if (!creature->IsWithinDistInMap(bot, INTERACTION_DISTANCE))
                return false;

            return true;
        }
        case TYPEID_GAMEOBJECT:
        {
            ObjectGuid guid = questGiver->GetGUID();
            if (GameObject* go = bot->GetMap()->GetGameObject(guid))
            {
                if (go->IsWithinDistInMap(bot))
                {
                    return true;
                }
            }
            return false;
        }
        // case TYPEID_PLAYER:
        //     return bot->IsAlive() && questGiver->ToPlayer()->IsAlive();
        // case TYPEID_ITEM:
        //     return bot->IsAlive();
        default:
            break;
    }
    return false;
}

bool NewRpgBaseAction::RestartQuest(Quest const* quest, ObjectGuid giver)
{
    if (RestartRefusal(quest, giver))
        return false;
    DropQuestSlot(bot, bot->FindQuestSlot(quest->GetQuestId()), QUEST_RESTART_WORD);
    AcceptQuest(quest, giver);
    return bot->GetQuestStatus(quest->GetQuestId()) == QUEST_STATUS_INCOMPLETE;
}

bool NewRpgBaseAction::AcceptQuest(Quest const* quest, ObjectGuid guid)
{
    CheckMountStateAction::LeaveTravelForm(bot);
    WorldPacket p(CMSG_QUESTGIVER_ACCEPT_QUEST);
    uint32 unk1 = 0;
    p << guid << quest->GetQuestId() << unk1;
    p.rpos(0);
    bot->GetSession()->HandleQuestgiverAcceptQuestOpcode(p);
    QuestGuard::Begin(botAI, quest, guid);

    return true;
}

bool NewRpgBaseAction::OrganizeQuestLog()
{
    // Logic cost LG4: the whole pass is one row
    PerfMonitorScope organizeScope(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "quest log organize")
                                                            : nullptr);
    if (!TestConstraints::QuestChoicesAllowed(botAI->testConstraints))
        return false;

    if (NewRpgHelpers::KeepsLogRule(botAI))
        return OrganizeLogByRule(botAI, bot);

    // A log without a limit drops nothing for room (questing WQ40, WQ.46 item 1): upstream's upkeep below is that of
    // a character with a client's 25 slots
    if (bot->HasUnlimitedQuestLog())
        return false;

    int32 freeSlotNum = 0;

    for (uint16 i = 0; i < bot->GetQuestLogSize(); ++i)
    {
        uint32 questId = bot->GetQuestSlotQuestId(i);
        if (!questId)
            freeSlotNum++;
    }

    // it's ok if we have two more free slots
    if (freeSlotNum >= 2)
        return false;

    int32 dropped = 0;
    // remove quests that not worth doing or not capable of doing
    for (uint16 i = 0; i < bot->GetQuestLogSize(); ++i)
    {
        uint32 questId = bot->GetQuestSlotQuestId(i);
        if (!questId)
            continue;

        Quest const* quest = sObjectMgr->GetQuestTemplate(questId);
        bool const worthDoing = NewRpgHelpers::IsQuestWorthDoing(bot, quest);
        bool const capableDoing = NewRpgHelpers::IsQuestCapableDoing(bot, quest);
        bool const failed = bot->GetQuestStatus(questId) == QUEST_STATUS_FAILED;
        if (!worthDoing || !capableDoing || failed)
        {
            QuestDropReason const reason = !worthDoing     ? QuestDropReason::NotWorth
                                           : !capableDoing ? QuestDropReason::NotCapable
                                                           : QuestDropReason::Failed;
            LOG_DEBUG("playerbots", "[New RPG] {} drop quest {}", bot->GetName(), questId);
            DropQuestSlot(bot, i, QuestDropReasonName(reason));
            if (botAI->GetMaster())
                botAI->TellMasterNoFacing(PlayerbotTextMgr::instance().GetBotTextOrDefault(
                    "new_rpg_quest_dropped", "Quest dropped %quest", {{"%quest", ChatHelper::FormatQuest(quest)}}));
            botAI->RecordQuestDropped(questId, reason);
            dropped++;
        }
    }

    // drop more than 8 quests at once to avoid repeated accept and drop
    if (dropped >= 8)
        return true;

    // remove festival/class quests and quests in different zone
    for (uint16 i = 0; i < bot->GetQuestLogSize(); ++i)
    {
        uint32 questId = bot->GetQuestSlotQuestId(i);
        if (!questId)
            continue;

        Quest const* quest = sObjectMgr->GetQuestTemplate(questId);
        const int64_t botZoneId = this->bot->GetZoneId();

        int32 const zoneOrSort = quest->GetZoneOrSort();
        if (zoneOrSort < 0 || (zoneOrSort > 0 && zoneOrSort != botZoneId))
        {
            QuestDropReason const reason =
                zoneOrSort < 0 ? QuestDropReason::ClassOrHoliday : QuestDropReason::OtherZone;
            LOG_DEBUG("playerbots", "[New RPG] {} drop quest {}", bot->GetName(), questId);
            DropQuestSlot(bot, i, QuestDropReasonName(reason));
            if (botAI->GetMaster())
                botAI->TellMasterNoFacing(PlayerbotTextMgr::instance().GetBotTextOrDefault(
                    "new_rpg_quest_dropped", "Quest dropped %quest", {{"%quest", ChatHelper::FormatQuest(quest)}}));
            botAI->RecordQuestDropped(questId, reason);
            dropped++;
        }
    }

    if (dropped >= 8)
        return true;

    // clear quests log
    for (uint16 i = 0; i < bot->GetQuestLogSize(); ++i)
    {
        uint32 questId = bot->GetQuestSlotQuestId(i);
        if (!questId)
            continue;

        Quest const* quest = sObjectMgr->GetQuestTemplate(questId);
        LOG_DEBUG("playerbots", "[New RPG] {} drop quest {}", bot->GetName(), questId);
        DropQuestSlot(bot, i, QuestDropReasonName(QuestDropReason::LogFull));
        if (botAI->GetMaster())
            botAI->TellMasterNoFacing(PlayerbotTextMgr::instance().GetBotTextOrDefault(
                "new_rpg_quest_dropped", "Quest dropped %quest", {{"%quest", ChatHelper::FormatQuest(quest)}}));
        botAI->RecordQuestDropped(questId, QuestDropReason::LogFull);
    }

    return true;
}

bool NewRpgBaseAction::SearchQuestGiverAndAcceptOrReward()
{
    OrganizeQuestLog();
    ObjectGuid npcOrGo = AI_VALUE(ObjectGuid, "new rpg quest giver");
    // A bot on an order: its pickups' plan is due once no giver in reach offers more (questing WQ31)
    if (NewRpgHelpers::OnOrder(botAI))
        Planner::NotePickup(botAI, false, !npcOrGo.IsEmpty());
    if (!npcOrGo)
        return CallQuestPerson();

    WorldObject* object = ObjectAccessor::GetWorldObject(*bot, npcOrGo);
    if (!object)
        return false;

    // The stand rule owns the walk at the giver (questing-2 QS7b): a trip of the bot's status to this giver ends here
    // as arrived once the bot is by the giver (its last link ends on the giver's own point), and the hand-in waits for
    // the approach's end, so the bot hands in from its stand point by the giver, not from wherever the walk passes its
    // reach. Only the trip's end judges its own giver (pathing-3 PD.3, StatusEnd::TripGoalGiver)
    BotTravel& travel = botAI->GetTravel();
    uint32 const status = static_cast<uint32>(botAI->rpgInfo.GetStatus());
    HeldTrip const* const trip = travel.Trip();
    bool const ownGoal = trip && travel.TripHolder() == status && !StatusEnd::TripEndsHolder(status) &&
                         object->GetExactDist(trip->dest) <= INTERACTION_DISTANCE;
    RpgMemos& memo = botAI->rpgMemos;
    StatusEnd::GoalGiver const goal = StatusEnd::TripGoalGiver(
        ownGoal, ::GoTo::ArrivedAtGiver(ownGoal, bot->GetExactDist(object)), StatusEnd::GiverWalk::Unasked);
    // A way that failed here is not searched again at every tick
    if (goal == StatusEnd::GoalGiver::Step || (goal == StatusEnd::GoalGiver::Ask && memo.goalGiverRefused == npcOrGo &&
                                               GetMSTimeDiffToNow(memo.goalGiverRefusedMs) < GOAL_GIVER_ASK_MS))
        return false;

    if (memo.questGiver != npcOrGo || !Planner::QuestExec::GiverHeld(memo.questGiverLastTry, getMSTime()))
    {
        memo.questGiver = npcOrGo;
        memo.questGiverSince = getMSTime();
    }
    memo.questGiverLastTry = getMSTime();

    // Unreachable, or an offer the interaction never clears: let the status action and grinding resume.
    if (GetMSTimeDiffToNow(memo.questGiverSince) > questGiverGiveUpTime)
    {
        LOG_DEBUG("playerbots", "[New RPG] {} gives up on quest giver {}", bot->GetName(), npcOrGo.ToString());
        if (TestProbe::On(botAI->testConstraints))
            LOG_INFO("playerbots", "[Probe] {} giver {} given up: interacts {} at {:.1f} yd", bot->GetName(),
                     object->GetEntry(), bot->CanInteractWithQuestGiver(object), bot->GetDistance(object));
        Planner::NoteGiverSkipped(botAI, npcOrGo);
        memo.questGiver.Clear();
        return false;
    }

    // Quiet: a giver seen in passing is skipped below, and no way from here does not refuse its place, which the
    // status's own trip may still reach from another side (pathing PA199c)
    ::GoTo::Answer const approach = Approach(npcOrGo, INTERACTION_DISTANCE, false, true);
    if (goal == StatusEnd::GoalGiver::Ask)
    {
        StatusEnd::GiverWalk const walk = approach == ::GoTo::Answer::Failed ? StatusEnd::GiverWalk::Failed
                                          : approach == ::GoTo::Answer::Going && GiverApproachByTrip()
                                              ? StatusEnd::GiverWalk::ByTrip
                                              : StatusEnd::GiverWalk::Feet;
        if (StatusEnd::TripGoalGiver(true, true, walk) == StatusEnd::GoalGiver::Step)
        {
            // No skip: the trip goes on to its end, and the holder asks again from there
            DropApproach();
            memo.questGiver.Clear();
            memo.goalGiverRefused = npcOrGo;
            memo.goalGiverRefusedMs = getMSTime();
            return false;
        }
        RpgStatus::TripEnded(botAI, StatusEnd::Outcome::Arrived);
    }
    if (approach == ::GoTo::Answer::Going)
        return true;
    if (bot->CanInteractWithQuestGiver(object))
    {
        InteractWithNpcOrGameObjectForQuest(npcOrGo);
        ForceToWait(5000);
        return true;
    }
    if (approach != ::GoTo::Answer::Failed)
        return true;
    // Someone the bot called is still in the air: the bot stays and looks again
    if (AwaitsCalled() && object->IsCreature() && !object->ToCreature()->GetSpawnId())
        return true;
    // Its stand point is not carried: skipped as a giver given up on
    Planner::NoteGiverSkipped(botAI, npcOrGo);
    memo.questGiver.Clear();
    return false;
}

// WT33b: the places come from the quest index (spawn heights; a baked floor where only a POI gives one), by the rule
// the planner uses (QuestPlaceRules.h). One snapshot lookup, only when the executor needs a destination
NewRpgBaseAction::PlaceAnswer NewRpgBaseAction::QuestPlaces(uint32 questId, std::vector<QuestDestination>& places,
                                                            WorldPosition const* left)
{
    places.clear();
    Quest const* quest = sObjectMgr->GetQuestTemplate(questId);
    if (!quest)
        return PlaceAnswer::None;
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    if (!index)
        return PlaceAnswer::NotReady;
    Planner::QuestRecord const* record = index->Find(questId);
    if (!record)
        return PlaceAnswer::None;
    uint32 const mapId = bot->GetMapId();
    float const x = bot->GetPositionX();
    float const y = bot->GetPositionY();
    QuestStatus const status = bot->GetQuestStatus(questId);
    if (status == QUEST_STATUS_COMPLETE)
    {
        if (Planner::AreaPoint const* ender =
                Planner::QuestPlaces::TurnInPlace(*record, mapId, x, y, static_cast<uint8>(bot->GetTeamId())))
            places.push_back({WorldPosition(mapId, ender->x, ender->y, ender->z), -1, 0.0f});
    }
    else if (status == QUEST_STATUS_INCOMPLETE)
    {
        QuestStatusData const& progress = bot->getQuestStatusMap().at(questId);
        auto const open = [this, quest, &progress](int32 slot)
        { return slot >= 0 && Planner::LogSlotOpen(bot, quest, progress, slot); };
        Player* const player = bot;
        auto const hasSkill = [player](uint16 skill) { return player->HasSkill(skill); };
        Planner::QuestPlaces::Skip skip;
        if (left)
            skip = {true, left->GetPositionX(), left->GetPositionY()};
        for (Planner::QuestPlaces::Place const& place : Planner::QuestPlaces::OpenPlaces(
                 *record, mapId, x, y, static_cast<uint8>(bot->GetTeamId()), open, hasSkill, skip))
            places.push_back({WorldPosition(mapId, place.area->x, place.area->y, place.area->z),
                              record->objectives[place.objective].poiIndex, Planner::QuestPlaces::Roam(*place.area)});
    }
    return places.empty() ? PlaceAnswer::None : PlaceAnswer::Found;
}

bool NewRpgBaseAction::HasQuestPlace(uint32 questId)
{
    // A pick keeps to quests with a place within QUEST_PICK_YARDS, as the POI filter did; once ordered, the executor
    // walks to its place at any distance on the map (a long walk is a trip, GoTo)
    std::vector<QuestDestination> places;
    return QuestPlaces(questId, places) == PlaceAnswer::Found &&
           bot->GetDistance2d(places.front().pos.GetPositionX(), places.front().pos.GetPositionY()) < QUEST_PICK_YARDS;
}

bool NewRpgInternal::StartOrderedQuest(PlayerbotAI* botAI, Player* bot, uint32 questId)
{
    Quest const* quest = sObjectMgr->GetQuestTemplate(questId);
    QuestStatus const questStatus = bot->GetQuestStatus(questId);
    if (!quest || (questStatus != QUEST_STATUS_INCOMPLETE && questStatus != QUEST_STATUS_COMPLETE))
    {
        LOG_INFO("playerbots", "[Route] {} quest {} not in the log", bot->GetName(), questId);
        return false;
    }
    // What the bot was doing when the order came: the engine, its target, its move
    AiObjectContext* const context = botAI->GetAiObjectContext();
    Unit* const target = context->GetValue<Unit*>("current target")->Get();
    LastMovement const& lastMove = context->GetValue<LastMovement&>("last movement")->Get();
    LOG_INFO("playerbots", "[Route] {} quest {} ordered: engine {}, target {} {:.1f} yd, moving {}, move prio {}",
             bot->GetName(), questId, botAI->GetState() == BOT_STATE_COMBAT ? "combat" : "noncombat",
             target ? target->GetEntry() : 0, target ? bot->GetDistance(target) : 0.0f, bot->isMoving() ? 1 : 0,
             static_cast<int>(lastMove.priority));
    botAI->GetTravel().CancelLootInteraction("order");
    NewRpgInfo::DoQuest order{quest, questId};
    order.ordered = true;
    RpgStatus::Start(botAI, std::move(order), "order", StatusEnd::Outcome::Ordered);
    EndQuestAtStart(botAI, bot);
    return true;
}

namespace
{
// How an order's status starts: the Status row's word, what a running status ends as, and whether the start is
// written to the server log at info level (a test's order; a route's orders only at debug level)
struct OrderStart
{
    char const* word{"order"};
    StatusEnd::Outcome why{StatusEnd::Outcome::Ordered};
    bool traced{true};
};

// An order's start (questing WQ19a field, WQ20 way): the planned walk, the log's needs counted and marked, then
// DoQuest in order mode at the order's point
bool StartOrder(PlayerbotAI* botAI, Player* bot, Planner::QuestOrder order,
                std::vector<Planner::QuestFields::Need> const& needs, char const* word, OrderStart const& start = {})
{
    float const x = order.x;
    float const y = order.y;
    WorldPosition const place(order.mapId, x, y, order.z);  // on its own map, which may not be the bot's (PB16a)
    Planner::QuestOrderRun run;
    run.order = std::move(order);
    // The planned walk: the route's own (its search's seconds, questing-2 QS25a), else straight yards at the bot's run
    // speed (a test order)
    run.order.walkMinutes = Planner::QuestFieldExec::StartWalkMinutes(
        run.order.walkMinutes, bot->GetExactDist2d(x, y) / std::max(bot->GetSpeed(MOVE_RUN), 1.0f) / 60.0f);
    CountOrder(bot, run, needs);
    bool added = false;
    NoteLog(bot, run.marks, added);
    run.startedAt = Planner::QuestFieldExec::Stamp(getMSTime());
    run.quick = TestConstraints::OrdersQuickened(botAI->testConstraints);
    // Questing-4 QU55: a quest that turned ready between orders (no order's count named it) gets its QuestReady row
    // here, from the order that hands it in
    std::vector<uint32> const unnamed = Planner::QuestFieldExec::ReadyUnnamed(
        run.order, [bot](uint32 questId) { return bot->GetQuestStatus(questId) == QUEST_STATUS_COMPLETE; },
        [botAI](uint32 questId) { return botAI->countedQuestCompletions.count(questId) != 0; });
    for (uint32 const questId : unnamed)
    {
        botAI->RecordQuestCompleted(questId);
        EventLog::Emit(bot, EventLog::EventType::QuestReady, "executor", questId, 0);
    }
    if (start.traced)
    {
        LOG_INFO("playerbots",
                 "[Route] {} {} order at {:.0f} {:.0f} ({:.0f} min, walk {:.1f} min, allowance {:.0f} yd): {} needs "
                 "open, {} expected",
                 bot->GetName(), word, x, y, run.order.minutes, run.order.walkMinutes, run.order.allowanceYards,
                 run.open.size(), run.order.expected.size());
    }
    else
    {
        LOG_DEBUG("playerbots", "[Route] {} {} order of its route at {:.0f} {:.0f}: {} needs open, {} expected",
                  bot->GetName(), word, x, y, run.open.size(), run.order.expected.size());
    }
    botAI->GetTravel().CancelLootInteraction("order");
    NewRpgInfo::DoQuest quest;
    quest.pos = place;
    quest.roam = ORDER_FIELD_ROAM_YARDS;
    quest.ordered = true;
    quest.order = std::move(run);
    AimOrder(bot, quest);  // first to the NPC of an expected hand-in or take (WQ18b parts 3 and 4)
    RpgStatus::Start(botAI, std::move(quest), start.word, start.why);
    return true;
}
}  // namespace

std::function<bool(uint32)> NewRpgInternal::OrderEnderElsewhere(Player* bot, Planner::QuestOrder const& order)
{
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    if (!index)
        return [](uint32) { return false; };
    auto const spots =
        std::make_shared<std::vector<Planner::QuestFieldExec::NpcSpot> const>(OrderSpots(bot, order, *index));
    float const x = bot->GetPositionX();
    float const y = bot->GetPositionY();
    return [order, spots, x, y, nodes = Planner::Nodes()](uint32 questId)
    {
        return Planner::QuestFieldExec::EnderElsewhere(order, Planner::QuestFieldExec::ViewOf(nodes.get()), *spots,
                                                       questId, x, y);
    };
}

namespace
{
// Questing-2 QS24c: a field order's node (0: none), the plan's walk to it, its search's minutes (StartOrder sets the
// executor's own straight walk; a test order has none), and its stay. Questing-4 QU23b: the spawns of the kinds the
// stop needs there and, as ref, the other bots ordered to the node, as the plan priced them (0 for a test order)
void NoteFieldNode(Player* bot, Planner::QuestOrder const& order)
{
    WorldLog::Decision(
        bot, WorldLogFormat::DecisionKind::QuestField, "node", Planner::QuestOrderWordName(order.word),
        static_cast<float>(order.node),
        {{"walk_min", order.walkMinutes}, {"stay_min", order.minutes}, {"spawns", static_cast<float>(order.spawns)}},
        order.crowdBots);
}

// Groups-guilds WS16d-3 (WS.42): a route order at a party stop, as it starts or as a plan marks the running one; value
// the node, alternative the group's members
void NoteFieldParty(Player* bot, Planner::QuestOrder const& order)
{
    Group const* const group = bot->GetGroup();
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField, "party", Planner::QuestOrderWordName(order.word),
                       static_cast<float>(order.node),
                       {{"members", static_cast<float>(group ? group->GetMembersCount() : 1)}}, 0);
}
}  // namespace

bool NewRpgInternal::YieldToOrder(PlayerbotAI* botAI, bool onFoot, bool walking, bool& aside)
{
    namespace Field = Planner::QuestFieldExec;
    auto const* data = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data);
    bool const ordered = data && data->order;
    bool const held = ordered && !data->targetGuid.IsEmpty();
    Field::TripYield const yield =
        Field::YieldOf(botAI->GetTravel().TripHolder(), ordered, onFoot, walking,
                       ordered && Field::LookDue(data->lastScan, GetMSTimeDiffToNow(data->lastScan)), held,
                       held && data->tripCarried == data->targetGuid);
    aside = yield == Field::TripYield::Target;
    return yield != Field::TripYield::Step;
}

bool NewRpgInternal::StartFieldOrder(PlayerbotAI* botAI, Player* bot, float x, float y, float z, float minutes,
                                     float allowance)
{
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    if (!index)
    {
        LOG_INFO("playerbots", "[Route] {} field order refused: the quest index is building", bot->GetName());
        return false;
    }
    std::vector<Planner::QuestFields::Need> const needs = LogNeeds(bot, *index);
    // Questing-2 QS24c: the order goes to the node nearest the point that holds an open need of the log, within the
    // dataset's reach; with none (or no node targets) it stays at the point with the word's height and names no node.
    // QS25a: it expects the needs worked at its node
    std::optional<Planner::NodeRoute::NodePoint> at;
    TravelGraph const& graph = TravelGraph::Instance();
    std::shared_ptr<Planner::NodeTargets const> const nodes = Planner::Nodes();
    Planner::QuestFieldExec::NodeView const view = Planner::QuestFieldExec::ViewOf(nodes.get());
    if (nodes && graph.IsReady())
        at = Planner::NodeRoute::NearestNeedNode(*nodes, graph, needs, bot->GetMapId(), x, y, view.reachYards);
    Planner::QuestOrder order =
        at ? Planner::QuestFieldExec::FieldOrder(view, needs, bot->GetMapId(), at->node, at->x, at->y, at->z, minutes)
           : Planner::QuestFieldExec::FieldOrder(view, needs, bot->GetMapId(), 0, x, y, z, minutes);
    order.allowanceYards = std::max(allowance, 0.0f);  // planner PN48: as the planner's orders carry the route's
    LOG_INFO("playerbots", "[Route] {} field order for the point {:.0f} {:.0f}: node {} at {:.1f} {:.1f} {:.1f}",
             bot->GetName(), x, y, order.node, order.x, order.y, order.z);
    // a test order without a node writes no row: a 0 is a route's fault (quest_field_orders_without_node)
    if (order.node)
        NoteFieldNode(bot, order);
    return StartOrder(botAI, bot, std::move(order), needs, "field");
}

bool NewRpgInternal::StartStepOrder(PlayerbotAI* botAI, Player* bot, WorldPosition const& place,
                                    std::vector<Planner::QuestOrderNeed> expected, char const* word)
{
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    if (!index)
        return false;
    std::vector<Planner::QuestFields::Need> const needs = LogNeeds(bot, *index);
    // The plan may be older than the log: only what is still open is worked
    std::vector<Planner::QuestOrderOpen> const open = Planner::QuestFieldExec::Open(needs);
    std::erase_if(expected, [&open](Planner::QuestOrderNeed const& need)
                  { return !Planner::QuestFieldExec::NeedOpen(open, need, [](uint32) { return false; }); });
    if (expected.empty())
        return false;
    Planner::QuestOrder order =
        Planner::QuestFieldExec::FieldOrder({}, {}, place.GetMapId(), 0, place.GetPositionX(), place.GetPositionY(),
                                            place.GetPositionZ(), Planner::Route::STAY_MINUTES);
    order.expected = std::move(expected);
    return StartOrder(botAI, bot, std::move(order), needs, "step", {word, StatusEnd::Outcome::Interrupted, false});
}

bool NewRpgInternal::StartWayOrder(PlayerbotAI* botAI, Player* bot, float x, float y, float z, float allowance)
{
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    if (!index)
    {
        LOG_INFO("playerbots", "[Route] {} way order refused: the quest index is building", bot->GetName());
        return false;
    }
    std::vector<Planner::QuestFields::Need> const needs = LogNeeds(bot, *index);
    return StartOrder(botAI, bot, Planner::QuestFieldExec::WayOrder(bot->GetMapId(), x, y, z, allowance), needs, "way");
}

std::function<bool(Planner::QuestOrderNeed const&)> NewRpgInternal::OrderNeedOpen(PlayerbotAI* botAI, Player* bot)
{
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    if (!index)
        return [](Planner::QuestOrderNeed const&) { return false; };
    auto const open = std::make_shared<std::vector<Planner::QuestOrderOpen> const>(
        Planner::QuestFieldExec::Open(LogNeeds(bot, *index)));
    std::shared_ptr<Planner::QuestLog::Record const> const record = NewRpgHelpers::OrderRecord(botAI, bot);
    // Groups-guilds WS13b: a help need the bot can help with is open for it (its executor counts it, OpenHelps), so
    // the route starts a stop of help alone instead of passing it by
    return [bot, open, record, index](Planner::QuestOrderNeed const& need)
    {
        if (Planner::QuestFieldExec::HelpNeed(need))
            return !HelpEntries(bot, *index, need.quest, need.objective).empty();
        return Planner::QuestFieldExec::NeedOpen(*open, need,
                                                 [&](uint32 questId) { return Takeable(bot, *record, questId); });
    };
}

bool NewRpgInternal::StartRouteOrder(PlayerbotAI* botAI, Player* bot, Planner::QuestOrder const& order,
                                     char const* word)
{
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    if (!index)
        return false;
    if (order.word == Planner::QuestOrderWord::Field)
        NoteFieldNode(bot, order);
    if (order.party)
        NoteFieldParty(bot, order);
    // The planner's start: the Status row's word is its own (a switch, a resume), a running status ends as interrupted
    return StartOrder(botAI, bot, order, LogNeeds(bot, *index), Planner::QuestOrderWordName(order.word),
                      {word, StatusEnd::Outcome::Interrupted, false});
}

void NewRpgInternal::MarkOrderReplaced(PlayerbotAI* botAI, Planner::QuestOrder const& order, bool replaced)
{
    auto* const doing = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data);
    if (doing && doing->order && Planner::SameOrder(doing->order->order, order))
        doing->order->replaced = replaced;
}

void NewRpgInternal::MarkOrderWaits(PlayerbotAI* botAI, Planner::QuestOrder const& order, float pricedMinutes)
{
    auto* const doing = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data);
    if (!doing || !doing->order || !Planner::SameOrder(doing->order->order, order))
        return;
    Planner::QuestOrderRun& run = *doing->order;
    uint32 const now = getMSTime();
    if (!Planner::QuestFieldExec::BeginPaidWait(run, now, pricedMinutes))
        return;
    WorldLog::Decision(botAI->GetBot(), WorldLogFormat::DecisionKind::QuestField, "paid_wait",
                       Planner::QuestOrderWordName(run.order.word), static_cast<float>(run.order.node),
                       {{"priced_s", run.paidMs / static_cast<float>(IN_MILLISECONDS)},
                        {"empty_s", (now - run.emptyAt) / static_cast<float>(IN_MILLISECONDS)}},
                       doing->questId);
}

void NewRpgInternal::MarkOrderKept(PlayerbotAI* botAI, Planner::QuestOrder const& order, bool working)
{
    auto* const doing = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data);
    if (!doing || !doing->order || !Planner::SameOrder(doing->order->order, order))
        return;
    Planner::QuestOrderRun& run = *doing->order;
    std::uint8_t const way = working ? Planner::ORDER_KEPT_WORKING : Planner::ORDER_KEPT_FIRST;
    if (run.plans & way)
        return;
    run.plans |= way;
    WorldLog::Decision(botAI->GetBot(), WorldLogFormat::DecisionKind::QuestField,
                       working ? "kept_working" : "kept_first", Planner::QuestOrderWordName(run.order.word),
                       static_cast<float>(run.order.node), {}, doing->questId);
}

void NewRpgInternal::MarkOrderNeeds(PlayerbotAI* botAI, Planner::QuestOrder const& order)
{
    auto* const doing = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data);
    if (!doing || !doing->order || !Planner::SameOrder(doing->order->order, order))
        return;
    Planner::QuestOrderRun& run = *doing->order;
    run.order.expected = order.expected;
    // Groups-guilds WS16d-3: a plan that marks the running order's stop for the party says so once
    if (order.party && !run.order.party)
        NoteFieldParty(botAI->GetBot(), order);
    run.order.party = order.party;
    // Only the takes are added: the count already holds every need of the log, and a recount here would take a
    // quest turned ready since the last tick before NoteOrderCredits names it
    Player* const bot = botAI->GetBot();
    std::shared_ptr<Planner::QuestLog::Record const> const record = NewRpgHelpers::OrderRecord(bot, run);
    std::size_t const counted = run.open.size();
    Planner::QuestFieldExec::OpenTakes(run.open, run.order,
                                       [&](uint32 questId) { return Takeable(bot, *record, questId); });
    // A take new to the order is walked to now: with the log already counted, no count may come to aim at its giver.
    // Once per take and count, so an order's walks still end; an aim that does not move keeps the arrival
    if (run.open.size() != counted)
        AimOrder(bot, *doing);
    AddHelps(bot, run);  // groups-guilds WS13b: the share's help needs, with their seeks (no aim: they are the field's)
}

bool NewRpgInternal::OrderWorking(PlayerbotAI* botAI, Planner::QuestOrder const& order)
{
    auto const* const doing = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data);
    return doing && doing->order && Planner::SameOrder(doing->order->order, order) &&
           Planner::QuestFieldExec::Working(*doing->order, getMSTime(), !doing->targetGuid.IsEmpty());
}

std::optional<bool> NewRpgInternal::OrderArrived(PlayerbotAI* botAI, Planner::QuestOrder const& order)
{
    auto const* const doing = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data);
    if (!doing || !doing->order || !Planner::SameOrder(doing->order->order, order))
        return std::nullopt;
    return doing->order->arrivedAt != 0;
}

std::optional<Planner::QuestOrderEnd> QuestGiveUp::OrderEnded(PlayerbotAI* botAI, NewRpgInfo::DoQuest const& data,
                                                              StatusEnd::Outcome outcome, char const* word)
{
    Player* const bot = botAI->GetBot();
    if (!bot || !data.order)
        return std::nullopt;
    Planner::QuestOrderRun const& run = *data.order;
    // The order's own ends come with their word and outcome (DoOrder); anything else took the bot over, which the row
    // counts as replaced
    std::optional<Planner::QuestOrderEnd> const own = Planner::QuestFieldExec::OwnEnd(word, outcome);
    Planner::QuestOrderEnd const end = own.value_or(Planner::QuestOrderEnd::Replaced);
    // WQ18c (WQ.44 item 2): the one writer of a refused take. A planned take the order's own end leaves open at its
    // giver is one give-up of the quest (cannot_take) when the take test, the game's answer with it (CanTakeQuest,
    // WQ41), still allows it: the giver did not offer it (a giver that is away: RefusedByGiver). The second puts it out
    // for the bot as any cause does. A take the game refuses is none: the plan read an answer that is old now, so the
    // next snapshot asks the game again. A bot the test keeps from choosing quests refused nothing
    bool const givesUp = own && Planner::QuestFieldExec::GivesUpTakes(*own) &&
                         TestConstraints::QuestChoicesAllowed(botAI->testConstraints);
    if (givesUp)
        Planner::AskTakesAgain(botAI);
    if (std::shared_ptr<Planner::QuestIndex const> const index = givesUp ? Planner::Quests() : nullptr)
    {
        std::vector<Planner::QuestFieldExec::NpcSpot> const spots = OrderSpots(bot, run.order, *index);
        NewRpgHelpers::LogAccept take(bot);
        auto const atGiver = [bot, &spots](uint32 questId)
        { return Planner::QuestFieldExec::AtGiver(spots, questId, bot->GetPositionX(), bot->GetPositionY()); };
        auto const mayTake = [&take, bot](uint32 questId)
        {
            Quest const* const quest = sObjectMgr->GetQuestTemplate(questId);
            return quest && take.Allows(quest) && bot->CanAddQuest(quest, false);
        };
        std::vector<uint32> const open = Planner::QuestFieldExec::RefusedTakes(run, *own, atGiver, mayTake);
        for (uint32 const questId : NewRpgInternal::RefusedByGiver(botAI, open))
        {
            NewRpgInfo::DoQuest one;
            one.questId = questId;
            Noted(botAI, one, Planner::QuestLog::CANNOT_TAKE.data());
        }
    }
    // The credits since the last tick count too
    std::vector<Planner::QuestOrderMark> marks = run.marks;
    bool added = false;
    uint32 const rise = NoteLog(bot, marks, added);
    uint32 const placeCredits = run.placeCredits + (run.arrivedAt ? rise : 0);
    uint32 const wayCredits = run.wayCredits + (run.arrivedAt ? 0 : rise);
    uint32 const minutes = run.startedAt ? getMSTimeDiff(run.startedAt, getMSTime()) / (MINUTE * IN_MILLISECONDS) : 0;
    uint32 const quests = Planner::QuestFieldExec::QuestsCredited(marks);
    // Questing-3 QT13: how plans kept the order, and whether a newer route replaced it or another status took the bot.
    // A newer route is the run's replaced flag: the executor's own end, or a switch of the same plan that took the bot
    // before that end (its interlude resumes the new route's first order, ResumeRoute)
    bool const byRoute = end == Planner::QuestOrderEnd::Replaced && run.replaced;
    std::uint8_t const plans = static_cast<std::uint8_t>(run.plans | (byRoute ? Planner::ORDER_ROUTE_REPLACED : 0));
    std::int64_t const amount =
        Planner::QuestFieldExec::RowAmount(placeCredits, wayCredits, minutes, run.order.cell, plans);
    EventLog::Emit(bot, EventLog::EventType::QuestOrder, Planner::QuestFieldExec::RowSource(run.order.word, end),
                   quests, amount);
    // The QuestOrder row holds every field of this line, so it is a debug line (WQ18b part 3: 2.6 % of a lab's log)
    LOG_DEBUG("playerbots",
              "[Quest] {} order {} ended {}: {} credits at the place, {} on the way, {} quests, {} min, {} left by "
              "awareness",
              bot->GetName(), Planner::QuestOrderWordName(run.order.word), Planner::QuestOrderEndName(end),
              placeCredits, wayCredits, quests, minutes, run.refused);
    // A case bot's trace (WQ18b part 3, fault F4): an order at NPCs that the clock ended, with what tells a bound
    // too short from an arrival that never came
    bool const expectsHandIn =
        std::any_of(run.order.expected.begin(), run.order.expected.end(), [](Planner::QuestOrderNeed const& need)
                    { return need.objective == Planner::QuestFields::HAND_IN; });
    if ((end == Planner::QuestOrderEnd::Time || end == Planner::QuestOrderEnd::Dry ||
         end == Planner::QuestOrderEnd::NoEnder) &&
        (expectsHandIn || run.order.word == Planner::QuestOrderWord::HandIn) && TestProbe::On(botAI->testConstraints))
    {
        float nearest = -1.0f;
        if (std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests())
            for (Planner::QuestFieldExec::NpcSpot const& spot : OrderSpots(bot, run.order, *index))
            {
                float const yards = bot->GetExactDist2d(spot.x, spot.y);
                nearest = nearest < 0.0f ? yards : std::min(nearest, yards);
            }
        uint32 const seconds = run.startedAt ? getMSTimeDiff(run.startedAt, getMSTime()) / IN_MILLISECONDS : 0;
        LOG_INFO("playerbots",
                 "[Probe] {} order {} ended {}: walk {:.2f} min, stay {:.2f} min, {} s since its start, {}, "
                 "{:.0f} yd from its place, nearest expected NPC {:.0f} yd, {} needs open, {} taken, {} handed in",
                 bot->GetName(), Planner::QuestOrderWordName(run.order.word), Planner::QuestOrderEndName(end),
                 run.order.walkMinutes, run.order.minutes, seconds, run.arrivedAt ? "arrived" : "not arrived",
                 bot->GetDistance(data.pos), nearest, run.open.size(), run.takes, run.handIns);
    }
    return own;
}
