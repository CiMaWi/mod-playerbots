/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "DungeonCatalog.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

#include "Awareness.h"
#include "Chat.h"
#include "DBCStores.h"
#include "DisableMgr.h"
#include "Group.h"
#include "GroupPurposeMgr.h"
#include "InstanceSaveMgr.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "PlannerIndexViews.h"
#include "PlannerIndexes.h"
#include "Player.h"
#include "PlayerbotsDatabase.h"
#include "StringFormat.h"
#include "ThreadCheck.h"
#include "TravelGraph.h"
#include "UpkeepIndex.h"

namespace DungeonCatalog
{
namespace
{
Planner::SharedSlot<Catalogue> _slot;
bool _resolvePending = false;  // world thread only
bool _gatherPending = false;   // world thread only
bool _questsPending = false;   // world thread only
// The travel nodes read around an entrance for its gathering place (more than lie within the bound in every city)
constexpr std::size_t GATHERING_NODES = 256;
constexpr std::array<char const*, 3> GROUND_WORDS = {"quiet", "passable", "deadly"};

TeamId SideOf(Team team) { return team == Team::Horde ? TEAM_HORDE : TEAM_ALLIANCE; }

char const* GroundWord(DangerRules::Ground ground) { return GROUND_WORDS[static_cast<std::size_t>(ground)]; }

FinderFacts FinderOf(std::uint32_t id)
{
    FinderFacts facts;
    LFGDungeonEntry const* dungeon = sLFGDungeonStore.LookupEntry(id);
    if (!dungeon)
        return facts;
    facts.found = true;
    facts.name = dungeon->Name[0] ? dungeon->Name[0] : "";
    facts.mapId = dungeon->MapID;
    facts.minLevel = dungeon->MinLevel;
    facts.maxLevel = dungeon->MaxLevel;
    facts.targetLevel = dungeon->TargetLevel;
    facts.targetMin = dungeon->TargetLevelMin;
    facts.targetMax = dungeon->TargetLevelMax;
    facts.typeId = dungeon->TypeID;
    facts.difficulty = dungeon->Difficulty;
    facts.expansion = dungeon->ExpansionLevel;
    facts.groupId = dungeon->GroupID;
    if (facts.typeId == FINDER_TYPE_RAID)
        if (MapDifficulty const* map = GetMapDifficultyData(facts.mapId, Difficulty(facts.difficulty)))
            facts.size = map->maxPlayers;
    return facts;
}

TriggerFacts TriggerOf(std::uint32_t triggerId)
{
    TriggerFacts facts;
    AreaTrigger const* trigger = sObjectMgr->GetAreaTrigger(triggerId);
    AreaTriggerTeleport const* teleport = sObjectMgr->GetAreaTriggerTeleport(triggerId);
    if (!trigger || !teleport)
        return facts;
    facts.found = true;
    facts.mapId = trigger->map;
    facts.x = trigger->x;
    facts.y = trigger->y;
    facts.z = trigger->z;
    facts.targetMapId = teleport->target_mapId;
    facts.targetX = teleport->target_X;
    facts.targetY = teleport->target_Y;
    facts.targetZ = teleport->target_Z;
    return facts;
}

// One faction's provisions place from the vendor index, among the vendors whose food counts for the band
Provisions ProvisionsOf(Entry const& entry, Team team, Planner::PlannerIndexes const& indexes,
                        std::unordered_set<std::uint32_t> const& foodVendors)
{
    Planner::PlaceSide const side = team == Team::Alliance ? Planner::PlaceSide::Alliance : Planner::PlaceSide::Horde;
    std::vector<Planner::Nearby> const nearest = indexes.NearestWhere(
        Planner::ServiceKind::Vendor, entry.outsideMapId, entry.x, entry.y, entry.z, 1,
        [&](Planner::Service const& service)
        { return KeepsVendor(foodVendors.count(service.entry) > 0, Planner::Serves(service.side, side)); },
        PROVISIONS_BOUND);

    Provisions provisions;
    if (nearest.empty() || !WithinBound(nearest.front().distance) || nearest.front().index >= indexes.services.size())
        return provisions;
    Planner::Service const& vendor = indexes.services[nearest.front().index];
    provisions.found = true;
    provisions.vendorEntry = vendor.entry;
    provisions.distance = nearest.front().distance;
    provisions.mapId = vendor.mapId;
    provisions.x = vendor.x;
    provisions.y = vendor.y;
    provisions.z = vendor.z;
    if (CreatureTemplate const* creature = sObjectMgr->GetCreatureTemplate(vendor.entry))
        provisions.vendorName = creature->Name;
    return provisions;
}

void Resolve()
{
    std::shared_ptr<Catalogue const> const current = _slot.Current();
    std::shared_ptr<Planner::PlannerIndexes const> const indexes = Planner::Indexes();
    std::shared_ptr<Planner::UpkeepIndex const> const upkeep = Planner::CurrentUpkeepIndex();
    if (!current || !indexes || !upkeep)
    {
        LOG_ERROR("playerbots", "Dungeon catalogue: the provisions places stay unresolved (no catalogue or index)");
        return;
    }

    auto next = std::make_shared<Catalogue>(*current);
    std::vector<Planner::VendorOffer> const& offers = upkeep->Offers(Planner::UpkeepStock::Food);
    std::array<std::uint32_t, TEAMS> found{};
    for (std::vector<Entry>* list : {&next->entries, &next->raids})
        for (Entry& entry : *list)
        {
            std::unordered_set<std::uint32_t> foodVendors;
            for (Planner::VendorOffer const& offer : offers)
                if (FoodOfferCounts(offer.GoldOnly(), offer.requiredFaction, offer.requiredLevel, entry.minLevel))
                    foodVendors.insert(offer.vendorEntry);
            for (std::size_t team = 0; team < TEAMS; ++team)
            {
                entry.provisions[team] = ProvisionsOf(entry, static_cast<Team>(team), *indexes, foodVendors);
                found[team] += entry.provisions[team].found ? 1 : 0;
            }
        }
    next->provisionsResolved = true;
    LOG_INFO("playerbots", "Dungeon catalogue: provisions places for {} of {} rows (alliance), {} (horde)", found[0],
             next->entries.size() + next->raids.size(), found[1]);
    _slot.Publish(std::move(next));
}

// The gathering places (WD8a): candidates are the outside point and the travel graph's nodes around it (no wait stops),
// refused where the ground is deadly for a healthy lone bot of the faction at the band's top level
void ResolveGathering()
{
    std::shared_ptr<Catalogue const> const current = _slot.Current();
    if (!current)
    {
        LOG_ERROR("playerbots", "Dungeon catalogue: the gathering places stay unresolved (no catalogue)");
        return;
    }

    TravelGraph const& graph = TravelGraph::Instance();
    auto next = std::make_shared<Catalogue>(*current);
    std::array<std::uint32_t, TEAMS> found{};
    std::array<std::uint32_t, TEAMS> refusedOutside{};
    for (std::vector<Entry>* list : {&next->entries, &next->raids})
        for (Entry& entry : *list)
        {
            Meeting const outside = OutsideOf(entry);
            std::vector<Meeting> candidates;
            for (std::uint32_t const index :
                 graph.NearestNodes(entry.outsideMapId, entry.x, entry.y, entry.z, GATHERING_NODES))
            {
                TravelGraphNode const& node = graph.GetNode(index);
                if (!node.waitStop)
                    candidates.push_back({node.mapId, node.x, node.y, node.z});
            }
            for (std::size_t team = 0; team < TEAMS; ++team)
            {
                TeamId const side = SideOf(static_cast<Team>(team));
                auto const refused = [&](Meeting const& point)
                {
                    return Awareness::GroundAt(point.mapId, point.x, point.y, point.z, entry.maxLevel, side) ==
                           DangerRules::Ground::Deadly;
                };
                Gathering const gathering = GatheringOf(outside, candidates, refused);
                entry.gathering[team] = gathering;
                DangerRules::Ground const lone =
                    Awareness::GroundAt(outside.mapId, outside.x, outside.y, outside.z, entry.maxLevel, side);
                DangerRules::Ground const party =
                    Awareness::GroundAt(outside.mapId, outside.x, outside.y, outside.z, entry.maxLevel, side,
                                        DangerRules::Condition{100, false, PARTY_MEMBERS});
                found[team] += gathering.found ? 1 : 0;
                refusedOutside[team] += lone == DangerRules::Ground::Deadly ? 1 : 0;
                std::string const place =
                    gathering.found ? Acore::StringFormat("{:.0f}yd at {} {:.1f} {:.1f} {:.1f}", gathering.distance,
                                                          gathering.place.mapId, gathering.place.x, gathering.place.y,
                                                          gathering.place.z)
                                    : std::string("none");
                LOG_INFO(
                    "playerbots",
                    "Dungeon catalogue: gathering {} '{}' {} level {} reach {}: outside {} lone, {} party; {} read, "
                    "{} refused; place {}",
                    entry.row.id, entry.name, TEAM_WORDS[team], entry.maxLevel,
                    REACH_WORDS[static_cast<std::size_t>(entry.ReachOf(static_cast<Team>(team)))], GroundWord(lone),
                    GroundWord(party), gathering.read, gathering.refused, place);
            }
        }
    next->gatheringResolved = true;
    LOG_INFO("playerbots",
             "Dungeon catalogue: gathering places for {} of {} rows (alliance), {} (horde); outside points refused "
             "lone {} (alliance), {} (horde)",
             found[0], next->entries.size() + next->raids.size(), found[1], refusedOutside[0], refusedOutside[1]);
    _slot.Publish(std::move(next));
}

// The dungeons' quests (WD27, WD.33): one pass over the quest index, each dungeon quest to the entries of the maps it
// ends on or whose objectives lie on (DungeonWish::InsideQuest); the wings of one map list the same quests
void ResolveQuests()
{
    std::shared_ptr<Catalogue const> const current = _slot.Current();
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    if (!current || !index)
    {
        LOG_ERROR("playerbots",
                  "Dungeon catalogue: the dungeons' quests stay unresolved (no catalogue or quest index)");
        return;
    }

    auto next = std::make_shared<Catalogue>(*current);
    std::unordered_map<std::uint32_t, std::vector<Entry*>> byMap;
    for (Entry& entry : next->entries)
    {
        entry.quests.clear();
        byMap[entry.mapId].push_back(&entry);
    }
    std::size_t listed = 0;
    std::size_t withQuests = 0;
    for (Planner::QuestRecord const& quest : index->quests)
    {
        if (!DungeonWish::AnyDungeonQuest(quest))
            continue;
        for (auto const& [mapId, entries] : byMap)
            if (DungeonWish::InsideQuest(*index, quest, mapId))
                for (Entry* entry : entries)
                    entry->quests.push_back(quest.id);
    }
    for (Entry const& entry : next->entries)
    {
        listed += entry.quests.size();
        withQuests += entry.quests.empty() ? 0 : 1;
    }
    next->questsResolved = true;
    LOG_INFO("playerbots", "Dungeon catalogue: {} quests listed for {} of {} dungeons", listed, withQuests,
             next->entries.size());
    _slot.Publish(std::move(next));
}

void TryProvisions()
{
    if (Planner::IndexesFailed())
    {
        LOG_ERROR("playerbots", "Dungeon catalogue: the planner's indexes failed; no provisions places");
        _resolvePending = false;
        return;
    }
    if (!Planner::IndexesReady() || !Planner::UpkeepIndexReady())
        return;
    PLAYERBOT_CHECK_WORLD_THREAD("DungeonCatalog::TryResolve");
    _resolvePending = false;
    Resolve();
}

std::string_view Trimmed(char const* args)
{
    std::string_view text = args ? args : "";
    while (!text.empty() && text.front() == ' ')
        text.remove_prefix(1);
    while (!text.empty() && text.back() == ' ')
        text.remove_suffix(1);
    return text;
}

std::string ProvisionsText(Catalogue const& catalogue, Entry const& entry, Team team)
{
    Provisions const& provisions = entry.provisions[static_cast<std::size_t>(team)];
    std::string_view const word = TEAM_WORDS[static_cast<std::size_t>(team)];
    if (!catalogue.provisionsResolved)
        return Acore::StringFormat("food {} pending", word);
    if (!provisions.found)
        return Acore::StringFormat("food {} none", word);
    return Acore::StringFormat("food {} '{}' {} {:.0f}yd", word, provisions.vendorName, provisions.vendorEntry,
                               provisions.distance);
}

std::string GatheringText(Catalogue const& catalogue, Entry const& entry, Team team)
{
    Gathering const& gathering = entry.gathering[static_cast<std::size_t>(team)];
    std::string_view const word = TEAM_WORDS[static_cast<std::size_t>(team)];
    if (!catalogue.gatheringResolved)
        return Acore::StringFormat("gather {} pending", word);
    if (!gathering.found)
        return Acore::StringFormat("gather {} none ({} refused)", word, gathering.refused);
    return Acore::StringFormat("gather {} {:.0f}yd", word, gathering.distance);
}
}  // namespace

void Load()
{
    auto catalogue = std::make_shared<Catalogue>();
    std::uint32_t refused = 0;
    if (PreparedQueryResult result =
            PlayerbotsDatabase.Query(PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_SEL_DUNGEON_CATALOGUE)))
    {
        do
        {
            Field* fields = result->Fetch();
            Row row;
            row.id = fields[0].Get<uint32>();
            row.wing = fields[1].Get<std::string>();
            row.trigger = fields[2].Get<uint32>();
            row.runMinutes = fields[3].Get<float>();
            row.wipeRate = fields[4].Get<float>();
            row.reach[static_cast<std::size_t>(Team::Alliance)] = fields[5].Get<uint8>();
            row.reach[static_cast<std::size_t>(Team::Horde)] = fields[6].Get<uint8>();
            row.offered = fields[7].Get<uint8>() != 0;
            row.tier = fields[8].Get<uint8>();
            row.tanksMin = fields[9].Get<uint8>();
            row.tanksMax = fields[10].Get<uint8>();
            row.healersMin = fields[11].Get<uint8>();
            row.healersMax = fields[12].Get<uint8>();
            row.door = fields[13].Get<uint32>();

            FinderFacts const finder = FinderOf(row.id);
            TriggerFacts const trigger = TriggerOf(row.trigger);
            bool const raid = IsClassicRaid(finder);
            TriggerFacts const door = row.door ? TriggerOf(row.door) : TriggerFacts{};
            RowRefusal const refusal = raid ? CheckRaidRow(row, finder, trigger, door) : CheckRow(row, finder, trigger);
            if (refusal != RowRefusal::None)
            {
                LOG_ERROR("playerbots", "Dungeon catalogue: row {} left out ({})", row.id,
                          ROW_REFUSAL_WORDS[static_cast<std::size_t>(refusal)]);
                ++refused;
                continue;
            }
            if (raid)
                catalogue->raids.push_back(RaidEntryOf(row, finder, trigger, door));
            else
                catalogue->entries.push_back(EntryOf(row, finder, trigger));
        } while (result->NextRow());
    }

