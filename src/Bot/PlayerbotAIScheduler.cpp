/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The bot's scheduler (BotEvents.h): the events of an update, the timers and the work chain of a check. Moved out of
// PlayerbotAI.cpp unchanged (QS33)
#include <algorithm>
#include <limits>
#include <utility>

#include "AiObjectContext.h"
#include "Awareness.h"
#include "AwarenessStore.h"
#include "BotEvents.h"
#include "BotMotion.h"
#include "BotMotionRules.h"
#include "BotTactics.h"
#include "ClockFinds.h"
#include "CombatTallyState.h"
#include "GameTime.h"
#include "GoalInterface.h"
#include "GroupClaimsBot.h"
#include "KnownTimes.h"
#include "LastMovementValue.h"
#include "LastSpellCastValue.h"
#include "NewRpgHelpers.h"
#include "PartyMemberToHeal.h"
#include "PerfMonitor.h"
#include "Pet.h"
#include "PlannerBotState.h"
#include "PlannerInternal.h"
#include "PlannerPool.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "QuestGroupBoard.h"
#include "QuestOrderWait.h"
#include "ReactionEngine.h"
#include "ReactionParams.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "TacticHooks.h"
#include "TestConstraints.h"
#include "Timer.h"
#include "Tune.h"
#include "World.h"

namespace
{
// An enemy on the bot or its pet (O(1): their attacker sets)
bool EnemyOn(Player const& bot)
{
    if (!bot.getAttackers().empty())
        return true;
    Pet const* const pet = bot.GetPet();
    return pet && !pet->getAttackers().empty();
}

// Nothing more to do at this check, whatever its last step was. A Feign Death ends the turn (KC.84; only its aura sets
// this state on a player): enemies act after the bot, and one struck in the same update would hold the bot in the fight
// it has just left
bool CannotGoOn(Player const& bot)
{
    return !bot.IsInWorld() || !bot.IsAlive() || bot.IsBeingTeleported() || bot.IsInFlight() ||
           bot.IsNonMeleeSpellCast(false, false, true) || bot.HasUnitState(UNIT_STATE_DIED);
}
}  // namespace

