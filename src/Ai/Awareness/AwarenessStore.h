/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_AWARENESSSTORE_H
#define _PLAYERBOT_AWARENESSSTORE_H

// What awareness keeps for a bot, for those that read or write its fields; Awareness.h only declares it

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "AwarenessRules.h"
#include "DangerRules.h"
#include "EncounterHelpers.h"
#include "HoldFirstRules.h"
#include "RestClock.h"

namespace Awareness
{
// The enemies of one fight that get a FightEnemy row (AW5); more are not written
constexpr std::size_t FIGHT_ENEMIES_KEPT = 32;
// The joiners a taken pick keeps for its target (AW54, the FightEnemy row's "named at the pull"); more go unmarked
constexpr std::size_t NAMED_KEPT = 16;

// The safe-point search's walkable tests, kept while the centre stays (AW7), and for a dead bot the ghost's place
// (AX25): these, the radius and per candidate the result and the ground's height
struct WalkCache
{
    std::uint32_t mapId = 0;
    std::uint32_t instanceId = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    bool dead = false;
    float fromX = 0.0f;
    float fromY = 0.0f;
    float fromZ = 0.0f;
    float radius = -1.0f;
    std::array<AwarenessRules::Walk, AwarenessRules::CANDIDATES_MAX> walk{};
    std::array<float, AwarenessRules::CANDIDATES_MAX> ground{};
    bool deep = false;  // AZ14: the corpse is in deep water; `heights` are the candidates' then
    std::array<float, AwarenessRules::CANDIDATES_MAX> heights{};
};

// AW8: the memo of one return from death (INTERFACE.md §3.4): the death it belongs to (AwarenessRules::DeathKey), when
// it began, the unclear clock, the healer's way once chosen and why, whether its grave had no healer (AW30b), the
// rule's last step with the facts the Rise row reads, the progress test of its walks and its healer searches (AW33b),
// the ground of its grave and the grave of its bound (AW38a). Cleared at the rise and at a new death; not a memory of
// a place (AW.1)
struct DeadMemo
{
    std::uint32_t death = 0;
    std::uint32_t startMs = 0;         // the first ask of this death: the bound's clock without corpse or death edge
    std::uint32_t unclearStartMs = 0;  // 0: no look without a clear point since the last one with
    bool healerChosen = false;
    AwarenessRules::DeadReason healerReason = AwarenessRules::DeadReason::None;
    bool graveWithoutHealer = false;  // a search at the grave found no healer (GraveFacts::searched)
    std::uint32_t healerGrave = 0;    // AX28: the grave the healer's way keeps (0: none yet)
    AwarenessRules::DeadStep last;
    std::uint32_t lastMs = 0;  // 0: no step yet
    AwarenessRules::DeadFacts facts;
    AwarenessRules::WalkWatch walk;  // AW33b: the walk under way and its window (WalkStalled)
    // PB15a: the way of the walk's last order and the target it was ordered to (NoteWalkWay; empty: none)
    std::vector<AwarenessRules::WayPoint> way;
    float wayX = 0.0f;
    float wayY = 0.0f;
    bool healerSearched = false;    // a search ran within GRAVE_SEARCH_YARDS of the grave's point
    std::int8_t healerFound = -1;   // what the last search at the grave found: -1 none yet, 0 no healer, 1 a healer
    std::uint32_t groundGrave = 0;  // AW38a: the grave whose ground graveGround holds (0: none judged yet)
    AwarenessRules::Ground graveGround = AwarenessRules::Ground::Quiet;
    bool boundGraveChosen = false;  // AW38a: the bound's grave was chosen (boundGrave; 0: the game's)
    std::uint32_t boundGrave = 0;
    // AW50a: the walk-start rows (the last start's step and target; the yards of the starts since the first Wait step)
    // and this tick's refused walk (its gate, read by the row the refusal leads to)
    AwarenessRules::DeadStep walkStep;
    bool walkStarted = false;
    float walkX = 0.0f;
    float walkY = 0.0f;
    bool waited = false;
    float walked = 0.0f;
    AwarenessRules::WalkGate gate = AwarenessRules::WalkGate::None;
    // AW50: the death's last refused walk (the revive row's gate) and how its search ended (the PathGenerator type, 0
    // when the refusal searched nothing), the kept waiting point and when
    // it was chosen (AwarenessRules::KeepPoint), the bound's steps taken where no way was left (boundTaken), the look
    // around of line 8 made (AwarenessRules::LooksAround)
    AwarenessRules::WalkGate lastGate = AwarenessRules::WalkGate::None;
    std::uint32_t gatePathType = 0;
    AwarenessRules::SafePoint point;
    std::uint32_t pointMs = 0;
    bool boundTaken = false;
    bool lookedAround = false;
    // AX25: the place the ghost's search tests its candidates from (AwarenessRules::LooksAnew)
    bool lookPlaceKept = false;
    AwarenessRules::WayPoint lookPlace;
};

// AW50a: a walk-start row is due (AwarenessRules::WalkStartDue) and the death's walked yards with it
struct WalkStart
{
    bool due = false;
    float walked = 0.0f;
};

// AW38b: a leaving under way (INTERFACE.md §3.6): begun by a Leave of a bot that is not sick, or because of a player
// (BeginPlayerLeaving), ended by its Done and by a death. The walk's place is searched once per walk (FindLeavePlace);
// the counts are the step's (LeaveStepFacts)
struct Leaving
{
    bool active = false;
    AwarenessRules::LeaveCause cause = AwarenessRules::LeaveCause::Ground;
    // World PvP WP61: it rose near a player it keeps away from; it walks first and recovers after (RecoverFactsOf)
    bool fromRise = false;
    // When and where from: the rise, or the moment and the place the bot gave up
    std::uint32_t startMs = 0;
    std::uint32_t originMap = 0;
    float originX = 0.0f;
    float originY = 0.0f;
    bool searched = false;
    bool placeFound = false;
    std::uint32_t placeMap = 0;
    float placeX = 0.0f;
    float placeY = 0.0f;
    float placeZ = 0.0f;
    bool walkBegun = false;
    // World PvP WP68: the place of the walk before this one, when the bot is under way because of a player and was not
    // clear at its end, and the walks that failed
    bool walkedBefore = false;
    float beforeX = 0.0f;
    float beforeY = 0.0f;
    std::uint32_t walksFailed = 0;
    std::uint32_t hearthTries = 0;
    std::uint32_t waitStartMs = 0;
    AwarenessRules::LeaveAct lastAct = AwarenessRules::LeaveAct::Yield;
};

// The bot's picture and its age; PlayerbotAI::awareness, created on the first Look or the record's first note of the
// bot (NoteAttack, OnFightOpen, OnRise, OnDeath)
struct Store
{
    AwarenessRules::Picture picture;
    bool built = false;
    std::uint32_t fillUs = 0;       // the last fill's duration
    std::uint16_t deadSkipped = 0;  // dead units within the range at the last fill, not in the picture
    // AW5, the record. The bot's own attack call (NoteAttack): its target, read and cleared at the fight's edges
    std::uint64_t notedTarget = 0;
    AwarenessRules::Caller notedCaller = AwarenessRules::Caller::Other;
    // The enemies of the bot's last fight with a FightEnemy row, kept until the next fight opens (a death reads them)
    std::array<std::uint64_t, FIGHT_ENEMIES_KEPT> fightEnemies{};
    std::uint8_t fightEnemyCount = 0;
    std::uint32_t fightStartMs = 0;
    std::uint32_t fightCloseMs = 0;  // the fight's close (OnDeath reads the set only for a while after it)
    // The bot's last rise (OnRise): when and where; AW9: the deaths in a row beside it (INTERFACE.md §3.5) and the
    // last death edge's stamp (OnDeath, wall seconds; 0 after the rise), the death a return belongs to
    bool rose = false;
    std::uint32_t roseMs = 0;
    std::uint32_t roseMap = 0;
    float roseX = 0.0f;
    float roseY = 0.0f;
    std::uint32_t row = 0;
    std::uint32_t died = 0;
    // AW55: the last death's place outside a battleground (OnDeath), kept over the rise: the row's anchor and the
    // careful stretch's (CareStretch). Reset by a new login only, never saved (AW.1: no memory of places)
    bool deathPlaced = false;
    std::uint32_t deathMap = 0;
    float deathX = 0.0f;
    float deathY = 0.0f;
    // AW7: created by the first FindSafePoint
    std::unique_ptr<WalkCache> walks;
    // AW8: the return from death under way
    DeadMemo dead;
    // AW37b: the last route the trigger `way danger` judged (DangerRules::WayDue)
    DangerRules::JudgedPair judged;
    // AW38b: a rise not judged by the leaving yet (LeaveDue): set by the rise, ended by the judgement and by a death
    bool leaveDue = false;
    Leaving leaving;
    // The trip id of a leaving's walk a death cut: ended at the next rise's judgement (0: none)
    std::uint32_t droppedWalk = 0;
    // AS33 (AS32 fault 4): the trip id of a leaving's walk that ended `done` while the walk goes on (ASL1): a death on
    // it still drops it (AwarenessRules::TripDeathDrops); ended by the next death (0: none)
    std::uint32_t leaveTrip = 0;
    // AW33b: the self-rise rule's last ask (one per tick), the first ask of a body whose death has no edge's stamp,
    // and the self-resurrection it ordered (the Rise row's `self`); all ended by the rise and by the next death
    std::uint32_t selfRiseAskMs = 0;
    std::uint32_t selfRiseStartMs = 0;
    std::uint32_t selfRiseOrderedMs = 0;
    AwarenessRules::SelfRiseFacts selfRiseFacts;
    AwarenessRules::SelfRiseAct selfRiseAct = AwarenessRules::SelfRiseAct::Wait;
    // AW54 (§3.9): the learned worth's sums, from the prior at each login (AW.40: a new store, no table)
    AwarenessRules::Worth worth;
    // AT61 (§3.13 rule 2): the fights won against one creature and their seconds, from the login on
    AwarenessRules::FightTime fightTime;
    // The open fight as the worth reads it (OnFightOpen to OnFightClose): the enemies as each entered, priced at the
    // close (AT4a; the same index as fightEnemies), whether all were creatures, whether anyone stood beside the bot,
    // its health at the start and the lowest an update saw
    bool fightOpen = false;
    std::array<AwarenessRules::PricedUnit, FIGHT_ENEMIES_KEPT> fightPriced{};
    bool fightCreaturesOnly = true;
    float fightRaise = 1.0f;  // AX23: the last entered enemy's healthRaise (FightLesson::raise)
    bool fightBeside = false;
    // AU51b (§3.9): the units that fought beside the bot (FightInputOf's members with `fights`), each at its worth and
    // health as it first fought, the first fightMemberCount, and their guids; what the lesson credits (LessonShare)
    std::array<AwarenessRules::FightMember, AwarenessRules::FIGHT_MEMBERS_MAX> fightMembers{};
    std::array<std::uint64_t, AwarenessRules::FIGHT_MEMBERS_MAX> fightMemberGuids{};
    std::uint8_t fightMemberCount = 0;
    std::uint8_t fightMembersStood = 0;  // AX2: who of them stood at the last tick (MemberFell)
    // AS.59: the side's health (the bot and the fight's pet) at the start and its lowest; the fight's pet, fixed at the
    // open (0: none), and its share of the side's maximum health then; the bot's own start and lowest, for the row
    float fightStartPct = 100.0f;
    float fightLowestPct = 100.0f;
    std::uint64_t fightPetGuid = 0;
    float fightPetShare = 0.0f;
    float fightOwnStartPct = 100.0f;
    float fightOwnLowestPct = 100.0f;
    // AU23b, AX15: the condition factor at the open; the durability a death takes must not reach the fight's lesson
    double fightGear = 1.0;
    // AW57 (§3.10 part 1): the fight judgement's last answer (stay at the open, before the first), the bot's health it
    // was judged at, and the combat references counted at the last tick (a join past the kept enemies raises it)
    AwarenessRules::FightAnswer fightAnswer;
    AwarenessRules::FinishWait finishWait;  // AT5a: the fight's finishing wait, the bound's clock
    float fightJudgedPct = 100.0f;
    std::uint32_t fightRefs = 0;
    // AW17 (§3.10 parts 4, 5): the flight under way (its take to its end; the step runs while it holds, on the bot's
    // map thread), its clock, the two moments for AW58 (cleared at the end), the pets and guardians it holds passive,
    // and what the end row reads: the map, the yards walked from the last place, the health at the take and the lowest
    // since
    bool fleeing = false;
    // AX2: the places of this fight's takes (a fight that opens during a flight has that flight's) and the end it
    // remembers (KeptEnd; On: none ended yet); FlightClosed reads both
    std::vector<AwarenessRules::TakePlace> fightTakes;
    AwarenessRules::FlightOutcome fightFlightEnd = AwarenessRules::FlightOutcome::On;
    // AU3c, AX2: the fight's last flight, what its lesson reads (reset at an open that is not a flight's)
    AwarenessRules::LastFlight lastFlight;
    AwarenessRules::FlightClock flight;
    AwarenessRules::FleeMoments moments;
    std::vector<EncounterHelpers::SavedMinionStance> stances;
    std::uint32_t fleeMapId = 0;
    float fleeLastX = 0.0f;
    float fleeLastY = 0.0f;
    float fleeWalked = 0.0f;
    std::uint32_t fleeStartHealth = 0;
    std::uint32_t fleeLowestHealth = 0;
    // AW18 (AW.52): the take's place (on fleeMapId), the careful stretch's place after a flight the bot survives (AS13)
    float takeX = 0.0f;
    float takeY = 0.0f;
    // LT1b: the way the bot came (KeepTrail); AS11b: the flight's direction
    AwarenessRules::Trail trail;
    // AS11b (INTERFACE.md §19.2): the flight on the steering layer: its chasers (read again at each step), the trail as
    // kept at the take and the step on it, the target to give back at `ground`, the last renewal of the entries, and
    // the watch of AS.26 (steps the layer was pressed; of them, steps the bot still gained on the nearest home)
    AwarenessRules::FlightChasers flightChasers;
    AwarenessRules::Trail flightTrail;
    std::uint8_t flightTrailStep = 0;
    AwarenessRules::FlightLook flightLook;  // awareness-8 BA1b: its last look round (LookRound), reset at the take
    // AV6b (awareness-supervised INTERFACE.md §4): the creature the bot ran past when this fight opened, until the
    // flight's next tick takes the run past or refuses it (0: none), and the route ahead then. In that flight
    // (flightPassing) flightTrail is that route, walked from the take's place on
    std::uint64_t passCreature = 0;
    AwarenessRules::Trail passAhead;
    bool flightPassing = false;
    std::optional<AwarenessRules::Spot> flightWater;  // WM13: the water the flight takes to (WaterOfFlight)
    std::uint64_t flightTarget = 0;
    std::uint32_t flightSetMs = 0;
    // AS27b: the flight's last step (OnFlightTick runs on its own clock at the bot's update)
    std::uint32_t flightTickMs = 0;
    // AS29 (AS.42): the last step at which a creature fought the bot, and the chasers the entries were last written
    // from, so the quiet second before a reset keeps them
    std::uint32_t flightFoughtMs = 0;
    AwarenessRules::FlightChasers flightEntryChasers;
    float flightHomeYards = 0.0f;
    std::uint32_t flightPressed = 0;
    std::uint32_t flightPressedAway = 0;
    // AS12b (AS.27, AS.28): the flight's ready tools, read at the take, after each cast of the bot (its last spell's id
    // and second) and on a change of the chasers, never per tick; the forecast at each step reads this list
    AwarenessRules::FlightTools flightTools;
    // AS31: the bot's own casts since the take, by spell (OnSpellCast); the end writes them
    AwarenessRules::FlightCasts flightCasts;
    std::uint32_t flightCastId = 0;
    std::int64_t flightCastTime = 0;
    // AS13 (AS.29): the layer found no ground at the flight's last step (the stretch does not open after it); the
    // careful stretch a survived flight opened and the one danger raised in it (AwarenessRules::AfterFlight)
    bool flightNoGround = false;
    // AS27b (AS.41, F1 settled 2, 3): the fresh creatures the flight's decided steps entered (pulls, each once, with
    // its head start; the forecast counts those AwarenessRules::PullsLive keeps), how many (at most the list), the
    // nearest the bot came to one's centre (below 0: none), and what the ticks watch (turns, the slow)
    AwarenessRules::FlightChasers flightPulls;
    std::uint32_t flightPulled = 0;
    float flightNearest = -1.0f;
    AwarenessRules::FlightWatch flightWatch;
    // AS29b (AS.46, S3): the flight's cause was the engine rule's leave (it never turns), when it last asked the turn,
    // the turn's last answer (AZ12: the leave's judgement, for its end row) and the fight as last judged outside a
    // flight
    bool flightUnfightable = false;
    std::uint32_t flightTurnAskMs = 0;
    AwarenessRules::TurnAnswer flightTurn;
    AwarenessRules::FightStand fightStand;
    AwarenessRules::FlightStretch stretch;
    // AS15 (AS.30, AS.58): the one recovery after a survived flight end or a rise (begun, or due at the combat flag's
    // fall), stepped at the bot's update (OnFlightTick)
    AwarenessRules::Recovery recovery;
    // AU.26: the walk clocks' and the quest order's one fact, a recovery or a rest to full (NoteRest)
    TravelProgress::RestClock rest;
    bool restingToFull = false;
    bool recoverArm = false;  // a rise's recovery: the layer's watch arms at the next update (RecoveryTick)
    // AS13 (AS.37): the last order's danger event, one per order (AwarenessRules::RaiseForOrder)
    AwarenessRules::OrderDanger orderDanger;
    // The pick's wait (and the quest executor's hold, AW54d): its clock on the map it began on, its point while the
    // last answer was `wait`, whether this wait's `wait` and `crowded` rows were written, the executor's look (its
    // ms stamp) HoldOff last answered, and who answered last (AwarenessRules::RowAfter: GRIND_WAIT, else the order's
    // HoldOwner; the grind walks only to its own point, GrindWalks)
    AwarenessRules::WaitClock waitClock;
    std::uint32_t waitMapId = 0;
    std::uint32_t waitInstanceId = 0;
    bool waiting = false;
    float waitX = 0.0f;
    float waitY = 0.0f;
    float waitZ = 0.0f;
    bool waitRowed = false;
    bool crowdedRowed = false;
    std::uint32_t holdLook = 0;
    std::uint32_t waitOwner = AwarenessRules::GRIND_WAIT;
    // The last taken pick's target and the joiners `target` named for it; the fight that opens on that target marks
    // them in its FightEnemy rows
    std::uint64_t namedTarget = 0;
    std::array<std::uint64_t, NAMED_KEPT> namedJoiners{};
    std::uint8_t namedCount = 0;
    bool fightNamed = false;
    // AX7d1: the hold the last answer named (HoldFirstRules::Answered), the promise the bot's attack made of it, and
    // the state its last row names
    HoldFirstRules::Promise answeredHold;
    HoldFirstRules::Promise promise;
    HoldFirstRules::State promiseState = HoldFirstRules::State::Pending;
    bool promiseWritten = false;
    // AY7: the creature of the pull whose fight the pet stays out of until it has come out (0: none), whether its
    // fight has begun, and since when the pet has waited (0: not yet)
    std::uint64_t pullPetTarget = 0;
    bool pullPetFights = false;
    std::uint32_t pullPetSinceMs = 0;
};
}  // namespace Awareness

#endif
