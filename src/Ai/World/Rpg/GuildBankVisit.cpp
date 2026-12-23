/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GuildBankVisit.h"

#include <algorithm>
#include <memory>

#include "Bag.h"
#include "BankMailConfig.h"
#include "BankMailService.h"
#include "BankMailState.h"
#include "ChatHelper.h"
#include "EventLog.h"
#include "GameObject.h"
#include "GameTime.h"
#include "Guild.h"
#include "GuildBankFacts.h"
#include "GuildBankStore.h"
#include "GuildMgr.h"
#include "GuildsConfig.h"
#include "Item.h"
#include "Log.h"
#include "Map.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "PlaceFeed.h"
#include "PlannerIndexViews.h"
#include "PlannerIndexes.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotTextMgr.h"
#include "ThreadCheck.h"
#include "Timer.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"
#include "WorldPacket.h"
#include "WorldSession.h"

namespace BankMail
{
using namespace GuildBankRules;

namespace
{
constexpr float VAULT_SEARCH_YARDS = 20.0f;
constexpr size_t GUILD_BANK_PACKET_BYTES = 32;
// The drain answers in the tick after the question: one that stays silent this long was refused (out of reach, no
// such tab)
constexpr uint32 SILENCE_MS = 1000;
// Rights change when a rank or a tab does: known this long before an errand check asks again
constexpr uint32 RIGHTS_MS = 10 * MINUTE * IN_MILLISECONDS;

static_assert(TAB_SLOTS == GUILD_BANK_MAX_SLOTS &&
              std::tuple_size_v<decltype(GuildBankState::tab)> == static_cast<size_t>(GUILD_BANK_MAX_TABS));

std::string_view Word(GuildBankWord word) { return GUILD_BANK_WORDS[static_cast<size_t>(word)]; }

uint32 Tick() { return static_cast<uint32>(GameTime::GetGameTimeMS().count()); }

Guild const* GuildOf(Player const* bot)
{
    return bot->GetGuildId() ? sGuildMgr->GetGuildById(bot->GetGuildId()) : nullptr;
}

// The knowledge of another guild's bank ends with the membership
GuildBankState& KnownOf(PlayerbotAI* botAI, Player const* bot)
{
    GuildBankState& state = GuildBankOf(botAI);
    if (state.guild != bot->GetGuildId())
    {
        state.guild = bot->GetGuildId();
        state.tabs = 0;
        state.rightsMs = 0;
        state.tab = {};
        state.lookedUntil = 0;
        state.stayed.clear();
    }
    return state;
}

template <typename Fits>
bool AnyTab(GuildBankState const& state, Fits const& fits)
{
    return std::any_of(state.tab.begin(), state.tab.begin() + state.tabs, fits);
}

// ---- The packets

// QueuePacket takes ownership; the world thread runs the handlers when it drains the bot's session
void Queue(Player* bot, WorldPacket&& packet) { bot->GetSession()->QueuePacket(new WorldPacket(std::move(packet))); }

void QueueRights(Player* bot, GuildBankState& state)
{
    state.rightsMs = std::max<uint32>(getMSTime(), 1);
    Queue(bot, WorldPacket(MSG_GUILD_PERMISSIONS, 0));
}

void QueueList(Player* bot, ObjectGuid vault, uint8 tab)
{
    constexpr uint8 FULL_LIST = 1;
    WorldPacket packet(CMSG_GUILD_BANK_QUERY_TAB, GUILD_BANK_PACKET_BYTES);
    packet << vault << tab << FULL_LIST;
    Queue(bot, std::move(packet));
}

// Into the bank wherever the tab has room, out of it wherever the bags have; a part of the stack by its units
void QueueMove(Player* bot, ObjectGuid vault, GuildBankMove const& move, Item const* item)
{
    constexpr uint8 WITH_THE_BAGS = 0;  // not from tab to tab
    constexpr uint8 NAMED_SLOTS = 0;    // not the client's auto store
    uint32 const stack = item ? item->GetCount() : 0;
    WorldPacket packet(CMSG_GUILD_BANK_SWAP_ITEMS, GUILD_BANK_PACKET_BYTES);
    packet << vault << WITH_THE_BAGS << move.tab << static_cast<uint8>(move.take ? move.slot : NULL_SLOT) << move.entry
           << NAMED_SLOTS << static_cast<uint8>(item ? item->GetBagSlot() : NULL_BAG)
           << static_cast<uint8>(item ? item->GetSlot() : NULL_SLOT) << static_cast<uint8>(move.take)
           << static_cast<int32>(item && move.units == stack ? 0 : move.units);
    Queue(bot, std::move(packet));
}

VisitTurn Ask(GuildBankState& state, GuildBankQuestion what, uint8 tab)
{
    state.ask = GuildBankAsk{};
    state.ask.what = what;
    state.ask.stepTick = Tick();
    state.ask.queuedMs = getMSTime();
    state.ask.tab = tab;
    return VisitTurn{VisitNext::Await};
}

// ---- The answers (world thread)

// GuildPermissionsQueryResults::Write
void ReadRights(GuildBankState& state, WorldPacket& packet)
{
    uint32 rank = 0;
    int32 rights = 0;
    int32 money = 0;
    int8 tabs = 0;
    packet >> rank >> rights >> money >> tabs;
    state.tabs = static_cast<uint8>(std::clamp<int32>(tabs, 0, GUILD_BANK_MAX_TABS));
    for (GuildBankTab& tab : state.tab)
    {
        int32 flags = 0;
        int32 takes = 0;
        packet >> flags >> takes;
        tab.view = (flags & GUILD_BANK_RIGHT_VIEW_TAB) != 0;
        tab.deposit = (flags & GUILD_BANK_RIGHT_DEPOSIT_ITEM) == GUILD_BANK_RIGHT_DEPOSIT_ITEM;
        tab.takes = takes;
    }
}

// GuildBankQueryResults::Write: the tab's number, or nothing for a list of changed slots only
std::optional<uint8> ReadList(GuildBankState& state, WorldPacket& packet)
{
    uint64 money = 0;
    uint8 number = 0;
    int32 takes = 0;
    uint8 full = 0;
    packet >> money >> number >> takes >> full;
    if (!full || number >= state.tab.size())
        return std::nullopt;
    if (!number)
    {
        uint8 names = 0;
        packet >> names;
        std::string name;
        std::string icon;
        for (uint8 i = 0; i < names; ++i)
            packet >> name >> icon;
        state.tabs = std::min<uint8>(names, GUILD_BANK_MAX_TABS);
    }

    GuildBankTab& tab = state.tab[number];
    tab.takes = takes;
    tab.listed = true;
    tab.stacks.clear();
    uint8 count = 0;
    packet >> count;
    for (uint8 i = 0; i < count; ++i)
    {
        uint8 slot = 0;
        TabStack stack;
        packet >> slot >> stack.entry;
        if (!stack.entry)
            continue;
        int32 flags = 0;
        int32 property = 0;
        int32 units = 0;
        int32 enchant = 0;
        uint8 charges = 0;
        uint8 sockets = 0;
        packet >> flags >> property;
        if (property)
            packet.read_skip<int32>();  // its seed
        packet >> units >> enchant >> charges >> sockets;
        for (uint8 socket = 0; socket < sockets; ++socket)
        {
            packet.read_skip<uint8>();
            packet.read_skip<int32>();
        }
        stack.slot = slot;
        stack.count = static_cast<uint32>(std::max(units, 0));
        tab.stacks.push_back(stack);
    }
    return number;
}

void WriteMove(Player* bot, GuildBankMove const& move, uint32 units)
{
    char const* const choice = IsRefusal(move.word) ? "refused" : move.take ? "take" : move.back ? "back" : "put";
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::GuildBank, choice, Word(move.word), static_cast<float>(units),
                       {{"tab", static_cast<float>(move.tab)}}, move.entry);
}

void Count(GuildBankVisitData& visit, GuildBankMove const& move)
{
    ++(IsRefusal(move.word) ? visit.refused : move.take ? visit.taken : visit.put);
}

// Why the core moved nothing, from what can be read; it names no reason itself
GuildBankWord WhyNothing(GuildBankState const& state, GuildBankMove const& move, Player const* bot)
{
    GuildBankTab const& tab = state.tab[move.tab];
    if (move.take)
        return tab.takes ? GuildBankWord::Core : GuildBankWord::Limit;
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(move.entry);
    Item const* item = bot->GetItemByGuid(ObjectGuid::Create<HighGuid::Item>(move.itemGuid));
    if (item && (item->IsSoulBound() || !item->CanBeTraded()))
        return GuildBankWord::Bound;
    if (!tab.deposit)
        return GuildBankWord::NoRight;
    return proto && !HasRoom(tab.stacks, move.entry, move.units, proto->GetMaxStackSize()) ? GuildBankWord::Full
                                                                                           : GuildBankWord::Core;
}

// The list after the move: what changed is what moved, whatever was asked for
void Settle(PlayerbotAI* botAI, Player* bot, GuildBankState& state)
{
    GuildBankAsk& ask = state.ask;
    GuildBankMove& move = ask.move;
    MoveSeen const seen =
        CompareMove(ask.heldBefore, ask.bankBefore, UnitsHeld(bot), UnitsIn(state.tab[move.tab].stacks));
    if (!seen.even)
        LOG_ERROR("playerbots", "[Guild bank] {}: the bags and tab {} do not add up after a {} of {} x{}",
                  bot->GetName(), move.tab, move.take ? "take" : "put", move.entry, move.units);

    for (Mark const& put : seen.put)
    {
        // It was neither used nor sold: the use measure and the loot places' records (as a deposit in the bot's own
        // bank, BankVisit.cpp)
        if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(put.entry))
            Planner::NoteNonUse(botAI, Planner::NonUseKindsOf(botAI, proto), put.units);
        PlaceFeed::NoteSale(bot, put.entry, put.units, 0);
        if (move.back && put.entry == move.entry)
            GuildBankStore::NoteReturned(bot, put.entry, std::min(put.units, move.back));
    }
    for (Mark const& taken : seen.taken)
        GuildBankStore::NoteTaken(bot, taken.entry, taken.units);