// The scheduler's events of this update (BotEvents.h): the bits the server's hooks set, and the edges of the bot's
// own state (combat, a move's end, a cast's end, a victim gone). They bring the next check: at once for what the bot
// foresaw, a shortest reaction later for a surprise, and through a wait an action asked for only for a combat edge (the
// quest order's wait also for what changes its work: BotEvents::EndsWait)
void PlayerbotAI::TakeEvents(bool isCasting)
{
    uint32 seen = events.exchange(0, std::memory_order_relaxed);

    // Logic cost LH18: what stood the bot up in its order's wait without an event is seen at the poll's next check
    if (orderWait && pollClock.AtCheck() && NewRpgHelpers::StoodInOrderWait(this))
        ResetActionDuration();

    // Logic cost LG17: the bot's work changed outside its check: its plan's job finished on a planner worker, or its
    // questing group's spot moved or freed. The worker and the board leave a mark under their own lock and keep only
    // the bot's guid, never the bot or its AI; the mark is read here, inside the bot's own update on the map thread
    // that owns it, so the bot cannot be gone while it is read. A mark goes with its result or board entry
    uint64 const self = bot->GetGUID().GetRawValue();
    if (planner.pending && Planner::Pool().TakeFinishedMark(self))
        seen |= BotEvents::Work;
    if (bot->GetGroup() && QuestGroupBoard::Instance().TakeWork(self))
        seen |= BotEvents::Work;
    // planner-5 PY15c: a kill of the group holds the member's leave for a while (the mates' loot)
    if ((seen & BotEvents::Kill) && bot->GetGroup())
        QuestGroupBoard::Instance().NoteKill(self);

    if (bot->IsInCombat() != inCombat)
    {
        inCombat = !inCombat;
        // "attackers" is cached for 1 s; refresh it so the assist actions see the new attacker this tick
        if (inCombat)
        {
            aiObjectContext->GetValue<GuidVector>("attackers")->Reset();
            botSkill->BeginFight(getMSTime());
        }

        seen |= inCombat ? BotEvents::CombatBegin : BotEvents::CombatEnd;
    }

    bool const moving = bot->isMoving();
    if (wasMoving && !moving)
        seen |= BotEvents::MoveEnd;
    wasMoving = moving;

    // LI27k: on foot out of a building, where no mount goes
    bool const outdoors = bot->IsOutdoors();
    if (outdoors && !wasOutdoors && !inCombat && !bot->IsMounted())
        seen |= BotEvents::Work;
    wasOutdoors = outdoors;

    bool const casting = bot->IsNonMeleeSpellCast(false, false, true);
    if (wasCasting && !casting)
        seen |= BotEvents::CastEnd;
    wasCasting = casting;

    Unit const* const victim = bot->GetVictim();
    ObjectGuid const victimGuid = victim ? victim->GetGUID() : ObjectGuid::Empty;
    if (lastVictim && victimGuid != lastVictim)
        seen |= BotEvents::VictimGone;
    lastVictim = victimGuid;

    if (victim && inCombat)
    {
        BotEvents::VictimPlace& was = victimPlace;
        BotEvents::VictimPlace is{bot->IsWithinMeleeRange(victim), true, bot->GetDistance(victim)};
        is.front = !is.melee || bot->HasInArc(CAST_ANGLE_IN_FRONT, victim);
        if (BotEvents::PlaceChanged(was, is))
            seen |= BotEvents::Reach;
        else
            is.yards = was.yards;
        was = is;
    }

    // The hold after a kill (HoldAfterKill) ends by its own time, at a new fight or the bot's death, or once an enemy
    // is on the bot, which ends its wait too; while it goes on the kill's own combat end does not cut it short
    bool killHeld = false;
    if (killHold)
    {
        bool const attacked = EnemyOn(*bot);
        killHeld = BotEvents::KillHoldGoesOn(getMSTimeDiff(killHoldAtMs, getMSTime()), seen, attacked);
        killHold = killHeld;
        if (attacked && !isCasting)
        {
            ResetActionDuration();
            sleepCause = BotEvents::Cause::Event;
        }
    }

    if (seen & BotEvents::AllyAura)
        botSkill->Reactions().NoteFriendAura();

    if (!seen)
        return;

    // awareness AW57 (§3.10 part 1): a hit in an open fight may be a new moment for the fight judgement (the damage is
    // applied by now; the judgement asks only after a fall of FIGHT_JUDGE_STEP)
    if ((seen & BotEvents::Damage) && awareness && awareness->fightOpen)
        Awareness::OnFightHurt(this);

    if (seen & BotEvents::SURPRISE)
        botSkill->Reactions().NoteSurprise(getMSTime(), EventReactMs());

    wokenBy |= seen;
    // The engine rule's ask (CF9e): at a combat edge or a victim gone at once, at a hit a shortest reaction later and
    // only while the combat engine does not run
    if (seen & (BotEvents::CombatBegin | BotEvents::VictimGone))
        DueEngineAsk(0);
    else if ((seen & BotEvents::Damage) && currentState != BOT_STATE_COMBAT)
        DueEngineAsk(EventReactMs());

    BotEvents::Wake const wake = BotEvents::WakeFor(seen, (seen & ~BotEvents::SURPRISE) ? 0 : EventReactMs());
    if (BotEvents::EndsWait(seen, orderWait) && !isCasting && !killHeld)
    {
        ResetActionDuration();
        sleepCause = BotEvents::Cause::Event;
    }
    else if (WakeIn(wake.inMs))
        sleepCause = BotEvents::Cause::Event;
}

