/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "NewRpgDoFish.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <optional>
#include <utility>
#include <vector>

#include "Bag.h"
#include "CheckMountStateAction.h"
#include "EventLog.h"
#include "FishGearState.h"
#include "FishRules.h"
#include "FishStand.h"
#include "GameObject.h"
#include "GoToRules.h"
#include "GoalInterface.h"
#include "Item.h"
#include "ItemPackets.h"
#include "Map.h"
#include "MeshMoveRules.h"
#include "MountRules.h"
#include "NaturalTurn.h"
#include "NewRpgHelpers.h"
#include "NewRpgInfo.h"
#include "NewRpgStatusEnd.h"
#include "PathGenerator.h"
#include "PerfMonitor.h"
#include "PlannerBotState.h"
#include "PlannerFishing.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "PvpCover.h"
#include "RecordRules.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "Timer.h"
#include "WorldPacket.h"
#include "WorldSession.h"

namespace
{
// The fishing ranks, highest first (Spell.dbc, read 2026-11-22: the spell_ranks chain of 7620, Apprentice to Grand
// Master; each is a channel that summons the bobber 35591 (effect 50) and asks a fishing pole in hand, item class 2
// subclass mask 0x100000)
constexpr uint32 FISHING_RANKS[] = {51294, 33095, 18248, 7732, 7731, 7620};
constexpr uint32 BOBBER = 35591;
// The bobber lands 10 to 20 yd ahead of the caster, within 17.5 degrees of its facing (Spell.cpp,
// TARGET_DEST_CASTER_FISHING; the spells' range), where the liquid must lie more than 0.75 yd above the ground (else
// TOO_SHALLOW or NOT_HERE) and in sight. A stand is a point of dry ground whose cast sector is water: SECTOR_WET of
// the nine points at 11, 15 and 19 yd and -15, 0 and 15 degrees, the middle one among them, in sight
constexpr float SECTOR_YARDS[] = {11.0f, 15.0f, 19.0f};
constexpr float SECTOR_RADIANS = 15.0f * static_cast<float>(M_PI) / 180.0f;
constexpr float CAST_HALF_ARC_DEGREES = 17.5f;  // the core's spread either side of the facing
constexpr uint32 SECTOR_WET = 7;
constexpr float FISHABLE_DEPTH = 1.0f;  // the core's 0.75 yd and a margin
constexpr float DRY_WADE_YARDS = 0.2f;  // a stand's ground lies at most this far under a liquid's surface
constexpr float HEIGHT_SEARCH_YARDS = 10.0f;
constexpr float RING_STEP_YARDS = 2.5f;
constexpr int RING_POINTS = 32;
constexpr int HERE_DIRECTIONS = 16;
constexpr float STAND_ABOVE_WATER_YARDS = 8.0f;          // higher ground is a cliff over the water
constexpr float POOL_SEARCH_YARDS = 30.0f;               // a live pool this near the trip's place is fished
constexpr float WATER_SEARCH_YARDS = 40.0f;              // open water this near the place is walked to
constexpr float OFFSHORE_YARDS[] = {0.0f, 5.0f, 10.0f};  // open water: the nearest point and further out
// A walk ends this near its stand (the mesh may end a step short of a probed point): the cast sector is judged again
// where the bot stands before every cast. A stand the probe set where the mesh's path to it ends (MeshStand) is walked
// to all the way: a bot 2.8 yd from its stand did not walk and found the sector dry where it stood (WR16b run 6)
constexpr float STAND_REACH_YARDS = 4.0f;
constexpr float MESH_REACH_YARDS = 0.75f;  // at 1.4 yd from such a stand the sector was dry (WR16b run 7)
constexpr float MESH_JUDGE_YARDS = 60.0f;  // a stand this near the bot is judged from its path's end
constexpr uint32 MESH_TRIES = 8;           // stands of a list judged by their path's end per probe
constexpr float HERE_YARDS = 4.0f;         // a bot this near the place tries to fish where it stands
constexpr float ON_FOOT_YARDS = 20.0f;     // a bot this near its stand walks on (KeepsOnFoot)
constexpr uint32 MAX_PROBES = 3;
constexpr uint32 CAST_START_MS = 2 * IN_MILLISECONDS;   // a cast that started no channel by then was refused
constexpr uint32 CAST_STALL_MS = 30 * IN_MILLISECONDS;  // longer than the channel (21 s): the cast is over
constexpr uint32 LOOT_WAIT_MS = 5 * IN_MILLISECONDS;    // the loot pipeline's time to store a catch
// The trip's own end words (the FishTrip row's source and the Status row's word); TripEnd's by FishRules.h's order
constexpr char const* TRIP_END_WORDS[Fish::TRIP_ENDS] = {"none", "fight", "bags_full", "time_up", "barren"};
constexpr char const* NO_SKILL = "no_skill";
constexpr char const* NO_POLE = "no_pole";
constexpr char const* POLE_REFUSED = "pole_refused";
constexpr char const* NO_WATER = "no_water";
constexpr char const* MAP_CHANGED = "map_changed";
constexpr char const* LOGOUT = "logout";
constexpr char const* DEADLINE = "deadline";

bool IsPole(Item const* item)
{
    ItemTemplate const* proto = item ? item->GetTemplate() : nullptr;
    return proto && proto->Class == ITEM_CLASS_WEAPON && proto->SubClass == ITEM_SUBCLASS_WEAPON_FISHING_POLE;
}

bool IsFishingRank(uint32 spell)
{
    return std::find(std::begin(FISHING_RANKS), std::end(FISHING_RANKS), spell) != std::end(FISHING_RANKS);
}

Item* MainHand(Player* bot) { return bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND); }