    for (std::vector<Entry>* list : {&catalogue->entries, &catalogue->raids})
        std::sort(list->begin(), list->end(), [](Entry const& a, Entry const& b)
                  { return std::tie(a.minLevel, a.maxLevel, a.row.id) < std::tie(b.minLevel, b.maxLevel, b.row.id); });
    LOG_INFO("server.loading", ">> Loaded {} dungeon catalogue rows and {} raid rows ({} left out)",
             catalogue->entries.size(), catalogue->raids.size(), refused);
    _slot.Publish(std::move(catalogue));
    _resolvePending = true;
    _gatherPending = true;
    _questsPending = true;
}

void TryResolve()
{
    if (_resolvePending)
        TryProvisions();
    // Its own pass, so a travel graph that does not load holds the provisions places back from nobody
    if (_gatherPending && TravelGraph::Instance().IsReady())
    {
        PLAYERBOT_CHECK_WORLD_THREAD("DungeonCatalog::TryResolve gathering");
        _gatherPending = false;
        ResolveGathering();
    }
    if (_questsPending && Planner::QuestsReady())
    {
        PLAYERBOT_CHECK_WORLD_THREAD("DungeonCatalog::TryResolve quests");
        _questsPending = false;
        ResolveQuests();
    }
}

std::shared_ptr<Catalogue const> Current() { return _slot.Current(); }