// The kill's update turns the bot to the loot at once (drop target, the move to the corpse, the loot's kneel: one work
// chain), and a client cuts the last swing's animation short (most likely at that turn; no client was read to tell
// which call). So after a kill with no enemy left the bot's next check waits until the swing has played out (QT39).
// No enemy left: none on the bot or its pet, and no other living unit in its fight (the attackers value, its group's
// too)
void PlayerbotAI::HoldAfterKill(ObjectGuid killed)
{
    if (EnemyOn(*bot))
        return;
    for (ObjectGuid const guid : aiObjectContext->GetValue<GuidVector>("attackers")->Get())
        if (guid != killed)
            if (Unit const* const unit = GetUnit(guid); unit && unit->IsAlive())
                return;
    SetNextCheckDelay(BotEvents::KILL_HOLD_MS);
    killHold = true;
    killHoldAtMs = getMSTime();
}

uint32 PlayerbotAI::EventReactMs()
{
    // Not the bot's reaction, only its look at what happened: the shortest a human's answer takes. Whoever then wants
    // to answer it opens its event, dated from when it happened (Reaction.h), and the answer waits for its due time.
    // A real player's bot looks at once
    if (HasGameClientMaster())
        return 0;

    ReactionParams const& params = REACTION_PARAMS;
    return params.MinMs + SkillReaction::TransitMs(params);
}

bool PlayerbotAI::GcdRunning(uint32* leftMs)
{
    LastSpellCast const& last = aiObjectContext->GetValue<LastSpellCast&>("last spell cast")->Get();
    SpellInfo const* const info = last.id ? sSpellMgr->GetSpellInfo(last.id) : nullptr;
    if (!info || !info->StartRecoveryCategory || !bot->GetSpellHistory()->HasGlobalCooldown(info))
        return false;
    if (leftMs)
        *leftMs = bot->GetSpellHistory()->GetRemainingGlobalCooldown(info);
    return true;
}

bool PlayerbotAI::PaceRuns() const
{
    return currentState == BOT_STATE_COMBAT && bot->IsAlive() && !botSkill->Full() &&
           Tune::Value(this, Tune::Key::Pace, true);
}

uint32 PlayerbotAI::BusyMs()
{
    // A cast off the global cooldown that came after hides the one that began it
    LastSpellCast const& last = aiObjectContext->GetValue<LastSpellCast&>("last spell cast")->Get();
    if (SpellInfo const* const info = last.id ? sSpellMgr->GetSpellInfo(last.id) : nullptr;
        info && info->StartRecoveryCategory)
        gcdSpell = last.id;

    uint32 left = 0;
    SpellHistory const* const history = bot->GetSpellHistory();
    if (SpellInfo const* const info = gcdSpell ? sSpellMgr->GetSpellInfo(gcdSpell) : nullptr;
        info && history->HasGlobalCooldown(info))
        left = history->GetRemainingGlobalCooldown(info);

    Spell* own = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
    if (!own || own->getState() != SPELL_STATE_PREPARING)
    {
        own = bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
        if (own && own->getState() != SPELL_STATE_CASTING)
            own = nullptr;
    }

    return own ? std::max(left, static_cast<uint32>(std::max(0, own->GetCastTimeRemaining()))) : left;
}

bool PlayerbotAI::SleepsOutGap(uint32 nowMs)
{
    if (!PaceRuns() || !bot->IsInCombat())
        return false;

    Pace::State& pace = botSkill->GetPace();
    uint32 const busyMs = BusyMs();
    Pace::NoteBusy(pace, busyMs, nowMs);
    if (busyMs != 0 || Pace::IsFree(pace, nowMs))
        return false;

    nextAICheckDelay = std::max(nextAICheckDelay, Pace::FreeAt(pace) - nowMs);
    lastCheckDelay = nextAICheckDelay;
    sleepCause = BotEvents::Cause::Timer;
    // The check that follows is still the one these events brought
    wokenBy |= lastWokenBy;
    return true;
}

// The looks that stay as they were: a fight's, a battleground's, a real player's bot's; and a dungeon party's, whose
// members go by where the others walk and what they need, which no event tells (LI27k)
bool PlayerbotAI::KeepsClock()
{
    return bot->IsInCombat() || currentState == BOT_STATE_COMBAT || bot->InBattleground() || HasGameClientMaster() ||
           (bot->GetGroup() && bot->GetMap()->IsDungeon());
}