// A pole in the hand or the bags
Item* FindPole(Player* bot)
{
    if (Item* worn = MainHand(bot); IsPole(worn))
        return worn;
    for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
        if (Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot); IsPole(item))
            return item;
    for (uint8 bag = INVENTORY_SLOT_BAG_START; bag < INVENTORY_SLOT_BAG_END; ++bag)
        if (Bag* container = bot->GetBagByPos(bag))
            for (uint32 slot = 0; slot < container->GetBagSize(); ++slot)
                if (Item* item = container->GetItemByPos(slot); IsPole(item))
                    return item;
    return nullptr;
}

// The client's own equip packet (FishingAction.cpp's EquipFishingPoleAction): a swap with what the slot holds
void Equip(Player* bot, Item* item, uint8 slot)
{
    WorldPacket packet(CMSG_AUTOEQUIP_ITEM_SLOT, 9);
    packet << item->GetGUID() << slot;
    WorldPackets::Item::AutoEquipItemSlot equip(std::move(packet));
    equip.Read();
    bot->GetSession()->HandleAutoEquipItemSlotOpcode(equip);
}

// An item the bot carries or wears; null once it is gone or in the bank
Item* Carried(Player* bot, ObjectGuid guid)
{
    Item* const item = guid.IsEmpty() ? nullptr : bot->GetItemByGuid(guid);
    return item && !Player::IsBankPos(item->GetPos()) ? item : nullptr;
}

// The core's own refusals of a weapon swap (Player::CanEquipItem, SwapItem); in a fight its weapon-change timer adds
// one
bool RefusesSwap(Player* bot)
{
    return !bot->IsAlive() || bot->HasUnitState(UNIT_STATE_STUNNED) || !bot->CanUseAttackType(BASE_ATTACK) ||
           !bot->CanUseAttackType(OFF_ATTACK) || bot->IsNonMeleeSpellCast(false);
}

// The item, when the bot may wear it in the slot. A refusal that passes (RefusesSwap, the weapon-change timer) counts
// as may; any other (dual wielding unlearnt, a main hand that closes the off-hand) would be asked again without end
Item* Wearable(Player* bot, Item* item, uint8 slot)
{
    if (!item)
        return nullptr;
    uint16 dest = 0;
    switch (bot->CanEquipItem(slot, dest, item, true))
    {
        case EQUIP_ERR_OK:
        case EQUIP_ERR_CANT_DO_RIGHT_NOW:
        case EQUIP_ERR_YOU_ARE_STUNNED:
        case EQUIP_ERR_YOU_ARE_DEAD:
        case EQUIP_ERR_NOT_WHILE_DISARMED:
            return item;
        default:
            return nullptr;
    }
}

void StowPole(Player* bot, Item* pole)
{
    ItemPosCountVec dest;
    if (bot->CanStoreItem(NULL_BAG, NULL_SLOT, dest, pole, false) != EQUIP_ERR_OK)
        return;
    bot->RemoveItem(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND, true);
    bot->StoreItem(dest, pole, true);
}

// The weapons the pole replaced back in hand, act by act (Fish::NextGearAct). They stay pending while the core refuses
void RestoreGear(PlayerbotAI* botAI)
{
    FishGear::Held& held = botAI->fishGear;
    if (!held.pending)
        return;
    Player* const bot = botAI->GetBot();
    held.triedMs = getMSTime();
    EventLog::SourceScope const back(RecordRules::GEAR_BACK_SOURCE);
    Fish::GearAct last = Fish::GearAct::Wait;
    while (true)
    {
        Item* const main = MainHand(bot);
        Item* const weapon = Wearable(bot, Carried(bot, held.weapon), EQUIPMENT_SLOT_MAINHAND);
        Item* const off = Wearable(bot, Carried(bot, held.offhand), EQUIPMENT_SLOT_OFFHAND);
        Fish::GearFacts gear;
        gear.refused = RefusesSwap(bot);
        gear.mainIsPole = IsPole(main);
        gear.weaponHeld = weapon != nullptr;
        gear.offhandHeld = off != nullptr;
        gear.offhandWorn = off && off->IsEquipped();
        gear.offhandFree = !bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND) && !bot->IsTwoHandUsed();
        Fish::GearAct const act = Fish::NextGearAct(gear);
        if (act == Fish::GearAct::Done)
        {
            held = {};
            return;
        }
        // The same act again: the core refused it
        if (act == Fish::GearAct::Wait || act == last)
            return;
        last = act;
        if (act == Fish::GearAct::EquipWeapon)
            Equip(bot, weapon, EQUIPMENT_SLOT_MAINHAND);
        else if (act == Fish::GearAct::StowPole)
            StowPole(bot, main);
        else
            Equip(bot, off, EQUIPMENT_SLOT_OFFHAND);
    }
}

// The core's test of a bobber's landing point: the liquid's level where it lies more than FISHABLE_DEPTH above the
// ground, else INVALID_HEIGHT
float FishableLevel(Map* map, uint32 phase, float x, float y, float z)
{
    float const ground = map->GetHeight(phase, x, y, z + HEIGHT_SEARCH_YARDS, true);
    if (ground <= INVALID_HEIGHT)
        return INVALID_HEIGHT;
    LiquidData const& liquid = map->GetLiquidData(phase, x, y, ground, DEFAULT_COLLISION_HEIGHT, {});
    if (liquid.Status == LIQUID_MAP_NO_WATER || liquid.Level < ground + FISHABLE_DEPTH)
        return INVALID_HEIGHT;
    return liquid.Level;
}

// Dry ground at a point (no liquid, or one the ground reaches): its height, else INVALID_HEIGHT
float DryGround(Map* map, uint32 phase, float x, float y, float z)
{
    float const ground = map->GetHeight(phase, x, y, z + HEIGHT_SEARCH_YARDS, true);
    if (ground <= INVALID_HEIGHT)
        return INVALID_HEIGHT;
    LiquidData const& liquid = map->GetLiquidData(phase, x, y, ground, DEFAULT_COLLISION_HEIGHT, {});
    if (liquid.Status != LIQUID_MAP_NO_WATER && liquid.Level > ground + DRY_WADE_YARDS)
        return INVALID_HEIGHT;
    return ground;
}