    std::vector<Mark> const& wanted = move.take ? seen.taken : seen.put;
    bool const moved =
        std::any_of(wanted.begin(), wanted.end(), [&move](Mark const& each) { return each.entry == move.entry; });
    if (!moved)
        move.word = move.take && !seen.taken.empty() ? GuildBankWord::Gone : WhyNothing(state, move, bot);
    uint32 const units = moved ? MarkedUnits(wanted, move.entry) : move.units;
    WriteMove(bot, move, units);
    move.units = units;

    // The visit goes on, or ended while the move was on its way
    GuildBankVisitData& visit = state.visit;
    if (visit.next < visit.moves.size() && VisitRunsOf(botAI->bankMail.visit, VisitKind::GuildBank))
    {
        visit.moves[visit.next] = move;
        Count(visit, move);
    }
    ask.answered = true;
}

// ---- The visit

// What the bot gives instead of selling, and what it once took and uses no more
std::vector<GuildBankMove> PlanPuts(PlayerbotAI* botAI, Player* bot, GuildBankState const& state)
{
    std::vector<GuildBankMove> moves;
    Guild const* guild = GuildOf(bot);
    if (!guild)
        return moves;

    std::vector<GuildBankFacts::Mate> const mates = GuildBankFacts::MatesOf(*guild);
    for (OwnedItem const& owned : GuildBankFacts::ItemsOf(GuildBankFacts::MemberOf(botAI), mates))
    {
        if (std::find(state.stayed.begin(), state.stayed.end(), owned.entry) != state.stayed.end())
            continue;
        std::vector<Guildmate> guildmates;
        guildmates.reserve(mates.size());
        for (GuildBankFacts::Mate const& mate : mates)
            guildmates.push_back({mate.guid, mate.level,
                                  std::find(owned.unfit.begin(), owned.unfit.end(), mate.guid) == owned.unfit.end()});
        std::vector<StackAnswer> const answers = JudgeBags(owned.item, bot->GetGUID().GetCounter(), guildmates);
        for (size_t i = 0; i < answers.size(); ++i)
            if (uint32 const units = answers[i].give + answers[i].back)
                moves.push_back({.entry = owned.entry,
                                 .units = units,
                                 .back = answers[i].back,
                                 .itemGuid = owned.item.stacks[i].id,
                                 .word = answers[i].back ? GuildBankWord::Outgrown : GuildBankWord::Unused});
    }
    return moves;
}