void PlayerbotAI::LookOnWay(BotEvents::Due due, uint32 inMs)
{
    if (bot->isMoving() && !bot->IsInFlight())
        LookAt(due, std::max(inMs, BotEvents::WAY_LEAST_MS));
}

uint32 PlayerbotAI::NamedMs()
{
    uint32 const next = knownTimes.NextMs(getMSTime(), habitNext);
    // A habit's time is a clock too: under the test constraint `noclock` it brings no look
    if (TestConstraints::ClockStopped(testConstraints))
        habitNext = {};
    return next;
}

uint32 PlayerbotAI::KnownMs()
{
    // A battleground's rules and a real player's bot keep their own short looks
    if (bot->InBattleground() || HasGameClientMaster())
        return BotEvents::NO_TIME;

    uint32 const now = getMSTime();
    uint32 next = NamedMs();
    // The pause after an ability: the next one (another mate to strengthen) can go
    if (uint32 left = 0; GcdRunning(&left))
        next = BotEvents::Sooner(next, left);
    // A hold of the bot's own moves (a mount's cast and its margin): a walk under way ends by its own event
    if (!bot->isMoving())
        next = BotEvents::Sooner(next, BotMotionRules::HoldLeftMs(
                                           aiObjectContext->GetValue<LastMovement&>("last movement")->Get().hold, now));

    BotEvents::PlanWait plan;
    plan.lastJobMs = planner.lastSnapshotMs;
    plan.jobOut = planner.pending && planner.jobVersion == planner.stateVersion;
    plan.asked = planner.snapshotDue;
    plan.askedNew = !std::exchange(planWasAsked, planner.snapshotDue);
    plan.spacingMs = Planner::GoalApply::MIN_SNAPSHOT_MS;
    plan.keepMs = Planner::RESULT_KEEP_MS;
    if (planner.goals && (planner.goals->inFallback || Planner::GoalApply::StoneWaits(*planner.goals)))
        plan.fallbackMs = Planner::FallbackAskMsOf(testConstraints);
    return std::min(next, BotEvents::PlanDueMs(plan, now));
}

