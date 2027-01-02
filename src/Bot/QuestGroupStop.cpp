/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <cmath>
#include <mutex>
#include <span>
#include <utility>
#include <vector>

#include "AwarenessRules.h"
#include "Group.h"
#include "GroupRoute.h"
#include "NewRpgInfo.h"
#include "Player.h"
#include "QuestFieldExec.h"
#include "QuestGroupBoard.h"
#include "QuestGroupBoardState.h"
#include "QuestGroupConfig.h"
#include "QuestGroupRules.h"
#include "TestConstraints.h"
#include "Timer.h"
#include "TravelGraph.h"

QuestGroupBoard::RestHold QuestGroupBoard::NoteRestWait(uint64 member, uint32 node, bool mateRests)
{
    RestHold answer;
    if (!_members.load(std::memory_order_relaxed) || !node)
        return answer;
    std::lock_guard<std::mutex> lock(_state->mutex);
    State::Member* own = nullptr;
    State::Entry* const entry = _state->EntryOf(member, &own);
    if (!entry || own->away)
        return answer;
    State::MemberAtStop& at = entry->stop.members[member];
    if (at.restNode != node)
    {
        at.restNode = node;
        at.restWait = {};
    }
    Planner::QuestGroupRules::RestAnswer const step = Planner::QuestGroupRules::RestStepOf(
        at.restWait, mateRests, std::max<uint32>(getMSTime(), 1), QuestGroupConfigStorage());
    answer.hold = step.step == Planner::QuestGroupRules::RestStep::Hold;
    answer.begun = step.begun;
    answer.over = step.step == Planner::QuestGroupRules::RestStep::Over;
    return answer;
}

// WS17f: the member's board entry and its own state, under the mutex; null when it has none
QuestGroupBoard::State::Entry* QuestGroupBoard::State::EntryOf(uint64 member, Member** own)
{
    auto const group = memberGroup.find(member);
    if (group == memberGroup.end())
        return nullptr;
    auto const found = groups.find(group->second);
    if (found == groups.end())
        return nullptr;
    auto const mate = found->second.members.find(member);
    if (mate == found->second.members.end())
        return nullptr;
    *own = &mate->second;
    return &found->second;
}

QuestGroupBoard::SpotView QuestGroupBoard::ReadSpot(uint64 member, uint32 node, float x, float y, float z, float atX,
                                                    float atY, bool found)
{
    SpotView view;
    if (!_members.load(std::memory_order_relaxed) || !node)
        return view;
    std::lock_guard<std::mutex> lock(_state->mutex);
    State::Member* own = nullptr;
    State::Entry* const entry = _state->EntryOf(member, &own);
    if (!entry || own->away || entry->stop.hold.Held().node != node)
        return view;
    Planner::QuestFieldExec::Spot& spot = entry->stop.spot;
    if (!spot.set || spot.node != node)
    {
        if (!found)
            return view;  // nothing in sight yet: the order's own look and walk
        spot.Arrive(node, x, y, z);
        view.set = true;
        _state->MarkWork(*entry, member);  // LG17: the members on their way walk to the spot now
    }
    _state->ReleaseSpot(*entry, member, member);
    // WS17f (WS.50): a member a party wait marked away is back at the spot; the plan counts it again
    State::MemberAtStop& at = entry->stop.members[member];
    if (at.partyAway && std::hypot(atX - spot.x, atY - spot.y) <= AwarenessRules::STRENGTH.helpYards)
    {
        at.partyAway = false;
        ++entry->inputSeq;
    }
    view.on = true;
    view.idle = spot.Idle(getMSTime());
    view.waiting = at.partyWaitMs != 0;
    view.x = spot.x;
    view.y = spot.y;
    view.z = spot.z;
    view.at = spot.at;
    return view;
}

bool QuestGroupBoard::MoveSpot(uint64 member, uint32 node, float x, float y, float z)
{
    if (!_members.load(std::memory_order_relaxed) || !node)
        return false;
    std::lock_guard<std::mutex> lock(_state->mutex);
    State::Member* own = nullptr;
    State::Entry* const entry = _state->EntryOf(member, &own);
    if (!entry || own->away || entry->stop.hold.Held().node != node || entry->stop.spot.node != node)
        return false;
    entry->stop.spot.MoveTo(x, y, z);
    entry->stop.spot.Busy(member, getMSTime());
    _state->MarkWork(*entry, member);  // LG17
    return true;
}

std::vector<Planner::QuestFieldExec::PlaceNode> QuestGroupBoard::PublishPlace(
    uint64 member, uint32 node, uint32 at, std::vector<Planner::QuestFieldExec::PlaceNode> place)
{
    using Planner::QuestFieldExec::PlaceNode;
    if (!_members.load(std::memory_order_relaxed) || !node)
        return {};
    std::lock_guard<std::mutex> lock(_state->mutex);
    State::Member* own = nullptr;
    State::Entry* const entry = _state->EntryOf(member, &own);
    if (!entry || own->away || entry->stop.hold.Held().node != node)
        return {};
    Planner::QuestFieldExec::Spot const& spot = entry->stop.spot;
    if (!spot.set || spot.node != node || spot.at != at)
        return {};
    State::MemberAtStop& mine = entry->stop.members[member];
    mine.place = std::move(place);
    mine.placeNode = node;
    uint32 const now = getMSTime();
    std::vector<PlaceNode> open = entry->PlaceAt(node);
    std::erase_if(open, [&spot, now](PlaceNode const& one) { return spot.SeenEmpty(one.node, now); });
    if (at && !spot.SeenEmpty(at, now) &&
        std::none_of(open.begin(), open.end(), [at](PlaceNode const& one) { return one.node == at; }))
        open.push_back({at, spot.x, spot.y, spot.z, false});
    return open;
}

