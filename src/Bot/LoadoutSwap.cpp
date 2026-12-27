/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "LoadoutSwap.h"

#include <algorithm>
#include <array>
#include <memory>
#include <shared_mutex>
#include <sstream>
#include <string>
#include <unordered_map>

#include "AmmoFit.h"
#include "EventLog.h"
#include "GlyphReader.h"
#include "Item.h"
#include "LoadoutStore.h"
#include "LoadoutStoreRules.h"
#include "LoadoutSwapSteps.h"
#include "Log.h"
#include "LoneKeys.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotFactory.h"
#include "PlayerbotOperation.h"
#include "PlayerbotWorldThreadProcessor.h"
#include "Playerbots.h"
#include "PvpCatalogue.h"
#include "RandomPlayerbotMgr.h"
#include "SidePlan.h"
#include "SpellAuras.h"
#include "StatsWeightCalculator.h"

namespace Loadout
{
namespace
{
// The world-thread operation the hooks queue: the bot is found also while it is between maps; Converge decides with
// what it finds then
class LoadoutSwapOperation : public PlayerbotOperation
{
public:
    // cause: Context (the hooks), On or Off (ShowPvpSet), Ended (EndDisplay)
    explicit LoadoutSwapOperation(ObjectGuid botGuid,
                                  LoadoutRules::DisplayCause cause = LoadoutRules::DisplayCause::Context)
        : m_botGuid(botGuid), m_cause(cause)
    {
    }

    bool Execute() override
    {
        Player* bot = ObjectAccessor::FindConnectedPlayer(m_botGuid);
        if (!bot)
            return false;

        using LoadoutRules::DisplayCause;
        if (m_cause == DisplayCause::Context)
            Converge(bot);
        else if (m_cause == DisplayCause::Ended)
            Converge(bot, -1, 0, false, m_cause);  // the show's own id, from the shown map
        else if (m_cause == DisplayCause::Off || IsShown(bot))
            DisplayNow(bot, m_cause == DisplayCause::On, 0);  // an `on` ended before it ran (a status start) is skipped
        return true;
    }

    ObjectGuid GetBotGuid() const override { return m_botGuid; }

    std::string GetName() const override { return "LoadoutSwap"; }