// The first thing the bot waits for and can foresee: its cast's end, and in combat the end of its global cooldown,
// the next cooldown to end, the energy a trigger found missing, a short wait an action asked for (a turn before a
// cast), its next chat reply; outside a fight what KnownMs names. UINT32_MAX for none. A small habit's time is not in
// it but in habitNext
uint32 PlayerbotAI::NextTimerMs()
{
    habitNext = {};
    // LI27c: a reply or a command put off to its time and the look a rule asked for, for a dead bot too; LI27j: and the
    // times it named
    uint32 const chatMs = ChatDueMs();
    uint32 next = std::min(chatMs, std::exchange(lookAgainMs, std::numeric_limits<uint32>::max()));
    if (!bot->IsAlive())
        return bot->InBattleground() || HasGameClientMaster() ? next : std::min(next, NamedMs());

    if (Spell* const spell = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        spell && spell->getState() == SPELL_STATE_PREPARING)
    {
        uint32 const left = static_cast<uint32>(std::max(0, spell->GetCastTimeRemaining()));
        Unit const* const patient = PartyMemberToHeal::WatchedPatient(spell);
        if (!patient)
            return left;
        // CF.292, CF.295: a watched heal is looked at again and again from its start, each time after the bot's
        // reaction to this patient and cast (at least the react delay)
        uint32 const lookMs =
            botSkill->Full()
                ? 0
                : botSkill->Reactions().DrawMs({SkillReaction::Kind::FriendHealth, patient->GetGUID().GetRawValue(), 0,
                                                GroupClaims::CastIdentity(spell)});
        return std::min(left, std::max<uint32>(lookMs, sPlayerbotAIConfig.ReactDelay));
    }

    // A bot on its way sleeps for seconds: under water no longer than its breath allows (water-movement WM8b)
    if (motion)
        next = std::min(next, motion->breath.lookMs);
    if (!bot->IsInCombat())
        return std::min(next, KnownMs());

    // With the pace the wait goes on past the global cooldown, to the end of the mash gap (WakeForDue)
    if (uint32 left = 0; !PaceRuns() && GcdRunning(&left))
        next = std::min(next, left);

    // The cooldowns' ends, the pet's too (its dispel and kick are the bot's answers), are on the game time's system
    // clock
    SystemTimePoint const now = GameTime::GetSystemTime();
    for (Unit const* const unit : {static_cast<Unit const*>(bot), static_cast<Unit const*>(bot->GetPet())})
        if (unit)
            for (auto const& [spellId, cooldown] : unit->GetSpellHistory()->GetSpellCooldowns())
                if (cooldown.CooldownEnd > now)
                    next = std::min<uint64>(next, duration_cast<Milliseconds>(cooldown.CooldownEnd - now).count());

    if (bot->getClass() == CLASS_DEATH_KNIGHT)
        for (uint8 rune = 0; rune < MAX_RUNES; ++rune)
            if (uint32 const left = bot->GetRuneCooldown(rune))
                next = std::min(next, left);

    // Only an energy note: a cat's mana heal or a death knight's runes wait for something else
    if (bot->getPowerType() == POWER_ENERGY && powerGate.NotedThisTick(CombatTally::Resource::Energy))
    {
        float const perSecond =
            (10.0f + bot->GetFloatValue(UNIT_FIELD_POWER_REGEN_FLAT_MODIFIER + AsUnderlyingType(POWER_ENERGY))) *
            sWorld->getRate(RATE_POWER_ENERGY);
        if (uint32 const wait = BotEvents::PowerWaitMs(bot->GetPower(POWER_ENERGY),
                                                       powerGate.Amount(CombatTally::Resource::Energy), perSecond))
            next = std::min(next, wait);
    }

    next = std::min(next, TacticHooks::NextControlMs(*tactics, getMSTime()));

    // A mana user has no other sign that its mana is enough again
    if (bot->getPowerType() == POWER_MANA && powerGate.NotedThisTick(CombatTally::Resource::Mana))
    {
        float const perSecond =
            bot->GetFloatValue((bot->IsUnderLastManaUseEffect() ? UNIT_FIELD_POWER_REGEN_INTERRUPTED_FLAT_MODIFIER
                                                                : UNIT_FIELD_POWER_REGEN_FLAT_MODIFIER) +
                               AsUnderlyingType(POWER_MANA));
        if (uint32 const wait = BotEvents::PowerWaitMs(bot->GetPower(POWER_MANA),
                                                       powerGate.Amount(CombatTally::Resource::Mana), perSecond))
            next = std::min(next, wait);
    }

    // Held, the bot weighs its way out as the danger grows
    if (bot->HasUnitState(UNIT_STATE_LOST_CONTROL))
        next = std::min(next, BotEvents::STEP_CHECK_MS);

    if (botSkill->Reactions().KickWaits(getMSTime()))
        next = std::min(next, BotEvents::KICK_LOOK_MS);

    if (holdDelay && !thinkDelay)
        next = std::min(next, std::max(holdDelay, BotEvents::STEP_CHECK_MS));

    return next;
}

void PlayerbotAI::Sleep()
{
    SleepUntil(NextTimerMs());
    WakeForDue();
}

// The earliest due time of what the bot has seen (Reaction.h), or the next look its pace asks for, is a timer of both
// its clocks, never lifted to TIMER_MIN_MS: the answer goes in the update it is due. A
// wait an action asked for goes on. During the bot's own cast only its reaction engine can answer; the cast's end wakes
// the main check
void PlayerbotAI::WakeForDue()
{
    uint32 const nowMs = getMSTime();
    uint32 dueMs = botSkill->Reactions().NextDue(nowMs);
    if (bot->IsInCombat() && PaceRuns())
    {
        // The pace's look: the end of the gap or of a hold
        Pace::State& pace = botSkill->GetPace();
        Pace::NoteBusy(pace, BusyMs(), nowMs);
        dueMs = std::min(dueMs, Pace::NextLook(pace, nowMs));
        if (botSkill->TakeNoticed())
            dueMs = std::min(dueMs, Pace::MashGapMs);
    }
    else if (uint32 left = 0; tactics->BusyModel(pvpSkill) && GcdRunning(&left))
        // A skilled bot the pace leaves alone (an exempt master's): no other timer names its global cooldown
        dueMs = std::min(dueMs, left);

    if (dueMs == std::numeric_limits<uint32>::max())
        return;

    habitWait.Other(dueMs);
    Spell const* const own = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
    if (!(own && own->getState() == SPELL_STATE_PREPARING) && WakeIn(dueMs))
        sleepCause = BotEvents::Cause::Timer;

    if (reactionEngine)
        reactionEngine->ReactBy(dueMs);
}