std::vector<GuildBankMove> PlanTakesNow(PlayerbotAI* botAI, Player* bot, GuildBankState const& state)
{
    Taker const taker{bot->GetLevel(), GuildBankFacts::RankOf(bot),
                      GuildBankStore::TakenToday(bot->GetGUID().GetCounter())};
    std::vector<GuildBankMove> moves;
    if (taker.takenToday >= StacksADay(taker.rank))
        return moves;

    GuildBankFacts::Member const member = GuildBankFacts::MemberOf(botAI);
    std::map<uint32, Want> wants;
    std::vector<BankStack> offered;
    for (uint8 number = 0; number < state.tabs; ++number)
    {
        GuildBankTab const& tab = state.tab[number];
        if (!tab.view || !tab.listed || !tab.takes)
            continue;
        for (TabStack const& stack : tab.stacks)
        {
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(stack.entry);
            if (!proto || proto->RequiredLevel > bot->GetLevel() ||
                KindOf(proto->Class, proto->SubClass) == Kind::Other)
                continue;
            auto const [want, first] = wants.try_emplace(stack.entry);
            if (first)
                want->second = GuildBankFacts::WantOf(member, proto);
            offered.push_back({number * TAB_SLOTS + stack.slot, stack.entry, want->second.kind, stack.count,
                               want->second.requiredLevel, want->second.wanted, want->second.upgrade,
                               want->second.places, want->second.worth});
        }
    }
    for (Take const& take : PlanTakes(taker, offered))
        moves.push_back({.take = true,
                         .entry = take.entry,
                         .units = take.units,
                         .tab = static_cast<uint8>(take.slot / TAB_SLOTS),
                         .slot = static_cast<uint8>(take.slot % TAB_SLOTS),
                         .word = GuildBankWord::OwnUse});
    return moves;
}

