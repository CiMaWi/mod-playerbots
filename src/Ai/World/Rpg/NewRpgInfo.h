/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_NEWRPGINFO_H
#define PLAYERBOTS_NEWRPGINFO_H

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

#include "Define.h"
#include "GatherMemoryState.h"
#include "GatherRateTypes.h"
#include "ObjectGuid.h"
#include "ObjectMgr.h"
#include "ObjectiveCrowdState.h"
#include "ObjectiveTypes.h"
#include "PlaceMemoryState.h"
#include "QuestDef.h"
#include "QuestOrderTypes.h"
#include "StatusEndTypes.h"
#include "Strategy.h"
#include "Timer.h"
#include "TravelLegTypes.h"
#include "TravelLifecycleTypes.h"
#include "TravelMgr.h"
#include "TravelProgressState.h"

using NewRpgStatusTransitionProb = std::vector<std::vector<int>>;

class Player;
struct HeldTrip;  // HeldTrip.h, not included here: the trip lives in BotTravel (WT64f)

namespace AssemblyRules
{
struct WantOrder;  // AssemblyDesk.h, not included here: an asker's elite want held until its walk ends (WS20b2)
}  // namespace AssemblyRules

namespace UpkeepNeeds
{
struct VisitNeeds;  // UpkeepNeedRules.h, not included here (CS16)
struct TripFunds;   // UpkeepNeedRules.h, not included here
}  // namespace UpkeepNeeds

struct NewRpgInfo
{
    NewRpgInfo() : data(Idle{}) {}
    ~NewRpgInfo() = default;