void PlayerbotAI::SleepUntil(uint32 otherMs)
{
    BotEvents::HabitTime const habit = std::exchange(habitNext, {});
    uint32 const timerMs = std::min(otherMs, habit.ms);
    bool const asked = std::exchange(orderWaitAsked, false);
    orderByNet = false;
    uint32 const reactMs = GetReactDelay();
    sleepPaced = reactPaced;
    // LI27a: under the test constraint `noclock` neither the regular nor the standing look comes; the travel pace's
    // looks, events, timers and the order's wait stay
    bool const noClock = TestConstraints::ClockStopped(testConstraints) && !sleepPaced;
    // Without the clock the order's own time takes the poll's place, or a later known time would hide it
    bool const orderAsks = asked && reactMs == BotEvents::STEP_CHECK_MS && !holdDelay && !thinkDelay;
    uint32 const orderMs =
        noClock && orderAsks ? NewRpgHelpers::OrderWaitMs(this, getMSTime(), TestConstraints::NO_CLOCK_MS) : 0;
    // LI27j, LI27k: where the clock goes on (ClockFinds::ClockGoesOn) its next look is no find's. Elsewhere the bot
    // waits for events and known times, and looks by itself only after about 30 s
    bool const stands = reactMs == BotEvents::STEP_CHECK_MS;
    bool const goesOn = ClockFinds::ClockGoesOn({acted, asked, stands && rpgInfo.GetStatus() == RPG_DO_QUEST,
                                                 bot->isDead(), rpgInfo.GetStatus() == RPG_DO_JOIN});
    sleepFollows = goesOn && !orderAsks && !sleepPaced;
    if (sleepFollows && !acted && PerfMonitor::IsEnabled())
        PerfMonitor::CountCall(sPerfMonitor.acquire(PERF_MON_TOTAL, "Scheduler clock kept"));
    bool const netOnly = !goesOn && !sleepPaced && !KeepsClock() && !TestConstraints::ClockOld(testConstraints);
    // A habit's time before every other, where no look of the clock follows in any case
    habitWait = {};
    if (habit.ms < otherMs && !sleepFollows && !sleepPaced)
        habitWait = {habit.due, getMSTime(), habit.ms, otherMs};
    uint32 const fallbackMs = noClock   ? (orderMs ? BotEvents::STEP_CHECK_MS : TestConstraints::NO_CLOCK_MS)
                              : netOnly ? urand(BotEvents::NET_LEAST_MS, BotEvents::NET_MOST_MS)
                                        : reactMs;
    bool byTimer = false;
    uint32 const sleepMs = BotEvents::SleepMs(fallbackMs, timerMs, byTimer);
    if (!byTimer)
    {
        sleepNet = netOnly;
        YieldThread(bot, fallbackMs);
        if (holdDelay >= fallbackMs)
            sleepCause = BotEvents::Cause::Hold;
        else
        {
            sleepCause = fallbackMs <= BotEvents::STEP_CHECK_MS ? BotEvents::Cause::Step : BotEvents::Cause::Fallback;
            // Logic cost LH18: a check that ended in the order's wait names its next one, where the poll's step would
            // follow it. It stays a `step` check (the `Standing poll:` rows)
            if (orderAsks)
            {
                uint32 const now = getMSTime();
                // No later than what else the bot can foresee (LI27c: its next chat reply)
                constexpr uint32 NET_MS = Planner::QuestFieldExec::ORDER_NET_MS;
                // A time that falls into the net's own step of the poll is that time's look, not the net's
                constexpr uint32 PAST_NET_MS = NET_MS + BotEvents::STEP_CHECK_MS;
                uint32 const leftMs = noClock ? orderMs : NewRpgHelpers::OrderWaitMs(this, now, PAST_NET_MS);
                uint32 const waitMs = noClock ? leftMs : std::min(leftMs, NET_MS);
                uint32 const dueMs = std::min(waitMs, timerMs);
                // LI27j: no known time ended this wait, so what the look finds is the clock's
                orderByNet = !noClock && leftMs == PAST_NET_MS && timerMs > waitMs;
                sleepNet = orderByNet;
                if (leftMs < PAST_NET_MS)
                    habitWait.Other(leftMs);
                uint32 const stepMs = noClock ? BotEvents::STEP_CHECK_MS : nextAICheckDelay;
                if (dueMs > stepMs)
                    SetOrderWait(dueMs, stepMs, now);
                else if (noClock && dueMs && WakeIn(dueMs))
                    sleepCause = BotEvents::Cause::Timer;
                else
                    sleepFollows = true;  // its time lies within the poll's next step: that step is a known time's
            }
        }
        return;
    }

    if (nextAICheckDelay < sleepMs && !thinkDelay)
        nextAICheckDelay = sleepMs;
    sleepCause = holdDelay >= sleepMs ? BotEvents::Cause::Hold : BotEvents::Cause::Timer;
}

