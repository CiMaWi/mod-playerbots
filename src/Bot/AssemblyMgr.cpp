/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "AssemblyMgr.h"

#include <algorithm>
#include <chrono>
#include <string_view>
#include <utility>

#include "AssemblyConfig.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "EventLog.h"
#include "FriendMgr.h"
#include "FriendsConfig.h"
#include "GameTime.h"
#include "GroupPurposeMgr.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "PerfMonitor.h"
#include "PlannerIndexes.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "RandomPlayerbotMgr.h"
#include "ThreadCheck.h"
#include "World.h"
#include "WorldLog.h"

using namespace AssemblyRules;

namespace
{
// The published inbox: swapped whole at every pass that changed an offer, readers keep theirs
Planner::SharedSlot<AssemblyMgr::Inbox> inboxSlot;

// An asker not in the who snapshot yet (a login, a restart) is looked at again so soon; the deadline still ends it
constexpr uint32 HOLD_SECONDS = 2;
constexpr uint32 PRUNE_MS = 60 * 1000;

// The `Assembly refused` row's amount
constexpr int64 REFUSED_INVALID = 1;
constexpr int64 REFUSED_RECENTLY_FAILED = 2;
constexpr int64 REFUSED_NOT_RANDOM = 3;
constexpr int64 REFUSED_GROUPED = 4;
constexpr int64 REFUSED_PURPOSE = 5;

uint32 Now() { return static_cast<uint32>(GameTime::GetGameTime().count()); }

ObjectGuid PlayerGuid(uint32 counter) { return ObjectGuid::Create<HighGuid::Player>(counter); }

std::string NameOf(uint32 guid)
{
    std::string name;
    if (!sCharacterCache->GetCharacterNameByGuid(PlayerGuid(guid), name))
        name = "#" + std::to_string(guid);
    return name;
}

// The first word and the rest of a console line
std::pair<std::string, std::string_view> SplitName(char const* args)
{
    std::string_view const text = args ? std::string_view(args) : std::string_view();
    std::vector<std::string_view> const words = GroupPurposeRules::Words(text);
    if (words.empty())
        return {"", ""};
    size_t const rest = static_cast<size_t>(words[0].data() + words[0].size() - text.data());
    return {std::string(words[0]), text.substr(rest)};
}

std::string SlotsText(Request const& request)
{
    std::string const needs = FormatNeeds(request);
    size_t const space = needs.find(' ');
    return space == std::string::npos ? needs : needs.substr(space + 1);
}
}  // namespace

Tuning AssemblyMgr::TuningNow()
{
    AssemblyConfig const& config = sPlayerbotAIConfig.Assembly;
    Tuning tuning;
    tuning.stepSeconds = {
        0, config.FriendsSeconds, config.GuildSeconds, config.EarshotSeconds, config.ZoneSeconds, config.CitySeconds};
    tuning.friendScore = sPlayerbotAIConfig.Friends.FriendScore;
    tuning.yellRange = sWorld->getFloatConfig(CONFIG_LISTEN_RANGE_YELL);
    tuning.memorySeconds = config.MemorySeconds;
    return tuning;
}

void AssemblyMgr::Load()
{
    // Runs in OnBeforeWorldInitialized after GroupPurposeMgr::Load: no query of its own, the purposes hold the requests
    uint32 unreadable = 0;
    for (GroupPurposeRules::Purpose const* purpose : GroupPurposeMgr::Instance().All())
    {
        if (purpose->needs.empty())
            continue;

        Request request;
        request.asker = purpose->asker;
        request.kind = purpose->kind;
        request.target = purpose->target;
        request.deadline = purpose->deadline;
        request.state = purpose->state;
        if (!ParseNeeds(purpose->needs, request) || purpose->step > LAST_STEP || !Live(request))
        {
            // Left to the purpose's deadline
            ++unreadable;
            LOG_ERROR("playerbots", "Assembly: the request of {} is unreadable ({} step {}), left to its deadline",
                      purpose->asker, purpose->needs, purpose->step);
            continue;
        }

        request.step = static_cast<Step>(purpose->step);
        _resume.insert(request.asker);
        _desk.Add(request, 0);
    }

    PublishInbox();
    LOG_INFO("server.loading", ">> Loaded {} assembly requests ({} unreadable)", _desk.Size(), unreadable);
}

