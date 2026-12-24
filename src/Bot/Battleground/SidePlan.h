/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */
#ifndef PLAYERBOTS_SIDEPLAN_H
#define PLAYERBOTS_SIDEPLAN_H

#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "MapSide.h"
#include "ObjectGuid.h"
#include "PersonWatch.h"
#include "SideAssign.h"
#include "SideCalls.h"
#include "SideCompany.h"
#include "SideLosses.h"
#include "SideMuster.h"
#include "SideOrders.h"
#include "SightingBoard.h"

class Battlefield;
class Battleground;
class Player;

// The plans of both sides of one match. A pass every few seconds, or after something happened, reads the match and
// gives every member its task. The pass runs on the world thread after all maps, so it needs no lock: a member writes
// its own slot and reads its own task on its map's threads. Only the pass adds and removes members. What members see
// goes into one board, under a lock: an open world map runs on several threads.
class SidePlan
{
public:
    SidePlan(uint32 match, std::unique_ptr<MapSide> map);

    uint32 Match() const { return _match; }

    // World thread, once a second
    void Update(SideMatch const& match);

    // The match's map threads
    void See(Player* member, GuidVector const& enemies);
    bool IsLookDue(Player const* member) const;
    void Fell(Player const* killer, Player const* killed);
    std::optional<BgSide::Task> TaskOf(Player const* member) const;
    bool Has(Player const* player) const;

    // World thread, before the first pass of a test match: "off" leaves this side to play without a plan, else
    // rule:number pairs with commas between them. False when it names no rule.
    bool Order(TeamId team, std::string const& order);

    // World thread: what a person on this side asks of its bots, at a landmark by name, or, without one, where they are
    enum class Asked : uint8
    {
        Taken,
        NoPlace,
        Nothing  // there was no order to take back
    };
    Asked Ask(Player* person, BgSide::OrderKind kind, std::string const& place, int number);

    // Any thread: the match is over
    void End() { _ended = true; }
    bool Ended() const { return _ended; }

private:
    struct Holder
    {
        bool Alive = true;
        bool There = false;  // has reached its task's point once
        uint32 SinceMs = 0;
        uint32 SeenMs = 0;  // when it last told what it sees
        uint16 Abilities = 0;
        uint32 AbilitiesMs = 0;
        std::optional<BgSide::Task> Task;
        // Closing up before a place: which, since when within the distance, and where it stopped for the others
        BgSide::PlaceId ClosesUpAt = BgSide::NO_PLACE;
        uint32 ClosesUpSinceMs = 0;
        std::optional<BgSide::Point> WaitsAt;
        uint32 GivesWaySinceMs = 0;  // 0: it does not
        int GaveWay = 0;             // so often on the way to this task
        bool Gathers = false;        // was sent to the muster point by the last pass
        BgSide::PersonWatch Person;  // of a person only
    };

    struct OneSide
    {
        std::mutex SightingLock;  // for members; the pass runs while no map does
        BgSide::SightingBoard Sightings;
        std::unordered_map<BgSide::MemberId, Holder> Holders;
        std::vector<BgSide::Task> Tasks;
        BgSide::Muster Muster;
        std::optional<BgSide::Point> TurnsBackTo;  // where who gives way goes; nothing when nobody does
        uint8 Shuns = 0;
        bool ShunsOnTheWay = false;  // to a place, on a map without a muster point
        BgSide::Company Company;
        BgSide::CallBook Calls;
        BgSide::LostAttacks Losses;
        BgSide::OrderBook Orders;
        bool Off = false;
    };

    // True when somebody came, left, died or stood up
    bool TakeMembers(SideMatch const& match, uint32 nowMs);
    BgSide::SideState StateOf(SideMatch const& match, TeamId team, uint32 nowMs) const;
    void Pass(SideMatch const& match, TeamId team, uint32 nowMs);
    void Give(BgSide::Member const& member, Holder& holder, BgSide::Task const* task, uint32 nowMs);
    void Gather(OneSide& side, BgSide::SideState const& state, BgSide::MapRules const& rules) const;
    // Between the passes too: who meets more than it can take on is told within a second
    void TurnBack(SideMatch const& match, TeamId team, uint32 nowMs);
    void SetOutTogether(OneSide& side, BgSide::SideState const& state, int least) const;
    void CloseUp(OneSide& side, BgSide::SideState const& state) const;
    // In battleground chat when a person on the side can read it; into the world log always
    void Tell(SideMatch const& match, TeamId team, std::vector<BgSide::Call> const& calls) const;
    void NoteArrivals(SideMatch const& match, uint32 nowMs);
    void NotePlaces(BgSide::SideState const& state) const;

    uint32 const _match;
    std::unique_ptr<MapSide> const _map;
    std::array<OneSide, PVP_TEAMS_COUNT> _sides;
    uint32 _nextPassMs = 0;
    std::atomic<bool> _ended = false;
};

// Every running match's plan
namespace SidePlans
{
// World thread: makes the plan of a match on a map that has one, runs it, and drops it when the match is over
void Update(Battleground* bg);
void End(uint32 match);     // any thread
void Remove(uint32 match);  // world thread

// World thread, once a second: the same for Wintergrasp's war and those who have joined it
void UpdateWar(Battlefield& war);

// Whether Order would take it
bool IsOrder(std::string const& order);

// World thread: how the sides of a test match play, before its first pass (SidePlan::Order). False: a bad order.
bool Order(Battleground* bg, TeamId team, std::string const& order);
bool Order(Battlefield& war, TeamId team, std::string const& order);

// The killer's map thread; anything but an enemy's kill in a match is passed over
void NoteKill(Player const* killer, Player const* killed);

// The number of the match this player is in or near, 0 for none, whether it has a plan or not
uint32 MatchOf(Player const* player);

// Fights in a battleground or in Wintergrasp's war: a spirit guide raises who falls there
bool InMatch(Player const* player);

// The plan of the match this player is in, or null. A bot keeps what it got (SideTaskValue).
std::shared_ptr<SidePlan> Of(Player const* player);
}  // namespace SidePlans

#endif