// The cast sector from a stand at a facing: its wet points of the nine, 0 when the middle one is dry or out of sight
// or too many are dry; the middle one's water as `aim`
uint32 SectorWet(Player* bot, float x, float y, float z, float facing, WorldPosition& aim)
{
    constexpr uint32 POINTS = 9;
    Map* map = bot->GetMap();
    uint32 const phase = bot->GetPhaseMask();
    float const mx = x + std::cos(facing) * SECTOR_YARDS[1];
    float const my = y + std::sin(facing) * SECTOR_YARDS[1];
    float const level = FishableLevel(map, phase, mx, my, z);
    if (level == INVALID_HEIGHT ||
        !map->isInLineOfSight(x, y, z + bot->GetCollisionHeight(), mx, my, level + 0.5f, phase, LINEOFSIGHT_ALL_CHECKS,
                              VMAP::ModelIgnoreFlags::Nothing))
        return 0;
    aim = WorldPosition(bot->GetMapId(), mx, my, level);
    uint32 wet = 1;
    uint32 dry = 0;
    for (float const yards : SECTOR_YARDS)
        for (float const offset : {-SECTOR_RADIANS, 0.0f, SECTOR_RADIANS})
        {
            if (offset == 0.0f && yards == SECTOR_YARDS[1])
                continue;
            float const px = x + std::cos(facing + offset) * yards;
            float const py = y + std::sin(facing + offset) * yards;
            if (FishableLevel(map, phase, px, py, z) != INVALID_HEIGHT)
                ++wet;
            else if (++dry > POINTS - SECTOR_WET)
                return 0;
        }
    return wet;
}

// A test bot's line on a stand (economy-3 EF6b): each point of the cast sector towards the water, by distance and from
// the right to the left: w wet, d no ground, water or depth there; the middle one's sight and what the bot is in there
void TraceSector(PlayerbotAI* botAI, char const* when, WorldPosition const& from, WorldPosition const& water)
{
    if (!botAI->testConstraints)
        return;
    Player* const bot = botAI->GetBot();
    Map* map = bot->GetMap();
    uint32 const phase = bot->GetPhaseMask();
    float const x = from.GetPositionX();
    float const y = from.GetPositionY();
    float const z = from.GetPositionZ();
    float const facing = std::atan2(water.GetPositionY() - y, water.GetPositionX() - x);
    std::string points;
    for (float const yards : SECTOR_YARDS)
        for (float const offset : {-SECTOR_RADIANS, 0.0f, SECTOR_RADIANS})
            points += FishableLevel(map, phase, x + std::cos(facing + offset) * yards,
                                    y + std::sin(facing + offset) * yards, z) == INVALID_HEIGHT
                          ? 'd'
                          : 'w';
    float const mx = x + std::cos(facing) * SECTOR_YARDS[1];
    float const my = y + std::sin(facing) * SECTOR_YARDS[1];
    float const level = FishableLevel(map, phase, mx, my, z);
    bool const sight =
        level != INVALID_HEIGHT && map->isInLineOfSight(x, y, z + bot->GetCollisionHeight(), mx, my, level + 0.5f,
                                                        phase, LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing);
    float const ground = map->GetHeight(phase, x, y, z + HEIGHT_SEARCH_YARDS, true);
    LiquidData const& liquid = map->GetLiquidData(phase, x, y, z, bot->GetCollisionHeight(), {});
    LOG_INFO(
        "playerbots",
        "[Probe] {} fish sector {}: from ({:.1f}, {:.1f}, {:.2f}) ground {:.2f} to water ({:.1f}, {:.1f}, {:.2f}), "
        "points {}, sight {}, eye {:.2f} yd, liquid {} level {:.2f}, in water {}, mounted {}",
        bot->GetName(), when, x, y, z, ground, water.GetPositionX(), water.GetPositionY(), water.GetPositionZ(), points,
        sight, bot->GetCollisionHeight(), static_cast<uint32>(liquid.Status), liquid.Level, bot->IsInWater(),
        bot->IsMounted());
}

// What a probe's rings held (the test trace)
struct StandCounts
{
    uint32 points{0};
    uint32 dry{0};
    uint32 wet{0};
};

// Stands for a water point: dry ground whose cast sector towards it is water, ring by ring in the order of `rings`
// (the first ring with any); the nearest to the bot first
std::vector<WorldPosition> Stands(Player* bot, WorldPosition const& water, Fish::Rings const& rings,
                                  StandCounts& counts)
{
    Map* map = bot->GetMap();
    uint32 const phase = bot->GetPhaseMask();
    std::vector<WorldPosition> points;
    for (float const dist : rings)
    {
        if (!points.empty())
            break;
        for (int i = 0; i < RING_POINTS; ++i)
        {
            ++counts.points;
            float const angle = 2.0f * static_cast<float>(M_PI) * i / RING_POINTS;
            float const x = water.GetPositionX() + std::cos(angle) * dist;
            float const y = water.GetPositionY() + std::sin(angle) * dist;
            float const ground = DryGround(map, phase, x, y, water.GetPositionZ());
            if (ground == INVALID_HEIGHT || ground > water.GetPositionZ() + STAND_ABOVE_WATER_YARDS)
                continue;
            ++counts.dry;
            WorldPosition aim;
            float const facing = std::atan2(water.GetPositionY() - y, water.GetPositionX() - x);
            if (SectorWet(bot, x, y, ground, facing, aim) < SECTOR_WET)
                continue;
            ++counts.wet;
            points.emplace_back(bot->GetMapId(), x, y, ground);
        }
    }
    std::sort(points.begin(), points.end(),
              [bot](WorldPosition const& a, WorldPosition const& b)
              {
                  return bot->GetExactDist2d(a.GetPositionX(), a.GetPositionY()) <
                         bot->GetExactDist2d(b.GetPositionX(), b.GetPositionY());
              });
    return points;
}