void AssemblyMgr::Update(uint32 diff)
{
    PLAYERBOT_CHECK_WORLD_THREAD("AssemblyMgr::Update");
    _pruneElapsed += diff;
    if (_pruneElapsed >= PRUNE_MS)
    {
        _pruneElapsed = 0;
        _memory.Prune(Now());
    }

    std::vector<uint32> const due = _desk.Entries() ? _desk.Due(Now()) : std::vector<uint32>();
    if (due.empty())
    {
        if (_inboxChanged)
            PublishInbox();
        return;
    }

    PerfMonitorOperation* pmo = sPerfMonitor.start(PERF_MON_TOTAL, "Assembly pass");
    auto const start = std::chrono::steady_clock::now();
    uint32 const now = Now();
    Tuning const tuning = TuningNow();
    for (uint32 const asker : due)
        Process(asker, now, tuning);
    if (_inboxChanged)
        PublishInbox();

    ++_passes;
    _lastPassDue = static_cast<uint32>(due.size());
    _lastPassMicroseconds = static_cast<uint32>(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count());
    if (pmo)
        pmo->finish();
}

std::string AssemblyMgr::Want(Player* asker, WantOrder const& order)
{
    PLAYERBOT_CHECK_WORLD_THREAD("AssemblyMgr::Want");
    uint32 const now = Now();
    Tuning const tuning = TuningNow();
    auto const refuse = [asker](int64 code, std::string const& why)
    {
        EventLog::Emit(asker, EventLog::EventType::Assembly, "refused", 0, code);
        LOG_INFO("playerbots", "Assembly: {} refused, {}", asker->GetName(), why);
        return why;
    };

    if (!sRandomPlayerbotMgr.IsRandomBot(asker))
        return refuse(REFUSED_NOT_RANDOM, "not a random bot");
    // A grouped bot's purpose starts at Gathering; assembly makes the group at its first take (WS12c)
    if (asker->GetGroup())
        return refuse(REFUSED_GROUPED, "the bot is in a group: a request starts alone");

    Request request;
    request.asker = asker->GetGUID().GetCounter();
    request.kind = order.kind;
    request.deadline = now + (order.seconds ? order.seconds : sPlayerbotAIConfig.Assembly.DeadlineSeconds);
    if (!ParseNeeds(order.needs, request))
        return refuse(REFUSED_INVALID, "unreadable needs");
    switch (Begin(request, _memory, now, tuning))
    {
        case Start::Ok:
            break;
        case Start::Invalid:
            return refuse(REFUSED_INVALID, Validate(request, now));
        case Start::RecentlyFailed:
            return refuse(REFUSED_RECENTLY_FAILED, "recently failed: the asker's memory holds this kind and target");
    }

    GroupPurposeRules::SetOrder set;
    set.kind = request.kind;
    set.map = order.map;
    set.x = order.x;
    set.y = order.y;
    set.z = order.z;
    set.seconds = request.deadline - now;
    set.target = request.target;
    set.needs = FormatNeeds(request);
    set.step = static_cast<uint8>(request.step);
    std::string const busy = GroupPurposeMgr::Instance().Set(asker, set);
    if (!busy.empty())
        return refuse(REFUSED_PURPOSE, busy);

    _desk.Add(request, now);
    Emit(request, "asked", static_cast<uint32>(request.slots.size()), set.seconds);
    LOG_INFO("playerbots", "Assembly: {} asked {} target {}, {}, {} s", asker->GetName(), KindWord(request.kind),
             request.target, set.needs, set.seconds);
    // The first step's offers now, or a hold until the who snapshot lists the asker
    Process(request.asker, now, tuning);
    return "";
}

