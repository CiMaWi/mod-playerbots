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
#include <optional>
#include <variant>

#include "CheckMountStateAction.h"
#include "MountRules.h"
#include "NewRpgStatusEnd.h"
#include "ObjectiveBoard.h"
#include "ObjectiveCatalog.h"
#include "ObjectiveMemory.h"
#include "ObjectiveRunRules.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "Timer.h"

namespace
{
using Visit = NewRpgInfo::OutdoorPvP;

constexpr float INSIDE_SHARE = 0.9f;    // of the radius: within it the bot counts as inside (the core measures in 3D)
constexpr float ARRIVE_SHARE = 0.5f;    // the walk ends this near the point
constexpr float SPOT_MIN_SHARE = 0.1f;  // a spot lies this far from the point at least, and at most
constexpr float SPOT_MAX_SHARE = 0.6f;
constexpr int SPOT_TRIES = 4;
constexpr uint32 LOOK_MS = 1000;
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
                ++data.taken;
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

    std::optional<Objectives::AreaState> const area = ObjectiveBoard::See(botAI, row.area);
    // What it remembers of a lock may have run out: only the zone's own sign counts
    data.locked = area && area->locked && bot->GetZoneId() == row.zone;
    data.owner = area ? area->points[data.point].owner : std::nullopt;
    if (!inside)
        return;
    std::optional<ObjectiveBoard::Reading> const reading = ObjectiveBoard::ReadPoint(row.area, data.point);
    if (!reading)
        return;
    data.owner = reading->owner;
    uint8 const side = static_cast<uint8>(bot->GetTeamId());
    if (reading->owner != side && !data.workedMs)
        data.workedMs = now;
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
        Objectives::ChoosePoint(row, ObjectiveBoard::See(botAI, row.area).value_or(Objectives::AreaState()),
                                static_cast<uint8>(bot->GetTeamId()), facts);
    if (!best)
        return false;
    data.point = static_cast<uint8>(*best);
    data.inside = false;
    data.setOutMs = now;
    data.workedMs = data.progressMs = data.readMs = data.spotMs = 0;
    data.owner.reset();
    return true;
}

bool NewRpgOutdoorPvpAction::Hold(Visit& data, Objectives::AreaRow const& row, uint32 now)
{
    // The core counts no hidden player (Player::IsOutdoorPvPActive)
    if (bot->HasStealthAura())
        bot->RemoveAurasByType(SPELL_AURA_MOD_STEALTH);
    if (bot->HasInvisibilityAura())
        bot->RemoveAurasByType(SPELL_AURA_MOD_INVISIBILITY);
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

bool NewRpgOutdoorPvpAction::EndOverdue(PlayerbotAI* botAI)
{
    Visit const* const data = VisitOf(botAI);
    if (!data || data->area >= Objectives::Area::Count)
        return false;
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
    if (data.area >= Objectives::Area::Count || !StatusEnd::Judged(outcome))
        return;
    Objectives::AreaMemory& memory = botAI->objectiveMemory.Of(data.area);
    memory.leftMs = Now();
    if (Objectives::Failed(outcome, word ? word : ""))
        memory.failedMs = memory.leftMs;
}

void NewRpgOutdoorPvpAction::OnDeath(Player* player)
{
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(player);
    Visit* const data = botAI ? VisitOf(botAI) : nullptr;
    if (data && data->arrivedMs && data->deaths < std::numeric_limits<uint8>::max())
        ++data->deaths;
}

bool NewRpgOutdoorPvpAction::KeepsOnFoot(PlayerbotAI* botAI)
{
    Visit const* const data = VisitOf(botAI);
    return data && data->area < Objectives::Area::Count &&
           Inside(botAI->GetBot(), Objectives::RowOf(data->area), data->point, INSIDE_SHARE);
}
