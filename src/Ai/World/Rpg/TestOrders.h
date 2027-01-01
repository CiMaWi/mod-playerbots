/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_TESTORDERS_H
#define PLAYERBOTS_TESTORDERS_H

#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "Define.h"
#include "GoalTypes.h"
#include "TestConstraintTypes.h"
#include "TravelCrossingTypes.h"
#include "TravelMgr.h"

class Player;
class PlayerbotAI;
namespace Tune
{
struct TuneSet;  // Tune.h
}
namespace Without
{
struct Set;  // Without.h
}

// GM orders for tests (`playerbots route go|stop|transport|constraint|hold|release|aboard|quest|start|flush|sight`):
// the command posts on the world thread, the bot's map thread takes its order at its next AI update, ahead of the AI's
// delays (TakeAndApply from PlayerbotAI::UpdateAI: one atomic load per update while no order waits for the bot; an
// order that moves the bot waits until it is out of combat, a constraint change never). A bot outside the new rpg
// strategy takes only the constraint change of an order (TestConstraints::NeedsNewRpg); an order not taken in a
// minute is dropped
struct TravelOrder
{
    WorldPosition dest{};
    std::string place;  // the name in the log lines
    bool stop{false};   // end the bot's trip instead
    uint32 postedMs{0};
    TestConstraints::Set on{0};  // bits set, then those cleared (`off`), before the rest of the order
    TestConstraints::Set off{0};
    uint32 aboard{0};  // `route aboard`: the transport entry to stand the bot on; 0 = none
    uint32 quest{0};   // `route quest`: the quest of the bot's log to do alone; 0 = none
    // `route errand`: one errand trip, for that purpose; None: for what is due
    std::optional<Planner::Goals::ErrandPurpose> errand;
    uint32 tactics{0};  // the row `tactics` (CF.335): the tactic set its `on` puts into the bot's mask
    std::shared_ptr<Tune::TuneSet const> tune;    // and the settings it gives the bot (Tune.h); null: none
    std::shared_ptr<Without::Set const> without;  // and what it leaves out (Without.h); null: nothing
    // The match harness's skill change (PlayerbotAI::SetPvpSkill's skill and first roll), so the bot takes it on its
    // map thread (test bench VT5b)
    std::optional<std::pair<std::uint8_t, std::uint8_t>> skill;
    bool field{false};    // `route field` (questing WQ19a): a field order at dest on the bot's map
    float minutes{0.0f};  // and its stay
    float detour{0.0f};   // and the way's allowance in yards (planner PN48; a way's rides in minutes)
    bool ghost{false};    // `route go <bot> ghost <place>` (pathing-instances PI8): the trip of a released bot's ghost
    std::string status;   // `route start` (WT64e, TestOrderStatus.h): the status word to start at dest; empty = none
    uint32 entry{0};      // what it needs besides the place (quest, vendor, trainer, flight master, node, point)
    bool flush{false};    // `route flush` (WT64e): the bot's MeshMiss rows written now, not at the travel block's flush
    // `route sight` (pathing PA206, SightFloor::Probe): the creature's (or, with sightObject, the object's) entry whose
    // sighted floor the bot logs; 0 = none. No trip: taken in a fight too, and outside the new rpg strategy
    uint32 sight{0};
    bool sightObject{false};
    uint32 talkFlight{0};  // `route talkflight`: the creature beside the bot whose talk starts a flight; 0 = none
    bool forget{false};    // `route forget`: what failed is forgotten (Planner::ForgetFailures)
    // `route remember` (questing-3 QT25b): the travel-graph node the planner remembers as a failed order's, after the
    // order's constraints (Planner::RememberNode), and the cause's word; 0 = none
    uint32 rememberNode{0};
    std::string remember;
    // `route aboard <bot> <entry> x y z` (PA76): the offset on the deck to stand the bot at; none: by the first row
    std::optional<TravelCrossing::Spot> aboardAt;
};

namespace TravelOrders
{
void Post(PlayerbotAI* botAI, TravelOrder order);
bool TakeAndApply(PlayerbotAI* botAI, Player* bot);  // on the bot's map thread: the order taken and applied

// `route transport` (PA166b): the trip of the bot's next trip order ends, as arrived, when its first transport leg is
// done (the vessel's arrival), not by a walk to the link's end node. EndAtArrival is posted with the order;
// EndsAtArrival asks, at a transport leg's end, whether this trip (by its world log id) is one
void EndAtArrival(PlayerbotAI* botAI);
bool EndsAtArrival(Player const* bot, uint32 tripId);

// `playerbots route corner <bot> <x,y,z,map>` (tests, pathing PA115a): one engine point move with a path
// (MovePoint) from where the bot stands, ordered on the bot's map thread at its next AI update and followed at every
// update until it ends; meanwhile the bot's AI does nothing else (CornerWalking). The rows, type Travel:
// - corner:order: id = the corner searches the order ran (one), amount = the searched way's map yards x 10;
// - corner:noway: the search found no way (id as above, amount = its status number) and nothing was ordered;
// - corner:arrived: within 1.5 yd of the point on the map; id = the bot's corner searches from the order to here,
//   amount = the map yards it walked x 10;
// - corner:stopped: the move ended elsewhere, or 20 minutes passed (id and amount as arrived).
// Each row has a "[Route] <bot> corner ..." line with the numbers (Playerbots.log).
void PostCornerWalk(PlayerbotAI* botAI, float x, float y, float z);
// Whether the bot is on a corner walk; one bit test for a bot without an order
bool CornerWalking(PlayerbotAI* botAI);
// From PathGenerator::CornerSearchHook, on the searching thread: a search of a bot on a corner walk is counted to it.
// One atomic load while no walk exists
void CountCornerSearch(uint64 guid, uint32 status, uint64 nodes, uint32 microseconds, float mapYards);
}  // namespace TravelOrders

#endif
