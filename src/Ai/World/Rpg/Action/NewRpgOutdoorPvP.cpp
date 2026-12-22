/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */
#include "NewRpgOutdoorPvP.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <list>
#include <optional>
#include <string_view>
#include <variant>
#include <vector>

#include "CheckMountStateAction.h"
#include "GameObject.h"
#include "GroundRules.h"
#include "MountRules.h"
#include "NewRpgHelpers.h"
#include "NewRpgStatusEnd.h"
#include "ObjectMgr.h"
#include "ObjectiveBoard.h"
#include "ObjectiveCatalog.h"
#include "ObjectiveMemory.h"
#include "ObjectiveRunRules.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "StatusEndRules.h"
#include "Timer.h"
#include "WorldLog.h"
#include "WorldLogTypes.h"
#include "WorldPacket.h"
#include "WorldSession.h"

namespace
{
using Visit = NewRpgInfo::OutdoorPvP;

constexpr float INSIDE_SHARE = 0.9f;    // of the radius: within it the bot counts as inside (the core measures in 3D)
constexpr float ARRIVE_SHARE = 0.5f;    // the walk ends this near the point
constexpr float SPOT_MIN_SHARE = 0.1f;  // a spot lies this far from the point at least, and at most
constexpr float SPOT_MAX_SHARE = 0.6f;
constexpr float DEATH_SHARE = 1.5f;  // a death this near the point is one at the objective
constexpr int SPOT_TRIES = 4;
constexpr uint32 LOOK_MS = 1000;
constexpr float LOAD_REACH_YARDS = 4.0f;     // it clicks a load from this near (the core allows INTERACTION_DISTANCE)
constexpr float SOURCE_REACH_YARDS = 20.0f;  // from this near it sees whether a load lies at a source
constexpr float DEPOT_REACH_YARDS = 2.0f;    // the depots' triggers have a radius of 4
constexpr uint32 ACT_AGAIN_MS = 3 * IN_MILLISECONDS;  // after a click or a hand-in the server has answered by then
constexpr uint32 SPOT_MIN_MS = 15 * IN_MILLISECONDS;
constexpr uint32 SPOT_MAX_MS = 45 * IN_MILLISECONDS;
constexpr uint32 STAND_MIN_MS = 2 * IN_MILLISECONDS;
constexpr uint32 STAND_MAX_MS = 4 * IN_MILLISECONDS;

Visit* VisitOf(PlayerbotAI* botAI) { return std::get_if<Visit>(&botAI->rpgInfo.data); }

uint32 Now() { return std::max<uint32>(getMSTime(), 1); }

uint32 Since(uint32 since, uint32 now) { return since ? getMSTimeDiff(since, now) : 0; }

Objectives::RunFacts FactsOf(Player* bot, Visit const& data, uint32 now)
{
    Objectives::RunFacts facts;
    facts.side = static_cast<uint8>(bot->GetTeamId());
    facts.inside = data.inside;
    facts.owner = data.owner;
    facts.locked = data.locked;
    facts.switchedOff = !ObjectiveCatalog::Usable(data.area);
    facts.deaths = data.deaths;
    facts.walkMs = Since(data.setOutMs, now);
    facts.stillMs = Since(data.progressMs, now);
    facts.visitMs = Since(data.arrivedMs, now);
    facts.stayMs = data.stayMs;
    return facts;
}

bool Inside(Player* bot, Objectives::AreaRow const& row, uint8 point, float share)
{
    if (point >= row.points.size() || bot->GetMapId() != row.map)
        return false;
    Objectives::Point const& place = row.points[point];
    return bot->GetExactDist(place.x, place.y, place.z) <= share * ObjectiveCatalog::RadiusOf(row.area, point);
}

bool AtDepot(Player* bot, Objectives::AreaRow const& row)
{
    AreaTrigger const* const trigger = sObjectMgr->GetAreaTrigger(row.depots[bot->GetTeamId()].trigger);
    return trigger && bot->IsInAreaTriggerRadius(trigger);
}

Objectives::CarryFacts CarryFactsOf(Player* bot, Visit const& data, Objectives::AreaRow const& row, uint32 now)
{
    Objectives::CarryFacts facts;
    facts.carrying = bot->HasAura(row.load.aura);
    facts.atDepot = facts.carrying && AtDepot(bot, row);
    facts.loadInSight = !data.load.IsEmpty();
    facts.placeLeft =
        Objectives::ChooseSource(ObjectiveCatalog::SourcesOf(row.area), data.looked, 0.0f, 0.0f).has_value();
    // The quests that want a delivery come with outdoor-pvp-objectives WOP15
    facts.goesOn = !data.single && Objectives::GoesOn(data.taken, false);
    facts.switchedOff = !ObjectiveCatalog::Usable(row.area);
    facts.delivered = data.taken;
    facts.deaths = data.deaths;
    facts.stepMs = Since(data.setOutMs, now);
    facts.visitMs = Since(data.arrivedMs, now);
    facts.stayMs = data.stayMs;
    return facts;
}

// What the zone shows the bot now; outside the zone nothing. Its memory is the wish's: a visit that has set out goes
// and looks, and no remembered state ends it before that
Objectives::AreaState Seen(PlayerbotAI* botAI, Objectives::AreaRow const& row)
{
    if (botAI->GetBot()->GetZoneId() != row.zone)
        return {};
    return ObjectiveBoard::See(botAI, row.area).value_or(Objectives::AreaState());
}

// One `objective` decision row (WorldLogTypes.h)
void Note(Player* bot, Visit const& data, std::string_view choice, std::string_view reason, float value)
{
    Objectives::AreaRow const& row = Objectives::RowOf(data.area);
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Objective, choice, reason, value,
                       {{row.word, static_cast<float>(static_cast<uint8>(row.area))}},
                       data.point < row.points.size() ? row.points[data.point].entry : row.load.source);
}
}  // namespace