// The first tab with room; with none the first the bot may put into, and the core has the word. False: no right
bool PickTab(GuildBankState const& state, GuildBankMove& move, uint32 stackSize, bool& full)
{
    bool found = false;
    full = true;
    for (uint8 number = 0; number < state.tabs; ++number)
    {
        GuildBankTab const& tab = state.tab[number];
        if (!tab.deposit || !tab.listed)
            continue;
        if (HasRoom(tab.stacks, move.entry, move.units, stackSize))
        {
            move.tab = number;
            full = false;
            return true;
        }
        if (!found)
            move.tab = number;
        found = true;
    }
    return found;
}

ObjectGuid VaultOf(PlayerbotAI* botAI, GuildBankVisitData const& visit)
{
    return visit.asked ? visit.vault : botAI->bankMail.visit.object;
}

// Queues the move, or tells why it is not worth asking the core
GuildBankWord StartMove(PlayerbotAI* botAI, Player* bot, GuildBankState& state, GuildBankMove& move)
{
    Item const* item = nullptr;
    if (move.take)
    {
        GuildBankTab const& tab = state.tab[move.tab];
        if (!tab.takes)
            return GuildBankWord::Limit;
        if (std::none_of(tab.stacks.begin(), tab.stacks.end(), [&move](TabStack const& stack)
                         { return stack.slot == move.slot && stack.entry == move.entry && stack.count >= move.units; }))
            return GuildBankWord::Gone;
        ItemPosCountVec dest;
        if (bot->CanStoreNewItem(NULL_BAG, NULL_SLOT, dest, move.entry, move.units) != EQUIP_ERR_OK)
            return GuildBankWord::Space;
        // The whole stack is no split: the core clones the item for one
        auto const stack = std::find_if(tab.stacks.begin(), tab.stacks.end(),
                                        [&move](TabStack const& each) { return each.slot == move.slot; });
        Ask(state, GuildBankQuestion::Move, move.tab);
        state.ask.move = move;
        if (stack->count == move.units)
            move.units = 0;
    }
    else
    {
        item = bot->GetItemByGuid(ObjectGuid::Create<HighGuid::Item>(move.itemGuid));
        if (!item || item->GetEntry() != move.entry || item->GetCount() < move.units || item->IsEquipped() ||
            !Player::IsInventoryPos(item->GetBagSlot(), item->GetSlot()))
            return GuildBankWord::Gone;
        bool full = false;
        if (!PickTab(state, move, item->GetMaxStackCount(), full))
            return GuildBankWord::NoRight;
        // The core's word once per visit: the next item without room is not carried to the counter
        bool const known = std::any_of(state.visit.moves.begin(), state.visit.moves.begin() + state.visit.next,
                                       [](GuildBankMove const& done) { return done.word == GuildBankWord::Full; });
        if (full && known)
            return GuildBankWord::Full;
        Ask(state, GuildBankQuestion::Move, move.tab);
        state.ask.move = move;
    }

    ObjectGuid const vault = VaultOf(botAI, state.visit);
    QueueList(bot, vault, state.ask.tab);
    QueueMove(bot, vault, move, item);
    QueueList(bot, vault, state.ask.tab);
    return GuildBankWord::None;
}