void AssemblyMgr::Process(uint32 asker, uint32 now, Tuning const& tuning)
{
    // A loaded Gathering request goes on (or seeks again when a slot is open)
    Request* request = _desk.Find(asker);
    if (request && request->state == State::Gathering && _resume.erase(asker))
    {
        Resume(*request, now, tuning);
        if (!Live(*request))
        {
            Close(asker, request->reason, request->step);
            return;
        }
        if (request->state == State::Assembling)
        {
            GroupPurposeMgr::Instance().Move(asker, State::Assembling);
            SaveStep(*request);
        }
    }

    // The look's hooks: a local class has the member function's access
    struct Hooks
    {
        AssemblyMgr& mgr;
        uint32 now;
        Tuning const& tuning;

        bool Resuming(uint32 who) const { return mgr._resume.count(who) > 0; }
        bool Offer(Request& offering) { return mgr.MakeOffers(offering, now, tuning); }
        // The step's new members: the world thread's join is WS12c's part 3; until then no take reaches the desk
        void Taken(Request const&, std::vector<uint32> const&) {}
        void Withdraw(uint32 who) { mgr.Withdraw(who); }
        void StepStarted(Request const& started) { mgr.SaveStep(started); }
        void Close(uint32 who, EndReason reason, Step step) { mgr.Close(who, reason, step); }
    } hooks{*this, now, tuning};
    LookAt(_desk, asker, now, tuning, HOLD_SECONDS, hooks);
}

bool AssemblyMgr::MakeOffers(Request& request, uint32 now, Tuning const& tuning)
{
    std::shared_ptr<Planner::WhoSnapshot const> const who = Planner::Who();
    Planner::WhoEntry const* asker = who ? who->Find(request.asker) : nullptr;
    if (!asker)
        return false;

    // A loaded request starts its current step again (offers are not saved)
    if (_resume.erase(request.asker))
    {
        Resume(request, now, tuning);
        SaveStep(request);
    }

    PerfMonitorOperation* pmo = sPerfMonitor.start(PERF_MON_TOTAL, "Assembly offers");
    std::shared_ptr<FriendRules::FriendView const> const friends = Friends::View();
    std::shared_ptr<GroupPurposeMgr::View const> const purposes = GroupPurposeMgr::Instance().CurrentView();
    // The who bit may be a refresh old: a bot without it is checked again on the purpose view now (the world tick runs
    // between map updates, so its group may be read)
    auto const held = [&purposes](Planner::WhoEntry const& entry)
    {
        if (entry.purpose)
            return true;
        Player* bot = ObjectAccessor::FindConnectedPlayer(PlayerGuid(entry.guid));
        return !bot || GroupPurposeMgr::PurposeIn(*purposes, bot).has_value();
    };
    std::vector<Offer> const offers = Candidates(request, *asker, *who, friends->Of(request.asker), held, tuning);

    GroupPurposeRules::Purpose const* purpose = GroupPurposeMgr::Instance().ByAsker(request.asker);
    OfferNote note;
    note.asker = request.asker;
    note.serial = request.serial;
    note.kind = request.kind;
    note.target = request.target;
    note.ends = request.stepEnds;
    for (AssemblyRules::Slot const& slot : request.slots)
        if (!slot.member)
            note.open.push_back(slot);
    if (purpose)
    {
        note.map = purpose->map;
        note.x = purpose->x;
        note.y = purpose->y;
        note.z = purpose->z;
    }

    uint32 made = 0;
    std::vector<uint32>& offeredTo = _offeredBy[request.asker];
    for (Offer const& offer : offers)
    {
        if (!RecordOffer(request, offer))
            continue;
        _inbox[offer.guid].push_back(note);
        offeredTo.push_back(offer.guid);
        ++made;
    }
    OffersMade(request);
    if (made)
        _inboxChanged = true;
    else if (offeredTo.empty())
        _offeredBy.erase(request.asker);
    ++_steps;
    _offers += made;
    if (pmo)
        pmo->finish();

    Emit(request, "step", static_cast<uint32>(request.step), made);
    WorldLog::Decision(request.asker, WorldLogFormat::DecisionKind::Assemble, StepWord(request.step),
                       KindWord(request.kind), static_cast<float>(made), {}, request.serial);
    LOG_DEBUG("playerbots", "Assembly: {} step {} offered to {} bots", NameOf(request.asker), StepWord(request.step),
              made);
    return true;
}

