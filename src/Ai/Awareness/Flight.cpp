/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "AiObjectContext.h"
#include "Awareness.h"
#include "AwarenessInternal.h"
#include "BotEvents.h"
#include "BotWatch.h"
#include "CombatRecord.h"
#include "Creature.h"
#include "EventLog.h"
#include "GameGraveyard.h"
#include "GenericSpellActions.h"
#include "LastSpellCastValue.h"
#include "Log.h"
#include "NewRpgStatusEnd.h"
#include "ObjectMgr.h"
#include "PathGenerator.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "SidePlan.h"
#include "SpecTableStrategy.h"
#include "SpellAuraEffects.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Steering.h"
#include "TestConstraints.h"
#include "Timer.h"
#include "TravelGraph.h"
#include "TravelLegRules.h"
#include "UpkeepRules.h"
#include "WalkChoiceRules.h"
#include "WalkWay.h"
#include "WaypointMgr.h"
#include "WorldLog.h"

namespace Awareness
{
bool CareStretch(PlayerbotAI* botAI)
{
    Store const* const store = botAI ? botAI->awareness.get() : nullptr;
    Player* const bot = botAI ? botAI->GetBot() : nullptr;
    if (!store || !bot || !bot->IsInWorld())
        return false;
    // One stretch, the newest start wins: a survived flight's end and its take's place (AS13), else the rise and the
    // death's place
    if (store->stretch.open)
        return AwarenessRules::InFlightStretch(
            store->stretch,
            AwarenessRules::StretchAt{getMSTime(), bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY()});
    AwarenessRules::CareFacts facts;
    facts.rose = store->rose;
    facts.sinceRiseSeconds = facts.rose ? getMSTimeDiff(store->roseMs, getMSTime()) / 1000 : 0;
    facts.sameMap = store->deathPlaced && store->deathMap == bot->GetMapId();
    facts.deathYards =
        AwarenessRules::PlanarDistance(store->deathX, store->deathY, bot->GetPositionX(), bot->GetPositionY());
    return AwarenessRules::InCareStretch(facts);
}

AfterFlight ReadAfterFlight(PlayerbotAI* botAI)
{
    AfterFlight read;
    Store const* const store = botAI ? botAI->awareness.get() : nullptr;
    Player* const bot = botAI ? botAI->GetBot() : nullptr;
    if (!store || !bot || !bot->IsInWorld())
        return read;
    read.careful = CareStretch(botAI);
    AwarenessRules::StretchAt const at{getMSTime(), bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY()};
    read.flight = AwarenessRules::AfterSurvivedFlight(store->stretch, at);
    if (read.flight)
        read.flightLeftMs = AwarenessRules::ROW_SECONDS * IN_MILLISECONDS - (at.nowMs - store->stretch.startMs);
    read.danger = AwarenessRules::OrderDangerAt(store->stretch, at);
    read.dangerMs = read.danger != AwarenessRules::DangerCause::None ? store->stretch.dangerMs : 0;
    return read;
}

namespace
{
// AS11b: the flight's entries live FLIGHT_LAPSE_MS and are renewed every FLIGHT_RENEW_MS, or at once on a change of
// the chasers or the trail's step; a bot whose updates stop is handed back by the lapse
constexpr std::uint32_t FLIGHT_LAPSE_MS = 2000;
constexpr std::uint32_t FLIGHT_RENEW_MS = 1000;
// AS27b: the flight's step runs on this clock at the bot's update, not at the AI's checks, which in a flight can come
// later than the lapse (the scheduler's fallback, a hold); the slow watch's ring is spaced alike
constexpr std::uint32_t FLIGHT_TICK_MS = 250;

// AS11b: the chasers now (AS.27), read again at each step: the creatures on the bot's PvE combat references, alive and
// not evading, each at its place with its home, its strike reach (its melee reach, or the distance it keeps to attack
// from range), the core's leash timer and the bot's last strike on it (kept from the take, which stands for the last
// strike; a joiner's is its first sight). One striking someone else than the bot or its minions gets no entry and no
// cost. `inReach`: the strike-reach entry of one that fights the bot is broken, the bot stands within that reach
// (AS12a's moment `fleeing in reach`); `nearest`: the nearest such chaser. AS12b (AS.36, tentative): the last strike is
// the core's own leash clock (Creature::GetLastLeashExtensionTime, whole seconds): any hostile spell or strike on the
// creature restarts it, a stun, fear or disorient extends it while it lasts. True on a change of the set
bool ReadChasers(Player* bot, Store& store, std::uint32_t nowMs, bool& inReach, Creature*& nearest)
{
    AwarenessRules::FlightChasers const before = store.flightChasers;
    AwarenessRules::FlightChasers& now = store.flightChasers;
    now.count = 0;
    inReach = false;
    nearest = nullptr;
    float nearestYards = 0.0f;
    std::int64_t const gameNow = GameTime::GetGameTime().count();
    bool changed = false;
    ObjectGuid const own = bot->GetGUID();
    for (auto const& [guid, ref] : bot->GetCombatManager().GetPvECombatRefs())
    {
        Unit* other = ref->GetOther(bot);
        Creature* creature = other ? other->ToCreature() : nullptr;
        if (!creature || !creature->IsAlive() || creature->IsInEvadeMode() || now.count >= now.units.size())
            continue;
        std::uint64_t const raw = creature->GetGUID().GetRawValue();
        AwarenessRules::FlightChaser& chaser = now.units[now.count];
        auto const keptEnd = before.units.begin() + before.count;
        auto const kept = std::find_if(before.units.begin(), keptEnd,
                                       [raw](AwarenessRules::FlightChaser const& one) { return one.guid == raw; });
        if (kept != keptEnd)
            chaser = *kept;
        else
        {
            Seen const seen = DescribeOne(bot, store, creature);
            chaser = AwarenessRules::FlightChaser{};
            chaser.guid = raw;
            Position const leash = LeashPoint(creature);
            chaser.homeX = leash.GetPositionX();
            chaser.homeY = leash.GetPositionY();
            chaser.lastStrikeMs = nowMs;
            chaser.costPerSecond = AwarenessRules::FlightCostEstimate(bot->getClass(), seen.rank, seen.levelDiff);
            changed = true;
        }
        bool const fought = chaser.fightsBot;
        Unit const* victim = creature->GetVictim();
        chaser.fightsBot = !victim || victim == bot || victim->GetCharmerOrOwnerGUID() == own;
        changed = changed || (kept != keptEnd && fought != chaser.fightsBot);
        chaser.x = creature->GetPositionX();
        chaser.y = creature->GetPositionY();
        // AS28 (AS.43): one the engine keeps at a spell's range strikes from that range, at its own pace
        Casting const casting = CastingOf(creature);
        chaser.reachYards = std::max(creature->GetMeleeRange(bot), casting.reachYards);
        chaser.casts = casting.casts;
        chaser.pace = creature->GetSpeed(MOVE_RUN);
        chaser.entersWater = creature->CanEnterWater();
        chaser.timerSeconds = creature->GetLeashTimer();
        std::int64_t const sinceMs =
            std::clamp<std::int64_t>((gameNow - creature->GetLastLeashExtensionTime()) * 1000, 0, nowMs);
        chaser.lastStrikeMs = nowMs - static_cast<std::uint32_t>(sinceMs);
        // The layer's measure of the entry (FlightEntriesOf: farther than the reach from the unit, planar)
        float const yards = bot->GetExactDist2d(creature);
        if (chaser.fightsBot && yards < chaser.reachYards)
        {
            inReach = true;
            if (!nearest || yards < nearestYards)
            {
                nearest = creature;
                nearestYards = yards;
            }
        }
        ++now.count;
    }
    return changed || now.count != before.count;
}

// AS12b (AS.36, tentative): the nearest chaser in strike reach is the bot's target while there is one, set without an
// attack (no Attack call, no strike: the core's leash clock is not touched), so a hinder row on the target reaches it;
// none in reach: no target
void AimAtChaser(PlayerbotAI* botAI, Player* bot, Unit* nearest)
{
    Value<Unit*>* const target = botAI->GetAiObjectContext()->GetValue<Unit*>("current target");
    if (target->Get() == nearest)
        return;
    target->Set(nearest);
    bot->SetSelection(nearest ? nearest->GetGUID() : ObjectGuid::Empty);
}

// AS12b (AS.27): what a ready spell does in the forecast, from its data in memory. A hostile spell strikes (restarts
// the timer) the nearest chaser that fights the bot, or each one within its radius around the bot; a root holds, a
// stun, fear or disorient holds and pauses (AwarenessRules::FlightTool); a speed aura on the bot is a Speed tool, a
// heal, a heal over time and an absorb a Health tool (damage reductions and immunities not counted)
void AddSpellTools(Player* bot, SpellInfo const* info, AwarenessRules::FlightChasers const& chasers,
                   std::size_t nearest, AwarenessRules::FlightTools& tools)
{
    std::uint32_t const duration = static_cast<std::uint32_t>(std::max(0, info->GetDuration()));
    float radius = 0.0f;
    bool hold = false;
    bool pause = false;
    float speed = 0.0f;
    double health = 0.0;
    for (SpellEffectInfo const& effect : info->GetEffects())
    {
        if (!effect.IsEffect())
            continue;
        if (effect.HasRadius())
            radius = std::max(radius, effect.CalcRadius(bot));
        int32 const value = std::max(0, effect.CalcValue(bot));
        if (effect.Effect == SPELL_EFFECT_HEAL)
            health += value;
        switch (effect.ApplyAuraName)
        {
            case SPELL_AURA_MOD_ROOT:
                hold = true;
                break;
            case SPELL_AURA_MOD_STUN:
            case SPELL_AURA_MOD_FEAR:
            case SPELL_AURA_MOD_CONFUSE:
                hold = pause = true;
                break;
            case SPELL_AURA_MOD_INCREASE_SPEED:
                speed = std::max(speed, value / 100.0f);
                break;
            case SPELL_AURA_SCHOOL_ABSORB:
                health += value;
                break;
            case SPELL_AURA_PERIODIC_HEAL:
                if (effect.Amplitude > 0)
                    health += static_cast<double>(value) * (duration / static_cast<std::uint32_t>(effect.Amplitude));
                break;
            default:
                break;
        }
    }
    if (!info->IsPositive())
    {
        AwarenessRules::FlightTool tool{
            hold ? AwarenessRules::FlightToolKind::Hold : AwarenessRules::FlightToolKind::Strike,
            0,
            hold ? duration : 0,
            0.0f,
            true,
            pause};
        for (std::size_t i = 0; i < chasers.count; ++i)
        {
            AwarenessRules::FlightChaser const& chaser = chasers.units[i];
            bool const inside = radius > 0.0f ? chaser.fightsBot && std::hypot(chaser.x - bot->GetPositionX(),
                                                                               chaser.y - bot->GetPositionY()) <= radius
                                              : i == nearest;
            tool.chaser = static_cast<std::uint8_t>(i);
            if (inside && !AwarenessRules::AddFlightTool(tools, tool))
                return;
        }
        return;
    }
    if (speed > 0.0f && duration > 0)
        AwarenessRules::AddFlightTool(
            tools, AwarenessRules::FlightTool{AwarenessRules::FlightToolKind::Speed, 0, duration, speed});
    if (health > 0.0 && bot->GetMaxHealth())
        AwarenessRules::AddFlightTool(tools,
                                      AwarenessRules::FlightTool{AwarenessRules::FlightToolKind::Health, 0, 0,
                                                                 static_cast<float>(health / bot->GetMaxHealth())});
}

// AS12b (AS.27, AS.28): the ready rows of the flight's purposes in the bot's table (a defensive, a heal of one, a
// hinder, a move tool to get away or free), each spell counted once as what it does; ready is the row's standing
// Known, an instant spell and no cooldown on it. A get-free row counts as the slow on the bot ending now. Read at the
// take, after each cast and on a change of the chasers, never per tick; no query. AS.48: a mounted bot rides, so a
// spell the core refuses to a rider is not ready (the flight's multiplier does not ask it either)
void ReadFlightTools(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t nowMs)
{
    store.flightTools = AwarenessRules::FlightTools{};
    LastSpellCast const& last = botAI->GetAiObjectContext()->GetValue<LastSpellCast&>("last spell cast")->Get();
    store.flightCastId = last.id;
    store.flightCastTime = static_cast<std::int64_t>(last.timer);
    SpecTableStrategy* const strategy = SpecTableStrategy::Of(botAI);
    if (!strategy)
        return;
    AwarenessRules::FlightChasers const& chasers = store.flightChasers;
    // AS13 (AS12b review): a one-target tool counts on the nearest chaser in strike reach only, as the gate and
    // AimAtChaser use it: the forecast holds what the bot can do now
    std::size_t nearest = chasers.count;
    float nearestYards = 0.0f;
    for (std::size_t i = 0; i < chasers.count; ++i)
    {
        float const yards =
            std::hypot(chasers.units[i].x - bot->GetPositionX(), chasers.units[i].y - bot->GetPositionY());
        if (chasers.units[i].fightsBot && yards < chasers.units[i].reachYards &&
            (nearest == chasers.count || yards < nearestYards))
        {
            nearest = i;
            nearestYards = yards;
        }
    }
    AiObjectContext* const context = botAI->GetAiObjectContext();
    spec::TableView const& view = strategy->Table();
    std::vector<uint32> counted;
    bool freed = false;
    for (std::size_t i = 0; i < view.count; ++i)
    {
        spec::Row const& row = view.rows[i];
        bool const getFree = row.kind == spec::Kind::MoveTool && row.purpose == spec::Purpose::Free;
        bool const purpose = row.kind == spec::Kind::Defensive || row.kind == spec::Kind::Shed ||
                             row.kind == spec::Kind::Control ||
                             (row.kind == spec::Kind::Heal &&
                              (row.scope == spec::HealScope::One || row.scope == spec::HealScope::Self)) ||
                             (row.kind == spec::Kind::MoveTool && row.purpose != spec::Purpose::Close);
        if (!purpose || (getFree && freed) || strategy->StandingAt(i, nowMs) != spec::Standing::Known)
            continue;
        CastSpellAction* const cast = dynamic_cast<CastSpellAction*>(context->GetAction(std::string(row.action)));
        uint32 const id = cast ? context->GetValue<uint32>("spell id", cast->getSpell())->Get() : 0;
        SpellInfo const* const info = id ? sSpellMgr->GetSpellInfo(id) : nullptr;
        if (!info || info->CalcCastTime(bot) > 0 || info->IsChanneled() || bot->GetSpellHistory()->HasCooldown(id) ||
            (bot->IsMounted() && !info->HasAttribute(SPELL_ATTR0_ALLOW_WHILE_MOUNTED)))
            continue;
        if (getFree)
        {
            freed = AwarenessRules::AddFlightTool(store.flightTools,
                                                  AwarenessRules::FlightTool{AwarenessRules::FlightToolKind::Free});
            continue;
        }
        if (std::find(counted.begin(), counted.end(), id) != counted.end())
            continue;
        counted.push_back(id);
        AddSpellTools(bot, info, chasers, nearest, store.flightTools);
    }
}

// The planar distance from (x, y) to the nearest home of a chaser that fights the bot; 0 with none
float NearestHome(AwarenessRules::FlightChasers const& chasers, float x, float y)
{
    float nearest = 0.0f;
    bool any = false;
    for (std::size_t i = 0; i < chasers.count; ++i)
        if (chasers.units[i].fightsBot)
        {
            float const yards = std::hypot(chasers.units[i].homeX - x, chasers.units[i].homeY - y);
            nearest = any ? std::min(nearest, yards) : yards;
            any = true;
        }
    return nearest;
}

// A flight row's place in the layer's one rank table
constexpr Steering::Rank SteeringRankOf(AwarenessRules::FlightRank rank)
{
    switch (rank)
    {
        case AwarenessRules::FlightRank::Home:
            return Steering::Rank::FlightHome;
        case AwarenessRules::FlightRank::Reach:
            return Steering::Rank::FlightReach;
        default:
            return Steering::Rank::FlightTrail;
    }
}

// WM13: a flight takes to water when that sheds every creature that chases it, to the nearest there is, and stays by
// it; from others it does not go in (Steering::KeepDry). A run past follows its route, water or not. A row `water` at
// the choice, amount the yards to it
void WaterOfFlight(PlayerbotAI* botAI, Player* bot, Store& store)
{
    AwarenessRules::FlightChasers const& chasers = store.flightEntryChasers;
    bool const sheds = !store.flightPassing && AwarenessRules::ShedByWater(chasers);
    Steering::KeepDry(botAI, !store.flightPassing && !sheds);
    if (!sheds)
    {
        store.flightWater.reset();
        return;
    }
    AwarenessRules::Spot const here{bot->GetPositionX(), bot->GetPositionY()};
    if (Steering::TouchesWater(bot))
    {
        if (!store.flightWater)
            store.flightWater = here;
        return;
    }
    if (store.flightWater && AwarenessRules::WaterServes(chasers, here, *store.flightWater))
        return;
    bool const told = store.flightWater.has_value();
    G3D::Vector3 const from(here.x, here.y, bot->GetPositionZ());
    store.flightWater = AwarenessRules::WaterToShed(
        chasers, here,
        [bot, &from](float angle, float yards)
        {
            // The water first, from above the bot's height: it is the cheaper question
            LiquidData const liquid = bot->GetMap()->GetLiquidData(
                bot->GetPhaseMask(), from.x + yards * std::cos(angle), from.y + yards * std::sin(angle), from.z + 2.0f,
                bot->GetCollisionHeight(), {});
            if (liquid.Status == LIQUID_MAP_NO_WATER)
                return false;
            SteeringRules::GroundAnswer const answer = Steering::GroundAt(bot, from, angle, yards);
            return SteeringRules::Passes(answer, yards) &&
                   Steering::SwimsAt(bot, answer.endX, answer.endY, answer.endZ);
        });
    if (store.flightWater && !told)
        EventLog::Emit(bot, EventLog::EventType::Retreat, "water", chasers.count,
                       static_cast<int64>(std::lround(AwarenessRules::PlanarDistance(
                           here.x, here.y, store.flightWater->x, store.flightWater->y))));
}

// awareness-8 BA1b: the ground of a way is asked in pieces of at most this length, each one's end for deep water
constexpr float WAY_PIECE_YARDS = 6.0f;

// How many yards the floor leads along `route` from the bot, up to all of it, through no water to swim in when the
// flight keeps dry; 0 when so far it leads at its height into a circle (AwarenessRules::WayShut)
float GroundLeads(Player* bot, std::span<AwarenessRules::Spot const> route, bool dry,
                  AwarenessRules::FlightChasers const& chasers, AwarenessRules::WayCircles const& circles, float pace)
{
    G3D::Vector3 at(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
    std::vector<AwarenessRules::Spot> places{AwarenessRules::Spot{at.x, at.y}};
    std::vector<float> heights{at.z};
    float led = 0.0f;
    bool ends = false;
    for (std::size_t i = 1; i < route.size() && !ends; ++i)
    {
        float const yards = AwarenessRules::PlanarDistance(route[i - 1].x, route[i - 1].y, route[i].x, route[i].y);
        float const angle = std::atan2(route[i].y - route[i - 1].y, route[i].x - route[i - 1].x);
        int const pieces = static_cast<int>(std::ceil(yards / WAY_PIECE_YARDS));
        for (int piece = 0; piece < pieces && !ends; ++piece)
        {
            float const length = yards / static_cast<float>(pieces);
            SteeringRules::GroundAnswer const answer = Steering::GroundAt(bot, at, angle, length);
            if (answer.status != SteeringRules::Ground::Floor ||
                (dry && Steering::SwimsAt(bot, answer.endX, answer.endY, answer.endZ)))
            {
                ends = true;
                break;
            }
            ends = !SteeringRules::Passes(answer, length);
            led += ends ? answer.reached : length;
            at = G3D::Vector3(answer.endX, answer.endY, answer.endZ);
            places.push_back(AwarenessRules::Spot{at.x, at.y});
            heights.push_back(at.z);
        }
    }
    return AwarenessRules::WayShut(places, chasers, circles.List(), pace, heights) ? 0.0f : led;
}

// awareness-8 BA1b (BA.1): the flight looks round for a free way (AwarenessRules::FreeWay) at its first entries, and
// again, FLIGHT_LOOK_MS after the last look at the soonest, once a creature that does not chase the bot has the rest of
// the way or the ground ended it (groundEnded, or awareness-9 BE10: the bot is at the end of a way the ground ends,
// AwarenessRules::WayEnded). The way becomes the flight's trail; none at the first look leaves the trail back, none
// later leaves no trail, for the way is shut. A run past and a flight to water keep their own way. True when it looked:
// a row `way`, amount the seconds since the take
bool LookRound(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t nowMs, bool groundEnded)
{
    using namespace AwarenessRules;
    if (store.flightPassing || store.flightWater || !TestConstraints::LooksForWay(botAI->testConstraints) ||
        !MayLook(store.flightLook, nowMs))
        return false;
    PerfMonitorScope const scope(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_VALUE, "awareness way")
                                                          : nullptr);
    WayAsk ask;
    ask.here = Spot{bot->GetPositionX(), bot->GetPositionY()};
    ask.mapId = bot->GetMapId();
    ask.takeMs = store.flight.takeMs;
    ask.pace = bot->GetSpeed(MOVE_RUN);
    ask.step = store.flightTrailStep;
    if (!TestConstraints::TakesShortWay(botAI->testConstraints))
        ask.leastYards = FREE_WAY_YARDS;
    FlightChasers const& chasers = store.flightEntryChasers;
    // A creature on another floor shuts a way only where the way's ground comes to its height
    WayCircles const circles = WayCirclesOf(Read(botAI, false));
    WayCircles const level = LevelWith(circles, bot->GetPositionZ());
    bool const dry = !ShedByWater(chasers) && !bot->IsInWater();
    auto const leads = [&](std::span<Spot const> route)
    { return GroundLeads(bot, route, dry, chasers, circles, ask.pace); };
    if (store.flightLook.done && !groundEnded && !WayEnded(store.flightLook, store.flightTrail, ask.here.x, ask.here.y))
    {
        WayBack const rest = WayBackOf(ask, store.flightTrail);
        std::span<Spot const> const route(rest.route.data(), rest.count);
        if (!WayShut(route, chasers, level.List(), ask.pace) &&
            (!WayShut(route, chasers, circles.List(), ask.pace) || leads(route) + FREE_WAY_SLACK_YARDS >= rest.yards))
            return false;
    }
    FreeWayAnswer const way = FreeWay(ask, store.flightTrail, chasers, level.List(), leads);
    if (way.kind == WayKind::Look || way.kind == WayKind::Short || (way.kind == WayKind::None && store.flightLook.done))
    {
        store.flightTrail = way.trail;
        store.flightTrailStep = 0;
    }
    store.flightLook = FlightLook{true, way.kind, nowMs, ask.here};
    EventLog::Emit(bot, EventLog::EventType::Retreat, "way", WayRowId(way),
                   getMSTimeDiff(store.flight.takeMs, nowMs) / 1000);
    return true;
}

// AS.26's entries (AwarenessRules::FlightEntriesOf) onto the layer as Source::Flight, at most the layer's list
void SetFlightEntries(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t nowMs)
{
    AwarenessRules::FlightEntries flight;
    // AS29: once no creature fights the bot, the last chasers' entries go on, so it keeps moving through the quiet
    // second
    auto const last = store.flightChasers.units.begin() + store.flightChasers.count;
    if (std::any_of(store.flightChasers.units.begin(), last,
                    [](AwarenessRules::FlightChaser const& one) { return one.fightsBot; }))
        store.flightEntryChasers = store.flightChasers;
    WaterOfFlight(botAI, bot, store);
    LookRound(botAI, bot, store, nowMs, false);
    AwarenessRules::Spot const here{bot->GetPositionX(), bot->GetPositionY()};
    AwarenessRules::FlightEntriesOf(flight, store.flightEntryChasers, store.flightTrail, store.flightTrailStep,
                                    bot->GetMapId(), store.flight.takeMs, 0, store.flightPassing ? &here : nullptr,
                                    store.flightWater ? &*store.flightWater : nullptr);
    std::array<SteeringRules::Entry, SteeringRules::LIST_MAX> entries{};
    std::size_t const count = std::min<std::size_t>(flight.count, entries.size());
    for (std::size_t i = 0; i < count; ++i)
    {
        AwarenessRules::FlightEntry const& from = flight.entries[i];
        SteeringRules::Entry& to = entries[i];
        to.anchor = from.anchor == AwarenessRules::FlightAnchor::Unit ? SteeringRules::Anchor::Unit
                                                                      : SteeringRules::Anchor::Point;
        to.unitId = from.unitId;
        to.x = from.x;
        to.y = from.y;
        to.kind = from.kind == AwarenessRules::FlightKind::Within     ? SteeringRules::Kind::Within
                  : from.kind == AwarenessRules::FlightKind::AwayFrom ? SteeringRules::Kind::AwayFrom
                                                                      : SteeringRules::Kind::FartherThan;
        to.range = from.range;
        to.rank = Steering::RankValue(SteeringRankOf(from.rank));
        to.source = Steering::SourceValue(Steering::Source::Flight);
    }
    Steering::Set(botAI, Steering::Source::Flight, entries.data(), count, FLIGHT_LAPSE_MS);
    store.flightSetMs = nowMs;
}

// AS27b: the layer's last step, when it is the flight's (it states that the bot flees). The fresh creatures its step
// enters become pulls, each once, with its head start from where the step passes it (AS.41: its run pace against the
// bot's); the nearest pass is kept for the `moves` row. True when the ground left the fleeing bot no way (AS.39): the
// flight ends `ground` in this tick; so does one on no ground (no polygon under it: no step the layer can order). A bot
// that cannot move reports CannotMove, never either
bool ReadFlightStep(Player* bot, Store& store, SteeringRules::Report const* report, std::uint32_t nowMs)
{
    store.flightNoGround = report && report->state == SteeringRules::State::NoGround;
    if (!report || !report->flees)
        return false;
    for (std::size_t i = 0; i < report->enteredCount; ++i)
    {
        SteeringRules::Entered const& entered = report->entered[i];
        store.flightNearest = store.flightNearest < 0.0f ? entered.yards : std::min(store.flightNearest, entered.yards);
        auto known = [&entered](AwarenessRules::FlightChasers const& list)
        {
            auto const end = list.units.begin() + list.count;
            return std::find_if(list.units.begin(), end, [&entered](AwarenessRules::FlightChaser const& one)
                                { return one.guid == entered.id; }) != end;
        };
        if (store.flightPulls.count >= store.flightPulls.units.size() || known(store.flightPulls) ||
            known(store.flightChasers))
            continue;
        Creature* creature = ObjectAccessor::GetCreature(*bot, ObjectGuid(entered.id));
        if (!creature || !creature->IsAlive())
            continue;
        Seen const seen = DescribeOne(bot, store, creature);
        AwarenessRules::FlightChaser& pull = store.flightPulls.units[store.flightPulls.count++];
        pull = AwarenessRules::FlightChaser{};
        pull.guid = entered.id;
        pull.x = creature->GetPositionX();
        pull.y = creature->GetPositionY();
        Position const leash = LeashPoint(creature);
        pull.homeX = leash.GetPositionX();
        pull.homeY = leash.GetPositionY();
        pull.reachYards = std::max(creature->GetMeleeRange(bot), CastingOf(creature).reachYards);
        pull.timerSeconds = creature->GetLeashTimer();
        pull.lastStrikeMs = nowMs;
        pull.costPerSecond = AwarenessRules::FlightCostEstimate(bot->getClass(), seen.rank, seen.levelDiff);
        pull.catchMs =
            AwarenessRules::FlightCatchMs(entered.yards, pull.reachYards, creature->GetSpeed(MOVE_RUN), entered.casts);
        ++store.flightPulled;
    }
    return report->state == SteeringRules::State::NoWay || report->state == SteeringRules::State::NoGround;
}

// The forecast with the pulls it counts now (AS.41)
AwarenessRules::FlightForecast FlightForecastNow(Player* bot, Store const& store, std::uint32_t nowMs)
{
    AwarenessRules::FlightChasers const pulls =
        AwarenessRules::PullsLive(store.flightPulls, store.flightChasers, nowMs);
    return AwarenessRules::ForecastFlight(store.flightChasers, BotFlightSelf(bot), store.flightTools, nowMs, &pulls);
}

// AZ12: the turn asked (AwarenessRules::JudgeTurn) on the open fight as the leave reads it now (FightInputOf), its
// members from a picture read here (Read, strict). A turn makes the nearest of the `fighting` chasers that fight the
// bot the target the end gives back
bool TurnNow(PlayerbotAI* botAI, Player* bot, Store& store, std::uint8_t fighting)
{
    std::uint64_t aim = 0;
    float nearest = 0.0f;
    for (std::size_t i = 0; i < store.flightChasers.count; ++i)
    {
        AwarenessRules::FlightChaser const& chaser = store.flightChasers.units[i];
        float const yards = std::hypot(chaser.x - bot->GetPositionX(), chaser.y - bot->GetPositionY());
        if (chaser.fightsBot && (!aim || yards < nearest))
        {
            aim = chaser.guid;
            nearest = yards;
        }
    }
    if (!aim)
        return false;
    Read(botAI, true);
    std::array<std::uint64_t, AwarenessRules::FIGHT_MEMBERS_MAX> memberGuids{};
    store.flightTurn = AwarenessRules::JudgeTurn(FightInputOf(bot, store, store.fightAnswer.why, memberGuids),
                                                 store.fightStand, fighting, store.flightUnfightable);
    if (store.flightTurn.turns)
        store.flightTarget = aim;
    return store.flightTurn.turns;
}

// AS15 (INTERFACE.md §19.5): the recovery's net under the test constraint shortgiveup (a case sees the net's end in
// seconds; the net's own length is RECOVER_NET_SECONDS)
constexpr std::uint32_t RECOVER_SHORT_NET_MS = 20 * 1000;
}  // namespace

// AS.30: grouped bots, instances and bots with a player keep what they had; a battleground's and a real player's bot
// has no recovery (as RecoverFactsOf reads it)
bool RecoversHere(PlayerbotAI* botAI, Player* bot) { return !SidePlans::InMatch(bot) && !botAI->HasGameClientMaster(); }

// The `decision recover` row (AS15): choice begin or the end's word, reason what began it, value the seconds since
// its begin; the alternatives health and a mana user's mana in %
void RecoveryRow(Player* bot, std::string_view choice, AwarenessRules::RecoverFrom from, std::uint32_t seconds)
{
    WorldLogFormat::Alternatives alternatives;
    alternatives.Add({"health", bot->GetHealthPct()});
    if (std::uint32_t const maxMana = bot->GetMaxPower(POWER_MANA))
        alternatives.Add(
            {"mana", 100.0f * static_cast<float>(bot->GetPower(POWER_MANA)) / static_cast<float>(maxMana)});
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Recover, choice, AwarenessRules::RecoverWord(from),
                       static_cast<float>(seconds), alternatives, 0);
}