Planner::QuestFieldExec::SpotChoice QuestGroupBoard::MoveSpotOn(
    uint64 member, uint32 node, uint32 at, std::span<Planner::QuestFieldExec::EmptyNote const> seen, float atX,
    float atY)
{
    Planner::QuestFieldExec::SpotChoice choice;  // Stay
    if (!_members.load(std::memory_order_relaxed) || !node)
        return choice;
    std::lock_guard<std::mutex> lock(_state->mutex);
    State::Member* own = nullptr;
    State::Entry* const entry = _state->EntryOf(member, &own);
    if (!entry || own->away || entry->stop.hold.Held().node != node)
        return choice;
    Planner::QuestFieldExec::Spot& spot = entry->stop.spot;
    if (!spot.set || spot.node != node || spot.at != at)
        return choice;
    choice = Planner::QuestFieldExec::EmptyLookAt(spot, seen, entry->PlaceAt(node), atX, atY,
                                                  AwarenessRules::STRENGTH.helpYards, getMSTime());
    if (choice.word == Planner::QuestFieldExec::SpotWord::Next)
        _state->MarkWork(*entry, member);  // LG17
    return choice;
}

bool QuestGroupBoard::TakeWork(uint64 member)
{
    if (!_state->workCount.load(std::memory_order_acquire))
        return false;
    std::lock_guard<std::mutex> lock(_state->mutex);
    if (!_state->workDue.erase(member))
        return false;
    _state->workCount.store(static_cast<uint32>(_state->workDue.size()), std::memory_order_release);
    return true;
}

void QuestGroupBoard::NoteSpotBusy(uint64 member, uint32 node)
{
    if (!_members.load(std::memory_order_relaxed) || !node)
        return;
    std::lock_guard<std::mutex> lock(_state->mutex);
    State::Member* own = nullptr;
    State::Entry* const entry = _state->EntryOf(member, &own);
    if (entry && !own->away && entry->stop.spot.set && entry->stop.spot.node == node)
        entry->stop.spot.Busy(member, getMSTime());
}

void QuestGroupBoard::NoteKill(uint64 member)
{
    if (!_members.load(std::memory_order_relaxed))
        return;
    std::lock_guard<std::mutex> lock(_state->mutex);
    State::Member* own = nullptr;
    if (_state->EntryOf(member, &own))
        own->killedMs = Planner::QuestGroupRules::KillStamp(own->killedMs, getMSTime());
}

void QuestGroupBoard::NoteSpotRelease(uint64 member)
{
    if (!_members.load(std::memory_order_relaxed))
        return;
    std::lock_guard<std::mutex> lock(_state->mutex);
    State::Member* own = nullptr;
    if (State::Entry* const entry = _state->EntryOf(member, &own))
    {
        _state->ReleaseSpot(*entry, member, member);
        // A wait belongs to the order that stood at the stop: one back later waits anew
        entry->stop.members[member].partyWaitMs = 0;
    }
}

QuestGroupBoard::PartyWait QuestGroupBoard::NotePartyWait(uint64 member, uint32 node,
                                                          std::vector<uint64> const& missing)
{
    PartyWait wait;
    if (!_members.load(std::memory_order_relaxed) || !node)
        return wait;
    std::lock_guard<std::mutex> lock(_state->mutex);
    State::Member* own = nullptr;
    State::Entry* const entry = _state->EntryOf(member, &own);
    if (!entry || own->away || entry->stop.hold.Held().node != node)
        return wait;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    State::MemberAtStop& at = entry->stop.members[member];
    if (!at.partyWaitMs)
    {
        at.partyWaitMs = now;
        wait.begun = true;
        return wait;
    }
    if (!Planner::QuestGroupRules::PartyWaitOver(at.partyWaitMs, now, QuestGroupConfigStorage()))
        return wait;
    for (uint64 guid : missing)
    {
        auto const mate = entry->members.find(guid);
        if (mate == entry->members.end() || mate->second.away)
            continue;
        State::MemberAtStop& there = entry->stop.members[guid];
        if (there.partyAway)
            continue;
        there.partyAway = true;
        _state->ReleaseSpot(*entry, guid, member);
        wait.over = true;
    }
    // One mark a wait: a member still short waits anew under the plan made for those there. With nobody left to mark
    // (none missing, or all marked) the clock stays over, so no new wait begins and no row repeats: the member stands
    // until those at the spot hold, the plan drops the stop or the hold's bound ends it
    if (wait.over)
    {
        at.partyWaitMs = 0;
        ++entry->inputSeq;
    }
    return wait;
}

void QuestGroupBoard::NotePartyReady(uint64 member)
{
    if (!_members.load(std::memory_order_relaxed))
        return;
    std::lock_guard<std::mutex> lock(_state->mutex);
    State::Member* own = nullptr;
    if (State::Entry* const entry = _state->EntryOf(member, &own))
        entry->stop.members[member].partyWaitMs = 0;
}