void AssemblyMgr::Close(uint32 asker, EndReason reason, Step step)
{
    Withdraw(asker);
    _resume.erase(asker);
    // The purpose's end comes back as OnPurposeEnded; without a purpose the request still ends there
    if (!GroupPurposeMgr::Instance().End(asker, reason, static_cast<uint8>(step)))
        OnPurposeEnded(asker, reason, static_cast<uint8>(step));
}

void AssemblyMgr::OnPurposeEnded(uint32 asker, EndReason reason, uint8 step)
{
    PLAYERBOT_CHECK_WORLD_THREAD("AssemblyMgr::OnPurposeEnded");
    if (!_desk.Find(asker))
        return;

    Withdraw(asker);
    _resume.erase(asker);
    std::optional<Request> const ended = _desk.Finish(asker, reason, step, _memory, Now(), TuningNow());
    if (!ended)
        return;

    Emit(*ended, "end", static_cast<uint32>(ended->step), GroupPurposeRules::EndCode(reason, step));
    LOG_INFO("playerbots", "Assembly: the request of {} ended {} (step {})", NameOf(asker), EndWord(reason),
             StepWord(ended->step));
}

void AssemblyMgr::SaveStep(Request const& request) const
{
    GroupPurposeMgr::Instance().SetNeeds(request.asker, FormatNeeds(request), static_cast<uint8>(request.step));
}

void AssemblyMgr::Withdraw(uint32 asker)
{
    auto const it = _offeredBy.find(asker);
    if (it == _offeredBy.end())
        return;

    for (uint32 const bot : it->second)
    {
        auto const box = _inbox.find(bot);
        if (box == _inbox.end())
            continue;
        std::vector<OfferNote>& notes = box->second;
        notes.erase(
            std::remove_if(notes.begin(), notes.end(), [asker](OfferNote const& note) { return note.asker == asker; }),
            notes.end());
        if (notes.empty())
            _inbox.erase(box);
    }

    _offeredBy.erase(it);
    _inboxChanged = true;
}

void AssemblyMgr::PushAnswer(AssemblyRules::Answer const& answer)
{
    std::lock_guard<std::mutex> const lock(_answersLock);
    _answers.push_back(answer);
}

void AssemblyMgr::PublishInbox()
{
    PerfMonitorOperation* pmo = sPerfMonitor.start(PERF_MON_TOTAL, "Assembly inbox");
    auto inbox = std::make_shared<Inbox>();
    inbox->byBot = _inbox;
    inbox->sequence = ++_inboxSequence;
    inboxSlot.Publish(std::move(inbox));
    _generation.fetch_add(1, std::memory_order_release);
    _inboxChanged = false;
    if (pmo)
        pmo->finish();
}

std::shared_ptr<AssemblyMgr::Inbox const> AssemblyMgr::CurrentInbox() const
{
    static std::shared_ptr<Inbox const> const empty = std::make_shared<Inbox const>();
    std::shared_ptr<Inbox const> inbox = inboxSlot.Current();
    return inbox ? inbox : empty;
}

void AssemblyMgr::Emit(Request const& request, char const* source, uint32 id, int64 amount) const
{
    // The asker's row: on its map when online, else without a place
    if (Player* asker = ObjectAccessor::FindConnectedPlayer(PlayerGuid(request.asker)))
    {
        EventLog::Emit(asker, EventLog::EventType::Assembly, source, id, amount);
        return;
    }

    EventLog::EmitAt(request.asker, WorldLogFormat::Place{}, EventLog::EventType::Assembly, source, id, amount);
}