// The open water nearest a point: the middle fishable point of the first ring that has one, within
// WATER_SEARCH_YARDS; its bearing from the point in `bearing`
WorldPosition NearestWater(Player* bot, WorldPosition const& from, float& bearing)
{
    Map* map = bot->GetMap();
    uint32 const phase = bot->GetPhaseMask();
    for (float dist = RING_STEP_YARDS; dist <= WATER_SEARCH_YARDS; dist += RING_STEP_YARDS)
    {
        std::vector<std::pair<WorldPosition, float>> ring;
        for (int i = 0; i < RING_POINTS; ++i)
        {
            float const angle = 2.0f * static_cast<float>(M_PI) * i / RING_POINTS;
            float const x = from.GetPositionX() + std::cos(angle) * dist;
            float const y = from.GetPositionY() + std::sin(angle) * dist;
            float const level = FishableLevel(map, phase, x, y, from.GetPositionZ());
            if (level != INVALID_HEIGHT)
                ring.emplace_back(WorldPosition(bot->GetMapId(), x, y, level), angle);
        }
        if (!ring.empty())
        {
            bearing = ring[ring.size() / 2].second;
            return ring[ring.size() / 2].first;
        }
    }
    return WorldPosition();
}

// The live fishing pool nearest the place, within POOL_SEARCH_YARDS
GameObject* NearestPool(PlayerbotAI* botAI, WorldPosition const& place)
{
    GameObject* nearest = nullptr;
    float best = POOL_SEARCH_YARDS;
    WorldPvp::Cover const cover = WorldPvp::LookForCover(botAI);
    for (ObjectGuid const& guid :
         botAI->GetAiObjectContext()->GetValue<GuidVector>("nearest game objects no los")->Get())
    {
        GameObject* go = botAI->GetGameObject(guid);
        if (!go || go->GetGoType() != GAMEOBJECT_TYPE_FISHINGHOLE || !go->isSpawned())
            continue;
        // World PvP WP67b: open water does as well as a pool beside a player the bot keeps away from
        if (WorldPvp::Covers(cover, botAI->GetBot(), go))
            continue;
        float const dist = go->GetExactDist2d(place.GetPositionX(), place.GetPositionY());
        if (dist < best)
        {
            best = dist;
            nearest = go;
        }
    }
    return nearest;
}

// The core's catch chance of the bot at its place (FishRules.h; 1 when the fishing index does not know the area)
float ChanceHere(Player* bot, bool atPool)
{
    std::shared_ptr<Fish::Index const> const index = Planner::CurrentFishIndex();
    std::optional<int32> const base = index ? index->BaseSkill(bot->GetAreaId(), bot->GetZoneId()) : std::nullopt;
    if (!base)
        return 1.0f;
    return static_cast<float>(Fish::CatchChance(bot->GetSkillValue(SKILL_FISHING), *base, atPool));
}

Fish::Stand StandOf(WorldPosition const& stand, WorldPosition const& water)
{
    return {stand.GetPositionX(), stand.GetPositionY(), water.GetPositionX(), water.GetPositionY()};
}

// Where the walk to a stand ends: the mesh's path end from the bot, when the bot is near and the path carries it to
// within STAND_REACH_YARDS (GoTo::Carried, the walk's own judge). The stand is moved there and its cast sector judged
// from it. A stand too far off to judge stays as probed: the walk judges it
Fish::StandWalk MeshStand(Player* bot, WorldPosition& stand, WorldPosition const& water, bool& onMesh)
{
    onMesh = false;
    if (bot->GetExactDist2d(stand.GetPositionX(), stand.GetPositionY()) > MESH_JUDGE_YARDS)
        return Fish::StandWalk::Wet;
    PathGenerator path(bot);
    path.CalculatePath(stand.GetPositionX(), stand.GetPositionY(), stand.GetPositionZ());
    G3D::Vector3 const& end = path.GetActualEndPosition();
    if (!GoTo::Carried(static_cast<uint32>(path.GetPathType()), stand.GetExactDist(end.x, end.y, end.z),
                       STAND_REACH_YARDS))
        return Fish::StandWalk::Unreached;
    WorldPosition aim;
    float const facing = std::atan2(water.GetPositionY() - end.y, water.GetPositionX() - end.x);
    if (SectorWet(bot, end.x, end.y, end.z, facing, aim) < SECTOR_WET)
        return Fish::StandWalk::Dry;
    stand = WorldPosition(bot->GetMapId(), end.x, end.y, end.z);
    onMesh = true;
    return Fish::StandWalk::Wet;
}

// The stand did not hold: neither it nor where the walk to it ended is taken again
void LeaveStand(Player* bot, NewRpgInfo::DoFish& data)
{
    data.refused.push_back(StandOf(data.stand, data.water));
    data.refused.push_back(StandOf(WorldPosition(bot), data.water));
    data.stand = WorldPosition();
}

// A test bot's watching tick: the longest gap between two of them while the cast is out
void NoteWatchTick(PlayerbotAI* botAI, NewRpgInfo::DoFish& data)
{
    if (!botAI->testConstraints)
        return;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    if (data.watchMs)
        data.watchGapMs = std::max(data.watchGapMs, getMSTimeDiff(data.watchMs, now));
    data.watchMs = now;
}

// A test bot's line at each cast without a catch: how it ended and the longest gap between two watching ticks
void TraceMiss(PlayerbotAI* botAI, NewRpgInfo::DoFish const& data, char const* how, GameObject const* bobber)
{
    if (!botAI->testConstraints)
        return;
    LOG_INFO("playerbots",
             "[Probe] {} fish miss {}: {} ms since the cast, longest tick gap {} ms, bobber {}, pool {}, casts {}",
             botAI->GetBot()->GetName(), how, GetMSTimeDiffToNow(data.castMs), data.watchGapMs,
             bobber ? static_cast<int32>(bobber->getLootState()) : -1, !data.pool.IsEmpty(), data.casts);
}

