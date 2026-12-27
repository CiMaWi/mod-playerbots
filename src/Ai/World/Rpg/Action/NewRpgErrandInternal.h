/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_NEWRPGERRANDINTERNAL_H
#define PLAYERBOTS_NEWRPGERRANDINTERNAL_H

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "Define.h"
#include "NewRpgInfo.h"

class Creature;
class Player;
class PlayerbotAI;
struct PerformanceData;

namespace BankMail
{
struct CraftOrder;
}  // namespace BankMail

namespace WorldTravel
{
struct ErrandPlace;
struct ErrandSnapshot;
struct ServiceStop;
struct TripPlan;
struct TripStop;
}  // namespace WorldTravel

namespace Planner
{
class PlannerIndexes;
class UpkeepIndex;
struct Service;
}  // namespace Planner

namespace UpkeepNeeds
{
struct Need;
struct NeedList;
}  // namespace UpkeepNeeds

// The errand, trainer and stable helpers of the RPG action layer (split from NewRpgInternal.h, CS13). Private to
// src/Ai/World/Rpg/: a file that calls one has `using namespace NewRpgInternal;`
namespace NewRpgInternal
{
// What the errand entry is asked (planning 3.19): the trigger's start (order false) or an order of the planner or the
// bridge. An order is never refused by worth (3.19 (7)): its vendor, when it names one, is on the trip (OrderedStop)
struct ErrandOrder
{
    bool order{false};             // skips the worth rules
    uint32 vendor{0};              // the vendor the trip is built around (creature entry); 0 = none
    uint32 item{0};                // for a bag: the item at that vendor
    uint32 trainer{0};             // NQ25: the class trainer the planner chose (creature entry): the trip's first stop
    WorldPosition trainerPlace{};  // its spawn, on any map
    uint32 forge{0};               // KD4b: the runeforge the planner chose (object entry): a stop of the trip
    WorldPosition forgePlace{};    // its spawn, on any map
    char const* reason{nullptr};   // why the planner orders it: the errand row's reason when nothing on the trip is due
    char const* word{"errand"};    // the start's Status row word (a running status ends as interrupted)
    bool strengthGear{false};      // strength SG7: the buy trip, one stop at the nearest auctioneer of the bot's side
};
// NQ5: why an errand or bind order cannot start this second (visit, combat, dead, sick: not handed over by recover,
// indexes: not built yet), null when it may be tried. The planner asks it first, and a start it names is no failure
char const* ErrandBlocked(PlayerbotAI* botAI);
// The errand entry, on the bot's map thread over the immutable indexes: builds the trip's stops and the needs list
// once and starts the trip. False when it cannot be done (a test's hold, no stop in reach; for an order also
// ErrandBlocked, a group, an instance) and, for the trigger's start only, by its worth rules
bool StartErrand(PlayerbotAI* botAI, ErrandOrder const& order);
// NR3 (NR.4): the planner's sick_hearth errand (GoalModel AddSickHearthErrand), on the bot's map thread: a sick bot
// handed over by recover with no errand in reach casts its hearthstone, in a rest the planner ends at the bind; its
// errand at the inn is the next plan's. False when the stone cannot be cast (not ready, a fight, the air, a group, an
// instance) or the bot is not handed over. `bound` (planner-4 PW1): the bound_hearth errand of a bot at the no-option
// bound, which needs no sickness and passes the group gate
bool StartSickHearth(PlayerbotAI* botAI, char const* word, bool bound = false);
// What the bind entry is asked (planning 3.19 (3.3)): an order of the planner (its innkeeper named) or the bridge
// (none named: the entry picks)
struct BindOrder
{
    uint32 innkeeper{0};      // the inn the planner chose (the innkeeper's creature entry); 0 = the entry's pick
    char const* word{"inn"};  // the start's Status row word (a running status ends as interrupted)
    // NQ1: the planner's home ratings of its inn and of the present home (Goals::AddHearth), for the inn row
    uint16 innRating{0};
    uint16 homeRating{0};
};
// The bind entry, on the bot's map thread over the immutable indexes: a trip to the inn's bind spot, bound on arrival
// (the trip's arrive arm). False when it cannot be done (ErrandBlocked, a group, an instance) or no inn fits within
// the inn walk
bool StartBind(PlayerbotAI* botAI, BindOrder const& order);
// The bind on arrival (NewRpgErrandVisit.cpp; the trip's arrive arm): an innkeeper in reach casts the bind on the bot.
// True when the bind point now lies at the bot (WorldTravel::BindTook); else `why` says what failed, and a cast that
// did not take is logged with its result, the bind before and after and the innkeeper (WT63d-b); one out of the
// innkeeper's sight names him in `outOfSight`, whom the bot then walks up to (WT63e-b)
bool BindAtInn(PlayerbotAI* botAI, char const*& why, ObjectGuid& outOfSight);
// The order's anchor (NewRpgErrandVisit.cpp): the stop of its trainer, of its runeforge, or of its vendor at the spawn
// nearest the bot on its map; none for an unordered trip or a spawn that is refused (NQ20)
std::optional<NewRpgInfo::ErrandStop> OrderedSpot(PlayerbotAI* botAI, Planner::PlannerIndexes const& indexes,
                                                  ErrandOrder const& order);
// Makes the order's stop the trip's first behind the `lead` hand-in stops (PN5): the trip's own stop of that entry,
// else `spot`. True when it is that stop (the trainer), or was added (the vendor)
bool OrderedStop(ErrandOrder const& order, std::optional<NewRpgInfo::ErrandStop> const& spot, std::size_t lead,
                 std::vector<NewRpgInfo::ErrandStop>& stops);
// Class combat 2 KD4b (NewRpgErrandVisit.cpp): the runeforge's stop for a bot whose weapons lack a rune
// (RuneRules::PlaceForge): the order's forge, else one beside a stop of the trip. An ordered forge takes the class
// trainer beside it along when `training` buys there (null: none). True when the trip has it
bool PlaceForgeStop(PlayerbotAI* botAI, Planner::PlannerIndexes const& indexes, Planner::UpkeepIndex const* index,
                    UpkeepNeeds::Need const* training, std::optional<NewRpgInfo::ErrandStop> const& ordered,
                    std::size_t lead, std::vector<NewRpgInfo::ErrandStop>& stops);
// The bag vendor nearest the bot on its map that trades with it, is not refused and sells the bag (the index, the
// vendor lists in memory); 0 = none
uint32 BagVendorOf(PlayerbotAI* botAI, Planner::PlannerIndexes const& indexes, uint32 item);
// NQ20: the record of failed attempts refuses the spawn's place (in memory; the bot's map thread)
bool SpawnRefused(PlayerbotAI* botAI, Planner::Service const& spawn);
// The general slots a vendor visit's sale would free (SellAction::ReadSale, which the destroy rule reads too); gear
// kept for a later level is not among them. The errand start's count and the planner's live Situation (WT63c)
uint32 SellableSlots(PlayerbotAI* botAI);
// Errands and trainers: the errand trip's helpers, called by the errand start, the errand visit and the trainer visits
bool BuysAtVendors(PlayerbotAI* botAI);
// The errand trip's needs (WU27, the visit list): the trip's kept list while the state is the one it was computed on,
// else one computed now (counted, kept with the trip); map thread only
std::shared_ptr<UpkeepNeeds::VisitNeeds const> ErrandNeeds(PlayerbotAI* botAI,
                                                           std::shared_ptr<Planner::UpkeepIndex const> const& index);
// What a stop paid for a need leaves the trip's plan (PN32): later stops spend only what is left of the need's share
void SpendFunded(PlayerbotAI* botAI, UpkeepNeeds::Need const& need, uint64 paid);
WorldTravel::ErrandPlace ErrandPlaceOf(Planner::Service const& spawn);
// The trainer part of an errand stop (trainerEntry and its kind) from the trip stop's errands; false = none
bool TrainerPart(WorldTravel::TripStop const& tripStop, NewRpgInfo::ErrandStop& stop);

// Trainers, called by the errand start (the trip's stops) and the errand visit (the trainer visits)
void TrainAtTrainer(PlayerbotAI* botAI, Creature* creature);
void RideAtTrainer(PlayerbotAI* botAI, Creature* creature);
void LearnAtWeaponMaster(PlayerbotAI* botAI, Creature* creature);
std::vector<Planner::Service const*> TrainerSpawns(Player* bot, Planner::PlannerIndexes const& indexes,
                                                   Planner::UpkeepIndex const& index, uint32 key, float reachYards);
void AddTrainerStops(std::vector<Planner::Service const*> const& spawns, uint32 service,
                     std::vector<WorldTravel::ServiceStop>& stops);

// Professions (NewRpgProfessions.cpp, WR4b): the trip's profession need and its teachers, called by the errand start;
// the profession trainer visit, called by the errand visit
UpkeepNeeds::Need const* ProfessionErrand(UpkeepNeeds::NeedList const& needs, bool buysAtVendors);
void AddProfessionTeachers(Player* bot, Planner::PlannerIndexes const& indexes, Planner::UpkeepIndex const& index,
                           uint32 spellId, float reachYards, std::vector<WorldTravel::ServiceStop>& stops);
void LearnAtProfessionTrainer(PlayerbotAI* botAI, Creature* creature);
// The craft errand (WR14): the skill path's queued craft for the trip and the stations of its focus within reach
void AddCraft(PlayerbotAI* botAI, Player* bot, Planner::PlannerIndexes const& indexes, float reachYards,
              WorldTravel::ErrandSnapshot& snapshot);
// EC18: the queued craft's product finds room in the bags (WorldTravel::CraftFindsRoom): the free slots first, the
// trip's sale (a bag scan) only when they do not suffice
bool QueuedCraftFindsRoom(PlayerbotAI* botAI, BankMail::CraftOrder const& order);
// Economy EC15b: the lagging line of the skill path's chosen stretch and its next craft, with what the bags, the bank,
// the mail, the house within the buy line's ceiling and the nearest supply vendors give for it (CraftLine, the town
// run's inputs); the supply vendors and, for a station craft, the stations within reach join the stops. Before
// AddBankMail and AddCraft. Economy ED5a: the line is a part's of the next craft where the bot makes it itself and
// nothing gives a cast of the next craft (RunCraftOf)
void AddCraftLine(PlayerbotAI* botAI, Player* bot, Planner::PlannerIndexes const& indexes, float reachYards,
                  WorldTravel::ErrandSnapshot& snapshot);
// Logic cost LH25: the PerfMonitor row of a part of the town run while the planner's submit reads it; null for the
// errand start's own read, which runs the same code, and while the monitor is off
PerformanceData* SubmitRow(PlayerbotAI* botAI, char const* name);
// Economy EC42 (EC.12): the town run's part of the trip planner's view as the errand start builds it (AddCraftLine,
// then the bank and mail part with the run's town), for the planner's errand option at a plan's fill (map thread).
// The caller sets the rates and the slots. False, and nothing else added, while no line lags
bool TownRunSnapshot(PlayerbotAI* botAI, Player* bot, Planner::PlannerIndexes const& indexes, float reachYards,
                     WorldTravel::ErrandSnapshot& snapshot);
// The town run the trip planned (BankMail::TownRun), or none; its row once per change of word or recipe
void NoteTownRun(PlayerbotAI* botAI, Player* bot, WorldTravel::ErrandSnapshot const& snapshot,
                 WorldTravel::TripPlan const& plan);
// At a vendor of the trip: the town run's reagents this vendor sells that the bags, the bank and the mail lack
void BuyCraftSupply(PlayerbotAI* botAI, Player* bot, Creature* vendor);

// Stable, called by the errand visit: the tame and the stable parts of an errand stop
enum class TameStep : uint8
{
    Busy,      // a cast or its channel runs: the stop holds
    Rest,      // the bot rests before a new try: other actions (food) may run
    Approach,  // the picked beast is out of reach or sight: walk to it
    Done       // tamed or given up: the stop's tame is over
};

TameStep TameAtBeast(PlayerbotAI* botAI, NewRpgInfo::ErrandStop& stop);

enum class StableStep : uint8
{
    Wait,
    Stored,
    Skipped
};

StableStep StableAtMaster(PlayerbotAI* botAI, Creature* master, NewRpgInfo::ErrandStop& stop, uint32& stored);

// The guild master (NewRpgGuildMaster.cpp, guilds WGU1c). The copper the bot's needs keep: every map thread caller's
// reserve for a guild's prices; nothing is spendable while the needs are unknown
uint64 CopperKept(PlayerbotAI* botAI);
// Map thread: whether the bot has something to do at a guild master that it can pay above `kept`, as the errand rules
// take it (ErrandSnapshot::MasterTask)
uint8 PayableMasterTask(Player* bot, uint64 kept);
// The visit's part: queues what the guild book does for the bot there (world thread) and waits for it; true once over
bool ActAtGuildMaster(PlayerbotAI* botAI, Creature* master, NewRpgInfo::ErrandStop& stop);

// Lots of one vendor row through the core's purchase, judged by the item count; returns the lots bought
// (NewRpgVendor.cpp; also the group's provisions, NQ27)
uint32 BuyLots(Player* bot, Creature* vendor, uint32 slot, uint32 item, uint32 lots);

// The shopping list at the errand's vendor, called by the errand visit (NewRpgVendor.cpp defines it)
void ShopAtVendor(PlayerbotAI* botAI, Creature* vendor, bool repaired, uint32 mountRank);

// Loadouts WLO6b: the due PvP gear needs (PvpErrandDue) this vendor sells, each queued as a world-thread purchase into
// the PvP set (Loadout::QueuePurchase writes the rows); called by the errand visit after the shopping
void PvpAtVendor(PlayerbotAI* botAI, Creature* vendor);
}  // namespace NewRpgInternal

#endif