bool NewRpgOutdoorPvpAction::Execute(Event /*event*/)
{
    Visit* const visit = VisitOf(botAI);
    if (!visit)
        return false;
    Visit& data = *visit;
    uint32 const now = Now();
    if (data.area >= Objectives::Area::Count)
    {
        Objectives::AreaRow const* const here = Objectives::RowOfZone(bot->GetZoneId());
        if (!here)
        {
            RpgStatus::End(botAI, StatusEnd::Outcome::Abandoned, {.word = "no_area"});
            return true;
        }
        data.area = here->area;
    }
    Objectives::AreaRow const& row = Objectives::RowOf(data.area);
    if (row.work == Objectives::Work::Carry)
        return Carry(data, row, now);
    if (data.point == Visit::NO_POINT && !Choose(data, row, now))
    {
        if (data.taken)
            RpgStatus::End(botAI, StatusEnd::Outcome::Finished, {.word = "taken"});
        else
            RpgStatus::End(botAI, StatusEnd::Outcome::Abandoned, {.word = "nothing_to_do"});
        return true;
    }
    if (!data.setOutMs)
        data.setOutMs = now;
    data.progressMs = data.progressMs ? Objectives::Paused(data.progressMs, data.tickMs, now) : 0;
    data.tickMs = now;
    Look(data, row, now);

    Objectives::Verdict const verdict = Objectives::Judge(FactsOf(bot, data, now));
    switch (verdict.step)
    {
        case Objectives::Step::End:
            RpgStatus::End(botAI, verdict.outcome, {.word = verdict.word});
            return true;
        case Objectives::Step::Next:
            // A point that was the side's before the bot worked there is no result of its own
            if (data.workedMs)
            {
                ++data.taken;
                Note(bot, data, "taken", row.points[data.point].word, data.taken);
            }
            // The quests that want a point come with outdoor-pvp-objectives WOP15
            if (data.single || !Objectives::GoesOn(data.taken, false))
            {
                RpgStatus::End(botAI, StatusEnd::Outcome::Finished, {.word = verdict.word});
                return true;
            }
            data.tried |= static_cast<uint8>(1u << data.point);
            data.point = Visit::NO_POINT;
            return true;
        case Objectives::Step::Go:
        {
            // A failed walk ends the status, and `data` with it: nothing is read after this
            Objectives::Point const& place = row.points[data.point];
            float const reach = ARRIVE_SHARE * ObjectiveCatalog::RadiusOf(row.area, data.point);
            return Away(WorldPosition(row.map, place.x, place.y, place.z), reach).value_or(false);
        }
        case Objectives::Step::Hold:
            return Hold(data, row, now);
    }
    return false;
}