bool AssemblyMgr::Holds() const
{
    if (!_desk.Holds())
        return false;

    GroupPurposeMgr const& purposes = GroupPurposeMgr::Instance();
    for (GroupPurposeRules::Purpose const* purpose : purposes.All())
        if (!purpose->needs.empty() && !_desk.Find(purpose->asker))
            return false;
    for (Request const* request : _desk.All())
    {
        GroupPurposeRules::Purpose const* purpose = purposes.ByAsker(request->asker);
        if (!purpose || purpose->needs.empty())
            return false;
    }

    return true;
}

bool AssemblyMgr::HandleWantCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("AssemblyMgr::HandleWantCommand");
    auto const [name, rest] = SplitName(args);
    Player* bot = name.empty() ? nullptr : ObjectAccessor::FindPlayerByName(name);
    if (!bot || !GET_PLAYERBOT_AI(bot))
    {
        handler->SendErrorMessage("ASSEMBLY want {}: refused, not an online bot", name);
        return false;
    }

    WantOrder order;
    std::string const wrong = ParseWant(rest, order);
    if (!wrong.empty())
    {
        handler->SendErrorMessage("ASSEMBLY want {}: refused, {}", bot->GetName(), wrong);
        return false;
    }

    AssemblyMgr& mgr = Instance();
    std::string const refused = mgr.Want(bot, order);
    if (!refused.empty())
    {
        handler->SendErrorMessage("ASSEMBLY want {}: refused, {}", bot->GetName(), refused);
        return false;
    }

    // Every step empty ends the request at once
    Request const* request = mgr._desk.Find(bot->GetGUID().GetCounter());
    if (!request)
        handler->PSendSysMessage("ASSEMBLY want {}: asked, {}, ended at once (no step had a candidate)", bot->GetName(),
                                 order.needs);
    else
        handler->PSendSysMessage("ASSEMBLY want {}: asked, {}, step {} serial {}, {} offers, deadline in {}s",
                                 bot->GetName(), order.needs, StepWord(request->step), request->serial,
                                 request->offered.size(), request->deadline - Now());
    return true;
}

bool AssemblyMgr::HandleListCommand(ChatHandler* handler, char const* /*args*/)
{
    PLAYERBOT_CHECK_WORLD_THREAD("AssemblyMgr::HandleListCommand");
    AssemblyMgr const& mgr = Instance();
    uint32 const now = Now();
    for (Request const* request : mgr._desk.All())
    {
        bool const hold = mgr._resume.count(request->asker) || !request->offersMade;
        handler->PSendSysMessage(
            "ASSEMBLY {}: {} target {} state {} step {} serial {} offers {} step left {}s deadline left {}s slots {}{}",
            NameOf(request->asker), KindWord(request->kind), request->target, StateWord(request->state),
            StepWord(request->step), request->serial, request->offered.size(),
            request->stepEnds > now ? request->stepEnds - now : 0,
            request->deadline > now ? request->deadline - now : 0, SlotsText(*request),
            hold ? " (waiting for the who snapshot)" : "");
    }

    std::shared_ptr<Inbox const> const inbox = mgr.CurrentInbox();
    handler->PSendSysMessage(
        "ASSEMBLY list: {} requests, {} bots with offers (inbox #{}), memory {}, passes {} (last {} "
        "due, {} us), steps {}, offers {}, heap {}, invariant {}",
        mgr._desk.Size(), inbox->byBot.size(), inbox->sequence, mgr._memory.Size(), mgr._passes, mgr._lastPassDue,
        mgr._lastPassMicroseconds, mgr._steps, mgr._offers, mgr._desk.Entries(), mgr.Holds() ? "ok" : "broken");
    return true;
}