    bool IsValid() const override { return ObjectAccessor::FindConnectedPlayer(m_botGuid) != nullptr; }

private:
    ObjectGuid m_botGuid;
    LoadoutRules::DisplayCause m_cause;
};

// The bots with a show (WLO9): written by the world thread and by a map thread's status start, read by map threads at
// each map arrival; memory only. A show is in force until its end is asked, then ending until its swap back ran
// (LoadoutRules::ShowEndOf); id: the rows' id of the call that started it (1 the test verb, 0 a caller)
struct Show
{
    uint32 id = 0;
    bool ending = false;
};

std::shared_mutex& ShownLock()
{
    static std::shared_mutex lock;
    return lock;
}

std::unordered_map<uint32, Show>& Shows()
{
    static std::unordered_map<uint32, Show> shows;
    return shows;
}

bool FindShow(uint32 guid, Show& out)
{
    std::shared_lock<std::shared_mutex> lock(ShownLock());
    if (Shows().empty())
        return false;
    auto const it = Shows().find(guid);
    if (it == Shows().end())
        return false;
    out = it->second;
    return true;
}

void PutShow(uint32 guid, Show const& show)
{
    std::unique_lock<std::shared_mutex> lock(ShownLock());
    Shows()[guid] = show;
}

// The end of a show is asked: kept, marked ending; false when the bot has none
bool MarkEnding(uint32 guid)
{
    {
        std::shared_lock<std::shared_mutex> lock(ShownLock());
        if (Shows().empty() || Shows().count(guid) == 0)
            return false;
    }
    std::unique_lock<std::shared_mutex> lock(ShownLock());
    auto const it = Shows().find(guid);
    if (it == Shows().end())
        return false;
    it->second.ending = true;
    return true;
}

bool OnPvpMap(Player* bot)
{
    Map* const map = bot->FindMap();
    if (map && map->IsBattlegroundOrArena())
        return true;

    // Wintergrasp's war is fought in the open world
    return !bot->InBattleground() && SidePlans::InMatch(bot);
}

// The PvP plan each bot's last swap executed (world thread): `loadout plan` prints it, the way back takes the keys
// from it (BackOfRows matches it by slot and item, so a stale one is never used)
std::unordered_map<uint32, LoadoutRules::SwapPlan>& Plans()
{
    static std::unordered_map<uint32, LoadoutRules::SwapPlan> plans;
    return plans;
}

// ActivateSpec, then what the group needs to be whole: the trained ranks carry the group's spec mask, so they are
// taught while it is active (WLO2); group 2's glyph slots that opened after its setup are filled (empty slots only) for
// a bot that is granted free glyphs, not for one that keeps its possessions
void Activate(Player* bot, uint8 want)
{
    if (bot->GetActiveSpec() == want)
        return;

    // the core interrupts a cast, saves the action bars, removes the pet, totems and controlled units (the AI summons
    // again) and swaps the talent and glyph auras; no activation spell is cast (WLO.14)
    bot->ActivateSpec(want);

    PlayerbotFactory factory(bot, bot->GetLevel());
    factory.LearnTalentSpellRanks();
    if (want == 1)
        factory.InitGlyphs(true);
    GlyphReader::RefreshSoon(bot);
    bot->SendTalentsInfoData(false);
}

// A PvP item could take the slot now, by the parts of CanEquipItem that do not depend on what is worn (level, skill,
// armour proficiency, class, the slot); dual wield and Titan's Grip are the plan's (canDualWield, titanGrip), the
// slot being free is the take-offs'. The put-on's CanEquipItem decides in the end (a refusal is a mismatch). A hunter
// keeps a bow it can fire instead of a gun it has no bullets for, and the other way round (AmmoFit::Disarms)
bool Usable(Player* bot, Item* item, uint8 slot)
{
    return bot->CanUseItem(item, false) == EQUIP_ERR_OK &&
           bot->FindEquipSlot(item->GetTemplate(), slot, true) == slot &&
           (slot != EQUIPMENT_SLOT_RANGED || !AmmoFit::Disarms(bot, item->GetTemplate()));
}

LoadoutRules::SwapItem ItemOf(Player* bot, Item* item, uint8 slot, StatsWeightCalculator& calc, bool pvp)
{
    LoadoutRules::SwapItem out;
    if (!item)
        return out;

    ItemTemplate const* const proto = item->GetTemplate();
    out.guid = item->GetGUID().GetCounter();
    out.entry = item->GetEntry();
    out.invType = uint8(proto->InventoryType);
    out.unique = proto->HasFlag(ITEM_FLAG_UNIQUE_EQUIPPABLE) || proto->MaxCount == 1;
    out.ccBreak = PvpCatalogue::BreaksControl(proto);
    out.score = calc.CalculatePiece(item, slot);
    out.usable = !pvp || Usable(bot, item, slot);
    return out;
}

// The plan's input, read with the PvP group active: its tree's weights, PvP weights (resilience counted) for every
// spec, no set bonus or overflow (as every compare), and its dual wield and Titan's Grip
LoadoutRules::SwapState StateOf(Player* bot)
{
    StatsWeightCalculator calc(bot);
    calc.SetUpForEquipCompare();
    calc.SetPvpSpec(true);
    LoadoutRules::SwapState state;
    for (uint8 slot = 0; slot < LoadoutStoreRules::SLOTS; ++slot)
    {
        state.worn[slot] = ItemOf(bot, bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot), slot, calc, false);
        state.pvp[slot] =
            ItemOf(bot, LoadoutStore::StoredItem(bot, LoadoutStoreRules::PVP_SET, slot), slot, calc, true);
    }
    state.canDualWield = bot->CanDualWield();
    state.titanGrip = bot->CanTitanGrip();
    return state;
}

// The way back's input: the store's rows (sets 1-3)
LoadoutRules::BackRows RowsOf(Player* bot)
{
    LoadoutRules::BackRows rows;
    for (uint8 slot = 0; slot < LoadoutStoreRules::SLOTS; ++slot)
    {
        Item const* const worn = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
        uint32 const marked = LoadoutStore::RowItem(bot, LoadoutStoreRules::PVP_WORN_SET, slot);
        if (worn && marked && worn->GetGUID().GetCounter() == marked)
            rows.marked[slot] = marked;
        else if (marked)
            rows.staleMark[slot] = true;

        if (LoadoutStore::StoredItem(bot, LoadoutStoreRules::PVE_SET, slot))
            rows.pve[slot] = LoadoutStore::RowItem(bot, LoadoutStoreRules::PVE_SET, slot);

        rows.keyHeld[slot] = LoadoutStore::StoredItem(bot, LoadoutStoreRules::PVP_SET, slot) != nullptr;
    }
    return rows;
}

struct GearDone
{
    uint32 moved = 0;  // the slots whose items changed as planned
    uint32 wrong = 0;  // the slots a primitive the core refused left as they were or empty
};

// The steps in one batch (the store's write order across the two databases); a slot whose take-off was refused
// takes nothing on. want: the group the Activate step activates
GearDone RunSteps(Player* bot, std::vector<LoadoutRules::GearStep> const& steps, uint32 slots, uint8 want)
{
    // the core refuses an item put on during a cast (CanEquipItem: EQUIP_ERR_CANT_DO_RIGHT_NOW), which left slots
    // empty: the swap stops the cast first, as ActivateSpec does for a group's (a mount's or a hearth's cast in the
    // swap's tick); a display swap activates no group
    if (bot->IsNonMeleeSpellCast(false))
        bot->InterruptNonMeleeSpells(false);

    GearDone done;
    std::array<bool, LoadoutStoreRules::SLOTS> failed{};
    LoadoutStore::Batch batch(bot);
    for (LoadoutRules::GearStep const& step : steps)
    {
        if (step.op == LoadoutRules::GearOp::Activate)
        {
            Activate(bot, want);
            continue;
        }
        if (failed[step.slot])
            continue;

        std::string refusal;
        switch (step.op)
        {
            case LoadoutRules::GearOp::TakeOff:
                refusal = LoadoutStore::Store(bot, step.slot, step.set, step.key, &batch);
                break;
            case LoadoutRules::GearOp::PutOn:
                refusal = LoadoutStore::Restore(bot, step.set, step.key, step.slot, &batch);
                break;
            case LoadoutRules::GearOp::Unmark:
                refusal = LoadoutStore::Unmark(bot, step.slot, &batch);
                break;
            default:
                refusal = LoadoutStore::Mark(bot, step.slot, &batch);
                break;
        }
        if (!refusal.empty())
        {
            failed[step.slot] = true;
            ++done.wrong;
            LOG_WARN("playerbots", "Loadout swap: {} slot {} set {} key {} refused for {}: {}", uint32(step.op),
                     uint32(step.slot), uint32(step.set), uint32(step.key), bot->GetName(), refusal);
        }
    }
    batch.Commit();
    done.moved = slots - done.wrong;
    return done;
}

// The swap in one direction: the group and the gear. PvP: the group first (the plan is scored under it), then the
// plan's take-offs and put-ons. PvE: the PvP items off, the group, the PvE items on (LeaveSteps). A set already worn
// (or none to take off) moves no item. WLO9: a show (want 0, gearPvp) puts the set on with the PvE group active, and
// its end is the way back
GearDone Apply(Player* bot, PlayerbotAI* botAI, uint8 want, bool gearPvp)
{
    PerfMonitorOperation* const pmo = sPerfMonitor.start(PERF_MON_TOTAL, "Loadout swap");
    float const healthPct = bot->GetHealthPct();
    uint32 const maxMana = bot->GetMaxPower(POWER_MANA);
    float const manaShare = maxMana ? float(bot->GetPower(POWER_MANA)) / float(maxMana) : 1.0f;
    uint32 const guid = bot->GetGUID().GetCounter();
    bool const wears = LoadoutStore::WearsPvpSet(guid);
    GearDone done;
    if (want == 1)
    {
        Activate(bot, 1);
        if (!wears)
        {
            LoadoutRules::SwapPlan const plan =
                LoadoutRules::PlanSwap(StateOf(bot), sPlayerbotAIConfig.Lone.LoadoutSwapMargin);
            Plans()[guid] = plan;
            if (!plan.moves.empty())
                done = RunSteps(bot, LoadoutRules::EnterSteps(plan), uint32(plan.moves.size()), 1);
        }
    }
    else if (gearPvp)
    {
        if (!wears)
        {
            LoadoutRules::SwapPlan const plan =
                LoadoutRules::PlanSwap(StateOf(bot), sPlayerbotAIConfig.Lone.LoadoutSwapMargin);
            Plans()[guid] = plan;
            if (!plan.moves.empty())
                done = RunSteps(bot, LoadoutRules::EnterSteps(plan), uint32(plan.moves.size()), 0);
        }
    }
    else if (wears)
    {
        auto const it = Plans().find(guid);
        LoadoutRules::BackPlan const executed =
            it == Plans().end() ? LoadoutRules::BackPlan() : LoadoutRules::PlanBack(it->second);
        LoadoutRules::BackPlan const back = LoadoutRules::BackOfRows(RowsOf(bot), executed);
        done = RunSteps(bot, LoadoutRules::LeaveSteps(back), uint32(back.moves.size()), 0);
    }
    else
        Activate(bot, 0);

    // a gun after a bow, or back: the selected ammunition follows the weapon
    if (done.moved)
        AmmoFit::Fit(bot);

    // the shares stay (other talents and other gear change the maximum); a druid in a form loses its mana in
    // ActivateSpec
    bot->SetHealth(std::max<uint32>(1, bot->CountPctFromMaxHealth(healthPct)));
    bot->SetPower(POWER_MANA, uint32(manaShare * float(bot->GetMaxPower(POWER_MANA)) + 0.5f));

    // the strategies follow the active group's tree (a healer's PvP build of a damage dealer's PvE one)
    botAI->ResetStrategies();

    if (pmo)
        pmo->finish();

    return done;
}
}  // namespace