void NewRpgOutdoorPvpAction::Look(Visit& data, Objectives::AreaRow const& row, uint32 now)
{
    bool const inside = Inside(bot, row, data.point, INSIDE_SHARE);
    bool const cameIn = inside && !data.inside;
    data.inside = inside;
    if (inside)
        data.setOutMs = now;
    if (data.readMs && !cameIn && getMSTimeDiff(data.readMs, now) < LOOK_MS)
        return;
    data.readMs = now;

    Objectives::AreaState const area = Seen(botAI, row);
    data.locked = area.locked;
    data.owner = area.points[data.point].owner;
    if (!inside)
        return;
    std::optional<ObjectiveBoard::Reading> const reading = ObjectiveBoard::ReadPoint(row.area, data.point);
    if (!reading)
        return;
    data.owner = reading->owner;
    uint8 const side = static_cast<uint8>(bot->GetTeamId());
    if (reading->owner != side && !data.workedMs)
        data.workedMs = now;
    if (!data.progressMs && reading->owner != side)
        Note(bot, data, "arrive", row.points[data.point].word, static_cast<float>(reading->bar));
    if (cameIn || !data.progressMs || Objectives::Progressed(data.bar, reading->bar, side))
        data.progressMs = now;
    data.bar = reading->bar;
    if (!data.arrivedMs)
        data.arrivedMs = now;
}

bool NewRpgOutdoorPvpAction::Choose(Visit& data, Objectives::AreaRow const& row, uint32 now)
{
    std::array<Objectives::PointFacts, Objectives::MAX_POINTS> facts{};
    for (std::size_t at = 0; at < row.points.size() && at < facts.size(); ++at)
    {
        Objectives::Point const& place = row.points[at];
        facts[at].yards = bot->GetMapId() == row.map ? bot->GetExactDist(place.x, place.y, place.z) : 0.0f;
        facts[at].skip = (data.tried >> at) & 1u;
    }
    std::optional<std::size_t> const best =
        Objectives::ChoosePoint(row, Seen(botAI, row), static_cast<uint8>(bot->GetTeamId()), facts);
    if (!best)
        return false;
    data.point = static_cast<uint8>(*best);
    data.inside = false;
    data.setOutMs = now;
    data.workedMs = data.progressMs = data.readMs = data.spotMs = 0;
    data.owner.reset();
    Note(bot, data, "go", row.points[*best].word, facts[*best].yards);
    return true;
}

bool NewRpgOutdoorPvpAction::Hold(Visit& data, Objectives::AreaRow const& row, uint32 now)
{
    // The core counts no hidden player (Player::IsOutdoorPvPActive)
    if (bot->HasStealthAura())
        bot->RemoveAurasByType(SPELL_AURA_MOD_STEALTH);
    if (bot->HasInvisibilityAura())
        bot->RemoveAurasByType(SPELL_AURA_MOD_INVISIBILITY);
    // Down first: the core counts no flyer, and a dismount in the air is a fall
    if (GetToGround(Ground::Origin::Pick))
        return true;
    if (bot->IsMounted())
    {
        CheckMountStateAction::Dismount(bot, MountRules::How::Plain);
        return true;
    }
    if (IsWaitingForLastMove(MovementPriority::MOVEMENT_NORMAL))
        return false;
    if (!data.spotMs)
        data.spotMs = now;
    if (static_cast<int32>(now - data.spotMs) >= 0)
    {
        data.spotMs = now + urand(SPOT_MIN_MS, SPOT_MAX_MS);
        Objectives::Point const& place = row.points[data.point];
        float const radius = ObjectiveCatalog::RadiusOf(row.area, data.point);
        for (int attempt = 0; attempt < SPOT_TRIES; ++attempt)
        {
            float const angle = static_cast<float>(rand_norm()) * 2.0f * static_cast<float>(M_PI);
            float const yards = radius * frand(SPOT_MIN_SHARE, SPOT_MAX_SHARE);
            // From the bot's own height: its floor is the one it came in on
            if (OrderRoamSample(place.x + yards * std::cos(angle), place.y + yards * std::sin(angle),
                                bot->GetPositionZ(), MovementPriority::MOVEMENT_NORMAL))
                return true;
        }
    }
    return ForceToWait(urand(STAND_MIN_MS, STAND_MAX_MS));
}

bool NewRpgOutdoorPvpAction::Carries(Player const* bot)
{
    return std::any_of(Objectives::AREAS.begin(), Objectives::AREAS.end(),
                       [bot](Objectives::AreaRow const& row) { return row.load.aura && bot->HasAura(row.load.aura); });
}