namespace
{
// AS15 (AS.30, AS.58; INTERFACE.md §19.5): the recovery's step at every update of a bot whose recovery is due or runs
// (PlayerbotAI's flight line; OnFlightTick while it does not flee): a due one begins at the combat flag's fall, a
// running one ends at death, a fight, rested (Upkeep::RestFull) or the net. A begin arms the layer's watch (a rise's
// begin and its row wait for this first update alive), an end moves the careful stretch's clock (StretchAtRecoveryEnd)
void RecoveryTick(PlayerbotAI* botAI, Player* bot, Store& store)
{
    if (!AwarenessRules::RecoveryLive(store.recovery))
        return;
    AwarenessRules::RecoverNow now;
    now.nowMs = getMSTime();
    if (TestConstraints::GiveUpShortened(botAI->testConstraints))
        now.netMs = RECOVER_SHORT_NET_MS;
    now.dead = !bot->IsAlive();
    now.inCombat = bot->IsInCombat();
    now.attacked = !bot->getAttackers().empty();
    std::uint32_t const maxMana = bot->GetMaxPower(POWER_MANA);
    now.full = Upkeep::RestFull(bot->GetHealthPct(), maxMana ? Upkeep::REST_FULL_PERCENT *
                                                                   static_cast<float>(bot->GetPower(POWER_MANA)) /
                                                                   static_cast<float>(maxMana)
                                                             : -1.0f);
    AwarenessRules::RecoverStepOut const out = AwarenessRules::RecoveryStep(store.recovery, now);
    if (out.begun || out.riseBegun)
        RecoveryRow(bot, "begin", out.from, 0);
    if (out.end != AwarenessRules::RecoverEnd::None)
    {
        store.recoverArm = false;
        RecoveryRow(bot, AwarenessRules::RecoverWord(out.end), out.from, out.seconds);
        AwarenessRules::StretchAtRecoveryEnd(store.stretch, out, now.nowMs);
        return;
    }
    if (out.begun || store.recoverArm)
    {
        store.recoverArm = false;
        Steering::Recover(botAI);
    }
}

// The end (AS11b, INTERFACE.md §19.2): the layer's source cleared, the `Retreat` row (the word of FlightNext; id the
// yards walked | seconds << 16, amount the health lost in % of the maximum, all of it at a death), AS.26's watch row
// `pressed` for a flight the layer was pressed in, the held stances back, the moments cleared, the end as a
// `decision fight` row (choice the end's word, reason flight, of `turned` what changed (TurnWhy), value the seconds
// since the take, ref the chasers left). `ground`, `bound` (AS29) and `spot` (AZ21d): the bot turns, its target back
// (else the nearest chaser that fights it), and the fight is judged again with the chasers left: `stay` (scope Fled)
// where FlightClosed forbids another flight, else as any moment of the fight. No engine changes. `turned` (AS29b,
// AS.46) does the same with the turn's aim as the target; its decision row's alternatives are the leave's figures at
// the turn (AZ12), and it opens no careful stretch (AfterFlight)
void EndFlight(PlayerbotAI* botAI, Player* bot, Store& store, AwarenessRules::FlightOutcome end)
{
    // AS15 (AS.58): a reset begins the recovery, ground, bound, turned and spot mark it due (it begins at the combat
    // flag's fall), a death drops it. A reset's stay is set before the flight's entries go (Steering::Recover, when a
    // creature is near), so the layer does not hand the bot back and wake it in between. Its row follows the end's
    bool recoveryBegun = false;
    if (RecoversHere(botAI, bot))
    {
        bool const opensStretch =
            (end == AwarenessRules::FlightOutcome::Reset || end == AwarenessRules::FlightOutcome::Ground ||
             end == AwarenessRules::FlightOutcome::Bound || end == AwarenessRules::FlightOutcome::Spot) &&
            !store.flightNoGround && !(store.flightPassing && end == AwarenessRules::FlightOutcome::Reset);
        AwarenessRules::RecoveryAtEnd(store.recovery, end, opensStretch, getMSTime());
        recoveryBegun = store.recovery.on;
        if (recoveryBegun)
            Steering::Recover(botAI);
    }
    else
        store.recovery = AwarenessRules::Recovery{};
    Steering::Clear(botAI, Steering::Source::Flight);
    std::uint32_t const lowest = end == AwarenessRules::FlightOutcome::Died ? 0 : store.fleeLowestHealth;
    EventLog::Emit(bot, EventLog::EventType::Retreat, AwarenessRules::Word(end),
                   AwarenessRules::RetreatEndId(store.fleeWalked, getMSTimeDiff(store.flight.takeMs, getMSTime())),
                   AwarenessRules::RetreatLostPct(store.fleeStartHealth, lowest, bot->GetMaxHealth()));
    // AS27b (F1 settled 2): with every end, the turns of more than 90 degrees, the creatures pulled and the nearest
    // pass
    EventLog::Emit(bot, EventLog::EventType::Retreat, "moves",
                   AwarenessRules::RetreatMovesId(store.flightWatch.turns, store.flightPulled),
                   AwarenessRules::RetreatNearestAmount(store.flightNearest));
    // AS31: what the flight used, for every bot: a row per spell (id the spell, amount its casts)
    for (std::size_t i = 0; i < store.flightCasts.count; ++i)
        EventLog::Emit(bot, EventLog::EventType::Retreat, "tool", store.flightCasts.spells[i],
                       store.flightCasts.casts[i]);
    if (store.flightPressed)
        EventLog::Emit(bot, EventLog::EventType::Retreat, "pressed", store.flightPressed,
                       static_cast<int64>(store.flightPressedAway));
    EncounterHelpers::SetMinionStancesForHold(bot, false, store.stances);
    store.stances.clear();
    store.fleeing = false;
    store.fightFlightEnd = AwarenessRules::KeptEnd(store.fightFlightEnd, end);
    store.lastFlight.end = end;
    // AS13 (AS.29): every end the bot survives where the layer found ground opens the careful stretch at the take's
    // place; a flight taken in it raises danger once (the `Retreat danger` row: id the cause, amount the seconds from
    // the stretch's start to this take). No order ends here: callers read the danger (ReadAfterFlight)
    AwarenessRules::FlightSeen seen;
    seen.take = AwarenessRules::StretchAt{store.flight.takeMs, store.fleeMapId, store.takeX, store.takeY};
    seen.end = AwarenessRules::StretchAt{getMSTime(), bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY()};
    seen.outcome = end;
    seen.noGround = store.flightNoGround;
    seen.passing = store.flightPassing;
    std::uint32_t const stretchMs = store.stretch.startMs;
    AwarenessRules::DangerCause const danger = AwarenessRules::AfterFlight(store.stretch, seen);
    if (danger != AwarenessRules::DangerCause::None)
    {
        EventLog::Emit(bot, EventLog::EventType::Retreat, "danger", static_cast<uint32>(danger),
                       static_cast<int64>(getMSTimeDiff(stretchMs, store.flight.takeMs) / 1000));
        // Logic cost LG17: the order reads this danger at its next look (ReadAfterFlight): the bot looks at once. The
        // dangers RaiseOrderDanger raises need no wake: each of its callers ends the order in the same check
        botAI->Notify(BotEvents::Work);
    }
    float const flightSeconds = static_cast<float>(getMSTimeDiff(store.flight.takeMs, getMSTime()) / 1000);
    float const worth = static_cast<float>(WorthNow(GET_PLAYERBOT_AI(bot)));
    if (end == AwarenessRules::FlightOutcome::Turned)
        // AZ12: the leave's figures at the turn (`theirs` in the place of its `cd`), the reason what changed
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Fight, AwarenessRules::Word(end),
                           AwarenessRules::Word(store.flightTurn.why), flightSeconds,
                           {{"stay", static_cast<float>(store.flightTurn.fight.stayEnd)},
                            {"leave", static_cast<float>(store.flightTurn.fight.leaveEnd)},
                            {"worth", worth},
                            {"theirs", static_cast<float>(Figure(store.flightTurn.fight.theirs))},
                            {"share", static_cast<float>(store.flightTurn.share)}},
                           store.flightChasers.count);
    else
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Fight, AwarenessRules::Word(end), "flight", flightSeconds,
                           {{"worth", worth}}, store.flightChasers.count);
    if ((end == AwarenessRules::FlightOutcome::Ground || end == AwarenessRules::FlightOutcome::Bound ||
         end == AwarenessRules::FlightOutcome::Turned || end == AwarenessRules::FlightOutcome::Spot) &&
        bot->IsAlive())
    {
        Unit* target = store.flightTarget ? ObjectAccessor::GetUnit(*bot, ObjectGuid(store.flightTarget)) : nullptr;
        if (!target || !target->IsAlive() || !bot->IsInCombatWith(target))
        {
            target = nullptr;
            float nearest = 0.0f;
            for (std::size_t i = 0; i < store.flightChasers.count; ++i)
            {
                AwarenessRules::FlightChaser const& chaser = store.flightChasers.units[i];
                Creature* creature =
                    chaser.fightsBot ? ObjectAccessor::GetCreature(*bot, ObjectGuid(chaser.guid)) : nullptr;
                if (!creature || !creature->IsAlive())
                    continue;
                float const yards = bot->GetExactDist2d(creature);
                if (!target || yards < nearest)
                {
                    target = creature;
                    nearest = yards;
                }
            }
        }
        if (target)
        {
            botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Set(target);
            bot->SetSelection(target->GetGUID());
        }
        JudgeOpenFight(bot, store, store.fightAnswer.why);
    }
    else  // AS13 (AS12b review): the chaser AimAtChaser set is no target after any other end
        AimAtChaser(botAI, bot, nullptr);
    store.moments = AwarenessRules::FleeMoments{};
    if (recoveryBegun)
        RecoveryRow(bot, "begin", store.recovery.from, 0);
}