RaidFacts RaidFactsOf(Player* member, Entry const& raid)
{
    PLAYERBOT_CHECK_WORLD_THREAD("DungeonCatalog::RaidFactsOf");
    RaidFacts facts;
    Difficulty const difficulty = RAID_DIFFICULTY_10MAN_NORMAL;  // the only one of a Classic raid
    if (InstancePlayerBind const* bind =
            sInstanceSaveMgr->PlayerGetBoundInstance(member->GetGUID(), raid.mapId, difficulty);
        bind && bind->perm && bind->save)
        facts.copy = bind->save->GetInstanceId();
    // A closed map is asked first: Satisfy would send the member the closed message
    facts.mayEnter = !sDisableMgr->IsDisabledFor(DISABLE_TYPE_MAP, raid.mapId, nullptr) &&
                     member->Satisfy(sObjectMgr->GetAccessRequirement(raid.mapId, difficulty), raid.mapId, false);
    return facts;
}

bool PartyWalksIn(Player const* bot)
{
    std::optional<GroupPurposeMgr::ViewEntry> const purpose = GroupPurposeMgr::Instance().PurposeOf(bot);
    if (!purpose || !GroupPurposeMgr::GoesIn(*purpose, bot))
        return false;
    std::shared_ptr<Catalogue const> const catalogue = Current();
    Entry const* entry = catalogue ? catalogue->FindAny(purpose->target) : nullptr;
    if (!entry)
        return false;
    Group const* group = bot->GetGroup();
    std::uint32_t const count = group ? group->GetMembersCount() : 1;
    DangerRules::Condition const party{100, false, static_cast<std::uint8_t>(std::min<std::uint32_t>(count, 255))};
    std::uint8_t const level = static_cast<std::uint8_t>(std::min<std::uint32_t>(bot->GetLevel(), 255));
    return Awareness::GroundAt(entry->outsideMapId, entry->x, entry->y, entry->z, level, bot->GetTeamId(), party) !=
           DangerRules::Ground::Deadly;
}