// The trip's clocks (FishRules.h Trip): its time at the water from its first cast, its age and its minutes
Fish::Trip Clocks(PlayerbotAI* botAI, NewRpgInfo::DoFish const& data)
{
    constexpr float MS_PER_MINUTE = static_cast<float>(MINUTE * IN_MILLISECONDS);
    Fish::Trip trip;
    trip.cast = data.firstCastMs != 0;
    if (trip.cast)
        trip.minutes = GetMSTimeDiffToNow(data.firstCastMs) / MS_PER_MINUTE;
    trip.statusMinutes = GetMSTimeDiffToNow(botAI->rpgInfo.startT) / MS_PER_MINUTE;
    if (data.planMs)
        trip.planMinutes = data.planMs / MS_PER_MINUTE;
    return trip;
}

// The cast's channel seen (the watch or the hold): the stand holds, so its refused casts count in a row again
// (FishRules.h RefusedAfter)
void SeeChannel(NewRpgInfo::DoFish& data)
{
    data.channelSeen = true;
    data.refusedCasts = Fish::RefusedAfter(data.refusedCasts, true);
}

// The bot faces the water before its cast. The core aims the bobber at the facing the bot holds when the spell runs
// (Spell.cpp TARGET_DEST_CASTER_FISHING), in the unit update before the movement update that would apply a
// SetFacingTo turn (Unit::Update), so the turn door writes the orientation itself and the cast waits for its answer;
// else the cast goes where the walk or another action left the bot turned and starts no channel (WR25a-2: 8 of 30
// first casts at a stand, 11 of 987 later ones)
bool FaceWater(PlayerbotAI* botAI, NewRpgInfo::DoFish const& data, float facing)
{
    Player* const bot = botAI->GetBot();
    if (botAI->testConstraints)
    {
        float const off = Position::NormalizeOrientation(bot->GetOrientation() - facing);
        float const degrees = std::min(off, 2.0f * static_cast<float>(M_PI) - off) * 180.0f / static_cast<float>(M_PI);
        if (degrees > CAST_HALF_ARC_DEGREES)
            LOG_INFO("playerbots", "[Probe] {} fish turn {:.0f} degrees before cast {}", bot->GetName(), degrees,
                     data.casts + 1);
    }
    return botAI->Face(TurnGoal::To(facing), TurnSnapSite::Fish);
}

// The cast is over: the next tick casts again
void CastOver(NewRpgInfo::DoFish& data)
{
    data.castMs = 0;
    data.watchMs = 0;
    data.watchGapMs = 0;
}

// The bot's bobber when a fish bites (GO_READY), else nullptr
GameObject* Bite(Player* bot, NewRpgInfo::DoFish const& data)
{
    GameObject* const bobber = bot->GetGameObject(data.spell);
    return bobber && bobber->GetEntry() == BOBBER && bobber->getLootState() == GO_READY ? bobber : nullptr;
}

// A bite clicked: the core rolls the catch at the click and opens its loot to the bot (GameObject::Use): the bobber's,
// or the pool's when the bobber lies in it. Junk opens loot but is no catch; no loot is a fish that got away
void Click(PlayerbotAI* botAI, NewRpgInfo::DoFish& data, GameObject* bobber)
{
    Player* const bot = botAI->GetBot();
    bobber->Use(bot);
    bool const lootOpen = !bot->GetLootGUID().IsEmpty();
    if (Fish::Caught(lootOpen, bobber->GetSpellId()))
    {
        ++data.catches;
        data.missesInARow = 0;
    }
    else
    {
        TraceMiss(botAI, data, lootOpen ? "junk" : "no_loot", bobber);
        ++data.missesInARow;
    }
    CastOver(data);
}

// Why a trip is still on at its deadline (profession coverage WPC12): both clocks and the plan, the branch its last
// tick waited in and what holds the bot there
void TraceDeadline(PlayerbotAI* botAI, NewRpgInfo::DoFish const& data, char const* word)
{
    Player* const bot = botAI->GetBot();
    Fish::Trip const trip = Clocks(botAI, data);
    LOG_INFO("playerbots",
             "[Professions] {} fishing trip deadline trace: word {}, status {:.1f} min, water {:.1f} min (cast {}), "
             "plan {:.1f} min, wait {}, last tick {} s ago, combat {}, mounted {}, flying {}, fly aura {}, moving {}, "
             "at ({:.1f}, {:.1f}, {:.1f}), stand ({:.1f}, {:.1f}, {:.1f}) {:.1f} yd, on mesh {}, probes {}, refused {}",
             bot->GetName(), word, trip.statusMinutes, trip.minutes, trip.cast ? 1 : 0, trip.planMinutes,
             data.waitAt ? data.waitAt : "none",
             data.tickMs ? static_cast<int32>(GetMSTimeDiffToNow(data.tickMs) / IN_MILLISECONDS) : -1,
             bot->IsInCombat(), bot->IsMounted(), bot->IsFlying(), bot->HasFlyAura(), bot->isMoving(),
             bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), data.stand.GetPositionX(),
             data.stand.GetPositionY(), data.stand.GetPositionZ(),
             bot->GetExactDist(data.stand.GetPositionX(), data.stand.GetPositionY(), data.stand.GetPositionZ()),
             data.standOnMesh, data.probes, data.refusedCasts);
}
}  // namespace

