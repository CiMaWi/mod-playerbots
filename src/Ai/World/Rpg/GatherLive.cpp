/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GatherLive.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "BotTravel.h"
#include "CatchUpRules.h"
#include "Chat.h"
#include "DBCStores.h"
#include "EarnRules.h"
#include "FarTaste.h"
#include "Formulas.h"
#include "GatherNodeMgr.h"
#include "GatherRules.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "PerfMonitor.h"
#include "PlaceFeed.h"
#include "PlaceMemoryRules.h"
#include "PlannerIndexViews.h"
#include "PlannerIndexes.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "PoolMgr.h"
#include "SkillPathBridge.h"
#include "SkillPathLive.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StringConvert.h"
#include "StringFormat.h"
#include "ThreadCheck.h"
#include "Timer.h"
#include "WorldSession.h"
#include "WorldTravelConfig.h"

namespace Planner
{
namespace
{
constexpr std::size_t NODES_SHOWN = 12;
constexpr std::size_t STOPS_SHOWN = 24;
constexpr float PASS_BY_YARDS = 100.0f;  // the nodes the command offers the pass-by rule: this near, there and back
constexpr float DETOUR_FACTOR = 2.0f;
constexpr uint32 OUTLAND_MAP = 530;  // the content band of a kill's XP (Acore::XP::BaseGain)
constexpr uint32 NORTHREND_MAP = 571;
constexpr uint32 RATE_PUBLISH_MS = 15000;  // the observed rate's publication, a few times a minute (WPC13b)

// The observed rate's tally (WPC13b): the map threads add spans, the world thread fades and publishes it
std::mutex rateMutex;
GatherRate::Book rateBook;  // under rateMutex
uint64 rateSpans = 0;       // under rateMutex: spans observed since the start
uint64 rateSkipped = 0;     // under rateMutex: ended circuits that were no observation (mixed ways, cut at once)
SharedSlot<GatherRate::Snapshot> rateSlot;  // any thread
uint32 rateTimer = 0;                       // world thread only
uint32 ratePublishedMs = 0;                 // world thread only: the last publication's time

char const* WayWord(GatherRate::Way way)
{
    switch (way)
    {
        case GatherRate::Way::Herbalism:
            return "herbalism";
        case GatherRate::Way::Mining:
            return "mining";
        case GatherRate::Way::Creatures:
            return "creatures";
        default:
            return "none";
    }
}

void PublishRates(std::shared_ptr<GatherRate::Snapshot const> snapshot)
{
    ratePublishedMs = getMSTime();
    rateSlot.Publish(std::move(snapshot));
}

uint32 SellCopper(uint32 item)
{
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
    return proto ? proto->SellPrice : 0;
}

// The spawn point's risk to a bot of the level (WR13b): its hostile creatures' level above the bot's, their elite
// share (GatherNodeMgr::Load; none within 40 yd: those within 120 yd; none there: 0)
Materials::PlaceRisk SpawnRisk(GatherNodeSpawn const& spawn, uint32 level)
{
    Materials::PlaceRisk risk;
    risk.levelsAbove = std::max(spawn.mobLevel - static_cast<float>(level), 0.0f);
    risk.eliteShare = spawn.eliteShare;
    return risk;
}

Planner::QuestPlan::Point HereOf(Snapshot const& snapshot)
{
    return {snapshot.position.x, snapshot.position.y, snapshot.position.z};
}

std::vector<GatherNodeSpawn> const* ZoneSpawns(uint32 mapId, uint32 zone)
{
    auto const& all = sGatherNodeMgr.Spawns();
    if (auto const map = all.find(mapId); map != all.end())
        if (auto const zoneSpawns = map->second.find(zone); zoneSpawns != map->second.end())
            return &zoneSpawns->second;
    return nullptr;
}

// The zone's spawn points as the gather rules' nodes: their yields (the recipe index's node rows) at the bot's prices
// and their risk to it
std::vector<Gather::Node> NodesOf(std::vector<GatherNodeSpawn> const& spawns, uint32 zone, uint32 level,
                                  SkillPath::Path const* path, PathData const& data, Market::View const& market)
{
    std::unordered_map<uint32, std::vector<Gather::Yield>> yieldsOf;
    for (Recipes::NodeRow const& row : data.recipes->Nodes())
        if (row.zone == zone)
        {
            SkillPath::Material const* material = path ? SkillPath::MaterialOf(*path, row.item) : nullptr;
            yieldsOf[row.entry].push_back(Gather::PricedYield(
                row.item, row.perNode, material ? material->copperEach : 0u, SellCopper(row.item), market));
        }
    std::vector<Gather::Node> nodes;
    nodes.reserve(spawns.size());
    for (GatherNodeSpawn const& spawn : spawns)
    {
        Gather::Node node;
        node.id = spawn.spawnId;
        node.skill = static_cast<uint16>(spawn.skillId);
        node.required = spawn.reqSkillValue;
        node.at = {spawn.pos.GetPositionX(), spawn.pos.GetPositionY(), spawn.pos.GetPositionZ()};
        node.respawnSecs = spawn.respawnSecs;
        node.share = spawn.share;
        node.pools = spawn.pools;
        node.risk = SpawnRisk(spawn, level);
        if (auto const yields = yieldsOf.find(spawn.entry); yields != yieldsOf.end())
            node.yields = yields->second;
        nodes.push_back(std::move(node));
    }
    return nodes;
}

Gather::Gatherer GathererOf(Player* bot, Materials::Rates const& rates, GatherRate::View const& gatherRates)
{
    Gather::Gatherer gatherer;
    gatherer.zone = bot->GetZoneId();
    gatherer.gatherRates = gatherRates;
    for (uint16 const skill : {SKILL_HERBALISM, SKILL_MINING, SKILL_SKINNING})
        gatherer.skills.push_back({skill, bot->GetSkillValue(skill), bot->GetMaxSkillValue(skill)});
    Gather::SetRates(gatherer, rates, sGatherNodeMgr.Rates(), bot->GetSpeed(MOVE_RUN));
    return gatherer;
}

std::string SkillText(Gather::Gatherer const& gatherer, uint16 skill, char const* name)
{
    Gather::SkillValue const* value = gatherer.Find(skill);
    return value ? Acore::StringFormat("{} {}/{}", name, value->value, value->max) : std::string(name) + " none";
}

// The zone's creature spawns as the gather rules' creature stops (professions WR20c, DECISIONS WR.24): the drop rows'
// kinds that give a material the bot's skill path pays for (a hide only with skinning) or, for a bot short of gold,
// any kind with a row it can take; each of their spawns on the bot's map within a circuit's reach of it. Economy EC6b:
// the zone and the anchor are a caller's (a catch-up trip's, else the bot's own), and `skins` chooses every kind the
// bot may skin there besides (a skinning line's trip); `only` that one kind (a place, economy EC36b). A kill's
// yields are the kind's corpse rows, its hide its skinning rows, its XP the engine's base gain at the kind's middle
// level; the rows carry no coins (0). Refused: when every kind that gives a wanted material is one the bot may not
// fight (Gather::MayFight; not for friendliness), the wanted item and the least of their levels above the bot, for
// the map thread's skip row
struct CreatureStops
{
    std::vector<Gather::Node> stops;
    uint32 refusedItem{0};
    float refusedLevels{0.0f};
};

CreatureStops CreatureStopsOf(Snapshot const& snapshot, SkillPath::Path const* path, PathData const& data,
                              Gather::Gatherer const& gatherer, uint32 zone, Planner::QuestPlan::Point const& anchor,
                              Market::View const& market, bool skins, uint32 only = 0)
{
    CreatureStops out;
    bool const wants = path && !path->materials.empty();
    if (!wants && !Gather::ChoosesKind(false, true, skins, gatherer))  // no skin kind either
        return out;
    bool const skinner = gatherer.Find(Gather::SKINNING) != nullptr;
    std::vector<Recipes::DropRow const*> rows;
    std::vector<uint32> chosen;
    std::vector<uint32> wanted;
    for (Recipes::DropRow const& row : data.recipes->Drops())
    {
        bool const skin = row.kind == Recipes::DropKind::Skin;
        if (row.zone != zone || (skin && row.skill != Gather::SKINNING))
            continue;
        rows.push_back(&row);
        if (skin && !skinner)
            continue;
        bool const material = path && SkillPath::MaterialOf(*path, row.item);
        if (material)
            wanted.push_back(row.entry);
        if (Gather::ChoosesKind(material, skin, skins, gatherer))
            chosen.push_back(row.entry);
    }
    if (only)
        chosen.assign(1, only);
    std::sort(chosen.begin(), chosen.end());
    chosen.erase(std::unique(chosen.begin(), chosen.end()), chosen.end());
    ContentLevels const content = snapshot.position.map == OUTLAND_MAP     ? CONTENT_61_70
                                  : snapshot.position.map == NORTHREND_MAP ? CONTENT_71_80
                                                                           : CONTENT_1_60;
    float const reach = Gather::CIRCUIT_YARDS * Gather::CIRCUIT_YARDS;
    bool fightable = false;
    for (uint32 const entry : chosen)
    {
        // A critter is no stop: the attack action opens no fight with one (NewRpgQuestAttack), so its stop would time
        // out (EC6b run 5: a skinning trip of four sheep, each written off after 90 s)
        CreatureTemplate const* creature = sObjectMgr->GetCreatureTemplate(entry);
        if (creature && creature->type == CREATURE_TYPE_CRITTER)
            continue;
        Gather::Node kind;
        kind.kind = Gather::StopKind::Creature;
        uint32 item = 0;
        for (Recipes::DropRow const* row : rows)
            if (row->entry == entry)
            {
                SkillPath::Material const* material = path ? SkillPath::MaterialOf(*path, row->item) : nullptr;
                Gather::Yield const yield = Gather::PricedYield(
                    row->item, row->perKill, material ? material->copperEach : 0u, SellCopper(row->item), market);
                (row->kind == Recipes::DropKind::Skin ? kind.creature.hide : kind.yields).push_back(yield);
                kind.creature.minLevel = row->minLevel;
                kind.creature.maxLevel = row->maxLevel;
                kind.creature.eliteShare = row->eliteShare;
                kind.creature.friendlyTo = row->friendlyTo;
                if (material && !item)
                    item = row->item;
            }
        if (creature)
            kind.creature.coinCopper =
                Gather::CoinsPerKill(creature->mingold, creature->maxgold, data.recipes->Rates().money);
        uint32 const top = std::max(kind.creature.minLevel, kind.creature.maxLevel);
        uint32 const middle = (kind.creature.minLevel + top) / 2;
        kind.creature.xpPerKill =
            static_cast<float>(Acore::XP::BaseGain(static_cast<uint8>(std::min<uint32>(snapshot.level, UINT8_MAX)),
                                                   static_cast<uint8>(std::min<uint32>(middle, UINT8_MAX)), content));
        kind.risk.levelsAbove = std::max(static_cast<float>(top) - static_cast<float>(snapshot.level), 0.0f);
        kind.risk.eliteShare = kind.creature.eliteShare;
        bool const isWanted = std::find(wanted.begin(), wanted.end(), entry) != wanted.end();
        if (Gather::MayFight(kind, gatherer))
            fightable = fightable || isWanted;
        else if (isWanted && !(kind.creature.friendlyTo & gatherer.side) &&
                 (!out.refusedItem || kind.risk.levelsAbove < out.refusedLevels))
        {
            out.refusedItem = item;
            out.refusedLevels = kind.risk.levelsAbove;
        }
        for (Recipes::DropSpawn const& spawn : data.recipes->DropSpawnsOf(zone, entry))
        {
            float const dx = spawn.x - anchor.x;
            float const dy = spawn.y - anchor.y;
            if (spawn.mapId != snapshot.position.map || dx * dx + dy * dy > reach)
                continue;
            Gather::Node stop = kind;
            stop.id = spawn.spawnId;
            stop.at = {spawn.x, spawn.y, spawn.z};
            stop.respawnSecs = spawn.respawnSecs;
            out.stops.push_back(std::move(stop));
        }
    }
    if (fightable)
        out = {std::move(out.stops), 0, 0.0f};
    return out;
}
}  // namespace

bool HandleNodesCommand(ChatHandler* handler, std::string name)
{
    Player* bot = !name.empty() && normalizePlayerName(name) ? ObjectAccessor::FindPlayerByName(name) : nullptr;
    PlayerbotAI* botAI = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
    if (!botAI || !bot->IsInWorld())
    {
        handler->SendErrorMessage("Usage: playerbots professions nodes <bot> (an online bot; {} is none)", name);
        return false;
    }
    PathData const data = PathDataNow();
    std::shared_ptr<UpkeepIndex const> const upkeep = UpkeepIndexReady() ? CurrentUpkeepIndex() : nullptr;
    if (!upkeep || !data.recipes)
    {
        handler->SendErrorMessage("Gather nodes: the upkeep or recipe index is not ready");
        return false;
    }
    // Commands run on the world thread outside the map updates: no map thread touches the bot (as `professions path`)
    PLAYERBOT_CHECK_WORLD_THREAD("professions nodes");
    Snapshot const snapshot = FillSnapshot(bot, 0);
    UpkeepNeeds::NeedList needs;
    UpkeepNeeds::NeedRates const rates = BotNeedRates(botAI, snapshot);
    std::shared_ptr<SkillPath::Path const> const path =
        NeedsWithPath(snapshot, *upkeep, rates, PathInputsOf(botAI), data, needs);
    Gather::Gatherer const gatherer = GathererOf(
        bot,
        SkillPathBridge::RatesOf(snapshot, SkillPathBridge::ReserveBeforeProfession(needs), rates.earnCopperPerMinute),
        data.gatherRates);

    uint32 const mapId = bot->GetMapId();
    uint32 const zone = bot->GetZoneId();
    std::vector<GatherNodeSpawn> const none;
    std::vector<GatherNodeSpawn> const* found = ZoneSpawns(mapId, zone);
    std::vector<GatherNodeSpawn> const& spawns = found ? *found : none;
    Planner::QuestPlan::Point const here{bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    std::vector<Gather::Node> nodes = NodesOf(spawns, zone, snapshot.level, path.get(), data, MarketView());
    Gather::ApplySight(nodes, snapshot.gatherUp, snapshot.gatherDown);
    std::unordered_map<uint32, GatherNodeSpawn const*> spawnOf;
    uint32 usable = 0;
    uint32 pooled = 0;
    for (GatherNodeSpawn const& spawn : spawns)
    {
        spawnOf[spawn.spawnId] = &spawn;
        pooled += spawn.share < 1.0f ? 1 : 0;
    }
    for (Gather::Node const& node : nodes)
        usable += Gather::Usable(node, gatherer) ? 1 : 0;
    std::sort(nodes.begin(), nodes.end(),
              [&here](Gather::Node const& a, Gather::Node const& b)
              {
                  float const ya = Planner::QuestPlan::Yards(here, a.at);
                  float const yb = Planner::QuestPlan::Yards(here, b.at);
                  return ya != yb ? ya < yb : a.id < b.id;
              });

    handler->PSendSysMessage(
        "Gather nodes of {} (level {}, zone {}, {}, {}, {}, run {:.1f} yd/s, need factor {:.2f}, "
        "minute {:.1f}): {} spawn points, {} usable, {} pooled, {} seen up, {} empty or taken",
        bot->GetName(), snapshot.level, zone, SkillText(gatherer, SKILL_HERBALISM, "herbalism"),
        SkillText(gatherer, SKILL_MINING, "mining"), SkillText(gatherer, SKILL_SKINNING, "skinning"),
        gatherer.rates.runSpeed, gatherer.rates.factor, gatherer.rates.minuteValue, nodes.size(), usable, pooled,
        snapshot.gatherUp.size(), snapshot.gatherDown.size());
    std::vector<Gather::Seen> inReach;
    for (std::size_t at = 0; at < nodes.size(); ++at)
    {
        Gather::Node const& node = nodes[at];
        float const yards = Planner::QuestPlan::Yards(here, node.at);
        Gather::Seen const seen{node, yards * DETOUR_FACTOR};
        if (yards <= PASS_BY_YARDS)
            inReach.push_back(seen);
        if (at >= NODES_SHOWN)
            continue;
        double const net = Gather::Net(seen, gatherer);
        handler->PSendSysMessage(
            "  - spawn {} entry {} skill {} req {} at {:.0f} yd: respawn {} s, share {:.2f}, danger level {:.0f} "
            "(+{:.0f}, elite {:.2f}), {} yields, worth {:.1f}, net there and back {}",
            node.id, spawnOf[node.id]->entry, node.skill, node.required, yards, node.respawnSecs, node.share,
            spawnOf[node.id]->mobLevel, node.risk.levelsAbove, node.risk.eliteShare, node.yields.size(),
            Gather::NodeWorth(node, gatherer),
            net == Gather::REFUSED ? std::string("refused") : Acore::StringFormat("{:.1f}", net));
    }
    std::size_t const pick = Gather::PassBy(inReach, gatherer);
    handler->PSendSysMessage(
        "  pass by (within {:.0f} yd): {}", PASS_BY_YARDS,
        pick == Gather::NO_PICK ? std::string("none pays") : Acore::StringFormat("spawn {}", inReach[pick].node.id));

    Gather::Circuit const circuit = Gather::BuildCircuit(here, nodes, gatherer);
    std::string stops;
    for (std::size_t at = 0; at < circuit.stops.size() && at < STOPS_SHOWN; ++at)
        stops += Acore::StringFormat("{}{}", at ? " " : "", circuit.stops[at]);
    handler->PSendSysMessage(
        "  circuit from here: {} stops, lap {:.0f} yd, {:.1f} min, longest respawn {} s, {}, worth "
        "{:.1f} per lap{}{}",
        circuit.stops.size(), circuit.lapYards, circuit.lapMinutes, circuit.longestRespawnSecs,
        circuit.once ? std::string("walked once") : Acore::StringFormat("{} laps", circuit.laps), circuit.worthPerLap,
        stops.empty() ? "" : ": ", stops);
    Goals::GatherNode const option = Gather::CircuitOption(circuit, nodes, gatherer, mapId);
    if (option.id)
        handler->PSendSysMessage(
            "  planner option: first stop {}, {:.1f} min, copper {:.0f}, item worth {:.0f}, skill points {:.1f}, "
            "danger +{:.1f} (elite {:.2f})",
            option.id, option.gatherMinutes, option.copperWorth, option.itemWorth, option.skillPoints,
            option.levelsAbove, option.eliteShare);
    return true;
}

uint32 GatherToolCategory(uint16 skill)
{
    // The base-rank Mining spell, the one OpenLootAction::DoLoot casts at a vein; the Skinning spell its corpse cast
    // uses (a skinner without a knife plans no creature circuit, economy EC7)
    constexpr uint32 MINING_SPELL = 2575;
    constexpr uint32 SKINNING_SPELL = 8613;
    uint32 const spellId = skill == SKILL_MINING ? MINING_SPELL : skill == SKILL_SKINNING ? SKINNING_SPELL : 0;
    SpellInfo const* spell = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
    return spell ? spell->TotemCategory[0] : 0;
}

bool HoldsGatherTool(std::vector<uint32> const& toolsHeld, uint16 skill)
{
    uint32 const category = GatherToolCategory(skill);
    TotemCategoryEntry const* wanted = category ? sTotemCategoryStore.LookupEntry(category) : nullptr;
    if (!wanted)
        return true;
    // The engine's rule (Player::IsTotemCategoryCompatiableWith): the same type, the held mask covers the wanted one
    return std::any_of(toolsHeld.begin(), toolsHeld.end(),
                       [wanted](uint32 tool)
                       {
                           ItemTemplate const* proto = sObjectMgr->GetItemTemplate(tool);
                           TotemCategoryEntry const* held = proto && proto->TotemCategory
                                                                ? sTotemCategoryStore.LookupEntry(proto->TotemCategory)
                                                                : nullptr;
                           return held && held->categoryType == wanted->categoryType &&
                                  (held->categoryMask & wanted->categoryMask) == wanted->categoryMask;
                       });
}

namespace
{
// The bot as the circuit rules see it (WR13b)
Gather::Gatherer GathererOf(Snapshot const& snapshot, Materials::Rates const& rates, PathData const& data,
                            bool shortOfGold)
{
    Gather::Gatherer gatherer;
    // A miner without a pick plans no vein (WPC8): the cast asks for one, so each vein timed out until the tool errand
    // bought it
    for (Skill const& skill : snapshot.skills)
        if ((skill.id == SKILL_HERBALISM || skill.id == SKILL_MINING || skill.id == SKILL_SKINNING) &&
            HoldsGatherTool(snapshot.toolsHeld, skill.id))
            gatherer.skills.push_back({skill.id, skill.value, skill.max});
    gatherer.level = snapshot.level;
    gatherer.side = Materials::SideBit(snapshot.team);
    gatherer.shortOfGold = shortOfGold;
    gatherer.zone = snapshot.zone;
    gatherer.gatherRates = data.gatherRates;
    Gather::SetRates(gatherer, rates, sGatherNodeMgr.Rates(), snapshot.runSpeed);
    gatherer.rates.groupSize = std::max<uint8>(snapshot.groupSize, 1);
    return gatherer;
}

// Economy EC6b: the catch-up trip's places (CatchUpRules.h), built once from immutable data. Per map, zone, skill
// and requirement one spot at the spawn nearest the group's middle: a node kind from GatherNodeMgr's spawns, a
// skinnable creature from the recipe index's skinning rows at its top level (apart by side and elite). Every spawn's
// zone and point by its stop key, so a later plan finds a session's goal again (a plan made mid-trip offers the
// same first stop)
struct TripSpot
{
    CatchUp::Spot spot;
    uint32 level{0};  // a skinnable creature's top level; 0 for a node
    bool elite{false};
    uint8 friendlyTo{0};
};

struct StopPlace
{
    uint32 map{0};
    uint32 zone{0};
    uint16 skill{0};  // 0: a creature that has no hide
    Planner::QuestPlan::Point at;
    uint32 entry{0};  // a creature's
};

struct TripTable
{
    std::vector<TripSpot> spots;
    // Economy EC36b: one spot per map, zone and kind of creature that drops goods; its skill 0 without a hide
    std::vector<std::pair<TripSpot, uint32>> creatures;  // with the entry
    std::unordered_map<uint32, StopPlace> stops;         // by stop key (Gather::StopKey)
};

std::shared_ptr<TripTable const> BuildTripTable(Recipes::RecipeIndex const& index)
{
    auto table = std::make_shared<TripTable>();
    struct Group
    {
        TripSpot first;
        std::vector<Planner::QuestPlan::Point> points;
    };
    // map, zone, skill, required, friendly to, elite: an ordered key, so the same data gives the same spots
    std::map<std::tuple<uint32, uint32, uint16, uint32, uint8, bool>, Group> groups;
    std::map<std::tuple<uint32, uint32, uint32>, Group> kinds;  // map, zone, entry
    auto const add = [&groups](TripSpot const& spot, Planner::QuestPlan::Point const& at)
    {
        Group& group =
            groups[{spot.spot.map, spot.spot.zone, spot.spot.skill, spot.spot.required, spot.friendlyTo, spot.elite}];
        if (group.points.empty())
            group.first = spot;
        group.first.level = std::max(group.first.level, spot.level);
        group.points.push_back(at);
    };
    for (auto const& [mapId, zones] : sGatherNodeMgr.Spawns())
        for (auto const& [zone, spawns] : zones)
            for (GatherNodeSpawn const& spawn : spawns)
            {
                Planner::QuestPlan::Point const at{spawn.pos.GetPositionX(), spawn.pos.GetPositionY(),
                                                   spawn.pos.GetPositionZ()};
                uint16 const skill = static_cast<uint16>(spawn.skillId);
                table->stops[Gather::StopKey(false, spawn.spawnId)] = {mapId, zone, skill, at};
                TripSpot spot;
                spot.spot.skill = skill;
                spot.spot.required = spawn.reqSkillValue;
                spot.spot.zone = zone;
                spot.spot.map = mapId;
                add(spot, at);
            }
    std::map<std::pair<uint32, uint32>, bool> dropping;  // zone, entry: whether it has a hide
    for (Recipes::DropRow const& row : index.Drops())
    {
        CreatureTemplate const* creature = sObjectMgr->GetCreatureTemplate(row.entry);
        if (!creature || creature->type != CREATURE_TYPE_CRITTER)
            dropping[{row.zone, row.entry}] |= row.kind == Recipes::DropKind::Skin && row.skill == Gather::SKINNING;
    }
    for (Recipes::DropRow const& row : index.Drops())
    {
        auto const kind = dropping.find({row.zone, row.entry});
        if (kind == dropping.end())
            continue;
        TripSpot spot;
        spot.level = std::max(row.minLevel, row.maxLevel);
        spot.elite = row.eliteShare > 0.0f;
        spot.friendlyTo = row.friendlyTo;
        spot.spot.skill = kind->second ? Gather::SKINNING : 0;
        spot.spot.required = kind->second ? Materials::SkinRequirement(spot.level) : 0;
        spot.spot.zone = row.zone;
        for (Recipes::DropSpawn const& spawn : index.DropSpawnsOf(row.zone, row.entry))
        {
            Planner::QuestPlan::Point const at{spawn.x, spawn.y, spawn.z};
            table->stops[Gather::StopKey(true, spawn.spawnId)] = {spawn.mapId, row.zone, spot.spot.skill, at,
                                                                  row.entry};
            Group& group = kinds[{spawn.mapId, row.zone, row.entry}];
            if (group.points.empty())
                group.first = spot;
            group.first.spot.map = spawn.mapId;
            group.points.push_back(at);
        }
        dropping.erase(kind);  // a kind's rows give several items
    }
    std::set<std::pair<uint32, uint32>> skinned;  // zone, entry: a kind's rows give several items
    for (Recipes::DropRow const& row : index.Drops())
    {
        if (row.kind != Recipes::DropKind::Skin || row.skill != Gather::SKINNING ||
            !skinned.insert({row.zone, row.entry}).second)
            continue;
        // a critter makes no trip place: it is no creature stop (CreatureStopsOf)
        if (CreatureTemplate const* creature = sObjectMgr->GetCreatureTemplate(row.entry))
            if (creature->type == CREATURE_TYPE_CRITTER)
                continue;
        TripSpot spot;
        spot.level = std::max(row.minLevel, row.maxLevel);
        spot.elite = row.eliteShare > 0.0f;
        spot.friendlyTo = row.friendlyTo;
        spot.spot.skill = Gather::SKINNING;
        spot.spot.required = Materials::SkinRequirement(spot.level);
        spot.spot.zone = row.zone;
        for (Recipes::DropSpawn const& spawn : index.DropSpawnsOf(row.zone, row.entry))
        {
            Planner::QuestPlan::Point const at{spawn.x, spawn.y, spawn.z};
            spot.spot.map = spawn.mapId;
            add(spot, at);
        }
    }
    auto const spotOf = [](Group const& group)
    {
        double x = 0.0;
        double y = 0.0;
        for (Planner::QuestPlan::Point const& at : group.points)
        {
            x += at.x;
            y += at.y;
        }
        Planner::QuestPlan::Point const middle{static_cast<float>(x / static_cast<double>(group.points.size())),
                                               static_cast<float>(y / static_cast<double>(group.points.size())), 0.0f};
        auto const nearest = std::min_element(
            group.points.begin(), group.points.end(), [&middle](auto const& a, auto const& b)
            { return std::hypot(a.x - middle.x, a.y - middle.y) < std::hypot(b.x - middle.x, b.y - middle.y); });
        TripSpot spot = group.first;
        spot.spot.at = *nearest;
        spot.spot.count = static_cast<uint32>(group.points.size());
        return spot;
    };
    table->spots.reserve(groups.size());
    for (auto const& [key, group] : groups)
        table->spots.push_back(spotOf(group));
    table->creatures.reserve(kinds.size());
    for (auto const& [key, group] : kinds)
        table->creatures.emplace_back(spotOf(group), std::get<2>(key));
    return table;
}

std::mutex tripMutex;
std::shared_ptr<Recipes::RecipeIndex const> tripIndex;  // under tripMutex: the index the table was built from
std::shared_ptr<TripTable const> tripTable;             // under tripMutex

// Any thread: the trip table of the published recipe index, built at its first use; none before the gather spawns
// are loaded (an empty build is not kept)
std::shared_ptr<TripTable const> TripTableOf(PathData const& data)
{
    std::lock_guard<std::mutex> lock(tripMutex);
    if ((!tripTable || tripIndex != data.recipes) && !sGatherNodeMgr.Spawns().empty())
    {
        tripTable = BuildTripTable(*data.recipes);
        tripIndex = data.recipes;
    }
    return tripTable;
}

// The held gathering lines behind their reference (SessionRules::Lags) whose tool the bot holds: a line without its
// tool goes to the tool's errand first (WPC8)
std::vector<uint16> LaggingLines(SkillPath::Path const* path, Gather::Gatherer const& gatherer)
{
    std::vector<uint16> lines;
    if (path)
        for (SessionRules::SkillState const& state : path->session)
            if (CatchUp::Gathers(state.skill) && !state.crafter && SessionRules::Lags(state) &&
                gatherer.Find(state.skill))
                lines.push_back(state.skill);
    return lines;
}

// One line's stops of a zone around an anchor: its node spawns, or for skinning the creatures it may skin there
std::vector<Gather::Node> LineNodes(Snapshot const& snapshot, SkillPath::Path const* path, PathData const& data,
                                    Gather::Gatherer const& gatherer, Goals::Situation const& situation, uint16 line,
                                    uint32 zone, Planner::QuestPlan::Point const& anchor, Market::View const& market)
{
    std::vector<Gather::Node> nodes;
    if (line == Gather::SKINNING)
    {
        CreatureStops creatures = CreatureStopsOf(snapshot, path, data, gatherer, zone, anchor, market, true);
        Gather::DropCreatureStops(creatures.stops, situation.fightsHeld, snapshot.unarmed);
        Gather::KeepSkinnableAtSkill(creatures.stops, gatherer);
        nodes = std::move(creatures.stops);
    }
    else if (std::vector<GatherNodeSpawn> const* spawns = ZoneSpawns(snapshot.position.map, zone))
    {
        nodes = NodesOf(*spawns, zone, snapshot.level, path, data, market);
        nodes.erase(
            std::remove_if(nodes.begin(), nodes.end(), [line](Gather::Node const& node) { return node.skill != line; }),
            nodes.end());
    }
    Gather::DropRefused(nodes, snapshot.position.map, snapshot.gatherRefused);
    Gather::DropLeft(nodes, snapshot.position.map, snapshot.leftAreas);
    Gather::ApplySight(nodes, snapshot.gatherUp, snapshot.gatherDown);
    Gather::KeepRoomy(nodes, snapshot.bagFree, snapshot.partStacks);
    return nodes;
}

// The minutes to a trip's spot by the job's route cost; empty without one: the straight line
std::function<double(CatchUp::Spot const&)> TravelOf(Snapshot const& snapshot, TravelCost const& travel)
{
    if (!travel)
        return {};
    return [&travel, &snapshot](CatchUp::Spot const& spot)
    {
        float const seconds = travel(snapshot.position, Place{spot.map, spot.at.x, spot.at.y, spot.at.z});
        return seconds < 0.0f ? -1.0 : static_cast<double>(seconds) / Goals::SECONDS_PER_MINUTE;
    };
}

// The lagging lines the lap where the bot stands gives no point ask CatchUp::Plans for a trip on the bot's map, its
// travel by the job's route cost (the straight line without one): each trip is the line's circuit around the trip's
// spot over that zone's stops, its travel the option's walk; a line with none names why (NoZone: no place; NoLap: the
// place's circuit is empty or gives no point)
void OfferTrips(Snapshot const& snapshot, SkillPath::Path const* path, PathData const& data,
                Gather::Gatherer const& gatherer, std::vector<uint16> const& lines, TravelCost const& travel,
                Market::View const& market, Goals::Situation& situation)
{
    std::shared_ptr<TripTable const> const table = lines.empty() ? nullptr : TripTableOf(data);
    if (!table)
        return;
    CatchUp::Input in;
    in.map = snapshot.position.map;
    in.zone = snapshot.zone;
    in.here = HereOf(snapshot);
    in.played = PlayedZonesOf(data.indexes.get(), snapshot.team, snapshot.level);
    in.runSpeed = gatherer.rates.runSpeed;
    in.server = gatherer.server;
    for (SessionRules::SkillState const& state : path->session)
        if (std::find(lines.begin(), lines.end(), state.skill) != lines.end())
            in.lines.push_back(state);
    // a skinnable kind the bot would not fight alone (above its level, elite, friendly to its side) is no trip's
    for (TripSpot const& entry : table->spots)
        if (entry.spot.map == in.map && std::find(lines.begin(), lines.end(), entry.spot.skill) != lines.end() &&
            (!entry.level || (entry.level <= snapshot.level && !entry.elite && !(entry.friendlyTo & gatherer.side))))
            in.spots.push_back(entry.spot);
    in.travel = TravelOf(snapshot, travel);
    for (CatchUp::Plan const& plan : CatchUp::Plans(in))
    {
        Goals::GatherNode option;
        if (plan.cause == SessionRules::Cause::None)
        {
            std::vector<Gather::Node> const nodes =
                LineNodes(snapshot, path, data, gatherer, situation, plan.skill, plan.zone, plan.at, market);
            Gather::Circuit const circuit = Gather::BuildCircuit(plan.at, nodes, gatherer, Gather::CIRCUIT_YARDS,
                                                                 static_cast<float>(SessionRules::TRIP_STAY_MINUTES));
            option = Gather::CircuitOption(circuit, nodes, gatherer, in.map, plan.skill);
        }
        if (!option.id || option.skillPoints <= 0.0f)
        {
            SessionRules::Cause const why =
                plan.cause == SessionRules::Cause::None ? SessionRules::Cause::NoLap : SessionRules::Cause::NoZone;
            situation.session.unoffered.push_back({plan.skill, why});
            continue;
        }
        option.walkMinutes = static_cast<float>(plan.travelMinutes);
        option.zone = plan.zone;
        situation.nodes.push_back(std::move(option));
    }
}

// Economy EC6b (EC6a review, EC6b review A): the session under way keeps its goal in every plan, a plan made mid-trip
// or after the arrival too. A gather session is its line in its zone (Goals::SessionHolds): when no option of the fill
// holds it, the line's circuit over that zone around the session's first stop, which starts at the line's best stop
// left there (the first stop taken, seen down or pruned only moves the start). Nothing when the stop is not found
// again or no usable stop of the line is left
void OfferSessionGoal(Snapshot const& snapshot, SkillPath::Path const* path, PathData const& data,
                      Gather::Gatherer const& gatherer, Market::View const& market, Goals::Situation& situation)
{
    if (!situation.sessionGoal || situation.sessionGoal->kind != Goals::GoalKind::Gather)
        return;
    Goals::SessionGoal const& goal = *situation.sessionGoal;
    if (std::any_of(situation.nodes.begin(), situation.nodes.end(), [&goal](Goals::GatherNode const& node)
                    { return Goals::SessionHolds(goal, Goals::GoalKind::Gather, node.id, node.skill, node.zone); }))
    {
        situation.sessionOffer = Goals::SessionOffer::Held;
        return;
    }
    situation.sessionOffer = Goals::SessionOffer::NoPlace;
    std::shared_ptr<TripTable const> const table = TripTableOf(data);
    if (!table)
        return;
    auto const found = table->stops.find(goal.target);
    if (found == table->stops.end() || found->second.map != snapshot.position.map)
        return;
    StopPlace const& place = found->second;
    uint16 const line = goal.skill ? goal.skill : place.skill;
    if (!gatherer.Find(line))
        return;
    situation.sessionOffer = Goals::SessionOffer::NoStop;
    bool const away = place.zone != snapshot.zone;
    std::vector<Gather::Node> const nodes =
        LineNodes(snapshot, path, data, gatherer, situation, line, place.zone, place.at, market);
    Gather::Circuit const circuit = Gather::BuildCircuit(
        place.at, nodes, gatherer, Gather::CIRCUIT_YARDS,
        static_cast<float>(away ? SessionRules::TRIP_STAY_MINUTES : SessionRules::SESSION_MINUTES));
    Goals::GatherNode option = Gather::CircuitOption(circuit, nodes, gatherer, snapshot.position.map, line);
    if (!option.id)
        return;
    if (away)
        option.walkMinutes =
            static_cast<float>(CatchUp::StraightMinutes(HereOf(snapshot), place.at, gatherer.rates.runSpeed));
    option.zone = goal.zone;  // the session's identity: a trip's zone, 0 for a lap where the bot stood
    situation.sessionOffer = Goals::SessionOffer::Offered;
    situation.nodes.push_back(std::move(option));
}

GatherPlaces::Key KeyOfLap(TripTable const& table, std::vector<uint32> const& stops, uint32 herbStops)
{
    GatherPlaces::Key key;
    auto const first = stops.empty() ? table.stops.end() : table.stops.find(stops.front());
    if (first == table.stops.end())
        return key;
    key.zone = first->second.zone;
    key.way = GatherRate::WayOf(static_cast<uint32>(stops.size()), herbStops,
                                static_cast<uint32>(std::count_if(stops.begin(), stops.end(), Gather::IsCreatureStop)));
    if (key.way == GatherRate::Way::Creatures)
        key.entry = first->second.entry;
    return key;
}

// The circuit of one place around a point of it, at today's estimate, for a bot that goes there for its money; id 0:
// nothing to take
Goals::GatherNode PlaceLap(Snapshot const& snapshot, SkillPath::Path const* path, PathData const& data,
                           Gather::Gatherer const& gatherer, Goals::Situation const& situation,
                           GatherPlaces::Key const& place, Planner::QuestPlan::Point const& anchor,
                           Market::View const& market)
{
    Gather::Gatherer there = gatherer;
    there.zone = place.zone;
    uint16 const line = place.way == GatherRate::Way::Herbalism ? SKILL_HERBALISM
                        : place.way == GatherRate::Way::Mining  ? SKILL_MINING
                                                                : 0;
    std::vector<Gather::Node> nodes;
    if (line)
        nodes = LineNodes(snapshot, path, data, there, situation, line, place.zone, anchor, market);
    else
    {
        there.shortOfGold = true;
        CreatureStops creatures =
            CreatureStopsOf(snapshot, path, data, there, place.zone, anchor, market, false, place.entry);
        Gather::DropCreatureStops(creatures.stops, situation.fightsHeld, snapshot.unarmed);
        nodes = std::move(creatures.stops);
        Gather::DropRefused(nodes, snapshot.position.map, snapshot.gatherRefused);
        Gather::ApplySight(nodes, snapshot.gatherUp, snapshot.gatherDown);
        Gather::KeepRoomy(nodes, snapshot.bagFree, snapshot.partStacks);
    }
    Gather::Circuit const circuit =
        Gather::BuildCircuit(anchor, nodes, there, Gather::CIRCUIT_YARDS,
                             static_cast<float>(place.zone != snapshot.zone ? SessionRules::TRIP_STAY_MINUTES
                                                                            : SessionRules::SESSION_MINUTES));
    return Gather::CircuitOption(circuit, nodes, there, snapshot.position.map, line);
}

// Economy EC36b (EC.24): a greedy bot's gather options weighed by its memory of places (GatherPlaces::Offer). The
// places it may choose are the node spots of its map and the creatures it would fight alone: every kind it remembers,
// and of the others those of its zone that still give XP. A gathering under way keeps its place in every plan, its own
// lap offered again while no option of the fill starts at its first stop
void OfferPlaces(Snapshot const& snapshot, SkillPath::Path const* path, PathData const& data,
                 Gather::Gatherer const& gatherer, TravelCost const& travel, Market::View const& market,
                 Goals::Situation& situation)
{
    GatherPlaces::View const& view = snapshot.places;
    std::shared_ptr<TripTable const> const table = view.Reads() ? TripTableOf(data) : nullptr;
    if (!table)
        return;
    GatherPlaces::Input in;
    in.greed = view.greed;
    in.ownRate = view.ownRate;
    in.bot = static_cast<uint32>(ObjectGuid(snapshot.bot).GetCounter());
    in.now = view.now;
    in.sick = snapshot.sickMs != 0;
    if (view.stalledZone)
        in.stalled.push_back(view.stalledZone);
    in.skills = gatherer.skills;
    in.map = snapshot.position.map;
    in.here = HereOf(snapshot);
    in.runSpeed = gatherer.rates.runSpeed;
    in.travel = TravelOf(snapshot, travel);
    in.option = [&](GatherPlaces::PlaceSpot const& at)
    { return PlaceLap(snapshot, path, data, gatherer, situation, GatherPlaces::KeyOf(at), at.spot.at, market); };

    std::vector<GatherPlaces::Today> today;
    for (Goals::GatherNode& node : situation.nodes)
    {
        GatherPlaces::Key const key = KeyOfLap(*table, node.stops, node.herbStops);
        today.push_back({key, std::move(node)});
    }
    in.underWay = view.underWay;
    if (auto const stop = view.goalStop ? table->stops.find(view.goalStop) : table->stops.end();
        stop != table->stops.end() && stop->second.map == in.map)
    {
        if (!in.underWay)
            in.underWay = KeyOfLap(*table, {view.goalStop}, stop->second.skill == SKILL_HERBALISM ? 1 : 0);
        bool const offered = std::any_of(today.begin(), today.end(), [&view](GatherPlaces::Today const& entry)
                                         { return entry.option.id == view.goalStop; });
        if (!offered && !in.sick && GatherPlaces::Valid(*in.underWay))
            if (Goals::GatherNode lap =
                    PlaceLap(snapshot, path, data, gatherer, situation, *in.underWay, stop->second.at, market);
                lap.id == view.goalStop)
            {
                lap.zone = in.underWay->zone;
                lap.walkMinutes = static_cast<float>(CatchUp::StraightMinutes(in.here, stop->second.at, in.runSpeed));
                today.push_back({*in.underWay, std::move(lap)});
            }
    }

    for (TripSpot const& entry : table->spots)
        if (entry.spot.map == in.map && !entry.level)
            in.spots.push_back({entry.spot, 0});
    if (!situation.fightsHeld && !snapshot.unarmed && !FarTaste::InFirstZone(snapshot.level))
        for (auto const& [entry, kind] : table->creatures)
        {
            if (entry.spot.map != in.map || entry.level > snapshot.level || entry.elite ||
                (entry.friendlyTo & gatherer.side))
                continue;
            GatherPlaces::PlaceSpot at{entry.spot, kind};
            Gather::SkillValue const* const skins = gatherer.Find(Gather::SKINNING);
            if (!skins || skins->value < at.spot.required)
                at.spot.skill = 0;
            if (GatherPlaces::Find(view.memory, GatherPlaces::KeyOf(at)) ||
                (at.spot.zone == snapshot.zone &&
                 entry.level > Acore::XP::GetGrayLevel(static_cast<uint8>(snapshot.level))))
                in.spots.push_back(at);
        }

    GatherPlaces::Verdict verdict = GatherPlaces::Offer(view.memory, in, today);
    situation.nodes.clear();
    for (Goals::GatherNode& node : verdict.nodes)
    {
        if (node.zone == snapshot.zone)
            node.zone = 0;  // a lap where the bot stands
        // two laps from one stop are one goal: the plan starts the first
        if (std::none_of(situation.nodes.begin(), situation.nodes.end(),
                         [&node](Goals::GatherNode const& other) { return other.id == node.id; }))
            situation.nodes.push_back(std::move(node));
    }
}

// Economy EC11 (NR.4): a sick bot's lap where it stands is safe (Goals::SickSafeLap) when it kills nothing and each
// stop lies in the bot's safe area (Situation::sickSafePlace) among grey creatures, the stop's spawn danger
// (GatherNodeSpawn). Only for a sick bot; on the planner job, from memory
void MarkSickSafe(Goals::GatherNode& lap, std::vector<GatherNodeSpawn> const* spawns, Snapshot const& snapshot,
                  Goals::Situation const& situation)
{
    if (!situation.sickSafePlace || !spawns || Goals::GatherFights(lap))
        return;
    std::vector<Goals::SickStop> stops;
    stops.reserve(lap.stops.size());
    for (uint32 const stop : lap.stops)
    {
        auto const spawn = std::find_if(spawns->begin(), spawns->end(),
                                        [stop](GatherNodeSpawn const& at) { return at.spawnId == stop; });
        if (spawn == spawns->end())
            return;
        stops.push_back({situation.sickSafePlace(snapshot.position.map, spawn->pos.GetPositionX(),
                                                 spawn->pos.GetPositionY(), snapshot.zone, 0),
                         spawn->mobLevel, spawn->eliteShare});
    }
    lap.safe = Goals::SickSafeLap(lap, stops, snapshot.level);
}
}  // namespace

void FillGatherCircuit(Snapshot const& snapshot, SkillPath::Path const* path, Materials::Rates const& rates,
                       PathData const& data, uint32 competing, bool shortOfGold, TravelCost const& travel,
                       Goals::Situation& situation)
{
    if (!data.recipes)
        return;
    Gather::Gatherer gatherer = GathererOf(snapshot, rates, data, shortOfGold);
    // A lagging skinner's laps need no gold need and no material (EC.11), at every plan, the session asked or not
    std::vector<uint16> const behind = LaggingLines(path, gatherer);
    gatherer.skinningLags = std::find(behind.begin(), behind.end(), Gather::SKINNING) != behind.end();
    Market::View const market = MarketView();
    // Economy EC6b: at a checkpoint (the session asked) each lagging gathering line is weighed on its own
    std::vector<uint16> const lagging = situation.sessionAsked ? behind : std::vector<uint16>{};
    auto const unoffered = [&situation, &lagging](SessionRules::Cause cause)
    {
        for (uint16 const line : lagging)
            situation.session.unoffered.push_back({line, cause});
    };
    std::vector<Gather::Node> nodes;
    std::vector<GatherNodeSpawn> const* const spawns = gatherer.Find(SKILL_HERBALISM) || gatherer.Find(SKILL_MINING)
                                                           ? ZoneSpawns(snapshot.position.map, snapshot.zone)
                                                           : nullptr;
    if (spawns)
        nodes = NodesOf(*spawns, snapshot.zone, snapshot.level, path, data, market);
    CreatureStops creatures =
        CreatureStopsOf(snapshot, path, data, gatherer, snapshot.zone, HereOf(snapshot), market, false);
    // No creature stop for a test's nofight bot or one without a weapon; a refusal is still named
    situation.gatherUnarmed = Gather::DropCreatureStops(creatures.stops, situation.fightsHeld, snapshot.unarmed);
    situation.gatherRefusedItem = creatures.refusedItem;
    situation.gatherRefusedLevels = creatures.refusedLevels;
    nodes.insert(nodes.end(), std::make_move_iterator(creatures.stops.begin()),
                 std::make_move_iterator(creatures.stops.end()));
    // No circuit in a zone whose gathering ended for danger within the block time (WPC27c); refusals are still named,
    // and no trip from there (cause Stalled)
    bool const sessionRuns = situation.sessionGoal && situation.sessionGoal->kind == Goals::GoalKind::Gather;
    if (snapshot.gatherStalled)
    {
        if (sessionRuns)
            situation.sessionOffer = Goals::SessionOffer::Stalled;
        unoffered(SessionRules::Cause::Stalled);
        return;
    }
    // Without room for a take (no free slot, no held stack for a node's main yield; economy EC56) none is planned and
    // the refusal is named (WPC9); a trip is no exception (cause Bags)
    bool const hadStops = !nodes.empty();
    Gather::KeepRoomy(nodes, snapshot.bagFree, snapshot.partStacks);
    if (!snapshot.bagFree && nodes.empty())
    {
        if (hadStops)
            situation.gatherBagsFull = Gather::BagUsedPercent(snapshot.bagSlots, snapshot.bagFree);
        if (sessionRuns)
            situation.sessionOffer = Goals::SessionOffer::Bags;
        unoffered(SessionRules::Cause::Bags);
        return;
    }
    std::vector<uint16> trips = lagging;  // the lagging lines the lap gives no point
    if (!nodes.empty())
    {
        Gather::DropRefused(nodes, snapshot.position.map, snapshot.gatherRefused);
        Gather::DropLeft(nodes, snapshot.position.map, snapshot.leftAreas);
        Gather::ApplySight(nodes, snapshot.gatherUp, snapshot.gatherDown);
        Gather::Circuit const circuit = Gather::BuildCircuit(HereOf(snapshot), nodes, gatherer);
        Goals::GatherNode option = Gather::CircuitOption(circuit, nodes, gatherer, snapshot.position.map);
        trips.clear();
        for (uint16 const line : lagging)
        {
            Goals::GatherNode lineOption = Gather::CircuitOption(circuit, nodes, gatherer, snapshot.position.map, line);
            if (!lineOption.id || lineOption.skillPoints <= 0.0f)
                trips.push_back(line);
            // the lap of a lagging line its first stop does not name is that line's session candidate too
            else if (option.id && option.skill != line)
            {
                lineOption.competingBots = competing;
                MarkSickSafe(lineOption, spawns, snapshot, situation);
                situation.nodes.push_back(std::move(lineOption));
            }
        }
        if (option.id)
        {
            option.competingBots = competing;
            MarkSickSafe(option, spawns, snapshot, situation);
            situation.nodes.push_back(std::move(option));
        }
    }
    OfferTrips(snapshot, path, data, gatherer, trips, travel, market, situation);
    OfferSessionGoal(snapshot, path, data, gatherer, market, situation);
    OfferPlaces(snapshot, path, data, gatherer, travel, market, situation);
}

GatherPlaces::Key PlaceOfLap(std::vector<uint32> const& stops, uint32 herbStops)
{
    std::shared_ptr<TripTable const> table;
    {
        std::lock_guard<std::mutex> lock(tripMutex);
        table = tripTable;
    }
    return table ? KeyOfLap(*table, stops, herbStops) : GatherPlaces::Key{};
}

// Offer prices at most SEARCHES places to try and as many to go back to
uint32 TripSearches(Snapshot const& snapshot, bool sessionAsked)
{
    std::size_t const places = snapshot.places.Reads() ? 2 * GatherPlaces::SEARCHES : 0;
    return static_cast<uint32>((sessionAsked ? CatchUp::TRIP_SEARCHES : 0) + places);
}

void FillEarnCircuit(Snapshot const& snapshot, SkillPath::Path const* path, Materials::Rates const& rates,
                     PathData const& data, Goals::Situation& situation)
{
    if (!data.recipes || snapshot.gatherStalled)
        return;
    Gather::Gatherer const gatherer = GathererOf(snapshot, rates, data, true);
    Market::View const market = MarketView();
    std::vector<Gather::Node> nodes;
    if (gatherer.Find(SKILL_HERBALISM) || gatherer.Find(SKILL_MINING))
        if (std::vector<GatherNodeSpawn> const* spawns = ZoneSpawns(snapshot.position.map, snapshot.zone))
            nodes = NodesOf(*spawns, snapshot.zone, snapshot.level, path, data, market);
    CreatureStops creatures =
        CreatureStopsOf(snapshot, path, data, gatherer, snapshot.zone, HereOf(snapshot), market, false);
    Gather::DropCreatureStops(creatures.stops, situation.fightsHeld, snapshot.unarmed);
    nodes.insert(nodes.end(), std::make_move_iterator(creatures.stops.begin()),
                 std::make_move_iterator(creatures.stops.end()));
    if (nodes.empty())
        return;
    Gather::DropRefused(nodes, snapshot.position.map, snapshot.gatherRefused);
    Gather::DropLeft(nodes, snapshot.position.map, snapshot.leftAreas);
    Gather::ApplySight(nodes, snapshot.gatherUp, snapshot.gatherDown);
    Planner::QuestPlan::Point const here{snapshot.position.x, snapshot.position.y, snapshot.position.z};
    std::optional<Gather::Circuit> const circuit = Strength::EarnCircuit(here, nodes, gatherer);
    if (!circuit)
        return;
    Goals::GatherNode option = Gather::CircuitOption(*circuit, nodes, gatherer, snapshot.position.map);
    if (!option.id)
        return;
    situation.earn = std::move(option);
}

void FillGatherSight(Player* bot, Snapshot& snapshot)
{
    bool gatherer = false;
    for (Skill const& skill : snapshot.skills)
        gatherer = gatherer || skill.id == SKILL_HERBALISM || skill.id == SKILL_MINING;
    // The respawn memory is read for every bot (a farmer must not plan the creature spawns it just cleared); the zone's
    // sight only for a herbalist or miner (WR25a, checkpoint 5 review)
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI)
        return;
    uint32 const now = getMSTime();
    snapshot.gatherRefused = Gather::RefusedPlaces(botAI->GetTravel().Failures(), now);
    snapshot.gatherStalled = botAI->rpgInfo.gatherStall.Holds(
        snapshot.zone, now, sPlayerbotAIConfig.WorldTravel.PlannerBlockMinutes * MINUTE * IN_MILLISECONDS);
    Gather::DangerStall const& stall = botAI->rpgInfo.gatherStall;
    snapshot.places = PlaceFeed::ViewOf(
        bot, botAI,
        stall.Holds(stall.zone, now, sPlayerbotAIConfig.WorldTravel.PlannerBlockMinutes * MINUTE * IN_MILLISECONDS)
            ? stall.zone
            : 0);
    for (Gather::Memory::Entry const& entry : botAI->rpgInfo.gatherMemory.ring)
        if (botAI->rpgInfo.gatherMemory.Away(entry.spawn, now))
            snapshot.gatherDown.push_back(entry.spawn);
    // A player sees a node on the minimap while it is within the client's sight: the map's visibility range
    if (std::vector<GatherNodeSpawn> const* spawns =
            gatherer ? ZoneSpawns(snapshot.position.map, snapshot.zone) : nullptr)
    {
        Map* map = bot->GetMap();
        WorldPosition at(bot);
        float const sight = map->GetVisibilityRange();
        for (GatherNodeSpawn const& spawn : *spawns)
            if (at.sqDistance(spawn.pos) <= sight * sight &&
                map->IsGridLoaded(spawn.pos.GetPositionX(), spawn.pos.GetPositionY()))
                (GatherNodeMgr::FindLiveNode(map, spawn.spawnId) ? snapshot.gatherUp : snapshot.gatherDown)
                    .push_back(spawn.spawnId);
    }
    std::sort(snapshot.gatherUp.begin(), snapshot.gatherUp.end());
    std::sort(snapshot.gatherDown.begin(), snapshot.gatherDown.end());
    snapshot.gatherDown.erase(std::unique(snapshot.gatherDown.begin(), snapshot.gatherDown.end()),
                              snapshot.gatherDown.end());
}

void NoteGatherSpan(GatherRate::Span span, uint32 startMs)
{
    if (!startMs)
        return;
    span.milliseconds = getMSTimeDiff(startMs, getMSTime());
    std::lock_guard<std::mutex> lock(rateMutex);
    ++(rateBook.Observe(span) ? rateSpans : rateSkipped);
}

void UpdateGatherRates(uint32 diff)
{
    rateTimer += diff;
    if (rateTimer < RATE_PUBLISH_MS)
        return;
    PLAYERBOT_CHECK_WORLD_THREAD("UpdateGatherRates");
    PerfMonitorOperation* pmo = sPerfMonitor.start(PERF_MON_TOTAL, "gather rates");
    std::shared_ptr<GatherRate::Snapshot const> snapshot;
    {
        std::lock_guard<std::mutex> lock(rateMutex);
        rateBook.Fade(rateTimer / GatherRate::MS_PER_MINUTE);
        snapshot = rateBook.Publish();
    }
    rateTimer = 0;
    PublishRates(std::move(snapshot));
    if (pmo)
        pmo->finish();
}

GatherRate::View GatherRatesNow() { return {rateSlot.Current()}; }

bool HandleStandCommand(ChatHandler* handler, std::vector<std::string> const& args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("professions stand");
    constexpr uint32 STAND_DRAWS = 64;  // a pool of n members misses one spawn 64 times with chance (1 - 1/n)^64
    WorldSession* const session = handler->GetSession();
    if (session && session->GetSecurity() < SEC_GAMEMASTER)
    {
        handler->SendErrorMessage("Professions stand needs a game master (a test fixture)");
        return false;
    }
    std::string name = args.size() > 1 ? args[1] : "";
    Player* bot = !name.empty() && normalizePlayerName(name) ? ObjectAccessor::FindPlayerByName(name) : nullptr;
    Optional<uint32> const spawnId = args.size() > 2 ? Acore::StringTo<uint32>(args[2]) : Optional<uint32>();
    if (!bot || !bot->IsInWorld() || !spawnId || !*spawnId)
    {
        handler->SendErrorMessage(
            "Usage: playerbots professions stand <bot> <spawnId> (an online bot, a pooled spawn)");
        return false;
    }
    uint32 const pool = sPoolMgr->IsPartOfAPool<GameObject>(*spawnId);
    if (!pool)
    {
        handler->SendErrorMessage("Professions stand: spawn {} is in no pool", *spawnId);
        return false;
    }
    SpawnedPoolData& spawns = bot->GetMap()->GetPoolData();
    uint32 draws = 0;
    while (!spawns.IsSpawnedObject<GameObject>(*spawnId) && draws < STAND_DRAWS)
    {
        sPoolMgr->DespawnPool(spawns, pool);
        sPoolMgr->SpawnPool(spawns, pool);
        ++draws;
    }
    if (!spawns.IsSpawnedObject<GameObject>(*spawnId))
    {
        handler->SendErrorMessage("Professions stand {}: spawn {} of pool {} not drawn after {} draws", bot->GetName(),
                                  *spawnId, pool, draws);
        return false;
    }
    handler->PSendSysMessage("Professions stand {}: ok, spawn {} of pool {} up after {} draws", bot->GetName(),
                             *spawnId, pool, draws);
    return true;
}

bool HandleRatesCommand(ChatHandler* handler, std::vector<std::string> const& args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("professions rates");
    if (!args.empty() && args[0] == "set")
    {
        WorldSession* const session = handler->GetSession();
        Optional<uint32> const zone = args.size() > 1 ? Acore::StringTo<uint32>(args[1]) : Optional<uint32>();
        GatherRate::Way way = GatherRate::Way::None;
        for (GatherRate::Way const each :
             {GatherRate::Way::Herbalism, GatherRate::Way::Mining, GatherRate::Way::Creatures})
            if (args.size() > 2 && args[2] == WayWord(each))
                way = each;
        Optional<double> const minutes = args.size() > 3 ? Acore::StringTo<double>(args[3]) : Optional<double>();
        Optional<double> const takes = args.size() > 4 ? Acore::StringTo<double>(args[4]) : Optional<double>();
        if ((session && session->GetSecurity() < SEC_GAMEMASTER) || !zone || !*zone || way == GatherRate::Way::None ||
            !minutes || !takes || *minutes < 0.0 || *takes < 0.0)
        {
            handler->SendErrorMessage(
                "Usage: playerbots professions rates set <zone> herbalism|mining|creatures "
                "<minutes> <takes> (a game master's test fixture)");
            return false;
        }
        std::shared_ptr<GatherRate::Snapshot const> snapshot;
        {
            std::lock_guard<std::mutex> lock(rateMutex);
            rateBook.tallies[GatherRate::KeyOf(*zone, way)] = {*minutes, *takes};
            snapshot = rateBook.Publish();
        }
        PublishRates(std::move(snapshot));
        handler->PSendSysMessage("Gather rates: zone {} {} set to {:.2f} min, {:.2f} takes, published", *zone,
                                 WayWord(way), *minutes, *takes);
        return true;
    }
    Optional<uint32> const only = args.empty() ? Optional<uint32>() : Acore::StringTo<uint32>(args[0]);
    if (!args.empty() && !only)
    {
        handler->SendErrorMessage("Usage: playerbots professions rates [zone]");
        return false;
    }
    std::map<uint64, GatherRate::Tally> tallies;
    uint64 spans = 0;
    uint64 skipped = 0;
    {
        std::lock_guard<std::mutex> lock(rateMutex);
        tallies.insert(rateBook.tallies.begin(), rateBook.tallies.end());
        spans = rateSpans;
        skipped = rateSkipped;
    }
    std::shared_ptr<GatherRate::Snapshot const> const published = rateSlot.Current();
    handler->PSendSysMessage(
        "Gather rates (WPC13b): {} spans observed since the start, {} not (mixed ways, cut at once or no zone); {} "
        "tallies, published {}; prior weight {:.0f} takes (observed from as many), half-life {:.0f} min",
        spans, skipped, tallies.size(),
        published ? Acore::StringFormat("{} s ago with {} tallies", getMSTimeDiff(ratePublishedMs, getMSTime()) / 1000,
                                        published->tallies.size())
                  : std::string("never (the static rule)"),
        GatherRate::PRIOR_TAKES, GatherRate::FADE_HALF_LIFE_MINUTES);
    for (auto const& [key, tally] : tallies)
    {
        uint32 const zone = static_cast<uint32>(key >> 8);
        if (only && *only != zone)
            continue;
        AreaTableEntry const* area = sAreaTableStore.LookupEntry(zone);
        handler->PSendSysMessage(
            "  zone {} {}: {}, {:.1f} min, {:.2f} takes of {:.1f} stops, {} min per take, {}", zone,
            area ? area->area_name[handler->GetSessionDbcLocale()] : "unknown",
            WayWord(static_cast<GatherRate::Way>(key & 0xFF)), tally.minutes, tally.takes, tally.resolved,
            tally.takes > 0.0 ? Acore::StringFormat("{:.2f}", tally.minutes / tally.takes) : std::string("-"),
            tally.takes >= GatherRate::PRIOR_TAKES ? "observed" : "prior");
    }
    return true;
}
}  // namespace Planner