bool NewRpgOutdoorPvpAction::Carry(Visit& data, Objectives::AreaRow const& row, uint32 now)
{
    bool const carrying = bot->HasAura(row.load.aura);
    if (!data.setOutMs || carrying != data.carrying)
    {
        data.setOutMs = now;
        data.actedMs = 0;
        data.load.Clear();
        if (carrying)
            Note(bot, data, "arrive", "load", data.taken);
        else if (data.carrying)
            Note(bot, data, "lost", "load", data.taken);  // a delivery clears `carrying` itself (HandIn)
        data.carrying = carrying;
        if (carrying && !data.arrivedMs)
            data.arrivedMs = now;
    }
    if (!carrying)
        LookForLoad(data, row, now);

    Objectives::CarryVerdict const verdict = Objectives::JudgeCarry(CarryFactsOf(bot, data, row, now));
    switch (verdict.step)
    {
        case Objectives::CarryStep::End:
            RpgStatus::End(botAI, verdict.outcome, {.word = verdict.word});
            return true;
        case Objectives::CarryStep::HandIn:
            return HandIn(data, row, now);
        case Objectives::CarryStep::Deliver:
        {
            // A failed walk ends the status, and `data` with it: nothing is read after this
            Objectives::Depot const& depot = row.depots[bot->GetTeamId()];
            return Away(WorldPosition(row.map, depot.x, depot.y, depot.z), DEPOT_REACH_YARDS).value_or(false);
        }
        case Objectives::CarryStep::Take:
            return Take(data, now);
        case Objectives::CarryStep::Seek:
            return Seek(data, row, now);
    }
    return false;
}

void NewRpgOutdoorPvpAction::LookForLoad(Visit& data, Objectives::AreaRow const& row, uint32 now)
{
    // A clicked load is held until its answer (Take)
    if (data.actedMs || (data.readMs && getMSTimeDiff(data.readMs, now) < LOOK_MS))
        return;
    data.readMs = now;
    data.load.Clear();
    if (bot->GetZoneId() != row.zone)
        return;
    std::list<GameObject*> loads;
    bot->GetGameObjectListWithEntryInGrid(loads, std::vector<uint32>{row.load.source, row.load.dropped},
                                          sPlayerbotAIConfig.SightDistance);
    float nearest = std::numeric_limits<float>::max();
    for (GameObject const* load : loads)
    {
        if (!load->isSpawned() || load->HasGameObjectFlag(GO_FLAG_IN_USE | GO_FLAG_NOT_SELECTABLE) ||
            load->GetGUID() == data.passed || !bot->InSamePhase(load))
            continue;
        if (float const yards = bot->GetExactDist(load); yards < nearest)
        {
            nearest = yards;
            data.load = load->GetGUID();
        }
    }
}

bool NewRpgOutdoorPvpAction::Seek(Visit& data, Objectives::AreaRow const& row, uint32 now)
{
    std::vector<Objectives::Source> const& sources = ObjectiveCatalog::SourcesOf(row.area);
    if (data.source >= sources.size())
    {
        std::optional<std::size_t> const next =
            Objectives::ChooseSource(sources, data.looked, bot->GetPositionX(), bot->GetPositionY());
        if (!next)
            return false;  // JudgeCarry ends the visit then
        data.source = static_cast<uint8>(*next);
        Objectives::Source const& place = sources[*next];
        Note(bot, data, "go", "source", bot->GetExactDist(place.x, place.y, place.z));
    }
    // A failed walk ends the status, and `data` with it
    Objectives::Source const& place = sources[data.source];
    if (std::optional<bool> const walk = Away(WorldPosition(row.map, place.x, place.y, place.z), SOURCE_REACH_YARDS))
        return *walk;
    // There, and none in sight
    if (!data.arrivedMs)
        data.arrivedMs = now;
    data.looked |= 1u << data.source;
    data.source = Visit::NO_SOURCE;
    return true;
}

