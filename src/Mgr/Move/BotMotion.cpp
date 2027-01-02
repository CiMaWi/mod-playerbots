/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BotMotion.h"

#include <algorithm>
#include <memory>
#include <string>

#include "Action.h"
#include "Awareness.h"
#include "CellImpl.h"
#include "Creature.h"
#include "EventLog.h"
#include "EventWanted.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "GroupPlaces.h"
#include "GroupWaterRules.h"
#include "ItemUsable.h"
#include "ItemUse.h"
#include "LastMovementValue.h"
#include "Map.h"
#include "MapCollisionData.h"
#include "MotionMaster.h"
#include "MoveSpline.h"
#include "ObjectDefines.h"
#include "PathGenerator.h"
#include "PathStretches.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PointMovementGenerator.h"
#include "PricedEnds.h"
#include "ReachRule.h"
#include "SpellMgr.h"
#include "Steering.h"
#include "Timer.h"
#include "WaterBoxes.h"
#include "WaterWay.h"
#include "WorldLog.h"

namespace BotMotion
{
namespace
{
MovementSlot SlotOf(BotMotionRules::Order const& order)
{
    return BotMotionRules::InControlledSlot(order) ? MOTION_SLOT_CONTROLLED : MOTION_SLOT_ACTIVE;
}

// Whether the engine took the order. It drops an order in silence, and the slot can then hold the order of another
bool Taken(Unit const& mover, BotMotionRules::Order const& order)
{
    // Only a jump goes past the flag
    if (order.word != BotMotionRules::Word::Jump && mover.HasUnitFlag(UNIT_FLAG_DISABLE_MOVE))
        return false;

    return BotMotionRules::HasPlace(order.word) || (order.target && order.target != mover.GetGUID().GetRawValue());
}

// The unit that got the recorded order, while it is the bot or carries the bot
Unit const* FindMover(Store const& store, Player const& bot)
{
    if (store.mover == bot.GetGUID().GetRawValue())
        return &bot;

    Unit const* const base = bot.GetVehicleBase();
    return base && store.mover == base->GetGUID().GetRawValue() ? base : nullptr;
}

// Where the way that the launch found ends. A vessel's points are its own, and a jump's first spline can be the walk to
// its take-off
BotMotionRules::Place WayEnd(Unit const& mover, BotMotionRules::Order const& order)
{
    if (order.word == BotMotionRules::Word::Jump || mover.movespline->Finalized() || mover.movespline->onTransport)
        return order.place;

    G3D::Vector3 const end = mover.movespline->FinalDestination();
    return {end.x, end.y, end.z};
}

// The whole way of the bot's present order to a point, which the core walks by pieces; none when it keeps none. An arc
// on that way runs in the slot above it
Movement::PointsArray const* WayOf(Unit const& mover)
{
    auto const* const point =
        dynamic_cast<PointMovementGenerator<Player> const*>(mover.GetMotionMaster()->GetMotionSlot(MOTION_SLOT_ACTIVE));
    return point && !point->GetWay().empty() ? &point->GetWay() : nullptr;
}

// Look::beyond. The core changes an order's way only together with its spline. Aboard a vessel the way is in the
// world's numbers and the spline in the vessel's own; a deck's way is ordered whole, so nothing of it is beyond the
// spline
float BeyondSpline(Store& store, Unit const& mover, BotMotionRules::Look const& look)
{
    BotMotionRules::MoveRecord const& record = store.record;
    if (!look.splineRuns || !record.order || look.slot != record.order ||
        BotMotionRules::InControlledSlot(record.asked) || mover.movespline->onTransport)
        return 0.0f;
    if (store.beyond.order == record.order && store.beyond.spline == look.spline)
        return store.beyond.yards;

    // Without a way the spline is all of it, but for an arc that left the way: the core searches anew at its landing
    float yards = look.arc ? BotMotionRules::YARDS_UNKNOWN : 0.0f;
    if (Movement::PointsArray const* const way = WayOf(mover))
        yards = BotMotionRules::YardsBeyond(*way, look.splineEnd);
    store.beyond = {record.order, look.spline, yards};
    return yards;
}

Store& Made(PlayerbotAI* botAI, Unit const& mover)
{
    Store& store = StoreOf(*botAI);
    store.mover = mover.GetGUID().GetRawValue();
    store.mapId = mover.GetMapId();
    store.instanceId = mover.GetInstanceId();
    return store;
}

// The record and the engine as they stand now
struct Settled
{
    BotMotionRules::MoveRecord record;
    BotMotionRules::Look look;
};

Settled SettledNow(PlayerbotAI* botAI)
{
    Settled now;
    if (!botAI->motion)
        return now;
    now.look = LookAt(*botAI->motion, *botAI->GetBot());
    now.record = botAI->motion->record;
    BotMotionRules::Settle(now.record, now.look);
    return now;
}

// ... without a walk that an action gave up since (LastMovement::Release)
Settled SettledWalk(PlayerbotAI* botAI, LastMovement const& last)
{
    Settled now = SettledNow(botAI);
    if (last.walk != now.record.launch)
        BotMotionRules::Release(now.record);
    return now;
}
}  // namespace

BotMotionRules::Look LookAt(Store& store, Player const& bot)
{
    BotMotionRules::Look look;
    Unit const* const mover = FindMover(store, bot);
    Unit const& stands = mover ? *mover : bot;
    look.place = {stands.GetPositionX(), stands.GetPositionY(), stands.GetPositionZ()};
    look.otherMap = bot.GetMapId() != store.mapId || bot.GetInstanceId() != store.instanceId;
    // The bot left the vehicle: the numbers of another unit say nothing about the order
    if (!mover)
        return look;

    MotionMaster const& motion = *mover->GetMotionMaster();
    look.running = motion.GetRunningOrderNumber();
    look.slot = motion.GetOrderNumber(SlotOf(store.record.asked));
    look.controlled = motion.GetOrderNumber(MOTION_SLOT_CONTROLLED);
    look.arc = motion.IsArcInFlight();
    look.spline = mover->movespline->GetId();
    look.splineRuns = !mover->movespline->Finalized();
    // The core's name says the opposite: this is the time that is left
    look.leftMs = look.splineRuns ? static_cast<std::uint32_t>(std::max(mover->movespline->timeElapsed(), 0)) : 0;
    if (look.splineRuns)
    {
        G3D::Vector3 const end = mover->movespline->FinalDestination();
        look.splineEnd = {end.x, end.y, end.z};
        look.velocity = mover->movespline->Velocity();
    }
    look.beyond = BeyondSpline(store, *mover, look);
    look.walks = Walks(*mover);
    return look;
}

Store& StoreOf(PlayerbotAI& botAI)
{
    if (!botAI.motion)
        botAI.motion = std::make_unique<Store>();

    return *botAI.motion;
}

float StandHeight(Player const& bot, float x, float y, float z)
{
    float const ground = bot.GetMapHeight(x, y, z);
    // The bed of the deep sea lies below the search for the ground: the water is looked for at the point itself then
    bool const hasGround = ground > INVALID_HEIGHT;
    LiquidData const water =
        bot.GetMap()->GetLiquidData(bot.GetPhaseMask(), x, y, hasGround ? ground : z, bot.GetCollisionHeight(),
                                    MAP_LIQUID_TYPE_WATER | MAP_LIQUID_TYPE_OCEAN);
    if (water.Status == LIQUID_MAP_NO_WATER || water.Level <= INVALID_HEIGHT ||
        (hasGround ? water.Status != LIQUID_MAP_UNDER_WATER : z - water.Level > DEFAULT_HEIGHT_SEARCH))
        return ground;

    return bot.HasWaterWalkAura() ? water.Level : std::max(ground, water.Level - bot.GetMinHeightInWater());
}

namespace
{
// The bot's own breathing that is cast, its reagents in the bags; 0: none
uint32 BreathSpell(Player& bot)
{
    for (uint32 const spell : Breath::CAST_SPELLS)
    {
        SpellInfo const* const info = bot.HasSpell(spell) ? sSpellMgr->GetSpellInfo(spell) : nullptr;
        if (!info)
            continue;

        bool stocked = true;
        for (std::size_t i = 0; i < info->Reagent.size(); ++i)
            if (info->Reagent[i] > 0 && !bot.HasItemCount(info->Reagent[i], info->ReagentCount[i]))
                stocked = false;

        if (stocked)
            return spell;
    }
    return 0;
}

// The use of a water-breathing item the bot carries and may use now or after its cast
std::optional<ItemUse::Request> BreathItem(Player& bot)
{
    if (!ItemUse::Allowed(&bot, ItemUse::Caller::Upkeep))
        return std::nullopt;

    for (ItemUse::UsableEntry const& entry : ItemUse::UsableOf(&bot))
    {
        if (entry.kind != ItemUse::Kind::Breath)
            continue;

        ItemUse::Request request;
        request.item = entry.item;
        request.target.kind = ItemUse::TargetKind::Self;
        request.caller = ItemUse::Caller::Upkeep;
        ItemUse::Cause const cause = ItemUse::Check(&bot, request);
        if (cause == ItemUse::Cause::None || cause == ItemUse::Cause::Busy)
            return request;
    }
    return std::nullopt;
}

// The pieces of the way, dives and dry stretches, and on each the creatures that would fight the bot there: those in
// the water, or ones that come into it, whose aggro reach holds the way
std::vector<Breath::Piece> BreathPieces(Player& bot, PathGenerator const& way)
{
    // No creature farther off than this is looked for
    constexpr float SEARCH_YARDS = 200.0f;
    constexpr float REACH_YARDS = 20.0f;

    Movement::PointsArray const& points = way.GetPath();
    std::vector<Breath::Piece> pieces;
    std::vector<std::size_t> pieceOf;
    float farthest = 0.0f;
    for (std::size_t i = 0; i + 1 < points.size(); ++i)
    {
        bool dive = false;
        for (Acore::PathStretches::Stretch const& stretch : way.GetStretches())
            if (stretch.kind == Acore::PathStretches::StretchKind::Dive && stretch.from <= i && i + 1 <= stretch.to)
                dive = true;

        if (pieces.empty() || pieces.back().dive != dive)
            pieces.push_back({dive, 0.0f, 0});
        pieces.back().yards += (points[i + 1] - points[i]).length();
        pieceOf.push_back(pieces.size() - 1);
        farthest = std::max(farthest, bot.GetExactDist(points[i + 1].x, points[i + 1].y, points[i + 1].z));
    }

    auto const meets = [&bot](Creature* creature)
    {
        return creature->IsAlive() && !creature->IsCritter() && creature->IsHostileTo(&bot) &&
               (creature->IsInWater() || creature->CanEnterWater());
    };
    std::list<Creature*> found;
    Acore::CreatureListSearcher<decltype(meets)> searcher(&bot, found, meets);
    Cell::VisitObjects(&bot, searcher, std::min(farthest + REACH_YARDS, SEARCH_YARDS));
    for (Creature const* creature : found)
    {
        G3D::Vector3 const at(creature->GetPositionX(), creature->GetPositionY(), creature->GetPositionZ());
        float nearest = creature->GetAggroRange(&bot);
        std::optional<std::size_t> piece;
        for (std::size_t i = 0; i < pieceOf.size(); ++i)
        {
            G3D::Vector3 const run = points[i + 1] - points[i];
            float const length = run.squaredLength();
            float const along = length > 0.0f ? std::clamp((at - points[i]).dot(run) / length, 0.0f, 1.0f) : 0.0f;
            float const off = (at - (points[i] + run * along)).length();
            if (off <= nearest)
            {
                nearest = off;
                piece = pieceOf[i];
            }
        }
        if (piece)
            ++pieces[*piece].fights;
    }
    return pieces;
}
}  // namespace

bool HasBreathMeans(Player& bot) { return BreathSpell(bot) || BreathItem(bot); }

bool TakeBreath(PlayerbotAI& botAI, Player& bot, char const* reason)
{
    float const seconds = bot.GetBreathLeft().value_or(0) / static_cast<float>(IN_MILLISECONDS);
    if (uint32 const spell = BreathSpell(bot))
    {
        if (botAI.CanCastSpell(spell, &bot) && botAI.CastSpell(spell, &bot))
        {
            WorldLog::Decision(&bot, WorldLogFormat::DecisionKind::Upkeep, "breath_spell", reason, seconds);
            return true;
        }
        // Out of the water the druid's form is not to be had yet; its own trigger takes it under water
        if (spell == Breath::FORM_SPELL && !bot.IsInWater())
            return false;
    }

    std::optional<ItemUse::Request> const item = BreathItem(bot);
    if (!item || ItemUse::Check(&bot, *item) != ItemUse::Cause::None ||
        ItemUse::Use(&bot, *item).outcome == ItemUse::Outcome::Refused)
        return false;

    ItemUse::MarkUsableDirty(&botAI);
    WorldLog::Decision(&bot, WorldLogFormat::DecisionKind::Upkeep, "breath_item", reason, seconds);
    return true;
}

bool BreathBeforeDive(PlayerbotAI& botAI, Player& bot, PathGenerator const& way)
{
    std::optional<uint32> const full = bot.GetFullBreath();
    if (!full || !DiveStart(way))
        return true;

    uint32 const own = BreathSpell(bot);
    if (!own && !BreathItem(bot))
        return true;

    std::vector<Breath::Piece> const pieces = BreathPieces(bot, way);
    if (pieces.empty())
        return true;

    float const speed = bot.GetSpeed(MOVE_SWIM);
    bool const under = Steering::UnderSurface(&bot);
    uint32 const left = bot.GetBreathLeft().value_or(*full);
    uint32 const fightMs = static_cast<uint32>(Awareness::FightSeconds(&botAI) * IN_MILLISECONDS);
    uint32 const air = Breath::AirMs(pieces, speed, fightMs, pieces.back().dive);
    // A druid on land goes on: its form comes once it is under
    if (!Breath::TakesBefore(air, *full, left, under) || TakeBreath(botAI, bot, "breath_long") ||
        (own == Breath::FORM_SPELL && !bot.IsInWater()))
        return true;

    // Not taken: the order goes on only where the bot's own breath allows the way
    float const allowed = under ? Breath::RiseYards(left, speed) : Breath::DiveYards(*full, speed);
    return std::all_of(pieces.begin(), pieces.end(),
                       [allowed](Breath::Piece const& piece) { return !piece.dive || piece.yards <= allowed; });
}

std::optional<float> DiveYardsOf(Player const& bot)
{
    std::optional<uint32> const full = bot.GetFullBreath();
    // A bot that can breathe under water is held to no limit; BreathBeforeDive takes that breathing
    // (the searches have the bot const, the look into the bags fills a cache)
    if (!full || HasBreathMeans(const_cast<Player&>(bot)))
        return std::nullopt;
    return Breath::DiveYards(*full, bot.GetSpeed(MOVE_SWIM));
}

namespace
{
PathGenerator::SwimLimits SwimLimitsOf(Player const& bot)
{
    // No place to come up is looked for farther off
    constexpr float FARTHEST = static_cast<float>(Acore::PricedEnds::FARTHEST);
    std::optional<float> const dive = DiveYardsOf(bot);
    if (!dive)
        return {FARTHEST, FARTHEST};

    uint32 const left = bot.GetBreathLeft().value_or(bot.GetFullBreath().value_or(0));
    return {std::min(Breath::RiseYards(left, bot.GetSpeed(MOVE_SWIM)), FARTHEST), std::min(*dive, FARTHEST)};
}
}  // namespace

void SetSwimLimitsHook() { PathGenerator::SwimLimitsHook = &SwimLimitsOf; }

bool WantsBreathing(PlayerbotAI& botAI, bool swimming)
{
    bool const ownDive = StoreOf(botAI).dive.ordered;
    bool leaderUnder = false;
    Player* const bot = botAI.GetBot();
    if (!swimming && !ownDive)
        if (Player* const leader = ReachRule::GroupLeaderAnyReach(&botAI); leader && leader != bot)
        {
            // Read as the bot may (map chunks MC35): the live unit within the reach only
            std::optional<GroupPlaces::Place> const place = GroupPlaces::PlaceOf(bot, leader->GetGUID());
            leaderUnder = place && place->live && Steering::UnderSurface(place->live->ToPlayer());
        }

    return GroupWaterRules::WantsBreathing(swimming, ownDive, leaderUnder);
}

std::optional<AboveHold> HoldAbove(PlayerbotAI& botAI, Player& bot, Unit const& followed)
{
    // Near enough over the point to count as above it, and near enough to the surface to be at it
    constexpr float ABOVE_YARDS = 6.0f;
    constexpr float BELOW_SURFACE_YARDS = 0.5f;

    GroupWaterRules::Followed facts;
    facts.inCombat = followed.IsInCombat();
    Position end = followed;
    bool const moving = !followed.movespline->Finalized();
    if (facts.inCombat || (!moving && !followed.IsInWater()))
        return std::nullopt;

    if (moving)
    {
        G3D::Vector3 const last = followed.movespline->FinalDestination();
        end.Relocate(last.x, last.y, last.z);
    }

    LiquidData const liquid = bot.GetMap()->GetLiquidData(bot.GetPhaseMask(), end.GetPositionX(), end.GetPositionY(),
                                                          end.GetPositionZ(), bot.GetCollisionHeight(), {});
    float const surface = liquid.Level;
    facts.endsUnder = liquid.Status == LIQUID_MAP_UNDER_WATER;
    facts.endYards = followed.GetExactDist2d(&end);
    facts.openAbove =
        facts.endsUnder && bot.GetMap()->isInLineOfSight(
                               end.GetPositionX(), end.GetPositionY(), surface - BELOW_SURFACE_YARDS,
                               end.GetPositionX(), end.GetPositionY(), end.GetPositionZ() + bot.GetCollisionHeight(),
                               bot.GetPhaseMask(), LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing);
    if (!GroupWaterRules::HoldsAbove(facts))
        return std::nullopt;

    // The follow under way would take the bot down by itself
    if (bot.GetMotionMaster()->GetCurrentMovementGeneratorType() == FOLLOW_MOTION_TYPE &&
        !Stop(&botAI, bot, Clearing::All))
        return AboveHold{};

    float const z = surface - BELOW_SURFACE_YARDS;
    if (bot.GetExactDist2d(&end) <= ABOVE_YARDS && bot.GetPositionZ() >= z - bot.GetCollisionHeight())
        return AboveHold{};

    return AboveHold{Position(end.GetPositionX(), end.GetPositionY(), z)};
}

bool WaterHolds(Map const& map, std::uint32_t phaseMask, float x, float y, float z)
{
    Acore::WaterBoxes::Water const* const water = map.GetMapCollisionData().GetWater();
    return water && map.IsUnderWater(phaseMask, x, y, z, DEFAULT_COLLISION_HEIGHT) &&
           water->Near({x, y, z}, Acore::WaterWay::BOX_REACH).has_value();
}

std::optional<NearMoveRules::Place> DiveStart(PathGenerator const& way)
{
    for (Acore::PathStretches::Stretch const& stretch : way.GetStretches())
        if (stretch.kind == Acore::PathStretches::StretchKind::Dive && stretch.from < way.GetPath().size())
        {
            G3D::Vector3 const& at = way.GetPath()[stretch.from];
            return NearMoveRules::Place{at.x, at.y, at.z};
        }
    return std::nullopt;
}

void NoteDive(PlayerbotAI& botAI, Player const& bot, PathGenerator const* way, bool pointUnder)
{
    DiveRules::Dive& dive = StoreOf(botAI).dive;
    std::optional<NearMoveRules::Place> const start =
        way ? DiveStart(*way)
            : std::optional(NearMoveRules::Place{bot.GetPositionX(), bot.GetPositionY(), bot.GetPositionZ()});
    // A ghost's dive is none of the bot's: it breathes, rides and reports nothing, and may rise under water
    dive.ordered = pointUnder && start && bot.IsAlive();
    if (!dive.ordered)
        return;
    dive.start = *start;
    dive.mapId = bot.GetMapId();
}

void NoteDiveReached(PlayerbotAI& botAI)
{
    if (Steering::UnderSurface(botAI.GetBot()))
        StoreOf(botAI).dive.reached = true;
}

bool FillsBreath(PlayerbotAI& botAI, Player const& bot)
{
    bool& filling = StoreOf(botAI).dive.filling;
    filling = filling && bot.GetBreathLeft() && !Steering::UnderSurface(&bot);
    return filling;
}

bool FillFirst(PlayerbotAI& botAI, Player const& bot, float yardsToDive)
{
    bool& filling = StoreOf(botAI).dive.filling;
    filling = Breath::FillsFirst(bot.GetBreathLeft(), bot.GetFullBreath().value_or(0), Steering::UnderSurface(&bot),
                                 yardsToDive, bot.GetSpeed(bot.IsInWater() ? MOVE_SWIM : MOVE_RUN));
    return filling;
}

bool NearDive(PlayerbotAI const& botAI, Player const& bot)
{
    return botAI.motion && DiveRules::NearStart(botAI.motion->dive, bot.GetMapId(),
                                                {bot.GetPositionX(), bot.GetPositionY(), bot.GetPositionZ()});
}

bool Walks(Unit const& unit)
{
    if (unit.movespline->Finalized())
        return false;

    G3D::Vector3 const end = unit.movespline->FinalDestination();
    // A swimmer's way may lead straight up or down
    return (unit.IsInWater() ? unit.GetExactDist(end.x, end.y, end.z) : unit.GetExactDist2d(end.x, end.y)) >
           CONTACT_DISTANCE;
}

BotMotionRules::Moves Read(PlayerbotAI* botAI)
{
    BotMotionRules::Moves now;
    if (!botAI)
        return now;

    Player const& bot = *botAI->GetBot();
    MovementGeneratorType const generator = bot.GetMotionMaster()->GetCurrentMovementGeneratorType();
    now.generator = generator != IDLE_MOTION_TYPE;
    now.generatorType = static_cast<std::uint8_t>(generator);
    now.spline = !bot.movespline->Finalized();
    now.walks = Walks(bot);
    if (!botAI->motion)
        return now;

    Store& store = *botAI->motion;
    BotMotionRules::Look const look = LookAt(store, bot);
    now.record = store.record;
    BotMotionRules::Settle(now.record, look);
    now.runs = BotMotionRules::Runs(now.record, look);
    now.own = store.mover == bot.GetGUID().GetRawValue();
    now.yards = BotMotionRules::LeftYards(look);
    return now;
}

bool WaitsForLast(PlayerbotAI* botAI, LastMovement const& last, MovementPriority priority)
{
    Settled const now = SettledWalk(botAI, last);
    return BotMotionRules::WaitsForLast(now.record, last.hold, priority, now.look, getMSTime());
}

bool LaunchWaits(PlayerbotAI* botAI, LastMovement const& last, MovementPriority priority)
{
    Settled const now = SettledWalk(botAI, last);
    return BotMotionRules::LaunchWaits(now.record, last.hold, priority, now.look, getMSTime(),
                                       sPlayerbotAIConfig.MaxWaitForMove);
}

void HoldForWalk(PlayerbotAI* botAI, LastMovement& last)
{
    Settled const now = SettledWalk(botAI, last);
    last.hold =
        BotMotionRules::HoldForWalk(now.record, last.hold, now.look, getMSTime(), sPlayerbotAIConfig.MaxWaitForMove);
}

bool FollowGoesOn(PlayerbotAI* botAI, BotMotionRules::Order const& order, bool atPlace)
{
    Settled const now = SettledNow(botAI);
    return BotMotionRules::FollowGoesOn(now.record, order, now.look, atPlace, getMSTime());
}

bool LayerMoves(PlayerbotAI* botAI) { return BotMotionRules::LayerMoves(Read(botAI)); }

std::uint32_t NoteLaunch(PlayerbotAI* botAI, Unit const& mover, BotMotionRules::Order const& order,
                         std::string_view wrapper)
{
    if (!Taken(mover, order))
        return 0;

    BotMotionRules::Launch launch;
    launch.order = mover.GetMotionMaster()->GetOrderNumber(SlotOf(order));
    if (!launch.order)
        return 0;

    launch.spline = mover.movespline->GetId();
    launch.atMs = getMSTime();
    launch.wayEnd = WayEnd(mover, order);
    // The first spline can end at a take-off, or not run yet: the way knows its end. A vessel's points are its own
    if (Movement::PointsArray const* const way = WayOf(mover);
        way && order.word == BotMotionRules::Word::Move && !mover.movespline->onTransport)
        launch.wayEnd = {way->back().x, way->back().y, way->back().z};

    Store& store = Made(botAI, mover);
    // One order serves a follower until its place changes; "again" is one that did not (scenario follow-walk)
    if (order.word == BotMotionRules::Word::Follow && EventLog::Wanted(EventLog::EventType::Motion))
        EventLog::Emit(botAI->GetBot(), EventLog::EventType::Motion,
                       BotMotionRules::FollowsAgain(store.record, order, launch.atMs) ? "follow again" : "follow", 0,
                       static_cast<std::int64_t>(launch.order));
    // The innermost action that runs; the record copies its name, since the action can be gone at the reading
    Action* const running = EventLog::currentSourceState.action;
    // Note reads the look for a stop alone
    BotMotionRules::Note(store.record, order, running ? std::string_view(running->getName()) : wrapper,
                         BotMotionRules::Answer::Made, BotMotionRules::Look{}, launch);
    return store.record.launch;
}

void NoteGlide(PlayerbotAI* botAI, Player const& bot, BotMotionRules::Order const& order)
{
    if (!botAI)
        return;

    BotMotionRules::Launch const launch{0, bot.movespline->GetId(), getMSTime(), WayEnd(bot, order)};
    BotMotionRules::Note(Made(botAI, bot).record, order, {}, BotMotionRules::Answer::Made, BotMotionRules::Look{},
                         launch);
}

void NoteAfter(PlayerbotAI* botAI, Unit const& unit)
{
    if (botAI && botAI->motion)
        botAI->motion->record.asked.after = unit.GetGUID().GetRawValue();
}

void NoteStop(PlayerbotAI* botAI, Player const& bot, BotMotionRules::Owner owner, std::uint8_t source)
{
    // The stop is the bot's own: an order of its vehicle goes on
    if (!botAI || !botAI->motion || botAI->motion->mover != bot.GetGUID().GetRawValue())
        return;

    Store& store = *botAI->motion;
    BotMotionRules::Order stop;
    stop.word = BotMotionRules::Word::Stop;
    stop.owner = owner;
    stop.source = source;
    BotMotionRules::Note(store.record, stop, {}, BotMotionRules::Answer::Made, LookAt(store, bot),
                         BotMotionRules::Launch{});
}

void NoteStopper(PlayerbotAI* botAI, Player const& bot)
{
    if (!botAI || !botAI->motion || !EventLog::Wanted(EventLog::EventType::Steer) || !Walks(bot))
        return;

    auto const [source, running] = EventLog::currentSourceState;
    std::string const name = running ? running->getName() : source ? source : "unnamed";
    Stopper& stopper = botAI->motion->stopper;
    stopper.name = {};
    std::copy_n(name.begin(), std::min(name.size(), BotMotionRules::NAME_SIZE - 1), stopper.name.begin());
    stopper.atMs = std::max<std::uint32_t>(getMSTime(), 1);
}

std::string_view StopperName(PlayerbotAI const* botAI, std::uint32_t withinMs)
{
    Store const* const store = botAI ? botAI->motion.get() : nullptr;
    std::uint32_t const now = getMSTime();
    if (store && store->stopper.atMs && getMSTimeDiff(store->stopper.atMs, now) <= withinMs)
        return store->stopper.name.data();
    if (store && store->record.asked.owner == BotMotionRules::Owner::Action && store->record.name[0] &&
        getMSTimeDiff(store->record.atMs, now) <= withinMs)
        return store->record.name.data();
    return "unnamed";
}

bool Stop(PlayerbotAI* botAI, Player& bot, Clearing clearing)
{
    if (Steering::Refuses(botAI, Steering::Raw::Move))
        return false;
    ForceStop(botAI, bot, clearing);
    return true;
}

void ForceStop(PlayerbotAI* botAI, Player& bot, Clearing clearing)
{
    NoteStopper(botAI, bot);
    NoteStop(botAI, bot, BotMotionRules::Owner::Action, 0);
    MotionMaster* const motion = bot.GetMotionMaster();
    if (clearing == Clearing::All || clearing == Clearing::Orders)
        motion->Clear();
    else if (clearing == Clearing::Active)
        motion->Clear(false);
    else
    {
        // A follow or a chase would launch its next spline: its slot goes with the stop, also from below an arc on its
        // way, which itself flies on to its landing
        MovementGeneratorType const type = motion->IsArcInFlight() ? motion->GetMotionSlotType(MOTION_SLOT_ACTIVE)
                                                                   : motion->GetCurrentMovementGeneratorType();
        if (type == FOLLOW_MOTION_TYPE || type == CHASE_MOTION_TYPE)
            motion->MovementExpiredOnSlot(MOTION_SLOT_ACTIVE, false);
    }
    if (clearing != Clearing::Orders)
        bot.StopMoving();
}

void SeeUnrecorded(Store const* store, Player& bot, std::uint32_t& seen)
{
    if (!EventLog::Wanted(EventLog::EventType::Motion))
        return;

    MotionMaster const& motion = *bot.GetMotionMaster();
    std::uint32_t const number = motion.GetRunningOrderNumber();
    // The controlled slot is the engine's (fear, charge, knockback, fall), and so are the idle and the taxi
    if (!number || number == seen || number == motion.GetOrderNumber(MOTION_SLOT_CONTROLLED))
        return;
    MovementGeneratorType const type = motion.GetCurrentMovementGeneratorType();
    if (type == IDLE_MOTION_TYPE || type == FLIGHT_MOTION_TYPE)
        return;

    // Also a recorded order is noted, which runs again once an engine's order above it ends
    seen = number;
    if (store && store->mover == bot.GetGUID().GetRawValue() && store->record.order == number)
        return;
    EventLog::Emit(&bot, EventLog::EventType::Motion, "unrecorded", type, number);
}

void Update(Store& store, Player& bot)
{
    if (store.record.end != BotMotionRules::End::Runs)
        return;

    BotMotionRules::Look const look = LookAt(store, bot);
    BotMotionRules::Settle(store.record, look);
    if (!BotMotionRules::StopDue(store.record, look))
        return;

    // The order's slot goes too: after a landing the core's walk would begin its next piece from a stopped spline
    bot.GetMotionMaster()->MovementExpiredOnSlot(MOTION_SLOT_ACTIVE, false);
    // What moves the bot above that slot now, a next arc or the engine, goes on
    if (!look.controlled)
        bot.StopMoving();
    BotMotionRules::Settle(store.record, LookAt(store, bot));
}
}  // namespace BotMotion