// Where a flight may be taken by the rules of the leave (LeaveWaits, FightScope::Instance): a bot that may not flee
// runs past nobody
bool MayRunPast(PlayerbotAI* botAI, Player* bot)
{
    return TestConstraints::Retreats(botAI->testConstraints) && !botAI->HasGameClientMaster() && bot->GetMap() &&
           !bot->GetMap()->Instanceable();
}

// The `decision fight pass` row (AV6b): reason passing or refused, value the forecast's seconds until the last chaser
// resets, the alternatives the health it leaves and the chasers it counts, ref the creature that was run past
void PassRow(Player* bot, std::uint64_t creature, char const* reason, AwarenessRules::FlightForecast const& forecast)
{
    WorldLog::Decision(
        bot, WorldLogFormat::DecisionKind::Fight, "pass", reason, static_cast<float>(forecast.lastResetMs) / 1000.0f,
        {{"health", static_cast<float>(forecast.healthEnd * 100.0)}, {"chasers", static_cast<float>(forecast.chasing)}},
        ObjectGuid(creature).GetEntry());
}

}  // namespace

WalkChoiceRules::NoPast JudgeRunPast(PlayerbotAI* botAI, std::uint64_t creatureGuid, WayRoundRules::Way const& way,
                                     float& healthEnd)
{
    using WalkChoiceRules::NoPast;
    Player* const bot = botAI->GetBot();
    Store& store = OwnStore(botAI);
    if (store.fleeing || !MayRunPast(botAI, bot))
        return NoPast::Off;
    Picture const& picture = Look(botAI);
    // A creature the picture left out could stand on the way unseen
    if (AwarenessRules::ViewYards(picture) < WalkChoiceRules::LengthOf(way.points.data(), way.count))
        return NoPast::Short;
    std::int16_t const slot = AwarenessRules::SlotOf(picture, creatureGuid);
    Creature* const creature = ObjectAccessor::GetCreature(*bot, ObjectGuid(creatureGuid));
    if (slot == AwarenessRules::NOT_IN_PICTURE || !creature || !creature->IsAlive())
        return NoPast::Off;

    // Its call at its place and its formation, wherever that stands; then who could answer a call beside the way
    if (JoinersIn(bot, picture, slot).size)
        return NoPast::Helper;
    WayRoundRules::Spot const at{creature->GetPositionX(), creature->GetPositionY(), creature->GetPositionZ()};
    float const callYards = AssistRadius();
    bool const hidden = Hidden(bot);
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        Seen const& unit = picture.units[i];
        if (static_cast<std::int16_t>(i) == slot || unit.type != UnitType::Creature || unit.side != Side::Enemy ||
            (unit.busy != Busy::Idle && unit.busy != Busy::OnPath) ||
            !WalkChoiceRules::MayHelp(way, at, {unit.x, unit.y, unit.z}, callYards + unit.estimateRadius))
            continue;
        Creature const* const other = ObjectAccessor::GetCreature(*bot, ObjectGuid(unit.guid));
        if (other && AnswersUnsighted(creature, other, bot, hidden))
            return NoPast::Helper;
    }

    std::uint32_t const nowMs = getMSTime();
    Seen const seen = DescribeOne(bot, store, creature);
    Casting const casting = CastingOf(creature);
    AwarenessRules::FlightChaser chaser;
    chaser.guid = creatureGuid;
    chaser.x = at.x;
    chaser.y = at.y;
    Position const leash = LeashPoint(creature);
    chaser.homeX = leash.GetPositionX();
    chaser.homeY = leash.GetPositionY();
    chaser.reachYards = std::max(creature->GetMeleeRange(bot), casting.reachYards);
    chaser.casts = casting.casts;
    chaser.pace = creature->GetSpeed(MOVE_RUN);
    chaser.timerSeconds = creature->GetLeashTimer();
    chaser.costPerSecond = AwarenessRules::FlightCostEstimate(bot->getClass(), seen.rank, seen.levelDiff);
    // The tools that need no chaser (speed, health, a get-free); one that names a chaser counts from the take on
    store.flightChasers = AwarenessRules::FlightChasers{};
    ReadFlightTools(botAI, bot, store, nowMs);
    AwarenessRules::FlightForecast const forecast = AwarenessRules::ForecastPass(
        chaser, WalkChoiceRules::YardsTo(way, at), BotFlightSelf(bot), store.flightTools, nowMs);
    healthEnd = static_cast<float>(forecast.healthEnd);
    return AwarenessRules::PassBegins(forecast, CareStretch(botAI)) ? NoPast::None : NoPast::Health;
}