    // RPG_GO_GRIND
    struct GoGrind
    {
        WorldPosition pos{};
    };
    // RPG_GO_CAMP
    struct GoCamp
    {
        WorldPosition pos{};
    };
    // RPG_WANDER_NPC
    struct WanderNpc
    {
        ObjectGuid npcOrGo{};
        uint32 lastReach{0};
    };
    // RPG_WANDER_RANDOM
    struct WanderRandom
    {
        WanderRandom() = default;
    };
    // RPG_DO_QUEST
    struct DoQuest
    {
        Quest const* quest{nullptr};
        uint32 questId{0};
        int32 objectiveIdx{0};
        WorldPosition pos{};
        uint32 lastReachPOI{0};
        float roam{0.0f};      // WT33b: how far the bot roams around pos once there (the area's spread)
        WorldPosition left{};  // WT33b: the place a stay with progress left, which the next pick passes over
        // WT35a: the target the executor holds (resolved each tick) and the places it tried in this run without a
        // target; nothing else is kept, the quest log is the state (QuestExecRules.h)
        ObjectGuid targetGuid{};
        WorldPosition targetPos{};
        ObjectGuid tripCarried{};  // Planner PN48 fix: the held target whose approach waits on a trip (YieldOf)
        // Groups-guilds WS18e (WS.56): the held target is a mate's foe the look took (TakeAssist), off the order
        bool assist{false};
        uint32 lastScan{0};
        uint32 creditTrigger{0};  // planner-4 PW3: the trigger the last credit message went for, and when
        uint32 creditAt{0};
        uint32 lastEngage{0};  // the last engage tick out of a fight
        Planner::ChainUse chainUse{};
        uint32 engagedMs{0};       // the held target's pursuit clock (QuestExec::Pursue)
        bool ticking{false};       // the engage tick before counted
        WorldPosition walkDest{};  // the executor's walk and its watch (QuestExec::WalkStalled)
        // Groups GR26a: the end of the last walk to the group's spot; its trips use no stone (RequestRoute)
        WorldPosition spotWalk{};
        float walkNearest{-1.0f};
        float walkBest{-1.0f};
        bool walkToTarget{false};  // the walk watched is to a held target: its own watch, even on the place's point
        uint32 walkStalledMs{0};
        uint32 lastWalk{0};
        std::array<ObjectGuid, 4> passed{};  // the last passed over (QuestExec::PASSED_TARGETS): a seek skips them
        uint8 passedNext{0};
        // AS13 (AS.38): of them, those to look at again after a flight, and the newest one's time (QuestExec::Relook)
        std::array<ObjectGuid, 4> relook{};
        uint32 relookAt{0};
        uint8 traced{0};  // the once-per-hold or -walk trace rows written (NewRpgQuest.cpp)
        // Questing-2 QS28: the held target's attack calls (the first ATTACK_ROWS write a row) and the first one's
        // time (0: none yet), which bounds the critter exception (SoughtTarget::Engaging)
        uint8 attackCalls{0};
        uint32 attackedAt{0};
        bool targetPull{false};       // the held target is to be pulled out of its group (awareness-supervised AV7c)
        uint32 askMs{0};              // the pick has asked for a pull since (AV8), 0: it does not
        bool ordered{false};          // started by an order (its first tick is traced)
        std::vector<uint16> tried{};  // QuestExec::PlaceKey of the places tried without a target
        uint16 place{0};              // QuestExec::PlaceKey of the place being worked
        uint8 work{0};                // QuestExec::Work done there
        // WT35c: the order clock's run stamp (PlayerbotAI::pursuitClocks; 0 until the first tick) and last tick
        uint32 run{0};
        uint32 pursuitTick{0};
        // WT35e: when the held object was used or handed to the loot path (0: not yet), and whether this run passed
        // over a container it could not open (its places running out end the order as locked)
        uint32 actedAt{0};
        bool lockedSeen{false};
        // Planner-5 PY23: the opening spell cast at the held object until it ends (0: none; NoteOpened turns it into
        // actedAt), and the need's count before the use
        uint32 openSpell{0};
        uint16 openCount{0};
        bool selected{false};   // WT35f: the held talk creature's option was picked (after its hello, actedAt)
        uint8 useTries{0};      // WT35b: the framework's retriable refusals at the held use target, the last ask
        uint32 wearAskedAt{0};  // when the quest's disguise was last put on (QuestRecord::wearItem)
        uint32 useAskedAt{0};   // and whether a timed use at it runs (its row ends it)
        bool usePending{false};
        // A hidden source (QuestExec::Work::Bring): the look or the hold is the act's, not its source's; the last
        // act's time (0: none) and how many of the objective's items the bot held at it
        bool bringing{false};
        uint32 broughtAt{0};
        uint32 broughtHeld{0};
        uint8 lastingPasses{0};  // questing-3 QT48 (LastingEnds): since the last use or closed need, over all needs
        uint8 useStep{0};        // the uses done at the held target (HandUse::step)
        bool useInFight{false};  // the held target is fought down until the use takes it (QuestExec::UseAct::Fight)
        bool useWeak{false};     // that use takes a weak target only
        bool useOthers{false};   // the use had several targets in sight when it took this one (PassOver)
        ObjectGuid useFoe{};     // while the attack is asked: the creature fought before the use at the held target
        uint32 useHoldMs{0};     // how long the last use is held for its credit (QuestExec::HoldMs)
        uint32 useWaitMs{0};     // questing-3 QT9: the cooldown left at a not_ready refusal, waited out from useAskedAt
        // Questing-2 QS29 (QuestExec::AfterUseRefusal): the stand points where the held object's use was refused for
        // sight, the walk to the next one (its start, 0: none) and the objects left for sight in this status
        std::array<std::array<float, 3>, 3> sightRefused{};  // QuestExec::SIGHT_POINTS
        uint8 sightPoints{0};
        uint32 repointAt{0};
        std::array<ObjectGuid, 32> sightLeft{};  // QuestExec::LEFT_TARGETS
        uint8 sightLeftNext{0};
        // Planner PN42: the listed unreached spawns a pick has left, their rows written (a kind bit above the spawn id)
        std::vector<uint64> listedSkipped{};
        // The held object's refused points, which its approach avoids (empty for every other target)
        std::vector<std::array<float, 3>> SightAvoid() const
        {
            std::size_t const count = sightPoints < sightRefused.size() ? sightPoints : sightRefused.size();
            return {sightRefused.begin(), sightRefused.begin() + static_cast<std::ptrdiff_t>(count)};
        }
        uint8 standRefusals{0};  // questing WQ33: a lone quest's refused stand points or walks (QuestFieldExec.h)
        // questing WQ19a: set, the bot is on an order (QuestOrderTypes.h): the executor works each open need of the log
        // it finds at the order's place, and the order's own end ends it (QuestFieldExec.h); questId, objectiveIdx,
        // place and work above hold the need picked last
        std::optional<Planner::QuestOrderRun> order{};
    };
    // RPG_TRAVEL_FLIGHT
    struct TravelFlight
    {
        uint32 flightMasterEntry{0};
        WorldPosition flightMasterPos{};
        std::vector<uint32> path;
        bool inFlight{false};
    };
    // RPG_REST
    struct Rest
    {
        Rest() = default;
    };
    // RPG_OUTDOOR_PVP
    // A visit to an outdoor PvP area (outdoor-pvp-objectives WOP13b, ObjectiveRunRules.h). Times are getMSTime()
    // values, 0: not yet
    struct OutdoorPvP
    {
        static constexpr uint8 NO_POINT = 0xFF;