// The next planned move on its way; false: none is left
bool NextMove(PlayerbotAI* botAI, Player* bot, GuildBankState& state)
{
    GuildBankVisitData& visit = state.visit;
    for (; visit.next < visit.moves.size(); ++visit.next)
    {
        GuildBankMove move = visit.moves[visit.next];
        GuildBankWord const refused = StartMove(botAI, bot, state, move);
        if (refused == GuildBankWord::None)
            return true;
        GuildBankMove& planned = visit.moves[visit.next];
        planned.word = refused;
        WriteMove(bot, planned, planned.units);
        Count(visit, planned);
    }
    return false;
}

void AddMoves(GuildBankVisitData& visit, std::vector<GuildBankMove> const& moves)
{
    visit.moves.insert(visit.moves.end(), moves.begin(), moves.end());
}

VisitTurn ActAtVault(PlayerbotAI* botAI, Player* bot)
{
    GuildBankState& state = KnownOf(botAI, bot);
    GuildBankVisitData& visit = state.visit;
    if (!state.guild)
        return VisitTurn{VisitNext::End, VisitEnd::NoTab};

    if (visit.stage == GuildBankStage::Rights)
    {
        visit.stage = GuildBankStage::List;
        QueueRights(bot, state);
        return Ask(state, GuildBankQuestion::Rights, 0);
    }
    if (visit.stage == GuildBankStage::List)
    {
        if (!AnyTab(state, [](GuildBankTab const& tab) { return tab.view; }))
            return VisitTurn{VisitNext::End, VisitEnd::NoTab};
        while (visit.nextTab < state.tabs && !state.tab[visit.nextTab].view)
            ++visit.nextTab;
        if (visit.nextTab < state.tabs)
        {
            uint8 const tab = visit.nextTab++;
            QueueList(bot, VaultOf(botAI, visit), tab);
            return Ask(state, GuildBankQuestion::List, tab);
        }
        visit.stage = GuildBankStage::Put;
        if (!visit.asked && AnyTab(state, [](GuildBankTab const& tab) { return tab.deposit; }))
            AddMoves(visit, PlanPuts(botAI, bot, state));
    }
    if (NextMove(botAI, bot, state))
        return VisitTurn{VisitNext::Await};
    if (visit.stage == GuildBankStage::Put && !visit.asked)
    {
        visit.stage = GuildBankStage::Take;
        AddMoves(visit, PlanTakesNow(botAI, bot, state));
        if (NextMove(botAI, bot, state))
            return VisitTurn{VisitNext::Await};
    }
    return VisitTurn{VisitNext::End, VisitEnd::Done};
}

