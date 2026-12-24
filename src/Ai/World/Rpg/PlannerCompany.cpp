/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "AssemblyMgr.h"
#include "Awareness.h"
#include "BotTraitMgr.h"
#include "ClassQuestCompletion.h"
#include "ClassQuestRules.h"
#include "CompanyJoinRules.h"
#include "CompanyWishes.h"
#include "DisableMgr.h"
#include "DungeonAsk.h"
#include "DungeonVisits.h"
#include "DungeonWishRules.h"
#include "EventLog.h"
#include "FriendMgr.h"
#include "GoalInterface.h"
#include "GoalsJobInputs.h"
#include "Group.h"
#include "GroupPurposeMgr.h"
#include "Log.h"
#include "NodeOffers.h"
#include "ObjectMgr.h"
#include "PerfMonitor.h"
#include "PersonInvites.h"
#include "PlannerInternal.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotOperations.h"
#include "PlayerbotWorldThreadProcessor.h"
#include "QuestFailRecord.h"
#include "QuestFieldExec.h"
#include "QuestGroupBoard.h"
#include "QuestGroupConfig.h"
#include "QuestGroupRules.h"
#include "QuestLogWalk.h"
#include "RandomPlayerbotMgr.h"
#include "ReachRule.h"
#include "RouteService.h"
#include "SessionRules.h"
#include "ShareQuestAction.h"
#include "StarterMgr.h"
#include "TestConstraints.h"
#include "Timer.h"
#include "WorldLog.h"

namespace Planner
{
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

namespace
{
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
}  // namespace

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
            ForEachLogQuest(bot,
                            [&](uint16 /*slot*/, uint32 quest)
                            {
                                if (bot->GetQuestStatus(quest) != QUEST_STATUS_INCOMPLETE)
                                    return;
                                ++open;
                                common += std::find(note.quests.begin(), note.quests.end(), quest) != note.quests.end();
                            });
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

namespace
{
bool AwayNow(Player* member) { return !member->IsAlive() || QuestGroupBoard::InInterlude(member); }
}  // namespace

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
        // Beyond the reach its planner state is another task's: it writes itself away (map chunks 2 MD4a)
        if (member != bot && !ReachRule::InReach(bot, member))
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
    // WS17c: each of the group's held stops over since its last take (id the stop, amount StopEnd's code)
    for (auto const& [stop, why] : took.events.stopsOver)
        EventLog::Emit(bot, EventLog::EventType::QuestGroup, "stop_over", stop, static_cast<int64>(why));
    if (took.events.wait)
        EventLog::Emit(bot, EventLog::EventType::QuestGroup, "wait", took.events.waitNode,
                       static_cast<int64>(took.events.wait));
    EventLog::Emit(bot, EventLog::EventType::QuestGroup, "stop", took.node, static_cast<int64>(took.version));
    if (took.events.moved)
        EventLog::Emit(bot, EventLog::EventType::QuestGroup, "moved", took.node, static_cast<int64>(took.version));
}

namespace
{
// Groups-2 GR16: a company's person within the member's reach (null: none there; its quest log is read) and whether the
// member is the voice that says the group's choices (CompanyRules::Voice over the bot members; no gains yet, so the
// lowest guid)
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
            if (!side.person && ReachRule::InReach(bot, member))
                side.person = member;
            continue;
        }
        seats.push_back({member->GetGUID().GetCounter(), 0.0f});
    }
    side.voice = CompanyRules::Voice(seats) == bot->GetGUID().GetCounter();
    return side;
}

// Groups-2 GR16: a quest of the member's log, under way, that it may share and its person (in reach) lacks and may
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
}  // namespace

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

namespace
{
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
}  // namespace

// Groups and guilds WS13c (WS.36): a questing member's verdict (QuestGroupBoard::Leaving). Its chosen goal by questing
// 4's kinds: an activity (the class quest, the skill path's quest, grind, a zone move or a trip elsewhere, an interest,
// an offer of another purpose) leaves at once; an interlude keeps it up to AwaySeconds; the quest goal stays while the
// one rule holds at its breaks; groups-2 GR26b: its own trip to another continent than the group's stop leaves `apart`
// (the class quest here, the stone home before its cast: StartSickHearth). Writes `decision:qgroup` (stay or leave, the
// cause; value the shared rate over its own, alternatives both rates and the margin; ref the group) and, on a leave,
// the GroupLeave row with the cause as it leaves. True: it leaves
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
        bool const classQuest = QuestGroupRules::IsClassQuest(goal) || goal.craftQuest;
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
}  // namespace Planner