        Objectives::Area area{Objectives::Area::Count};  // Count: the area of the zone the bot is in
        uint8 point{NO_POINT};                           // the place in the area's points it goes to or holds
        bool single{false};                              // an order for this point alone
        bool quests{false};                              // it takes the area's quests first and works them
        // The asker of the party the bot is there with (WOP22b), 0: alone. The asker's visit is the party's
        uint32 party{0};
        uint32 partyMs{0};  // the last look at the party
        // The giver of a quest the bot came for (WOP15, ObjectiveQuests.h), before the area's own work
        bool gotQuests{false};  // the giver was seen to, or none was due
        WorldPosition giver{};  // invalid until chosen
        uint32 giverEntry{0};
        bool giverIsObject{false};
        uint32 giverMs{0};     // it came to the giver's place
        uint32 stayMs{0};      // the visit's length from its first arrival; 0: its work's
        uint32 wayMs{0};       // the time its way may take; 0: the rules' default
        uint8 tried{0};        // a bit per point done or given up in this visit
        uint8 taken{0};        // points that became the side's while the bot worked there
        uint8 deaths{0};       // since its first arrival
        uint8 lostWays{0};     // ways that failed since the last arrival or result
        uint32 lostMs{0};      // the last of them
        bool inside{false};    // within the point's radius at the last tick
        uint32 setOutMs{0};    // the walk to the point began, or the bot was last inside
        uint32 arrivedMs{0};   // first inside a radius
        uint32 workedMs{0};    // first inside this point's radius
        uint32 progressMs{0};  // the bar last moved the bot's way, or the bot came in
        uint32 tickMs{0};
        uint32 readMs{0};  // the last look at the zone and the bar
        uint32 spotMs{0};  // when it takes its next spot
        uint32 bar{50};
        std::optional<uint8> owner;  // by the last look
        bool locked{false};
        // Carry (WOP17); `point` stays NO_POINT, `setOutMs` is when it began to look for a load or to carry one
        static constexpr uint8 NO_SOURCE = 0xFF;
        ObjectGuid load;                     // the load in sight it goes to
        std::array<ObjectGuid, 4> passed{};  // the last loads it could not reach or take since the last delivery
        uint8 passedNext{0};
        uint8 tries{0};           // clicks on `load` that brought nothing
        uint32 looked{0};         // a bit per source looked at since the last delivery
        uint32 actedMs{0};        // it last clicked a load or handed one in
        uint8 source{NO_SOURCE};  // the source it walks to
        bool carrying{false};     // at the last tick
        // Plant (WOP21); `carrying`, `load`, `passed`, `actedMs` and `tries` serve the standard and its banner too
        uint8 standard{0};     // the StandardStep of the last tick
        uint32 standardMs{0};  // the last look at whether the standard is due
        uint32 settleMs{0};    // since it waits for the board to show what just changed; 0: it does not
        bool standardDue{false};
        bool noStandard{false};  // the scout had none for the bot
        // Town (WOP23, WOP24); `load`, `passed`, `actedMs`, `tries` and `settleMs` serve what it clicks at a roost
        uint8 town{0};         // the TownStep of the last tick
        uint8 site{NO_POINT};  // the roost it goes to
        uint8 sitesTried{0};   // a bit per roost it could not use
        uint32 siteMs{0};      // since it came to this roost
        uint32 guards{0};      // left, at the last tick
        uint32 guardMs{0};     // since a guard last fell, or it came to its first roost
        std::array<std::pair<ObjectGuid, uint32>, 6> bombed{};  // the last guards it threw a bomb at, and when
        uint8 bombedNext{0};
        Objectives::CrowdSeat seat;  // counts the bot among the area's visitors (WOP14)
    };
    // RPG_DO_GATHER
    struct DoGather
    {
        ObjectGuid::LowType nodeSpawnId{0};
        WorldPosition nodePos{};
        std::unordered_set<ObjectGuid::LowType> visited;  // written off for this status
        uint32 lastReach{0};
        uint32 lastPassiveCheck{0};
        // The planned circuit (professions WR13b): spawn ids in walk order, walked `laps` times (a stop taken or
        // found empty waits out its respawn in the bot's gatherMemory); empty: the one nearest live node
        std::vector<ObjectGuid::LowType> circuit;
        uint32 laps{1};
        uint32 lap{0};
        uint32 next{0};  // the stop targeted or due
        // A creature stop: the bot's skin cast went at its kill (NoteHarvestCast). A node stop's take is read from
        // the record of harvest casts instead (Gather::OwnTakeInStatus), whichever came first, cast or target
        bool harvestCast{false};
        // Strength SG8: an earning at full bags told the planner (Strength::AskAtFullBags)
        bool bagsAsked{false};
        // The walk to the target and its watch (GatherRules.h Gather::WalkStalled), reset with the target
        std::array<float, 3> walkAnchor{};
        uint32 walkStalledMs{0};
        uint32 walkTickMs{0};  // the walk's last tick; 0 before its first
        // A creature stop (professions WR20c; nodeSpawnId its key, Gather::StopKey): the kind sought there, the
        // creature attacked (SoughtTarget::Held), when it died to the bot and when its corpse was seen skinnable
        uint32 creatureEntry{0};
        ObjectGuid targetGuid;
        uint32 killedMs{0};
        uint32 skinSeenMs{0};
        // The observed rate's span (professions WPC13b): a planned circuit's start (0: none, not observed), its zone
        // and way then, the stops it took and resolved; the status's end enters it in the tally
        uint32 spanStartMs{0};
        GatherRate::Span span;
        GatherPlaces::Visit visit;  // what a greedy bot's memory of places notes of it (economy EC36b)
    };
    // RPG_DO_FISH: a fishing trip (professions WR16b, NewRpgDoFish.h): the place the order or plan named, the stand
    // probed there and the water it faces, what the pole replaced, the casts so far
    struct DoFish
    {
        WorldPosition shore{};  // the trip's place: a point on a shore or in the water
        WorldPosition stand{};  // where the bot casts from; invalid until probed
        WorldPosition water{};  // the water it faces there
        ObjectGuid pool{};      // the live fishing pool it fishes at; empty at open water
        ObjectGuid weapon{};    // the main-hand item the pole replaced; empty: none
        ObjectGuid offhand{};   // the off-hand item the two-handed pole sent to the bags; empty: none
        uint32 planMs{0};       // the trip's time; 0: Fish::TRIP_MINUTES
        uint32 spell{0};        // the fishing rank it casts; 0 before the first tick
        uint32 castMs{0};       // the cast in flight began; 0: none
        uint32 firstCastMs{0};  // the trip's first cast: its time at the water from here (FishRules.h); 0: none
        uint32 lootMs{0};       // a catch's loot window was first seen open; 0: none
        uint32 casts{0};
        uint32 catches{0};
        uint32 missesInARow{0};
        uint32 refusedCasts{0};       // casts refused at this stand
        uint32 probes{0};             // stand points tried
        uint32 watchMs{0};            // the last tick that watched the cast (a test bot's trace)
        uint32 watchGapMs{0};         // the cast's longest gap between two watching ticks (a test bot's trace)
        float chance{1.0f};           // the bot's catch chance at this water (FishRules.h)
        bool channelSeen{false};      // the cast in flight started its channel
        bool poleOut{false};          // the trip put the pole in hand
        bool standOnMesh{false};      // the stand is where the mesh's path to it ends: the walk goes all the way
        char const* waitAt{nullptr};  // the branch the last tick waited in, for the deadline's trace; a literal
        uint32 tickMs{0};             // the last tick of the trip's action; 0: none
    };
    // RPG_TRAVEL: the holder of a trip to dest (WT64f). The trip itself (legs, route wait, progress) is held in the
    // bot's travel block (BotTravel::Trip, HeldTrip.h), begun with this status by the status core; the route follower
    // (NewRpgTravelAction) steps it
    struct Travel
    {
        WorldPosition dest{};
        std::string place;  // a GM order's place (`playerbots route go`): its first route is logged
        // Planner-7 PX2c: the node of the group's far stop the trip goes to; 0: another trip
        uint32 groupStop{0};
    };
    // RPG_ERRANDS: a trip through stops near the bot (WorldTravel::PlanTrip, ErrandRules.h); at each stop the bot does
    // every errand assigned there: sell, buy (a bag by worth, the shopping list) and repair at its vendor, turn in
    // completed quests, visit a trainer, the banker and the mailbox (BankVisit.h, MailVisit.h)
    struct ErrandTurnIn
    {
        uint32 questId{0};
        uint32 ender{0};  // the creature or object entry that takes it
        bool enderIsObject{false};
    };
    struct ErrandStop
    {
        WorldPosition pos{};
        uint32 vendorEntry{0};          // the vendor of this stop; 0 = none
        uint32 trainerEntry{0};         // the trainer of this stop; 0 = none
        bool trainerRiding{false};      // the trainer teaches riding (WU14), else the class trainer (WU13)
        bool trainerWeapon{false};      // a weapon master (WU15a)
        bool trainerProfession{false};  // a profession trainer (WR4b)
        uint32 mountRank{0};            // the riding rank whose mount the trip planned here; 0 = none
        uint32 tameEntry{0};            // the beast to tame at this stop, its spawn the stop's place (WU21b); 0 = none
        // The tame at the stop (WU21b-2): the beast picked, the casts made, a cast whose channel's end is still to be
        // read, when the bot arrived or its last channel ended (the rest before a new try), the last cast and the
        // last AI update that saw its channel run (the channel's length in the channel_broken row)
        ObjectGuid tameBeast;
        uint8 tameTries{0};
        bool tameCast{false};
        uint32 tameSinceMs{0};
        uint32 tameCastMs{0};
        uint32 tameSeenMs{0};
        uint32 tamePickMs{0};  // the reach bound's start past the rest, kept by a new pick (TameReachStartMs)
        // The site and the respawn (WU.23): the threats fought at the cast (TAME_MAX_CLEARS), a fight to clear one
        // whose end starts the rest and reach bounds again; the first wait for a respawn, the wait's end after it
        uint8 tameClears{0};
        bool tameClearing{false};
        uint32 tameWaitFirstMs{0};
        uint32 tameWaitUntilMs{0};
        // The stable at this stop (WU21c): the stable master's entry, the wanted beast and its spawn for the tame stop
        // the visit puts after this one, the wait for the pet to come back after a dismount; tameStabled on that
        // tame stop: the old pet's entry (its PetTamed src stabled; only wanted families are tamed there)
        uint32 stableEntry{0};
        uint32 stableBeast{0};
        WorldPosition stableBeastAt{};
        uint32 stableSinceMs{0};
        uint32 tameStabled{0};
        // The guild master at this stop (guilds WGU1c): what the bot asked the guild book to do there, and when
        uint32 guildMasterEntry{0};
        uint8 masterTask{0};  // GuildRules::MasterTask; 0 = not asked yet
        uint32 masterAskedMs{0};
        std::vector<ErrandTurnIn> turnIns;
        // The bank and mail errands of the stop (WB8b), each cleared when its visit starts: a banker visit before
        // the vendor part when it withdraws (it deposits in the same visit), after it when it only deposits; the
        // mailbox last, once the sale has made room
        bool bankBefore{false};
        bool guildBank{false};  // the guild's bank, before the vendor part (guilds WGU2b)
        bool bankAfter{false};
        bool mail{false};
        // The craft errand (professions WR14): the skill path's queued crafts done here, before the deposit; the
        // queue's crafts looked at so far (one craft visit each, a bounded number per stop)
        bool craft{false};
        uint8 craftsTried{0};
        // Class combat 2 KD4b: the stop is a runeforge, where a death knight puts the runes its weapons lack on; the
        // casts started there
        bool rune{false};
        uint8 runesTried{0};
        // The auction errand (auction house WA3b): an auctioneer visit lists the bag stock, before the deposit
        bool auction{false};
    };
    // RPG_DO_JOIN: the bot's party meets (groups and guilds WS12d, NewRpgDoJoin.h): its asker, and the game time the
    // way and the wait end unless the purpose ends them first
    struct DoJoin
    {
        uint32 asker{0};                    // the asker's guid counter
        uint32 deadline{0};                 // game time (s): the purpose's deadline and a grace
        bool joined{false};                 // the bot has its seat; false only for an asker whose purpose has not begun
        std::optional<WorldPosition> city;  // the asker's step city (WS12e): the capital it walks to
        // WS3b, an asker's own elite request: the game time until which its want, queued to the world thread, may
        // still be on its way (its purpose not yet assembling); 0: none pending. Set when the want is queued, on the
        // walk's arrival
        uint32 asking{0};
        // WS20b2 (WS.80), an asker's own elite request: the offer's place (its target's node) the bot walks to first,
        // and the want it queues on arrival with the place it then stands at as the meeting place; empty: no walk
        std::optional<WorldPosition> walk;
        std::shared_ptr<AssemblyRules::WantOrder const> want;
        uint32 finderAt{0};  // the game time from which the finder's teleport is asked again (groups-3 GC12)
        // Guilds WGU3b: the bot goes to its guild's meeting and waits there; no asker and no offer stand behind it.
        // Its place and times are read from the guild book's view
        struct GuildMeet
        {
            uint32 guild{0};
            uint32 start{0};
            bool arrived{false};
        };
        std::optional<GuildMeet> meet;
    };
    struct Errands
    {
        std::vector<ErrandStop> stops;
        uint8 stop{0};           // the stop the bot walks to or works at
        bool arrived{false};     // the bot reached the current stop
        bool vendorDone{false};  // the current stop's vendor part is done (or its vendor is gone)
        uint8 awayTraced{0};     // the walk's answer last traced at the current stop (NR1 group D): 0 none, 1 + answer
        ObjectGuid vendor;       // the current stop's vendor, found near its spawn on arrival
        bool visited{false};     // an errand was done at some stop
        bool opened{false};      // a stop paid the usual trip's minutes: a visited trip's minutes are measured (NQ8)
        bool keptLogged{false};  // NQ23: what the sale keeps though marked for sale is logged, once a trip
        uint32 vendorEntry{0};   // the trip's first vendor (the world log, the Inventory rows)
        uint32 moneyAtStart{0};
        std::shared_ptr<UpkeepNeeds::VisitNeeds const> needs;  // the trip's needs (WU27): ErrandNeeds
        // What the trip's plan gave each need (PN32): set at the start, less what each stop pays, gone with the trip
        std::shared_ptr<UpkeepNeeds::TripFunds> funds;
        uint32 tripMs{0};  // the time the ended trips this status held ran (StatusEnd::NoTripMs: its deadline's clock)
    };
    struct Idle
    {
    };

