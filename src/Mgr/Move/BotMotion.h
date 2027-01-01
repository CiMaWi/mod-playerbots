/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_BOTMOTION_H
#define _PLAYERBOT_BOTMOTION_H

#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>

#include "BotMotionRules.h"
#include "BreathRules.h"
#include "DiveRules.h"
#include "MoveSplineInitArgs.h"
#include "NearMoveRules.h"

class LastMovement;
class Map;
class PathGenerator;
class Player;
class PlayerbotAI;
class Unit;

// The one door for a bot's movement (rules: BotMotionRules.h). It stands at every launch of the movement wrappers, and
// at every launch and stop of the steering layer, and records them. The layer goes by the record; the wrappers still
// ask their own questions first.
namespace BotMotion
{
// Water movement WM2: what the breath trigger read and where the breath action swims (BreathActions.h)
struct Breathing
{
    Breath::Order order = Breath::Order::None;  // the trigger's last answer
    bool holding = false;                       // the bot goes up for air or waits there for a full breath
    bool held = false;                          // the row of the arrival at air is written
    bool back = false;                          // the way up is blocked: `to` is where the bot went under
    bool charted = false;                       // the water boxes know the way to air
    std::uint32_t idleSinceMs = 0;              // since when the bot has stood under water with nothing to do
    NearMoveRules::Place to{};                  // the order up
    // The last place in water with the head out, and its map
    std::optional<NearMoveRules::Place> dry;
    std::uint32_t dryMap = 0;
    // The longest wait until the next check that the breath allows (Breath::NextLookMs), the trigger's last answer
    std::uint32_t lookMs = std::numeric_limits<std::uint32_t>::max();
};

// The action that last stopped the bot, or asked to move or stop it, while it walked (awareness-8 BA6). The name is a
// copy: the action can be gone when it is read
struct Stopper
{
    std::array<char, BotMotionRules::NAME_SIZE> name{};
    std::uint32_t atMs = 0;
};

// Made at the bot's first launch (PlayerbotAI::motion). Only the bot's map thread touches it; not saved
struct Store
{
    BotMotionRules::MoveRecord record;
    // What the order's way has behind the end of this spline: added up once for each spline, read at every look
    struct
    {
        std::uint32_t order = 0;
        std::uint32_t spline = 0;
        float yards = 0.0f;
    } beyond;
    Stopper stopper;
    // The guid of the unit that got the order: the bot, or the vehicle that it steers. Each unit counts its own orders
    std::uint64_t mover = 0;
    // The last question for a near move
    NearMoveRules::Asked nearAsked;
    // The point of the last order refused under water that has its row, and when: an order is given again every tick
    std::optional<NearMoveRules::Place> diveRefused;
    std::uint32_t diveRefusedMs = 0;
    // The searches through the water that found no way: not asked again for a moment
    DiveRules::Refusals refusedDives;
    Breathing breath;
    DiveRules::Dive dive;
    // Where the order was given: a place of another map is never reached here
    std::uint32_t mapId = 0;
    std::uint32_t instanceId = 0;
};

// The bot's store, made when it has none
Store& StoreOf(PlayerbotAI& botAI);

// Whether the breathing spells are wanted before the water (water-movement WM16; GroupWaterRules::WantsBreathing):
// `swimming` now, the bot's own dive is ordered, or its group's leader, within its reach, is under water
bool WantsBreathing(PlayerbotAI& botAI, bool swimming);

// Above a followed unit that only works under water the follower waits at the surface (water-movement WM16;
// GroupWaterRules::HoldsAbove). `goTo` is the point of the surface to move to; none: it is there, and stays
struct AboveHold
{
    std::optional<Position> goTo;
};

// Nothing when the follower does not hold, and the follow goes on. A hold stops the follow generator under way
std::optional<AboveHold> HoldAbove(PlayerbotAI& botAI, Player& bot, Unit const& followed);

// Records an order of an action right after its launch. `mover` is the unit that got the order. `wrapper` names the
// order when no action runs. An order that the engine did not take leaves no record. Returns the launch in the record
// (MoveRecord::launch), 0 without one
std::uint32_t NoteLaunch(PlayerbotAI* botAI, Unit const& mover, BotMotionRules::Order const& order,
                         std::string_view wrapper);

// Records a bare spline of the steering layer (or of a scenario's order) right after its launch
void NoteGlide(PlayerbotAI* botAI, Player const& bot, BotMotionRules::Order const& order);

// Right after a launch to a place that only serves to stay behind a unit (a dungeon run's member on its leader's
// trail): that walk is one after the unit, as the core's follow is
void NoteAfter(PlayerbotAI* botAI, Unit const& unit);

// Records a stop of the bot; called before the stop, so the end it causes finds its owner. A stop while the bot jumps
// on its order's way is kept, and Update does it after the landing
void NoteStop(PlayerbotAI* botAI, Player const& bot, BotMotionRules::Owner owner, std::uint8_t source);

// Keeps the name of the action that runs as the bot's stopper; not while the bot stands, nor when nobody reads `Steer`
void NoteStopper(PlayerbotAI* botAI, Player const& bot);

// Who took a move from the layer within the last `withinMs`: the stopper, else the action whose order was launched;
// "unnamed" when neither is known (the core, a script, a direct stop)
std::string_view StopperName(PlayerbotAI const* botAI, std::uint32_t withinMs);

// What a stop takes from the motion master before it halts the spline
enum class Clearing : std::uint8_t
{
    Spline,  // nothing: the spline halts, and with it a follow or a chase ends
    All,     // Clear()
    Active,  // Clear(false)
    Orders,  // Clear() alone, no halt
};

// An action's stop: asks the steering layer, records the stopper, then stops. False when the layer holds the bot;
// nothing is stopped then. Without an AI it is never refused
bool Stop(PlayerbotAI* botAI, Player& bot, Clearing clearing = Clearing::Spline);

// The same for a stop that asks nobody: the caller has asked already, or must not be held back
void ForceStop(PlayerbotAI* botAI, Player& bot, Clearing clearing = Clearing::Spline);

// The engine as it stands for the recorded order
BotMotionRules::Look LookAt(Store& store, Player const& bot);

// What moves the bot now. The record is settled in the copy: it is written at the bot's update only, and an action can
// have ended an order since. Without a record nothing of the bot's own runs
BotMotionRules::Moves Read(PlayerbotAI* botAI);

// Whether the bot's last move, or a wait, keeps an order of this priority waiting (BotMotionRules::WaitsForLast)
bool WaitsForLast(PlayerbotAI* botAI, LastMovement const& last, MovementPriority priority);

// The same at the launch of a move to another place (BotMotionRules::LaunchWaits)
bool LaunchWaits(PlayerbotAI* botAI, LastMovement const& last, MovementPriority priority);

// Called before a follow or a chase is ordered: who waits for the walk under way waits on (BotMotionRules::HoldForWalk)
void HoldForWalk(PlayerbotAI* botAI, LastMovement& last);

// Whether this follow goes on as it is, so that it need not be ordered again (BotMotionRules::FollowGoesOn)
bool FollowGoesOn(PlayerbotAI* botAI, BotMotionRules::Order const& order, bool atPlace);

// Whether an order of the steering layer moves the bot now
bool LayerMoves(PlayerbotAI* botAI);

// The height at which the bot stands on the ground under the point, or floats where that ground is under water: a point
// on the bed of a lake would be an order to dive. INVALID_HEIGHT without ground and water
float StandHeight(Player const& bot, float x, float y, float z);

// At startup: sets PathGenerator::SwimLimitsHook, the yards a bot may swim under water, for every search that states no
// others, the core's chase and follow too (Breath::RiseYards, Breath::DiveYards)
void SetSwimLimitsHook();

// Water movement WM19: whether the bot can breathe under water if it chooses to: a spell or form of its own, or a
// water-breathing item it may use. Its swim limit counts that
bool HasBreathMeans(Player& bot);

// The bot takes it now, its own spell before the item; reason breath_long or breath_last. False: nothing was taken
bool TakeBreath(PlayerbotAI& botAI, Player& bot, char const* reason);

// The yards the bot may swim to an end under water in one full breath (Breath::DiveYards); none: no limit, it needs no
// breath or has the means to breathe. The path search and the route search (TravelRoute::Snapshot) share it
std::optional<float> DiveYardsOf(Player const& bot);

// Before an order along the way: a long time without air is met with the bot's breathing. False: the bot has to take
// its spell or item first and could not now, so the order waits
bool BreathBeforeDive(PlayerbotAI& botAI, Player& bot, PathGenerator const& way);

// Whether the point lies under water that the map's water boxes hold: a search leads there, and a floor does not
bool WaterHolds(Map const& map, std::uint32_t phaseMask, float x, float y, float z);

// Where the way first goes under water; none: nowhere
std::optional<NearMoveRules::Place> DiveStart(PathGenerator const& way);

// The bot got an order on foot. way: its search, none for a straight line; pointUnder: the order's point is under water
void NoteDive(PlayerbotAI& botAI, Player const& bot, PathGenerator const* way, bool pointUnder);

// The bot's walk says that it is at its place: with the head under water the dive's `there`
void NoteDiveReached(PlayerbotAI& botAI);

// Whether the bot waits for a full breath now. FillFirst: whether it begins to, before a dive this far off
bool FillsBreath(PlayerbotAI& botAI, Player const& bot);
bool FillFirst(PlayerbotAI& botAI, Player const& bot, float yardsToDive);

// Whether the bot's order goes under water near by: it stays off its mount
bool NearDive(PlayerbotAI const& botAI, Player const& bot);

// Whether the unit's spline leads on from where it stands; a turn's does not
bool Walks(Unit const& unit);

// A `Motion unrecorded` row, once per order, for an order that runs on the bot and did not pass the door (night check
// orders_without_record). `seen` is the last number looked at. A bare spline and a vehicle's orders are not seen
void SeeUnrecorded(Store const* store, Player& bot, std::uint32_t& seen);

// Writes how the last order stands into the record, at each update of the bot, and does a stop that was kept in the air
// (BotMotionRules::StopDue)
void Update(Store& store, Player& bot);
}  // namespace BotMotion

#endif