// The drain runs after this tick's map update (as the mail visit's answers); a teleport skips it
VisitTurn AwaitCore(PlayerbotAI* botAI, Player* bot)
{
    GuildBankState& state = GuildBankOf(botAI);
    GuildBankAsk& ask = state.ask;
    if (ask.stepTick == Tick() || bot->IsBeingTeleported())
        return VisitTurn{VisitNext::Pending};
    if (!ask.answered)
    {
        if (getMSTimeDiff(ask.queuedMs, getMSTime()) < SILENCE_MS)
            return VisitTurn{VisitNext::Pending};
        if (ask.what == GuildBankQuestion::Rights)
            return VisitTurn{VisitNext::End, VisitEnd::NoTab};
        return VisitTurn{VisitNext::End, VisitEnd::Unreached};  // a list always comes to a member in reach
    }
    if (ask.what == GuildBankQuestion::Move)
        ++state.visit.next;
    ask.what = GuildBankQuestion::None;
    return VisitTurn{VisitNext::Continue};
}

uint32 LimitSeconds() { return sPlayerbotAIConfig.BankMail.BankVisitDeadlineSeconds; }

ObjectGuid FindVault(Player* bot, VisitState const& /*visit*/)
{
    GameObject const* found = bot->FindNearestGameObjectOfType(GAMEOBJECT_TYPE_GUILD_BANK, VAULT_SEARCH_YARDS);
    return found ? found->GetGUID() : ObjectGuid::Empty;
}

WorldObject const* ResolveVault(Player* bot, ObjectGuid vault) { return bot->GetMap()->GetGameObject(vault); }

// The handlers' own check: out of reach they ignore the packet
bool VaultInReach(Player* bot, WorldObject const& vault, float& /*range*/)
{
    return bot->GetGameObjectIfCanInteractWith(vault.GetGUID(), GAMEOBJECT_TYPE_GUILD_BANK);
}

std::string Answer(GuildBankMove const& move)
{
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(move.entry);
    char const* name = "guild_bank_refused";
    char const* text = "The guild bank did not take %item.";
    switch (move.word)
    {
        case GuildBankWord::Asked:
            name = "guild_bank_put";
            text = "I put %item into the guild bank.";
            break;
        case GuildBankWord::Bound:
            name = "guild_bank_bound";
            text = "I can't put %item into the guild bank, it is bound to me.";
            break;
        case GuildBankWord::Full:
            name = "guild_bank_full";
            text = "I can't put %item into the guild bank, there is no room for it.";
            break;
        case GuildBankWord::NoRight:
            name = "guild_bank_no_right";
            text = "I can't put %item into the guild bank, my rank may not put anything in.";
            break;
        default:
            break;
    }
    return PlayerbotTextMgr::instance().GetBotTextOrDefault(
        name, text, {{"%item", proto ? ChatHelper::FormatItem(proto, move.units) : std::to_string(move.entry)}});
}

void AnswerMaster(PlayerbotAI* botAI, GuildBankVisitData const& visit, VisitEnd end)
{
    if (end == VisitEnd::NoTab)
    {
        botAI->TellMaster(PlayerbotTextMgr::instance().GetBotTextOrDefault(
            "guild_bank_no_tab", "Our guild bank has no tab I may look into.", {}));
        return;
    }
    for (size_t i = 0; i < visit.moves.size(); ++i)
    {
        GuildBankMove move = visit.moves[i];
        if (i >= visit.next && !IsRefusal(move.word))
            move.word = GuildBankWord::Core;  // never answered
        botAI->TellMaster(Answer(move));
    }
}