uint8_t WantedGroup(Player* bot) { return LoadoutRules::WantedGroup(OnPvpMap(bot)); }

bool WearsPvpSet(Player const* bot) { return bot && LoadoutStore::WearsPvpSet(bot->GetGUID().GetCounter()); }

bool GearUpkeepHeld(Player const* bot) { return WearsPvpSet(bot); }

bool OwnsBuild(Player* bot)
{
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot);
    return botAI && sRandomPlayerbotMgr.IsRandomBot(bot) && !botAI->HasGameClientMaster();
}

namespace
{
// The core refuses every item put on while stunned (CanEquipItem) and every weapon off or on a disarmed slot
// (CanUnequipItem, CanEquipItem): a swap now would leave slots of the wrong set (loadouts WLOL3)
bool GearLocked(Player const* bot)
{
    return bot->HasUnitState(UNIT_STATE_STUNNED) || !bot->CanUseAttackType(BASE_ATTACK) ||
           !bot->CanUseAttackType(OFF_ATTACK) || !bot->CanUseAttackType(RANGED_ATTACK);
}

LoadoutRules::SwapInput InputOf(Player* bot, int8_t want)
{
    LoadoutRules::SwapInput in;
    in.want = want < 0 ? WantedGroup(bot) : uint8_t(want ? 1 : 0);
    in.active = bot->GetActiveSpec();
    in.groups = bot->GetSpecsCount();
    in.owned = OwnsBuild(bot);
    in.alive = bot->IsAlive();
    in.inCombat = bot->IsInCombat();
    in.inWorld = bot->IsInWorld();
    in.farTeleport = bot->IsBeingTeleportedFar();
    in.nearTeleport = bot->IsBeingTeleportedNear();
    in.gearLocked = GearLocked(bot);
    return in;
}
}  // namespace

