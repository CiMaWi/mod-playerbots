/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_WALKWAY_H
#define _PLAYERBOT_WALKWAY_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

#include "G3D/Vector3.h"
#include "SteeringRules.h"
#include "WalkChoiceRules.h"
#include "WayRouteRules.h"

class Player;
class PlayerbotAI;

// The game side of a walk's question (awareness-supervised INTERFACE.md §1, §2): the circles with their prices, the
// floor and the ground that WalkChoiceRules::Step asks for. All on the bot's map thread
namespace Steering
{
struct Store;

// The judgement of one creature, kept between two looks
struct WayMark
{
    std::uint64_t id = 0;
    bool take = false;
    bool unknown = false;  // it could not be judged
    bool asks = false;     // left as `many`, and whether it can be pulled is not asked yet (AV.53)
    bool pull = false;     // `take`, but only by a pull (AV7c)
    float fightSeconds = 0.0f;
    bool judged = false;  // else what is above says nothing yet (WalkChoiceRules::Reads)
};

// The walk's side of a store (Store::way): made at the walk's first ReadCircles. The state lasts as long as the walk to
// the same end, the floor and the marks only while the walk source holds (FreeWay)
struct WayStore
{
    WalkChoiceRules::WalkState state;
    std::array<WayRoundRules::Circle, WayRoundRules::CIRCLES_MAX> circles{};
    std::size_t circleCount = 0;
    std::uint32_t hidden = 0;  // WalkIn::hidden and WalkIn::moves over `circles`
    std::uint32_t moves = 0;
    std::uint32_t noted = 0;    // bit i: circle i is a note of BlockedWay, not a creature of the picture
    std::uint32_t players = 0;  // WalkIn::players: circle i is a player's the bot keeps away from (§9)
    std::array<WayMark, WayRoundRules::CIRCLES_MAX> marks{};
    std::size_t markCount = 0;
    std::uint32_t markedMs = 0;
    std::uint64_t pullNext = 0;  // the creature whose pull is asked about next: the nearest on the route that `asks`
    std::shared_ptr<WayRoundRules::Floor> floor;  // about 70 KB; a pull's plan uses it too (PullStore)
    // The route as the bot walked it when the walk source took it over, and the wanted creature its end goes along with
    WayRouteRules::Route route;
    std::uint64_t endUnit = 0;
    WayRoundRules::Spot endOff;
    // What the way that is walked keeps to each circle of its question (WalkState::found)
    std::array<SteeringRules::WayEdge, WayRoundRules::CIRCLES_MAX> edges{};
    std::size_t edgeCount = 0;
    bool follows = false;        // the bot was under a follow when the walk source last had no hold of it
    std::uint32_t calledMs = 0;  // the last StepWay
    float pastHealth = 0.0f;     // the share of its health the last forecast of a run past leaves the bot
    // The answer of the last row
    WalkChoiceRules::Answer told = WalkChoiceRules::Answer::Nothing;
    WalkChoiceRules::Why toldWhy = WalkChoiceRules::Why::Clear;
    std::uint64_t toldCreature = 0;

    // The creature is judged anew at the next marking
    void Forget(std::uint64_t id);
};

// The circles now, all shut: first the players of store.units the bot keeps away from, wanted or not, unless it goes
// straight past them (ThreatStop::straight); then the awareness picture's creatures, but for the `wanted` ids and the
// busy ones. The places are those of store.units where it holds the creature: call it after the near fill. `in`: the
// bot, its speed and its route, for where a player will be meanwhile
void ReadCircles(PlayerbotAI* botAI, Player* bot, Store const& store, std::span<std::uint64_t const> wanted,
                 WayStore& way, WayRoundRules::Input const& in, std::uint32_t now);
// The judgement on each creature's circle that the coming step reads (WalkChoiceRules::Reads; StepWay judges the rest
// for a question): a fight with its price, else shut, as one in a player's reach always is. A creature is judged again
// after WalkChoiceRules::WATCH_MS; `moves` also gets those that could not be judged, and those on the route whose pull
// is still to be asked about. After every ReadCircles whose circles go to StepWay
void MarkCircles(PlayerbotAI* botAI, Player* bot, Store const& store, WayStore& way, WalkChoiceRules::WalkIn const& in,
                 std::uint32_t now);
// Whether the walk source would start: while it is off, ask this before MarkCircles
bool WayMeets(WayRoundRules::Input const& in);
// WalkChoiceRules::Step with this walk's floor and the engine's ground. in.way's circles are way.circles
WalkChoiceRules::WalkOut StepWay(PlayerbotAI* botAI, Player* bot, Store const& store, WayStore& way,
                                 WalkChoiceRules::WalkIn const& in, WayRouteRules::Route const& route);
// The floor around `at`: made, or read anew once `at` is too far from its middle
void FloorAt(Player* bot, WayRoundRules::Spot const& at, std::shared_ptr<WayRoundRules::Floor>& floor);
// How many yards of the straight piece have floor; `dry`: wet ground is none (KeptDry)
float WayGround(Player* bot, WayRoundRules::Spot const& a, WayRoundRules::Spot const& b, bool dry = false);
// Whether a walk of `route` keeps out of the water (Steering.cpp)
bool WalksDry(Player const* bot, WayRouteRules::Route const& route);
// The ground's answer from `from` for a walk that keeps out of the water: no yard of it when it ends or crosses in
// water (Steering.cpp)
SteeringRules::GroundAnswer KeptDry(Player const* bot, G3D::Vector3 const& from, SteeringRules::GroundAnswer answer);
// The search's arrays of this map thread, several hundred KB
WayRoundRules::Scratch& SearchScratch();
// The walk source is given back
void FreeWay(WayStore& way);

// AS.24: the distance a pet out follows its owner at, as the core places it (FollowMovementGenerator: the pet's reach
// plus the follow distance); 0 without one (Steering.cpp)
float PetYards(Player const* bot);
// The ground's answer for one straight piece from `from` (Steering.cpp, §8)
SteeringRules::GroundAnswer GroundAt(Player* bot, G3D::Vector3 const& from, float angle, float yards);
// The same for a bot on a way (AV4a): a piece that falls short is asked from its far end too, which lies at height
// `farZ` or within WayCircleRules::STANDS_HEIGHT of it
SteeringRules::GroundAnswer GroundOnWay(Player* bot, G3D::Vector3 const& from, float angle, float yards, float farZ);
}  // namespace Steering

#endif