bool PlayerbotAI::TookTime()
{
    if (nextAICheckDelay || CannotGoOn(*bot))
        return true;
    // Out of combat the move is the work; in combat a bot runs and strikes, and waits for its global cooldown and the
    // mash gap after it
    if (!bot->IsInCombat())
        return bot->isMoving();

    if (!PaceRuns())
        return GcdRunning();

    uint32 const nowMs = getMSTime();
    Pace::State& pace = botSkill->GetPace();
    Pace::NoteBusy(pace, BusyMs(), nowMs);
    return !Pace::IsFree(pace, nowMs);
}

// The check goes on while its steps take no time (BotEvents::ChainGoesOn), in combat too: a piece of work (drop the
// dead target, pick the loot, walk to it; an ability off the global cooldown, then the strike) is one check and not
// one regular check per step. A pass goes on after an action other than the last one run, or after a step that asked
// for it (ChainOn); it ends at an action that takes time and after BotEvents::CHAIN_PASSES.
void PlayerbotAI::RunWorkChain(bool minimal)
{
    // Logic cost LI27g: something new came near enough. The step that finds it may be the last check's too, and the
    // next pass is the one that takes it
    bool const sighted = (lastWokenBy & BotEvents::Sight) != 0;
    if (sighted)
        chainLast = nullptr;
    for (uint32 pass = 1; pass <= BotEvents::CHAIN_PASSES; ++pass)
    {
        Action* const ran = std::exchange(chainRan, nullptr);
        bool const asked = std::exchange(chainOn, false);
        bool const fresh = ran && (ran != chainLast || asked);
        if (ran)
        {
            chainLast = ran;
            chainLastMs = getMSTime();
        }
        // A walking bot takes what it saw in this check, or it has passed it by the next one: while the steps ask to go
        // on, the walk under way is not their work
        bool const walksOn = sighted && asked && !bot->IsInCombat();
        bool const tookTime = walksOn ? nextAICheckDelay || CannotGoOn(*bot) : TookTime();
        if (minimal || HasGameClientMaster() || !BotEvents::ChainGoesOn(pass, fresh, tookTime))
            return;
        if (PerfMonitor::IsEnabled())
            PerfMonitor::CountCall(sPerfMonitor.acquire(PERF_MON_TOTAL, "Scheduler chain pass"));
        orderWaitAsked = false;  // the last pass's to ask
        UpdateAIInternal(0, minimal);
    }
}