bool NewRpgDoFishAction::Execute(Event /*event*/)
{
    auto* dataPtr = std::get_if<NewRpgInfo::DoFish>(&botAI->rpgInfo.data);
    if (!dataPtr)
        return false;
    NewRpgInfo::DoFish& data = *dataPtr;
    data.tickMs = std::max<uint32>(getMSTime(), 1);
    if (!bot->IsAlive() || bot->IsInCombat())
    {
        data.waitAt = bot->IsAlive() ? "combat" : "dead";
        return false;
    }

    if (bot->GetMapId() != data.shore.GetMapId())
    {
        Finish(MAP_CHANGED);
        return true;
    }
    // The first tick: the skill, the rank it casts and a pole
    if (!data.spell)
    {
        for (uint32 rank : FISHING_RANKS)
            if (bot->HasSpell(rank))
            {
                data.spell = rank;
                break;
            }
        if (!data.spell || !bot->GetSkillValue(SKILL_FISHING))
        {
            Finish(NO_SKILL);
            return true;
        }
        if (!FindPole(bot))
        {
            Finish(NO_POLE);
            return true;
        }
    }
    // Profession coverage WPC29: a session ends at its time or once its lag closed (O(1) without one)
    if (char const* ended = Planner::SessionEnded(botAI))
    {
        Finish(ended);
        return true;
    }
    // The trip's own ends (FishRules.h): full bags, its time at the water, a water that gives nothing; a fight ends it
    // by OnCombat
    Fish::Trip trip = Clocks(botAI, data);
    trip.bagShare = AI_VALUE(uint8, "bag space") / 100.0;
    trip.missesInARow = data.missesInARow;
    trip.chance = data.chance;
    if (Fish::TripEnd const end = Fish::Ends(trip); end != Fish::TripEnd::None && !data.castMs)
    {
        Finish(TRIP_END_WORDS[static_cast<std::size_t>(end)]);
        return true;
    }

    // World PvP WP67b: no stand is looked for at a shore a player covers whom the bot keeps away from
    if (!data.stand.IsValid())
        if (WorldPvp::Cover const cover = WorldPvp::LookForCover(botAI); cover.count)
        {
            bool const covered = WorldPvp::Covers(
                cover, {data.shore.GetPositionX(), data.shore.GetPositionY(), data.shore.GetPositionZ()});
            if (WorldPvp::PickUnderCover(botAI, WorldPvp::CoverWork::Fish, !covered, covered, true) ==
                WorldPvp::CoverAct::Wait)
            {
                Trace(data, "covered");
                return false;
            }
        }
    if (!data.stand.IsValid() && !Probe(data))
    {
        Finish(NO_WATER);
        return true;
    }
    if (std::optional<bool> const away = Away(data.stand, data.standOnMesh ? MESH_REACH_YARDS : STAND_REACH_YARDS))
    {
        Trace(data, *away ? "walk" : "walk unspent");
        return *away;
    }
    if (bot->isMoving())
    {
        Trace(data, "moving");
        return false;
    }
    if (data.castMs)
        return Watch(data);
    // The catch's loot is the pipeline's (StoreLootAction); one it left open is released before the next cast
    if (ObjectGuid const loot = bot->GetLootGUID(); !loot.IsEmpty())
    {
        if (!data.lootMs)
            data.lootMs = std::max<uint32>(getMSTime(), 1);
        if (GetMSTimeDiffToNow(data.lootMs) < LOOT_WAIT_MS)
        {
            Trace(data, "loot");
            return true;
        }
        bot->GetSession()->DoLootRelease(loot);
    }
    data.lootMs = 0;

    // Where the walk ended: in the water, or the cast sector towards the water not wet from here: the next stand
    WorldPosition aim;
    float const facing = bot->GetAngle(data.water.GetPositionX(), data.water.GetPositionY());
    if (bot->IsInWater() ||
        SectorWet(bot, bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), facing, aim) < SECTOR_WET)
    {
        Trace(data, bot->IsInWater() ? "stand in water" : "stand sector dry");
        TraceSector(botAI, "refused", WorldPosition(bot), data.water);
        LeaveStand(bot, data);
        if (data.probes >= MAX_PROBES)
            Finish(NO_WATER);
        return true;
    }
    // Fishing is not cast mounted or in a shapeshift (a trip arrives mounted); the mount policy keeps the bot on foot
    // from here (KeepsOnFoot). The one dismount request stops the bot too
    if (NewRpgHelpers::RealShapeshift(bot))
    {
        Trace(data, "shapeshift");
        botAI->RemoveShapeshift();
        return true;
    }
    if (bot->IsMounted())
    {
        Trace(data, "dismount");
        CheckMountStateAction::Dismount(bot, MountRules::How::Plain);
        return true;
    }
    if (!PoleInHand(data))
    {
        Finish(POLE_REFUSED);
        return true;
    }
    if (!FaceWater(botAI, data, facing))
        return true;
    if (!botAI->CastSpell(data.spell, bot))
    {
        Trace(data, "cast refused");
        data.refusedCasts = Fish::RefusedAfter(data.refusedCasts, false);
        if (Fish::StandLost(data.refusedCasts))
            LeaveStand(bot, data);
        return true;
    }
    data.castMs = std::max<uint32>(getMSTime(), 1);
    if (!data.firstCastMs)
        data.firstCastMs = data.castMs;
    data.channelSeen = false;
    ++data.casts;
    return true;
}