bool NewRpgOutdoorPvpAction::Take(Visit& data, uint32 now)
{
    // The click's answer is the aura, seen by the next tick; a load still without it is passed over
    if (data.actedMs)
    {
        if (getMSTimeDiff(data.actedMs, now) < ACT_AGAIN_MS)
            return true;
        data.actedMs = 0;
        data.passed = data.load;
        data.load.Clear();
        return true;
    }
    switch (Approach(data.load, LOAD_REACH_YARDS))
    {
        case ::GoTo::Answer::Going:
            return true;
        case ::GoTo::Answer::Failed:
            data.passed = data.load;
            data.load.Clear();
            return true;
        case ::GoTo::Answer::There:
            break;
    }
    if (GetToGround(Ground::Origin::Pick))
        return true;
    if (bot->IsMounted())
    {
        CheckMountStateAction::Dismount(bot, MountRules::How::Plain);
        return true;
    }
    if (NewRpgHelpers::RealShapeshift(bot))
    {
        bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);
        return true;
    }
    data.actedMs = now;
    WorldPacket packet(CMSG_GAMEOBJ_USE, 8);
    packet << data.load;
    bot->GetSession()->HandleGameObjectUseOpcode(packet);
    return true;
}

bool NewRpgOutdoorPvpAction::HandIn(Visit& data, Objectives::AreaRow const& row, uint32 now)
{
    if (data.actedMs && getMSTimeDiff(data.actedMs, now) < ACT_AGAIN_MS)
        return true;
    data.actedMs = now;
    WorldPacket packet(CMSG_AREATRIGGER, 4);
    packet << row.depots[bot->GetTeamId()].trigger;
    bot->GetSession()->HandleAreaTriggerOpcode(packet);
    if (bot->HasAura(row.load.aura))
        return true;
    data.actedMs = 0;
    data.carrying = false;
    data.setOutMs = now;
    ++data.taken;
    // The sources fill again on their own: every one is worth a look
    data.looked = 0;
    data.source = Visit::NO_SOURCE;
    data.passed.Clear();
    Note(bot, data, "taken", "load", data.taken);
    return true;
}

bool NewRpgOutdoorPvpAction::EndOverdue(PlayerbotAI* botAI)
{
    Visit const* const data = VisitOf(botAI);
    if (!data || data->area >= Objectives::Area::Count)
        return false;
    if (Objectives::AreaRow const& row = Objectives::RowOf(data->area); row.work == Objectives::Work::Carry)
    {
        // Where the next load is, is the visit's own ticks'
        Objectives::CarryFacts carry = CarryFactsOf(botAI->GetBot(), *data, row, Now());
        carry.loadInSight = true;
        Objectives::CarryVerdict const verdict = Objectives::JudgeCarry(carry);
        if (verdict.step != Objectives::CarryStep::End)
            return false;
        RpgStatus::End(botAI, verdict.outcome, {.word = verdict.word});
        return true;
    }
    // The point's result and the bar's rest are the visit's own ticks'
    Objectives::RunFacts facts = FactsOf(botAI->GetBot(), *data, Now());
    facts.owner.reset();
    facts.locked = false;
    facts.stillMs = 0;
    Objectives::Verdict const verdict = Objectives::Judge(facts);
    if (verdict.step != Objectives::Step::End)
        return false;
    RpgStatus::End(botAI, verdict.outcome, {.word = verdict.word});
    return true;
}

void NewRpgOutdoorPvpAction::EndVisit(PlayerbotAI* botAI, Visit const& data, StatusEnd::Outcome outcome,
                                      char const* word)
{
    if (data.area >= Objectives::Area::Count)
        return;
    std::string_view const end = word ? word : StatusEnd::Word(outcome);
    Note(botAI->GetBot(), data, "end", end, data.taken);
    if (!StatusEnd::Judged(outcome))
        return;
    Objectives::AreaMemory& memory = botAI->objectiveMemory.Of(data.area);
    memory.leftMs = Now();
    if (Objectives::Failed(outcome, end))
        memory.failedMs = memory.leftMs;
}

void NewRpgOutdoorPvpAction::OnDeath(Player* player)
{
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(player);
    Visit* const data = botAI ? VisitOf(botAI) : nullptr;
    if (!data || !data->arrivedMs || data->deaths == std::numeric_limits<uint8>::max())
        return;
    // A Carry visit's place is its whole zone: a carrier can be met anywhere on its way
    Objectives::AreaRow const& row = Objectives::RowOf(data->area);
    if (row.work == Objectives::Work::Carry ? player->GetZoneId() == row.zone
                                            : Inside(player, row, data->point, DEATH_SHARE))
        ++data->deaths;
}

bool NewRpgOutdoorPvpAction::KeepsOnFoot(PlayerbotAI* botAI)
{
    Visit const* const data = VisitOf(botAI);
    return data && data->area < Objectives::Area::Count &&
           Inside(botAI->GetBot(), Objectives::RowOf(data->area), data->point, INSIDE_SHARE);
}