LoadoutRules::SwapStep Converge(Player* bot, int8_t want, uint32_t id, bool check, LoadoutRules::DisplayCause cause)
{
    using LoadoutRules::DisplayCause;
    LoadoutRules::SwapInput const in = InputOf(bot, want);
    Show show;
    bool const had = !in.want && FindShow(bot->GetGUID().GetCounter(), show);
    if (in.want)
        ForgetDisplay(bot);  // the context wears the set: a show never outlives it
    else if (had && show.ending && (cause == DisplayCause::Context || cause == DisplayCause::Ended))
    {
        // a deferred end's retry (a status start, or a map arrival's gear check): its row carries the show's id
        cause = DisplayCause::Ended;
        id = show.id;
    }
    else if (cause == DisplayCause::Ended)
        cause = DisplayCause::Context;  // the show is gone (an off came first) or in force again (a new on)
    bool const ending = cause == DisplayCause::Off || cause == DisplayCause::Ended;
    bool const gearPvp = in.want || (had && !show.ending);
    bool const wears = LoadoutStore::WearsPvpSet(bot->GetGUID().GetCounter());
    bool const holds = !LoadoutStore::StoredSlots(bot, LoadoutStoreRules::PVP_SET).empty();
    LoadoutRules::SwapStep const step = LoadoutRules::SwapStepOf(in, LoadoutRules::GearMatches(gearPvp, wears, holds));
    GearDone done;
    if (step == LoadoutRules::SwapStep::Swap)
    {
        done = Apply(bot, GET_PLAYERBOT_AI(bot), in.want, gearPvp);
        // WLO2's reset rule skips a group while group 2 is active: back on group 1 it checks once (O(1) when nothing
        // differs); it tops up no free points, the next level-up's talent pass spends them
        if (check && in.want == 0)
        {
            PlayerbotFactory factory(bot, bot->GetLevel());
            factory.CheckTalentGroups();
        }
    }
    // amount: the slots swapped (the plan's moves); a refused primitive adds a mismatch row (amount: the slots wrong).
    // A show's rows (WLO9) are its own words: its end's row also for a show whose set never went on (Nothing), a
    // deferred end's `display deferred <word>`; the show stays (ending) until its swap back ran
    bool const display = cause != DisplayCause::Context;
    LoadoutRules::ShowEnd const end = LoadoutRules::ShowEndOf(step, done.wrong != 0);
    char const* source = nullptr;
    if (!display)
        source = LoadoutRules::SwapRowSource(step, in.want);
    else if (step == LoadoutRules::SwapStep::Swap || (ending && had && step == LoadoutRules::SwapStep::Nothing))
        source = LoadoutRules::DisplayRowSource(cause);
    else if (ending && end == LoadoutRules::ShowEnd::Deferred)
        source = LoadoutRules::DisplayDeferredSource(LoadoutRules::DisplayDeferralOf(in));
    if (source)
        EventLog::Emit(bot, EventLog::EventType::Loadout, source, id, done.moved);
    if (done.wrong)
        EventLog::Emit(bot, EventLog::EventType::Loadout,
                       display ? LoadoutRules::DISPLAY_MISMATCH_SOURCE : LoadoutRules::SwapMismatchSource(in.want), id,
                       done.wrong);
    if (ending && end == LoadoutRules::ShowEnd::Ended)
        ForgetDisplay(bot);
    return step;
}