bool Fleeing(PlayerbotAI const* botAI) { return botAI && botAI->awareness && botAI->awareness->fleeing; }

AwarenessRules::FleeMoments Moments(PlayerbotAI const* botAI)
{
    return botAI && botAI->awareness ? botAI->awareness->moments : AwarenessRules::FleeMoments{};
}

bool TakeFlight(PlayerbotAI* botAI, FlightCause cause)
{
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    Store* store = botAI ? botAI->awareness.get() : nullptr;
    if (!bot || !store || !store->fightOpen || store->fleeing || !bot->IsInWorld() || !bot->IsAlive())
        return false;
    bool const carried = Steering::Carried(bot);
    if (!AwarenessRules::MayTakeFlight(store->fightFlightEnd, YardsFromTakes(bot, *store),
                                       cause == FlightCause::Unfightable, carried))
    {
        // The bot moved near a take since the answer: judged here it is `stay`, so LeaveWaits holds no engine rule
        if (cause == FlightCause::Lost && !carried)
            JudgeOpenFight(bot, *store, store->fightAnswer.why);
        return false;
    }
    PerfMonitorOperation* pmo =
        PerfMonitor::IsEnabled() ? sPerfMonitor.start(PERF_MON_VALUE, "awareness retreat", nullptr) : nullptr;
    std::uint32_t const nowMs = getMSTime();
    bool inReach = false;
    Creature* nearest = nullptr;
    store->flightChasers = AwarenessRules::FlightChasers{};
    ReadChasers(bot, *store, nowMs, inReach, nearest);
    ReadFlightTools(botAI, bot, *store, nowMs);
    AwarenessRules::FlightForecast const forecast =
        AwarenessRules::ForecastFlight(store->flightChasers, BotFlightSelf(bot), store->flightTools, nowMs);
    // AV.42: at the notice only survival is asked; the reserve decided the beginning. Nobody after it: no flight
    bool const passes = cause == FlightCause::Passing;
    std::uint64_t const passed = store->passCreature;
    if (passes && (!forecast.chasing || !forecast.lives || !MayRunPast(botAI, bot)))
    {
        PassRow(bot, passed, "refused", forecast);
        if (pmo)
            pmo->finish();
        return false;
    }
    // AS.27: a flight the bot would not live through is not taken; it fights on, the answer stay until the next moment
    // judges again. The engine rule's leave (Unfightable) has no fight to stay in
    if (cause == FlightCause::Lost && !AwarenessRules::TakesFlight(store->fightAnswer, forecast))
    {
        store->fightAnswer.verdict = AwarenessRules::FightVerdict::Stay;
        EventLog::Emit(bot, EventLog::EventType::Retreat, "refused", forecast.chasing,
                       AwarenessRules::RetreatRefusedAmount(forecast.healthEnd, store->fightAnswer.stayEnd,
                                                            store->fightAnswer.theirs, WorthNow(botAI)));
        if (pmo)
            pmo->finish();
        return false;
    }
    Unit const* target = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
    store->flightTarget = target ? target->GetGUID().GetRawValue() : bot->GetTarget().GetRawValue();
    store->flight = AwarenessRules::FlightClock{};
    store->flight.takeMs = nowMs;
    store->flight.chaserCount = forecast.chasing;
    // The trail as kept at the take: the flight's own way adds no point to it (KeepTrail skips a fleeing bot). A run
    // past heads on along its route
    store->flightPassing = passes;
    store->flightWater.reset();
    store->flightTrail = passes ? store->passAhead : store->trail;
    store->flightTrailStep =
        passes ? 0 : AwarenessRules::FlightTrailStep(store->flightTrail, 0, bot->GetPositionX(), bot->GetPositionY());
    store->flightLook = AwarenessRules::FlightLook{};
    store->flightHomeYards = NearestHome(store->flightChasers, bot->GetPositionX(), bot->GetPositionY());
    store->flightPressed = 0;
    store->flightPressedAway = 0;
    store->flightCasts = AwarenessRules::FlightCasts{};
    store->flightNoGround = false;
    store->flightPulls = AwarenessRules::FlightChasers{};
    store->flightPulled = 0;
    store->flightNearest = -1.0f;
    store->flightWatch = AwarenessRules::WatchFrom(bot->GetPositionX(), bot->GetPositionY(), nowMs);
    store->flightTickMs = nowMs;
    store->flightFoughtMs = nowMs;
    store->flightEntryChasers = AwarenessRules::FlightChasers{};
    store->flightUnfightable = cause == FlightCause::Unfightable;
    store->flightTurnAskMs = nowMs;
    store->flightTurn = AwarenessRules::TurnAnswer{};
    // AU3c: what the fight's lesson reads, the side's health and the leave's price of what stood
    AwarenessRules::NoteTake(
        store->lastFlight, AwarenessRules::SidePct(bot->GetHealthPct(), store->fightPetShare, FightPetPct(bot, *store)),
        store->fightAnswer.theirs);
    store->fleeing = true;
    store->fleeMapId = bot->GetMapId();
    store->fleeLastX = bot->GetPositionX();
    store->fleeLastY = bot->GetPositionY();
    store->takeX = store->fleeLastX;
    store->takeY = store->fleeLastY;
    store->fightTakes.push_back({store->fleeMapId, store->takeX, store->takeY});
    store->fleeWalked = 0.0f;
    store->fleeStartHealth = bot->GetHealth();
    store->fleeLowestHealth = store->fleeStartHealth;

    // The stop (AW.56): the attack, the casts (Auto Shot too), the target; the pets and guardians with pet controls
    // called back and held passive (their stances kept). The ban on every action stays (a strike restarts a timer)
    bot->AttackStop();
    bot->InterruptNonMeleeSpells(true);
    botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Set(nullptr);
    bot->SetSelection(ObjectGuid::Empty);
    // A minion already passive is not held, but may strike on an order: every one is called back
    EncounterHelpers::CallBackPets(bot);
    EncounterHelpers::SetMinionStancesForHold(bot, true, store->stances);
    // AS30: a flight taken before the fight reached the combat engine enters it now, without the engine rule's attack
    // (the flight holds the rule at leaving), so its tools run as in any flight and its target is kept; whatever the
    // take's end, the ends leave the engine as they leave a flight taken in combat
    if (botAI->GetState() == BOT_STATE_NON_COMBAT)
        botAI->ChangeEngine(BOT_STATE_COMBAT);
    // The layer moves the bot from here on: the flight issues no move of its own (INTERFACE.md §19.2). AS27b: its first
    // step is taken now (the next update would take it), so the forecast counts the creatures that step's way enters
    SetFlightEntries(botAI, bot, *store, nowMs);
    Steering::Update(botAI, bot);
    bool const noWay = ReadFlightStep(bot, *store, Steering::Read(botAI), nowMs);
    AwarenessRules::FlightForecast const pulled = FlightForecastNow(bot, *store, nowMs);
    AimAtChaser(botAI, bot, nearest);
    store->flight.boundMs = AwarenessRules::FlightBoundOf(store->flightChasers, pulled.lastResetMs);

    // The take row's amount: the forecast's seconds until the last chaser resets, the flight's expected length
    EventLog::Emit(bot, EventLog::EventType::Retreat, "take", pulled.chasing,
                   static_cast<int64>(std::lround(pulled.lastResetMs / 1000.0)));
    if (passes)
        PassRow(bot, passed, "passing", pulled);
    // Judged once more under the flight it answers stay (scope Fled), so the trigger reads only the answer
    JudgeOpenFight(bot, *store, store->fightAnswer.why);
    store->moments = AwarenessRules::MomentsOf(AwarenessRules::FleeFacts{true, inReach});
    // AS.39: no way on the ground, and the flight ends `ground` at once. AT.7: the forecast with the first step's pulls
    // ends nothing (the take's gate was TakesFlight's); it gives the take row and the bound
    if (noWay)
        EndFlight(botAI, bot, *store, AwarenessRules::FlightOutcome::Ground);
    if (pmo)
        pmo->finish();
    return true;
}