// GuildBankVisit: src the end word; id = put | taken << 10 | refused << 20 (stacks); amount = the stacks the bot took
// since the last guild reset
bool WriteVaultEnd(PlayerbotAI* botAI, Player* bot, VisitState const& state, VisitEnd end)
{
    GuildBankState& known = GuildBankOf(botAI);
    GuildBankVisitData const visit = std::move(known.visit);
    known.visit = GuildBankVisitData{};
    char const* how = VisitEndWord(VisitKind::GuildBank, end);
    uint32 const today = GuildBankStore::TakenToday(bot->GetGUID().GetCounter());
    EventLog::Emit(bot, EventLog::EventType::GuildBankVisit, how,
                   WorldLogFormat::PackVisitCounts(visit.put, visit.taken, visit.refused), today);
    LOG_DEBUG("playerbots", "[Guild bank] {} visit {}: {} put, {} taken, {} refused, {} taken today, {} s",
              bot->GetName(), how, visit.put, visit.taken, visit.refused, today,
              getMSTimeDiff(state.startedMs, getMSTime()) / IN_MILLISECONDS);
    if (visit.asked)
    {
        AnswerMaster(botAI, visit, end);
        return false;
    }
    if (end == VisitEnd::Done)
    {
        known.lookedUntil = GuildBankStore::DayEnds();
        for (GuildBankMove const& move : visit.moves)
            if (!move.take && IsRefusal(move.word))
                known.stayed.push_back(move.entry);
    }
    return visit.taken > 0;
}

constexpr VisitKindRow GUILD_BANK_VISIT{.startWord = "guild_bank",
                                        .searchYards = VAULT_SEARCH_YARDS,
                                        .missing = VisitEnd::NoSpot,
                                        .limitSeconds = &LimitSeconds,
                                        .find = &FindVault,
                                        .resolve = &ResolveVault,
                                        .reach = &VaultInReach,
                                        .approach = nullptr,
                                        .awaited = &AwaitCore,
                                        .act = &ActAtVault,
                                        .end = &WriteVaultEnd};

void NewVisit(PlayerbotAI* botAI)
{
    GuildBankState& state = GuildBankOf(botAI);
    state.ask = GuildBankAsk{};
    state.visit = GuildBankVisitData{};
}
}  // namespace

VisitKindRow const& GuildBankVisitRow() { return GUILD_BANK_VISIT; }

GuildBankState& GuildBankOf(PlayerbotAI* botAI)
{
    std::shared_ptr<GuildBankState>& state = botAI->bankMail.guildBank;
    if (!state)
        state = std::make_shared<GuildBankState>();
    return *state;
}

Units UnitsHeld(Player const* bot)
{
    Units units;
    auto const add = [&units](Item const* item)
    {
        if (item)
            units[item->GetEntry()] += item->GetCount();
    };
    for (uint32 slot = EQUIPMENT_SLOT_START; slot < PLAYER_SLOTS_COUNT; ++slot)
    {
        if (slot >= BUYBACK_SLOT_START && slot < BUYBACK_SLOT_END)
            continue;  // sold
        Item const* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, static_cast<uint8>(slot));
        add(item);
        Bag const* bag = item ? item->ToBag() : nullptr;
        for (uint32 inside = 0; bag && inside < bag->GetBagSize(); ++inside)
            add(bag->GetItemByPos(static_cast<uint8>(inside)));
    }
    return units;
}