bool HandleCatalogueCommand(ChatHandler* handler, char const* args)
{
    std::shared_ptr<Catalogue const> const catalogue = Current();
    if (!catalogue)
    {
        handler->SendSysMessage("DUNGEON catalogue: not loaded");
        return true;
    }

    std::string_view const filter = Trimmed(args);
    std::uint32_t filterId = 0;
    bool const byId = !filter.empty() && std::from_chars(filter.data(), filter.data() + filter.size(), filterId).ptr ==
                                             filter.data() + filter.size();

    std::uint32_t offered = 0;
    std::array<std::uint32_t, TEAMS> withFood{};
    std::array<std::uint32_t, TEAMS> withGathering{};
    for (Entry const& entry : catalogue->entries)
    {
        offered += entry.row.offered ? 1 : 0;
        for (std::size_t team = 0; team < TEAMS; ++team)
        {
            withFood[team] += entry.provisions[team].found ? 1 : 0;
            withGathering[team] += entry.gathering[team].found ? 1 : 0;
        }
    }
    handler->PSendSysMessage(
        "DUNGEON catalogue: {} rows, {} offered, provisions {} (food a {}, h {}, bound {:.0f}yd), "
        "gathering {} (a {}, h {}, bound {:.0f}yd)",
        catalogue->entries.size(), offered, catalogue->provisionsResolved ? "resolved" : "pending", withFood[0],
        withFood[1], PROVISIONS_BOUND, catalogue->gatheringResolved ? "resolved" : "pending", withGathering[0],
        withGathering[1], GATHERING_BOUND);

    std::uint32_t shown = 0;
    for (Entry const& entry : catalogue->entries)
    {
        if (!filter.empty() && (byId ? entry.row.id != filterId : entry.row.wing != filter))
            continue;
        ++shown;
        handler->PSendSysMessage(
            "DUNGEON {} {} '{}' map {} band {}-{} target {}-{} ask {} offered {} trigger {} at {} {:.1f} {:.1f} {:.1f} "
            "run {:.0f}min "
            "wipes {:.2f} reach a {} h {} {} {} {} {} quests {}",
            entry.row.id, entry.row.wing.empty() ? "-" : entry.row.wing, entry.name, entry.mapId, entry.minLevel,
            entry.maxLevel, entry.targetMin, entry.targetMax, entry.askFrom, entry.row.offered ? "yes" : "no",
            entry.row.trigger, entry.outsideMapId, entry.x, entry.y, entry.z, entry.row.runMinutes, entry.row.wipeRate,
            REACH_WORDS[static_cast<std::size_t>(entry.ReachOf(Team::Alliance))],
            REACH_WORDS[static_cast<std::size_t>(entry.ReachOf(Team::Horde))],
            ProvisionsText(*catalogue, entry, Team::Alliance), ProvisionsText(*catalogue, entry, Team::Horde),
            GatheringText(*catalogue, entry, Team::Alliance), GatheringText(*catalogue, entry, Team::Horde),
            catalogue->questsResolved ? std::to_string(entry.quests.size()) : std::string("pending"));
        // WD27: the dungeon's quests by id when one dungeon is asked for
        if (byId && !entry.quests.empty())
        {
            std::string ids;
            for (std::uint32_t const quest : entry.quests)
                ids += Acore::StringFormat("{}{}", ids.empty() ? "" : " ", quest);
            handler->PSendSysMessage("DUNGEON {} quests: {}", entry.row.id, ids);
        }
    }
    for (Entry const& raid : catalogue->raids)
    {
        if (!filter.empty() && (!byId || raid.row.id != filterId))
            continue;
        ++shown;
        handler->PSendSysMessage(
            "DUNGEON raid {} '{}' map {} tier {} size {} least {} tanks {}-{} healers {}-{} band {}-{} ask {} open {} "
            "offered {} trigger {} at {} {:.1f} {:.1f} {:.1f} {} {}",
            raid.row.id, raid.name, raid.mapId, raid.row.tier, raid.size, LeastToGo(raid.size), raid.row.tanksMin,
            raid.row.tanksMax, raid.row.healersMin, raid.row.healersMax, raid.minLevel, raid.maxLevel, raid.askFrom,
            sDisableMgr->IsDisabledFor(DISABLE_TYPE_MAP, raid.mapId, nullptr) ? "no" : "yes",
            raid.row.offered ? "yes" : "no", raid.row.trigger, raid.outsideMapId, raid.x, raid.y, raid.z,
            GatheringText(*catalogue, raid, Team::Alliance), GatheringText(*catalogue, raid, Team::Horde));
    }
    if (!filter.empty() && !shown)
        handler->PSendSysMessage("DUNGEON catalogue: no dungeon {}", filter);
    return true;
}
}  // namespace DungeonCatalog