bool NewRpgDoFishAction::Probe(NewRpgInfo::DoFish& data)
{
    if (data.probes >= MAX_PROBES)
        return false;
    ++data.probes;
    data.refusedCasts = 0;
    data.pool = ObjectGuid::Empty;
    auto const started = std::chrono::steady_clock::now();
    StandCounts counts;
    char const* way = nullptr;
    uint32 meshDry = 0;  // stands whose path's end has a dry sector
    // The first stand the walk does not reach, with its water and pool: taken only when no way has another, since the
    // walk ends short of it, where nobody judged the water (fish-westfall-A: 9.7 yd short, out of the water's sight)
    WorldPosition shortStand;
    WorldPosition shortWater;
    ObjectGuid shortPool;
    auto const take = [&](std::vector<WorldPosition> const& points, WorldPosition const& water, ObjectGuid pool)
    {
        std::vector<Fish::Stand> stands;
        for (WorldPosition const& point : points)
            stands.push_back(StandOf(point, water));
        WorldPosition stand;
        bool onMesh = false;
        Fish::StandPick const pick = Fish::PickStand(stands, data.refused, MESH_TRIES,
                                                     [&](std::size_t i)
                                                     {
                                                         stand = points[i];
                                                         Fish::StandWalk const walk =
                                                             MeshStand(bot, stand, water, onMesh);
                                                         return Fish::Judged{walk, StandOf(stand, water)};
                                                     });
        meshDry += pick.dry;
        if (pick.unreached && !shortStand.IsValid())
        {
            shortStand = points[*pick.unreached];
            shortWater = water;
            shortPool = pool;
        }
        if (!pick.taken)
            return false;
        data.stand = stand;
        data.water = water;
        data.pool = pool;
        data.standOnMesh = onMesh;
        return true;
    };
    // A live pool near the place first (the surer catch, FishRules.h)
    if (GameObject* pool = NearestPool(botAI, data.shore))
    {
        WorldPosition const water(pool->GetMapId(), pool->GetPositionX(), pool->GetPositionY(), pool->GetPositionZ());
        if (take(Stands(bot, water, Fish::POOL_RINGS, counts), water, pool->GetGUID()))
            way = "pool";
    }
    // The bot on dry ground at the place with water in its cast sector: it fishes where it stands
    if (!way && !bot->IsInWater() &&
        bot->GetExactDist2d(data.shore.GetPositionX(), data.shore.GetPositionY()) < HERE_YARDS)
        for (int i = 0; i < HERE_DIRECTIONS; ++i)
        {
            WorldPosition aim;
            float const facing = 2.0f * static_cast<float>(M_PI) * i / HERE_DIRECTIONS;
            if (SectorWet(bot, bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), facing, aim) < SECTOR_WET)
                continue;
            if (!Fish::Refused(data.refused, StandOf(WorldPosition(bot), aim)))
            {
                data.stand = WorldPosition(bot);
                data.water = aim;
                data.standOnMesh = true;  // no walk
                way = "here";
            }
            break;
        }
    // Else the open water nearest the place, and further out the same way, with a stand on its shore
    if (!way)
    {
        float bearing = 0.0f;
        WorldPosition nearest = NearestWater(bot, data.shore, bearing);
        if (nearest.IsValid())
            for (float const out : OFFSHORE_YARDS)
            {
                float const x = nearest.GetPositionX() + std::cos(bearing) * out;
                float const y = nearest.GetPositionY() + std::sin(bearing) * out;
                float const level = FishableLevel(bot->GetMap(), bot->GetPhaseMask(), x, y, nearest.GetPositionZ());
                if (level == INVALID_HEIGHT)
                    continue;
                if (take(Stands(bot, WorldPosition(bot->GetMapId(), x, y, level), Fish::OPEN_RINGS, counts),
                         WorldPosition(bot->GetMapId(), x, y, level), ObjectGuid::Empty))
                {
                    way = "open";
                    break;
                }
            }
    }
    if (!way && shortStand.IsValid())
    {
        data.stand = shortStand;
        data.water = shortWater;
        data.pool = shortPool;
        data.standOnMesh = false;
        way = "short";
    }
    if (botAI->testConstraints)
        LOG_INFO(
            "playerbots",
            "[Probe] {} fish probe {}: {}, ring points {}, dry {}, wet {}, path end dry {}, on mesh {}, {} us",
            bot->GetName(), data.probes, way ? way : "none", counts.points, counts.dry, counts.wet, meshDry,
            data.standOnMesh,
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count());
    if (!way)
        return false;
    TraceSector(botAI, "taken", data.stand, data.water);
    data.chance = ChanceHere(bot, !data.pool.IsEmpty());
    return true;
}

bool NewRpgDoFishAction::KeepsOnFoot(PlayerbotAI* botAI, Player* bot)
{
    auto const* data = std::get_if<NewRpgInfo::DoFish>(&botAI->rpgInfo.data);
    return data && !(data->stand == WorldPosition()) && data->stand.GetMapId() == bot->GetMapId() &&
           bot->GetExactDist2d(data->stand.GetPositionX(), data->stand.GetPositionY()) < ON_FOOT_YARDS;
}

bool NewRpgDoFishAction::PastDeadline(PlayerbotAI* botAI)
{
    auto const* data = std::get_if<NewRpgInfo::DoFish>(&botAI->rpgInfo.data);
    return data && Fish::PastDeadline(Clocks(botAI, *data));
}

void NewRpgDoFishAction::Trace(NewRpgInfo::DoFish& data, char const* where)
{
    data.waitAt = where;
    if (!botAI->testConstraints || where == traced)
        return;
    traced = where;
    LOG_INFO(
        "playerbots",
        "[Probe] {} fish wait {}: at ({:.1f}, {:.1f}, {:.1f}), stand ({:.1f}, {:.1f}, {:.1f}) {:.1f} yd, moving {}, "
        "mounted {}, shapeshifted {}, loot {}, casts {}",
        bot->GetName(), where, bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), data.stand.GetPositionX(),
        data.stand.GetPositionY(), data.stand.GetPositionZ(),
        bot->GetExactDist(data.stand.GetPositionX(), data.stand.GetPositionY(), data.stand.GetPositionZ()),
        bot->isMoving(), bot->IsMounted(), static_cast<uint32>(bot->GetShapeshiftForm()), !bot->GetLootGUID().IsEmpty(),
        data.casts);
}