LoadoutRules::SwapPlan const* ExecutedPlan(Player* bot)
{
    auto const it = Plans().find(bot->GetGUID().GetCounter());
    return it == Plans().end() ? nullptr : &it->second;
}

std::string PlanText(Player* bot)
{
    std::ostringstream out;
    auto const it = Plans().find(bot->GetGUID().GetCounter());
    size_t const moves = it == Plans().end() ? 0 : it->second.moves.size();
    out << "moves=" << moves;
    for (size_t i = 0; i < moves; ++i)
    {
        LoadoutRules::SwapMove const& move = it->second.moves[i];
        out << (i ? "," : " ") << uint32(move.wear) << ":"
            << (move.from == LoadoutRules::SWAP_NONE ? std::string("-") : std::to_string(move.from)) << ":"
            << move.pvpGuid << ":" << move.pveGuid;
    }
    return out.str();
}

bool IsShown(Player const* bot)
{
    Show show;
    return bot && FindShow(bot->GetGUID().GetCounter(), show) && !show.ending;
}

void ForgetDisplay(Player const* bot)
{
    if (!bot)
        return;

    uint32 const guid = bot->GetGUID().GetCounter();
    {
        std::shared_lock<std::shared_mutex> lock(ShownLock());
        if (Shows().empty() || Shows().count(guid) == 0)
            return;
    }
    std::unique_lock<std::shared_mutex> lock(ShownLock());
    Shows().erase(guid);
}

std::string DisplayNow(Player* bot, bool on, uint32_t id)
{
    using LoadoutRules::DisplayCause;
    using LoadoutRules::DisplayRefusal;
    if (!bot)
        return LoadoutRules::DisplayRefusalWord(DisplayRefusal::NotOwned);

    if (!on)
    {
        // the show stays, ending, until its swap back ran (Converge forgets it then); an end that could not swap
        // answers why (dead, combat, busy) and is retried at the next moment
        MarkEnding(bot->GetGUID().GetCounter());
        LoadoutRules::SwapStep const step = Converge(bot, -1, id, false, DisplayCause::Off);
        if (LoadoutRules::ShowEndOf(step, false) != LoadoutRules::ShowEnd::Deferred)
            return "";
        return LoadoutRules::DisplayRefusalWord(LoadoutRules::DisplayDeferralOf(InputOf(bot, -1)));
    }

    LoadoutRules::DisplayInput in;
    in.owned = OwnsBuild(bot);
    in.pvpMap = OnPvpMap(bot);
    in.alive = bot->IsAlive();
    in.inCombat = bot->IsInCombat();
    in.wearsPvp = WearsPvpSet(bot);
    in.holdsPvp = !LoadoutStore::StoredSlots(bot, LoadoutStoreRules::PVP_SET).empty();
    in.settled = bot->IsInWorld() && !bot->IsBeingTeleported() && !GearLocked(bot);
    DisplayRefusal const why = LoadoutRules::DisplayRefusalOf(in);
    if (why != DisplayRefusal::None)
    {
        // a caller's request ShowPvpSet entered goes; a show whose set is on stays as it was (its end takes it off)
        if (!in.wearsPvp)
            ForgetDisplay(bot);
        EventLog::Emit(bot, EventLog::EventType::Loadout, LoadoutRules::DisplayRefusedSource(why), id, 0);
        return LoadoutRules::DisplayRefusalWord(why);
    }

    PutShow(bot->GetGUID().GetCounter(), Show{id, false});
    Converge(bot, -1, id, false, DisplayCause::On);
    return "";
}