void KeepTrail(PlayerbotAI* botAI)
{
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot || !bot->IsInWorld() || !bot->IsAlive() || bot->IsInFlight() || bot->GetTransport())
        return;
    // AU12b: from the first check after the login, so a bot that fights at once knows the way it came
    Store& store = OwnStore(botAI);
    if (store.fleeing)
        return;
    AwarenessRules::KeepOnTrail(store.trail, bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), getMSTime());
}

void OnSpellCast(Spell const* spell, Unit* caster)
{
    Player* player = caster ? caster->ToPlayer() : nullptr;
    if (!player || !spell || spell->IsTriggered() || spell->IsAutoRepeat())
        return;
    PlayerbotAI* const botAI = PlayerbotsMgr::instance().GetPlayerbotAI(player);
    Store* store = botAI ? botAI->awareness.get() : nullptr;
    if (store && store->fleeing)
        AwarenessRules::NoteFlightCast(store->flightCasts, spell->GetSpellInfo()->Id);
}

void OnFlightTick(PlayerbotAI* botAI)
{
    Store* store = botAI ? botAI->awareness.get() : nullptr;
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    if (!store || !bot)
        return;
    // AV6b: the notice under a run past, once per fight
    if (store->passCreature)
    {
        bool const taken = TakeFlight(botAI, FlightCause::Passing);
        store->passCreature = 0;
        if (taken)
            return;
        BotWatch::NoteAttacked(bot, bot->GetCombatManager().GetAnyTarget());
    }
    // AS15: the line also runs while a recovery is due or runs; it steps that recovery once the bot does not flee
    if (!store->fleeing)
    {
        RecoveryTick(botAI, bot, *store);
        NoteRest(botAI);  // AU.26
        return;
    }
    std::uint32_t const nowMs = getMSTime();
    if (getMSTimeDiff(store->flightTickMs, nowMs) < FLIGHT_TICK_MS)
        return;
    store->flightTickMs = nowMs;
    if (bot->IsAlive())
        store->fleeLowestHealth = std::min(store->fleeLowestHealth, bot->GetHealth());
    if (bot->GetMapId() == store->fleeMapId)
    {
        store->fleeWalked += std::hypot(bot->GetPositionX() - store->fleeLastX, bot->GetPositionY() - store->fleeLastY);
        store->fleeLastX = bot->GetPositionX();
        store->fleeLastY = bot->GetPositionY();
    }
    // AS13: the layer's last step; one with no ground leaves no careful stretch at the flight's end (AfterFlight).
    // AS27b: its pulls and whether the ground left no way
    SteeringRules::Report const* report = Steering::Read(botAI);
    bool const noWay = ReadFlightStep(bot, *store, report, nowMs);
    // AS11b: the chasers read again and the forecast asked who still fights the bot (AT.7: its verdict ends nothing);
    // the step of AS11a (FlightNext) ends the flight or goes on
    AwarenessRules::FlightNow now;
    now.dead = !bot->IsAlive();
    now.takeMs = store->flight.takeMs;
    now.boundMs = store->flight.boundMs;
    now.nowMs = nowMs;
    bool inReach = false;
    bool changed = false;
    float const x = bot->GetPositionX();
    float const y = bot->GetPositionY();
    bool const held = !bot->CanFreeMove() || (report && report->state == SteeringRules::State::CannotMove);
    if (!now.dead)
    {
        Creature* nearest = nullptr;
        changed = ReadChasers(bot, *store, nowMs, inReach, nearest);
        // AS12b: the tools read again after a cast of the bot and on a change of the chasers (a tool names one)
        LastSpellCast const& last = botAI->GetAiObjectContext()->GetValue<LastSpellCast&>("last spell cast")->Get();
        if (changed || last.id != store->flightCastId || static_cast<std::int64_t>(last.timer) != store->flightCastTime)
            ReadFlightTools(botAI, bot, *store, nowMs);
        AimAtChaser(botAI, bot, nearest);
        AwarenessRules::FlightForecast const forecast = FlightForecastNow(bot, *store, nowMs);
        now.fighting = forecast.chasing;
        now.noGround = noWay;
        if (now.fighting)
            store->flightFoughtMs = nowMs;
        now.foughtMs = store->flightFoughtMs;
        // AS29b (AS.46): the fight judged again on a change of the chasers and once a second
        if (now.fighting && AwarenessRules::TurnAsked(changed, store->flightTurnAskMs, nowMs))
        {
            store->flightTurnAskMs = nowMs;
            now.turns = TurnNow(botAI, bot, *store, now.fighting);
        }
        // AZ21d: a flight that gets nowhere. A cast is no running, nor is the wait in the water that sheds the chasers
        bool const still =
            held || bot->IsNonMeleeSpellCast(false, false, true) || (store->flightWater && Steering::TouchesWater(bot));
        now.onSpot = AwarenessRules::OnOneSpot(store->flightWatch, x, y, nowMs, still);
        // BA1b: ground that ends the way it looked for lets it look once more before it ends the flight
        if (noWay && now.fighting && !now.turns && LookRound(botAI, bot, *store, nowMs, true) &&
            store->flightLook.kind != AwarenessRules::WayKind::None)
        {
            now.noGround = false;
            changed = true;
        }
    }
    AwarenessRules::FlightOutcome const outcome = AwarenessRules::FlightNext(now);
    if (outcome != AwarenessRules::FlightOutcome::On)
    {
        EndFlight(botAI, bot, *store, outcome);
        return;
    }
    // AS.26's watch: an update whose last layer step was pressed, and whether the bot still gained on the nearest home
    float const home = NearestHome(store->flightChasers, x, y);
    if (report && report->state == SteeringRules::State::Pressed)
    {
        ++store->flightPressed;
        store->flightPressedAway += home > store->flightHomeYards;
    }
    store->flightHomeYards = home;
    // AS27b (F1 settled 3): the turns, and the first 3 s the bot, free to move, advanced under 3 yd
    float advanced = 0.0f;
    if (AwarenessRules::WatchStep(store->flightWatch, x, y, nowMs, held, advanced))
        EventLog::Emit(bot, EventLog::EventType::Retreat, "slow", getMSTimeDiff(store->flight.takeMs, nowMs) / 1000,
                       static_cast<int64>(std::lround(advanced * 10.0f)));
    std::uint8_t const step =
        store->flightPassing
            ? AwarenessRules::PassTrailStep(store->flightTrail, store->flightTrailStep, store->takeX, store->takeY, x,
                                            y)
            : AwarenessRules::WayStep(store->flightLook, store->flightTrail, store->flightTrailStep, x, y);
    // While a point of the route is left, the place behind the bot moves with it
    changed = changed || step != store->flightTrailStep || (store->flightPassing && step < store->flightTrail.count);
    store->flightTrailStep = step;
    // BE10: at the end of a way the ground ends it looks round as soon as it may
    changed = changed || (AwarenessRules::WayEnded(store->flightLook, store->flightTrail, x, y) &&
                          AwarenessRules::MayLook(store->flightLook, nowMs));
    if (changed || getMSTimeDiff(store->flightSetMs, nowMs) >= FLIGHT_RENEW_MS)
        SetFlightEntries(botAI, bot, *store, nowMs);
    store->moments = AwarenessRules::MomentsOf(AwarenessRules::FleeFacts{true, inReach});
}
}  // namespace Awareness