    uint32 startT{0};  // start timestamp of the current status
    // The current status came from the weighted pick (RpgStatus::Start's word "pick")
    bool picked{false};
    // How the last work or trip ended (StatusEnd::SetsOut); a rest after it keeps it, awareness's leaving above all
    StatusEnd::Outcome lastEnd{StatusEnd::Outcome::Interrupted};
    // The spawn points the bot took or found empty lately (professions WR13d): it outlives the gather status, so the
    // next circuit's plan and lap skip them until their respawn (GatherMemoryState.h)
    Gather::Memory gatherMemory;
    // A gather status given up for danger: its zone plans no circuit for the planner's block time (WPC27c)
    Gather::DangerStall gatherStall;

    using RpgData = std::variant<Idle, GoGrind, GoCamp, WanderNpc, WanderRandom, DoQuest, Rest, TravelFlight,
                                 OutdoorPvP, DoGather, Travel, Errands, DoFish, DoJoin>;
    RpgData data;

    NewRpgStatus GetStatus();
    static NewRpgStatus StatusFromString(std::string const& name);
    bool HasStatusPersisted(uint32 maxDuration) { return GetMSTimeDiffToNow(startT) > maxDuration; }
    bool CanChangeTo(NewRpgStatus status);
    // The status for `rpg status`; a travel status shows its held trip (BotTravel::Trip)
    std::string ToString(HeldTrip const* trip = nullptr);

private:
    friend struct RpgStatusCore;  // the status core (NewRpgStatusEnd.cpp): a status ends and starts only there
    void ReplaceStatus(RpgData replacement) { data = std::move(replacement); }
};

#endif