std::string ShowPvpSet(Player* bot, bool on)
{
    using LoadoutRules::DisplayRefusal;
    if (!bot || !GET_PLAYERBOT_AI(bot))
        return LoadoutRules::DisplayRefusalWord(DisplayRefusal::NotOwned);

    if (on)
    {
        // the checks of any thread; the world thread's run adds the set's (it reads the store)
        LoadoutRules::DisplayInput in;
        in.owned = OwnsBuild(bot);
        in.pvpMap = OnPvpMap(bot);
        in.alive = bot->IsAlive();
        in.inCombat = bot->IsInCombat();
        DisplayRefusal const why = LoadoutRules::DisplayRefusalOf(in);
        if (why != DisplayRefusal::None)
        {
            EventLog::Emit(bot, EventLog::EventType::Loadout, LoadoutRules::DisplayRefusedSource(why), 0, 0);
            return LoadoutRules::DisplayRefusalWord(why);
        }
        // the show is in force from the call: a status start before the operation runs ends it
        PutShow(bot->GetGUID().GetCounter(), Show{0, false});
    }
    PlayerbotWorldThreadProcessor::instance().QueueOperation(std::make_unique<LoadoutSwapOperation>(
        bot->GetGUID(), on ? LoadoutRules::DisplayCause::On : LoadoutRules::DisplayCause::Off));
    return "";
}

void EndDisplay(Player* bot)
{
    // a show in force or an end not yet done (deferred): the swap back is queued again
    if (!bot || !MarkEnding(bot->GetGUID().GetCounter()))
        return;

    PlayerbotWorldThreadProcessor::instance().QueueOperation(
        std::make_unique<LoadoutSwapOperation>(bot->GetGUID(), LoadoutRules::DisplayCause::Ended));
}

void QueueConverge(Player* bot)
{
    if (!bot || !GET_PLAYERBOT_AI(bot))
        return;

    PlayerbotWorldThreadProcessor::instance().QueueOperation(std::make_unique<LoadoutSwapOperation>(bot->GetGUID()));
}

bool ConvergeWhenAble(Player* bot, uint8_t group)
{
    using LoadoutRules::SwapStep;
    // One that a person leads by now changes back when the person lets it go
    if (!OwnsBuild(bot))
        return group || (!bot->GetActiveSpec() && !WearsPvpSet(bot));

    // The change of talents would throw it out
    if (bot->GetVehicle())
        return false;

    LoadoutRules::SwapInput const in = InputOf(bot, -1);
    if (in.want != group)
        return false;

    bool const holds = !LoadoutStore::StoredSlots(bot, LoadoutStoreRules::PVP_SET).empty();
    SwapStep const step = LoadoutRules::SwapStepOf(in, LoadoutRules::GearMatches(in.want, WearsPvpSet(bot), holds));
    // Here and now, and once: a set that differs from the worn one by no item is never "worn", so asking whether the
    // gear matches afterwards would swap every second
    if (step == SwapStep::Swap)
        Converge(bot);

    return step != SwapStep::Defer && step != SwapStep::Wait;
}

void OnMapChanged(Player* bot)
{
    if (!bot)
        return;

    uint8 const want = WantedGroup(bot);
    if (bot->GetActiveSpec() == want && (want || !WearsPvpSet(bot) || IsShown(bot)))
        return;

    QueueConverge(bot);
}

void OnAuraEnded(Player* bot, Aura const* aura)
{
    if (!bot || !aura)
        return;

    if (aura->HasEffectType(SPELL_AURA_MOD_STUN) || aura->HasEffectType(SPELL_AURA_MOD_DISARM) ||
        aura->HasEffectType(SPELL_AURA_MOD_DISARM_OFFHAND) || aura->HasEffectType(SPELL_AURA_MOD_DISARM_RANGED))
        OnMapChanged(bot);
}
}  // namespace Loadout