bool NewRpgDoFishAction::PoleInHand(NewRpgInfo::DoFish& data)
{
    Item* const worn = MainHand(bot);
    if (IsPole(worn))
        return true;
    Item* const pole = FindPole(bot);
    if (!pole)
        return false;
    // What the pole replaces (a two-handed pole sends the off-hand to the bags), remembered until it is back in hand
    Item* const off = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND);
    FishGear::Held& held = botAI->fishGear;
    if (Fish::Remembers(held.pending, worn != nullptr))
        held.weapon = worn ? worn->GetGUID() : ObjectGuid::Empty;
    if (Fish::Remembers(held.pending, off != nullptr))
        held.offhand = off ? off->GetGUID() : ObjectGuid::Empty;
    held.pending = true;
    Equip(bot, pole, EQUIPMENT_SLOT_MAINHAND);
    return IsPole(MainHand(bot));
}

bool NewRpgDoFishAction::Watch(NewRpgInfo::DoFish& data)
{
    NoteWatchTick(botAI, data);
    Spell* const channel = bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
    bool const fishing = channel && channel->m_spellInfo && IsFishingRank(channel->m_spellInfo->Id);
    if (fishing)
        SeeChannel(data);
    if (GameObject* const bobber = Bite(bot, data))
    {
        Click(botAI, data, bobber);
        return true;
    }
    if (fishing && GetMSTimeDiffToNow(data.castMs) < CAST_STALL_MS)
        return true;
    if (!data.channelSeen && GetMSTimeDiffToNow(data.castMs) < CAST_START_MS)
        return true;
    // The channel ended without a bite (the fish got away), or the cast never started (no water ahead, refused)
    if (data.channelSeen)
    {
        TraceMiss(botAI, data, "got_away", bot->GetGameObject(data.spell));
        ++data.missesInARow;
    }
    else
    {
        TraceMiss(botAI, data, "no_channel", nullptr);
        data.refusedCasts = Fish::RefusedAfter(data.refusedCasts, false);
        if (Fish::StandLost(data.refusedCasts))
            LeaveStand(bot, data);
    }
    CastOver(data);
    return true;
}

bool NewRpgDoFishAction::HoldFishChannel(PlayerbotAI* botAI)
{
    auto* const data = std::get_if<NewRpgInfo::DoFish>(&botAI->rpgInfo.data);
    if (!data || !data->castMs)
        return false;
    Player* const bot = botAI->GetBot();
    Spell* const channel = bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
    if (!channel || !channel->m_spellInfo || !IsFishingRank(channel->m_spellInfo->Id) || bot->IsInCombat())
        return false;
    PerfMonitorScope scope(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "NewRpgDoFish::HoldChannel")
                                                    : nullptr);
    SeeChannel(*data);
    NoteWatchTick(botAI, *data);
    if (GameObject* const bobber = Bite(bot, *data))
        Click(botAI, *data, bobber);
    return true;
}

void NewRpgDoFishAction::Finish(char const* word)
{
    RpgStatus::End(botAI, StatusEnd::Outcome::Abandoned, {.word = word});
}

void NewRpgDoFishAction::EndTrip(PlayerbotAI* botAI, NewRpgInfo::DoFish const& data, StatusEnd::Outcome outcome,
                                 char const* word)
{
    Player* const bot = botAI->GetBot();
    if (!bot)
        return;
    if (Spell* channel = bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
        channel && channel->m_spellInfo && IsFishingRank(channel->m_spellInfo->Id))
        bot->InterruptSpell(CURRENT_CHANNELED_SPELL);
    if (ObjectGuid const loot = bot->GetLootGUID(); loot.IsGameObject())
        if (GameObject* go = botAI->GetGameObject(loot);
            go && (go->GetEntry() == BOBBER || go->GetGoType() == GAMEOBJECT_TYPE_FISHINGHOLE))
            bot->GetSession()->DoLootRelease(loot);
    if (data.catches && botAI->planner.goals)
        Planner::GoalApply::NoteCatch(*botAI->planner.goals);
    RestoreGear(botAI);
    char const* const source = outcome == StatusEnd::Outcome::TimedOut ? DEADLINE : word;
    if (outcome == StatusEnd::Outcome::TimedOut)
        TraceDeadline(botAI, data, word);
    uint32 const area = bot->GetAreaId();
    LOG_INFO("playerbots",
             "[Professions] {} fishing trip {}: area {}, {} casts, {} catches, {} at a pool, chance {:.2f}, weapon "
             "back {}, {} s",
             bot->GetName(), source, area, data.casts, data.catches, data.pool.IsEmpty() ? "not" : "", data.chance,
             botAI->fishGear.pending ? 0 : 1, GetMSTimeDiffToNow(botAI->rpgInfo.startT) / IN_MILLISECONDS);
    // The trip's casts beside its catches (WR19c); the row's own area column says where
    EventLog::Emit(bot, EventLog::EventType::FishTrip, source, data.casts, data.catches);
}

void NewRpgDoFishAction::OnCombat(PlayerbotAI* botAI)
{
    if (std::holds_alternative<NewRpgInfo::DoFish>(botAI->rpgInfo.data))
        RpgStatus::End(botAI, StatusEnd::Outcome::Abandoned,
                       {.word = TRIP_END_WORDS[static_cast<std::size_t>(Fish::TripEnd::Fight)]});
}

void NewRpgDoFishAction::OnLogout(PlayerbotAI* botAI)
{
    if (std::holds_alternative<NewRpgInfo::DoFish>(botAI->rpgInfo.data))
        RpgStatus::End(botAI, StatusEnd::Outcome::Abandoned, {.word = LOGOUT});
    else
        RestoreGear(botAI);
}

void NewRpgDoFishAction::RetryGear(PlayerbotAI* botAI)
{
    // A new trip keeps the pole in hand; its own end gives the weapons back
    if (std::holds_alternative<NewRpgInfo::DoFish>(botAI->rpgInfo.data) ||
        GetMSTimeDiffToNow(botAI->fishGear.triedMs) < GEAR_RETRY_MS)
        return;
    RestoreGear(botAI);
    if (!botAI->fishGear.pending)
        LOG_INFO("playerbots", "[Professions] {} has its weapons back after its fishing trip",
                 botAI->GetBot()->GetName());
}