bool GuildBankOffers(PlayerbotAI* botAI)
{
    Player* bot = botAI->GetBot();
    if (!GuildsConfigStorage().Enable || !bot->GetGuildId() || botAI->HasGameClientMaster())
        return false;

    GuildBankState& state = KnownOf(botAI, bot);
    if (!state.rightsMs || getMSTimeDiff(state.rightsMs, getMSTime()) >= RIGHTS_MS)
        QueueRights(bot, state);
    if (!state.tabs)
        return false;

    if (GameTime::GetGameTime().count() >= state.lookedUntil)
    {
        state.stayed.clear();
        if (GuildBankStore::TakenToday(bot->GetGUID().GetCounter()) < StacksADay(GuildBankFacts::RankOf(bot)) &&
            AnyTab(state, [](GuildBankTab const& tab) { return tab.view && tab.takes; }))
            return true;
    }
    return AnyTab(state, [](GuildBankTab const& tab) { return tab.deposit; }) && !PlanPuts(botAI, bot, state).empty();
}

std::optional<VisitSpot> GuildBankSpotNear(Player* bot, uint32 mapId, float x, float y, float z, float yards)
{
    std::shared_ptr<Planner::PlannerIndexes const> const indexes =
        Planner::IndexesReady() ? Planner::Indexes() : nullptr;
    if (!bot || !indexes)
        return std::nullopt;

    std::vector<Planner::Nearby> const nearest =
        indexes->Nearest(Planner::ServiceKind::GuildBank, mapId, x, y, z, 1, yards);
    if (nearest.empty())
        return std::nullopt;
    Planner::Service const& service = indexes->services[nearest.front().index];
    return VisitSpot{.mapId = service.mapId,
                     .x = service.x,
                     .y = service.y,
                     .z = service.z,
                     .entry = service.entry,
                     .distance = bot->GetExactDist(service.x, service.y, service.z)};
}

bool BeginGuildBankVisit(PlayerbotAI* botAI, VisitSpot const& spot)
{
    if (!BeginVisit(botAI, VisitKind::GuildBank, &spot))
        return false;
    NewVisit(botAI);
    return true;
}

bool BeginGuildBankPut(PlayerbotAI* botAI, ObjectGuid vault, std::vector<Item*> const& items)
{
    if (!BeginVisit(botAI, VisitKind::GuildBank, nullptr))
        return false;
    NewVisit(botAI);
    GuildBankVisitData& visit = GuildBankOf(botAI).visit;
    visit.asked = true;
    visit.vault = vault;
    for (Item const* item : items)
        visit.moves.push_back({.entry = item->GetEntry(),
                               .units = item->GetCount(),
                               .itemGuid = item->GetGUID().GetCounter(),
                               .word = GuildBankWord::Asked});
    return true;
}

void NoteGuildBankAnswer(PlayerbotAI* botAI, WorldPacket const& packet)
{
    PLAYERBOT_CHECK_WORLD_THREAD("NoteGuildBankAnswer");
    // A bot that never asked: a list of its guild's changes
    if (!botAI->bankMail.guildBank)
        return;

    Player* bot = botAI->GetBot();
    GuildBankState& state = KnownOf(botAI, bot);
    GuildBankAsk& ask = state.ask;
    WorldPacket answer(packet);
    answer.rpos(0);
    if (packet.GetOpcode() == MSG_GUILD_PERMISSIONS)
    {
        ReadRights(state, answer);
        ask.answered = ask.answered || (!state.peeking && ask.what == GuildBankQuestion::Rights);
        return;
    }

    std::optional<uint8> const tab = ReadList(state, answer);
    if (!tab || *tab != ask.tab || state.peeking || ask.answered)
        return;
    if (ask.what == GuildBankQuestion::List)
        ask.answered = true;
    else if (ask.what == GuildBankQuestion::Move && !ask.begun)
    {
        ask.begun = true;
        ask.heldBefore = UnitsHeld(bot);
        ask.bankBefore = UnitsIn(state.tab[*tab].stacks);
    }
    else if (ask.what == GuildBankQuestion::Move)
        Settle(botAI, bot, state);
}
}  // namespace BankMail
