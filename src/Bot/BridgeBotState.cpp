/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BridgeBotState.h"

#include <algorithm>
#include <limits>
#include <list>
#include <optional>
#include <thread>

#include "AuctionBuyList.h"
#include "AuctionHouseMgr.h"
#include "AuctionIndex.h"
#include "Bag.h"
#include "BankMailService.h"
#include "BankMailState.h"
#include "BotKind.h"
#include "BotPastMgr.h"
#include "BotRecordMgr.h"
#include "BotTravel.h"
#include "BridgeAbilities.h"
#include "BridgeAround.h"
#include "BridgeAuctionTopic.h"
#include "BridgeBotFacts.h"
#include "BridgeBotTopics.h"
#include "BridgeBotTraits.h"
#include "BridgeDungeonNames.h"
#include "BridgeGroupTopic.h"
#include "BridgeGuildTopic.h"
#include "BridgeItemsTopic.h"
#include "BridgeKnowledgeRules.h"
#include "BridgeLookupRules.h"
#include "BridgeNameIndex.h"
#include "BridgeNames.h"
#include "BridgeNeedsTopic.h"
#include "BridgeOwnRules.h"
#include "BridgePerception.h"
#include "BridgeProfessionsTopic.h"
#include "BridgeTexts.h"
#include "CharacterCache.h"
#include "CompanyRules.h"
#include "CompanyWishes.h"
#include "Creature.h"
#include "DBCStores.h"
#include "DungeonCatalog.h"
#include "Formulas.h"
#include "FriendMgr.h"
#include "FriendsConfig.h"
#include "GameObject.h"
#include "GameTime.h"
#include "Group.h"
#include "GroupPurposeMgr.h"
#include "Guild.h"
#include "GuildBook.h"
#include "GuildMgr.h"
#include "GuildOrderBoard.h"
#include "GuildRules.h"
#include "HeldTrip.h"
#include "ItemDemand.h"
#include "ItemUse.h"
#include "ItemUseKinds.h"
#include "LootObjectStack.h"
#include "NewRpgInfo.h"
#include "ObjectAccessor.h"
#include "ObjectGuid.h"
#include "ObjectMgr.h"
#include "PerfMonitor.h"
#include "Pet.h"
#include "PlannerIndexViews.h"
#include "PlannerIndexes.h"
#include "PlannerService.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PursuitRules.h"
#include "QuestDef.h"
#include "QuestFailRecord.h"
#include "QuestGroupBoard.h"
#include "QuestLogWalk.h"
#include "RecordWords.h"
#include "RouteService.h"
#include "SkillPathLive.h"
#include "SpellAuraEffects.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include "TravelGraph.h"
#include "TravelMgr.h"
#include "TravelPlaces.h"
#include "World.h"
#include "WorldThread.h"

namespace PlayerbotBridge
{
namespace
{
// Cached zone and area ids; never a terrain lookup.
std::string AreaName(uint32 areaId)
{
    AreaTableEntry const* entry = sAreaTableStore.LookupEntry(areaId);
    return entry ? PlayerbotAI::GetLocalizedAreaName(entry) : std::string();
}

// Groups-3 GC20: the name of the land a player stands in; before a dungeon the land often bears its name, so the name
// alone reads as being inside. One pass over the catalogue per ask, only outside an instance
std::string PlaceName(Player* player, uint32 areaId)
{
    std::string name = AreaName(areaId);
    if (name.empty() || player->GetMap()->Instanceable())
        return name;

    if (std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = DungeonCatalog::Current())
        for (DungeonCatalog::Entry const& entry : catalogue->entries)
            if (NamesDungeon(name, entry.name))
            {
                std::string place = BridgeTexts::Places::AT_DUNGEON;
                std::string_view constexpr field = "{place}";
                return place.replace(place.find(field), field.size(), name);
            }

    return name;
}

// The bot's free and total places: the backpack and the plain bags (the core's count takes quivers and soul bags in)
Topics::BagPlaces PlacesOf(Player* bot)
{
    Topics::BagPlaces places;
    uint32 free = 0;
    for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
        if (!bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
            ++free;

    places.Add(true, free, INVENTORY_SLOT_ITEM_END - INVENTORY_SLOT_ITEM_START);
    for (uint8 bagSlot = INVENTORY_SLOT_BAG_START; bagSlot < INVENTORY_SLOT_BAG_END; ++bagSlot)
        if (Bag* bag = bot->GetBagByPos(bagSlot))
            places.Add(bag->GetTemplate()->Class == ITEM_CLASS_CONTAINER &&
                           bag->GetTemplate()->SubClass == ITEM_SUBCLASS_CONTAINER,
                       bag->GetFreeSlots(), bag->GetBagSize());

    return places;
}

void ReadInventory(Player* bot, std::vector<BotStateItem>& items)
{
    for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
        if (Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
            items.push_back({item->GetTemplate()->Name1, item->GetTemplate()->Quality, item->GetCount(), 1});
    std::vector<Topics::CarriedStack> stacks;
    auto const carry = [&](Item* item)
    {
        if (item)
            stacks.push_back(
                {item->GetEntry(), {item->GetTemplate()->Name1, item->GetTemplate()->Quality, item->GetCount(), 0}});
    };
    for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
        carry(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot));
    for (uint8 bagSlot = INVENTORY_SLOT_BAG_START; bagSlot < INVENTORY_SLOT_BAG_END; ++bagSlot)
        if (Bag* bag = bot->GetBagByPos(bagSlot))
            for (uint32 slot = 0; slot < bag->GetBagSize(); ++slot)
                carry(bag->GetItemByPos(static_cast<uint8>(slot)));
    std::vector<BotStateItem> const carried = Topics::SumByEntry(stacks);
    items.insert(items.end(), carried.begin(), carried.end());
}

// The reason the bridge tells for a give-up cause; empty: none to tell
char const* GiveUpReason(std::string_view cause)
{
    namespace L = BridgeTexts::Lookups;
    if (cause == Pursuit::TIMEOUT)
        return L::QUEST_NO_TIME;
    if (cause == Pursuit::NO_ENDER)
        return L::QUEST_NO_ENDER;
    if (cause == "no_target" || cause == "no_place" || cause == "no_stand" || cause == "locked")
        return L::QUEST_NOTHING_FOUND;
    return cause == "quest_failed" ? L::QUEST_TOO_HARD : "";
}

// The newest quests the bot gave up and neither holds nor has done since
constexpr std::size_t GIVEN_UP_SHOWN = 3;

void ReadGivenUpQuests(Player* bot, std::vector<BotStateItem>& items)
{
    std::vector<std::pair<std::uint32_t, QuestFail::Row>> rows = QuestFailRecord::RowsOf(bot->GetGUID().GetCounter());
    std::sort(rows.begin(), rows.end(),
              [](auto const& a, auto const& b) { return a.second.lastTime > b.second.lastTime; });
    std::size_t shown = 0;
    for (auto const& [questId, row] : rows)
    {
        if (shown >= GIVEN_UP_SHOWN)
            break;
        Quest const* quest = sObjectMgr->GetQuestTemplate(questId);
        if (!quest || InLog(bot, questId) || bot->GetQuestRewardStatus(questId))
            continue;
        BotStateItem item{quest->GetTitle()};
        item.code = 3;
        item.text = GiveUpReason(row.lastCause);
        items.push_back(std::move(item));
        ++shown;
    }
}

void ReadQuests(Player* bot, std::vector<BotStateItem>& items)
{
    QuestStatusMap& statuses = bot->getQuestStatusMap();
    for (uint16 slot = 0; slot < bot->GetQuestLogSize(); ++slot)
    {
        uint32 const questId = bot->GetQuestSlotQuestId(slot);
        Quest const* quest = questId ? sObjectMgr->GetQuestTemplate(questId) : nullptr;
        auto const status = statuses.find(questId);
        if (!quest || status == statuses.end())
            continue;
        BotStateItem item{quest->GetTitle()};
        for (uint8 i = 0; i < QUEST_OBJECTIVES_COUNT; ++i)
        {
            item.extra += quest->RequiredNpcOrGoCount[i];
            item.value += std::min<uint32>(status->second.CreatureOrGOCount[i], quest->RequiredNpcOrGoCount[i]);
        }
        for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
        {
            item.extra += quest->RequiredItemCount[i];
            item.value += std::min<uint32>(status->second.ItemCount[i], quest->RequiredItemCount[i]);
        }
        item.code = status->second.Status == QUEST_STATUS_COMPLETE ? 1
                    : status->second.Status == QUEST_STATUS_FAILED ? 2
                                                                   : 0;
        items.push_back(std::move(item));
    }
    ReadGivenUpQuests(bot, items);
}

void ReadCooldowns(Player* bot, std::vector<BotStateItem>& items)
{
    for (auto const& [key, cooldown] : bot->GetSpellHistory()->GetSpellCooldowns())
    {
        SpellInfo const* spell = sSpellMgr->GetSpellInfo(key.SpellId);
        uint32 const left = spell ? bot->GetSpellHistory()->GetRemainingCooldown(spell, key.ItemId) : 0;
        if (!left || spell->HasAttribute(SPELL_ATTR0_DO_NOT_DISPLAY) || !spell->SpellName[0])
            continue;
        items.push_back({spell->SpellName[0], (left + 999) / 1000});
    }
    std::stable_sort(items.begin(), items.end(),
                     [](BotStateItem const& a, BotStateItem const& b) { return a.value > b.value; });
}

void ReadStrategies(PlayerbotAI* ai, std::vector<BotStateItem>& items)
{
    for (std::string& name : ai->GetStrategies(BOT_STATE_COMBAT))
        items.push_back({std::move(name), 0, 0, 1});
    for (std::string& name : ai->GetStrategies(BOT_STATE_NON_COMBAT))
        items.push_back({std::move(name), 0, 0, 0});
}

void ReadSpells(Player* bot, std::vector<BotStateItem>& items)
{
    std::vector<std::pair<uint32, BotStateItem>> spells;
    for (auto const& [spellId, known] : bot->GetSpellMap())
    {
        if (!known || known->State == PLAYERSPELL_REMOVED || !known->Active || !known->IsInSpec(bot->GetActiveSpec()))
            continue;
        SpellInfo const* spell = sSpellMgr->GetSpellInfo(spellId);
        if (!spell || spell->IsPassive() || spell->HasAttribute(SPELL_ATTR0_DO_NOT_DISPLAY) ||
            spell->SpellFamilyName == SPELLFAMILY_GENERIC || !spell->SpellName[0])
            continue;
        SpellInfo const* next = spell->GetNextRankSpell();
        if (next && bot->HasSpell(next->Id))
            continue;
        spells.push_back({spell->SpellLevel, {spell->SpellName[0], spell->GetRank()}});
    }
    std::stable_sort(spells.begin(), spells.end(), [](auto const& a, auto const& b) { return a.first > b.first; });
    for (auto& spell : spells)
        items.push_back(std::move(spell.second));
}

// The planner topics read the view the bot's map thread published; out of the planner's scope (a master at a game
// client, not persistent) the planner sets no goal, so they show none
Topics::PlanInput PlanInputOf(Player* bot, PlayerbotAI* ai)
{
    Topics::PlanInput in;
    in.inScope = ai->KeepsPossessions();
    in.seen = in.inScope && Planner::PublishedPlan(bot->GetGUID().GetRawValue(), in.view);
    in.nowMs = getMSTime();
    in.mapId = bot->GetMapId();
    in.x = bot->GetPositionX();
    in.y = bot->GetPositionY();
    in.z = bot->GetPositionZ();
    in.open = [bot](uint32 quest) { return bot->GetQuestStatus(quest) == QUEST_STATUS_INCOMPLETE; };
    in.title = [](uint32 quest)
    {
        Quest const* questTemplate = sObjectMgr->GetQuestTemplate(quest);
        return questTemplate ? questTemplate->GetTitle() : std::string();
    };
    return in;
}

void ReadBags(Player* bot, PlayerbotAI* ai, std::vector<BotStateItem>& items)
{
    Topics::PlanInput const plan = PlanInputOf(bot, ai);
    Topics::BagsInput in;
    Topics::BagPlaces const places = PlacesOf(bot);
    in.freeSlots = places.free;
    in.slots = places.slots;
    in.plan = &plan;
    // Stored knowledge only (WB.4: how much mail waits, never what is inside), as the WB2 and WB5 commands read it
    BankMail::BotBankMail const& known = ai->bankMail;
    in.mailWaiting = BankMail::CountWaitingMail(bot);
    in.mailSeenCopper = known.mail.seenCopper;
    in.mailExpectedCopper = known.mail.expectedCopper;
    in.keepsPossessions = BotKind::KeepsPossessions(bot);
    if (in.keepsPossessions)
    {
        auto const addKept = [&](uint32 entry, uint8 dueLevel, bool inBank)
        {
            if (ItemTemplate const* itemTemplate = sObjectMgr->GetItemTemplate(entry))
                in.kept.push_back({itemTemplate->Name1, dueLevel, inBank, dueLevel <= bot->GetLevel()});
        };
        for (BankMail::KeptItem const& kept : known.bank.kept)
            addKept(kept.entry, kept.dueLevel, true);
        for (BankMail::KeptEntry const& kept : known.bank.carried.items)
            addKept(kept.entry, kept.dueLevel, false);
        in.bankFree = known.bank.freeSlots;
        in.bankSlots = known.bank.slots;
    }
    Topics::BagsItems(in, items);
}

void ReadPlaces(Player* bot, std::vector<BotStateItem>& items)
{
    TravelRoute::Snapshot const snapshot = TravelRoute::FillSnapshot(bot, 0);
    Topics::PlacesInput in;
    in.bot = snapshot.position;
    in.hasHearthstone = snapshot.hasHearthstone;
    in.hearthCooldownMs = snapshot.hearthCooldownMs;
    in.hearthArea = AreaName(bot->m_homebindAreaId);
    for (uint32 node = 1; node <= TravelRoute::TAXI_MASK_SIZE * 32; ++node)
        if (snapshot.KnowsTaxiNode(node))
            if (TaxiNodesEntry const* entry = sTaxiNodesStore.LookupEntry(node))
            {
                char const* name = entry->name[sWorld->GetDefaultDbcLocale()];
                in.known.push_back({node,
                                    name && *name ? name : entry->name[LOCALE_enUS],
                                    {entry->map_id, entry->x, entry->y, entry->z}});
            }
    Topics::PlacesItems(in, items);
}

// The bot's own trip when it leads to the place asked, else one search on this thread
void ReadRoute(Player* bot, PlayerbotAI* ai, std::string const& argument, std::vector<BotStateItem>& items)
{
    Topics::RouteInput in;
    std::optional<NamedPlace> const place = ResolvePlace(bot, argument);
    in.known = place.has_value();
    if (place)
    {
        in.place = place->name;
        in.goal = {place->mapId, place->x, place->y, place->z};
        if (HeldTrip const* held = ai->GetTravel().Trip())
        {
            in.tripEnd = {held->dest.GetMapId(), held->dest.GetPositionX(), held->dest.GetPositionY(),
                          held->dest.GetPositionZ()};
            in.tripLegs = held->trip.legs;
            in.tripLeg = held->trip.legIdx;
            in.legGoneSeconds = held->trip.legStartMs ? GetMSTimeDiffToNow(held->trip.legStartMs) / IN_MILLISECONDS : 0;
            in.farePaid = held->trip.taxiActivated;
        }
        if (!Topics::OnTheWay(in))
            in.route = TravelRoute::SearchNow(bot, in.goal, "bridge route topic");
    }
    Topics::RouteItems(in, items);
}

// A DBC name in the server's locale, else in English
template <typename Names>
std::string DbcName(Names const& names)
{
    char const* name = names[sWorld->GetDefaultDbcLocale()];
    return name && *name ? name : (names[LOCALE_enUS] ? names[LOCALE_enUS] : "");
}

// LC7: the game's names of a record row's ids, from templates, DBC stores and the character cache (no DB)
class GameLookup final : public RecordWords::Lookup
{
public:
    std::string PlaceName(uint32 area, uint32 zone) const override
    {
        std::string name = AreaName(area);
        return name.empty() ? AreaName(zone) : name;
    }

    std::string ZoneName(uint32 zone) const override { return AreaName(zone); }

    std::string CreatureName(uint32 entry) const override
    {
        CreatureTemplate const* creature = sObjectMgr->GetCreatureTemplate(entry);
        return creature ? creature->Name : std::string();
    }

    uint32_t CreatureType(uint32 entry) const override
    {
        CreatureTemplate const* creature = sObjectMgr->GetCreatureTemplate(entry);
        return creature ? creature->type : 0;
    }

    bool Boss(uint32 entry) const override
    {
        CreatureTemplate const* creature = sObjectMgr->GetCreatureTemplate(entry);
        return creature && (creature->rank == CREATURE_ELITE_WORLDBOSS ||
                            creature->HasFlagsExtra(CREATURE_FLAG_EXTRA_DUNGEON_BOSS));
    }

    std::string QuestTitle(uint32 id) const override
    {
        Quest const* quest = sObjectMgr->GetQuestTemplate(id);
        return quest ? quest->GetTitle() : std::string();
    }

    std::string ItemName(uint32 id) const override
    {
        ItemTemplate const* item = sObjectMgr->GetItemTemplate(id);
        return item ? item->Name1 : std::string();
    }

    std::string SpellName(uint32 id) const override
    {
        SpellInfo const* spell = sSpellMgr->GetSpellInfo(id);
        return spell ? DbcName(spell->SpellName) : std::string();
    }

    std::string SkillName(uint32 id) const override
    {
        SkillLineEntry const* skill = sSkillLineStore.LookupEntry(id);
        return skill ? DbcName(skill->name) : std::string();
    }

    std::string FlightPointName(uint32 node) const override
    {
        TaxiNodesEntry const* entry = sTaxiNodesStore.LookupEntry(node);
        return entry ? DbcName(entry->name) : std::string();
    }

    std::string DungeonName(uint32 map) const override
    {
        MapEntry const* entry = sMapStore.LookupEntry(map);
        return entry && entry->IsDungeon() ? DbcName(entry->name) : std::string();
    }

    std::optional<RecordWords::Person> Character(uint32 guid) const override
    {
        CharacterCacheEntry const* character =
            sCharacterCache->GetCharacterCacheByGuid(ObjectGuid::Create<HighGuid::Player>(guid));
        if (!character)
            return std::nullopt;
        return RecordWords::Person{character->Name, character->Race, character->Class};
    }
};

using RecordReader = std::vector<RecordWords::Entry> (*)(std::vector<RecordRules::Row> const& rows, uint32 self,
                                                         uint32 now, RecordWords::Lookup const& lookup);

void ReadRecord(Player* bot, RecordReader reader, char const* (*word)(uint8_t), std::vector<BotStateItem>& items)
{
    uint32 const self = bot->GetGUID().GetCounter();
    std::vector<RecordRules::Row> const rows = BotRecordMgr::Instance().Rows(self);
    uint32 const now = static_cast<uint32>(GameTime::GetGameTime().count());
    std::vector<PastRules::Colour> colours;  // LC20a: a major event row carries the bot's colour line of it
    bool coloursRead = false;
    for (RecordWords::Entry& entry : reader(rows, self, now, GameLookup()))
    {
        BotStateItem item{std::move(entry.Name), entry.Value,     entry.Extra, entry.Code,
                          std::move(entry.Text), word(entry.Code)};
        if (entry.EventId)
        {
            if (!coloursRead)
                colours = BotPastMgr::Instance().Colours(self);
            coloursRead = true;
            item.event = entry.EventId;
            if (PastRules::Colour const* colour = PastRules::ColourOf(colours, entry.EventId))
                item.colour = colour->Text;
        }
        items.push_back(std::move(item));
    }
}

std::vector<RecordWords::Entry> LatelyEntries(std::vector<RecordRules::Row> const& rows, uint32 self, uint32 now,
                                              RecordWords::Lookup const& lookup)
{
    return RecordWords::Lately(rows, self, now, lookup);
}

std::vector<RecordWords::Entry> KnownEntries(std::vector<RecordRules::Row> const& rows, uint32 self, uint32 now,
                                             RecordWords::Lookup const& lookup)
{
    return RecordWords::KnownBots(rows, self, now, lookup);
}

// WU23: the needs list `playerbots planner needs` shows (Planner::BotNeedsNow, on this world thread), worded by name
void ReadNeeds(Player* bot, PlayerbotAI* ai, std::vector<BotStateItem>& items)
{
    Topics::NeedsInput in;
    in.governed = BotKind::KeepsPossessions(bot);
    UpkeepNeeds::NeedList list;
    if (in.governed)
    {
        Planner::Snapshot snapshot;
        UpkeepNeeds::NeedRates rates;
        in.ready = Planner::BotNeedsNow(bot, ai, snapshot, rates, list);
        in.cls = snapshot.cls;
    }
    in.list = &list;
    in.itemName = [](uint32 entry)
    {
        ItemTemplate const* itemTemplate = sObjectMgr->GetItemTemplate(entry);
        return itemTemplate ? itemTemplate->Name1 : std::string();
    };
    in.spellName = [](uint32 spellId)
    {
        SpellInfo const* spell = sSpellMgr->GetSpellInfo(spellId);
        return spell && spell->SpellName[0] ? std::string(spell->SpellName[0]) : std::string();
    };
    Topics::NeedsItems(in, items);
}

// LC18a: what the bot knows of places, from stored values: its side and level, the zones of its visits and living
// record rows and the zone it stands in (LC18e), the positions of the taxi nodes it knows (no terrain lookup, no query)
Knowledge::BotKnowledge KnowledgeOf(Player* bot)
{
    Knowledge::BotKnowledge know;
    know.side = Knowledge::SideOfTeam(bot->GetTeamId());
    know.level = bot->GetLevel();
    uint32 const guid = bot->GetGUID().GetCounter();
    know.stayedZones =
        Knowledge::StayedZones(BotRecordMgr::Instance().Rows(guid), BotRecordMgr::Instance().Visits(guid),
                               static_cast<uint32>(GameTime::GetGameTime().count()), bot->GetZoneId());
    TravelRoute::Snapshot const snapshot = TravelRoute::FillSnapshot(bot, 0);
    for (uint32 node = 1; node <= TravelRoute::TAXI_MASK_SIZE * 32; ++node)
        if (snapshot.KnowsTaxiNode(node))
            if (TaxiNodesEntry const* entry = sTaxiNodesStore.LookupEntry(node))
                know.flightPoints.push_back({entry->map_id, entry->x, entry->y, entry->z});
    return know;
}

Knowledge::MapPoint PointOf(Player* bot)
{
    return {bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
}

std::string ServiceNameOf(Planner::Service const& service)
{
    if (service.IsObject())
    {
        GameObjectTemplate const* object = sObjectMgr->GetGameObjectTemplate(service.entry);
        return object ? object->name : std::string();
    }
    CreatureTemplate const* creature = sObjectMgr->GetCreatureTemplate(service.entry);
    return creature ? creature->Name : std::string();
}

Knowledge::WhereCandidate PersonOf(Planner::PlannerIndexes const& index, Planner::Service const& service,
                                   Planner::ServiceKind kind, std::string name)
{
    std::string place = AreaName(service.hub < index.hubs.size() ? index.hubs[service.hub].zoneId : service.zoneId);
    return {std::move(name),
            Knowledge::ServiceWhat(kind),
            std::move(place),
            {service.mapId, service.x, service.y, service.z},
            Knowledge::PlaceOfService(index, service),
            service.side};
}

// LC18a: where a service, a person or a place is. A service word: the nearest spawns of that service on the bot's
// map that serve its side (LC18g); else every service spawn whose name fits and every town whose name fits, of either
// side. Loaded stores only, no query; one pass over the index for a name, on a rare request.
void ReadWhere(Player* bot, std::string const& argument, std::vector<BotStateItem>& items)
{
    std::shared_ptr<Planner::PlannerIndexes const> const index = Planner::Indexes();
    if (!index)
        return Knowledge::WherePending(items);
    Knowledge::MapPoint const from = PointOf(bot);
    Knowledge::BotKnowledge const know = KnowledgeOf(bot);
    std::vector<Knowledge::WhereCandidate> things;
    if (std::optional<Planner::ServiceKind> const kind = Knowledge::AskedService(argument))
    {
        constexpr std::size_t NEAREST_SERVICES = 64;
        for (Planner::Nearby const& hit : Knowledge::NearestOffered(*index, know.side, *kind, from, NEAREST_SERVICES))
        {
            Planner::Service const& service = index->services[hit.index];
            if (std::string name = ServiceNameOf(service); !name.empty())
                things.push_back(PersonOf(*index, service, *kind, std::move(name)));
        }
    }
    else
    {
        std::string const key = NameKey(argument);
        for (Planner::Service const& service : index->services)
            if (std::string name = ServiceNameOf(service); !service.focus && Knowledge::NameFits(key, name))
                things.push_back(PersonOf(*index, service, Knowledge::KindOf(service), std::move(name)));
        for (Knowledge::WhereCandidate& town : Knowledge::TownCandidates(*index, from, &AreaName))
            if (Knowledge::NameFits(key, town.name))
                things.push_back(std::move(town));
    }
    Knowledge::WhereItems(know, from, std::move(things), items);
}

// LC18b: a person of the world as the lookup rule's fact, from its template: its side by its faction template's group,
// its level the top of its range. Where it stands: the first service spawn of its entry, when the index has one.
Knowledge::NpcFact NpcOf(Planner::PlannerIndexes const& index, CreatureTemplate const& creature, bool seen)
{
    Knowledge::NpcFact npc;
    npc.name = creature.Name;
    npc.level = creature.maxlevel;
    npc.seen = seen;
    if (FactionTemplateEntry const* faction = sFactionTemplateStore.LookupEntry(creature.faction))
        npc.side = Knowledge::SideOfFactionGroup(faction->ourMask);
    for (Planner::Service const& service : index.services)
    {
        if (service.IsObject() || service.entry != creature.Entry)
            continue;
        npc.what = Knowledge::ServiceWhat(Knowledge::KindOf(service));
        npc.place = AreaName(service.hub < index.hubs.size() ? index.hubs[service.hub].zoneId : service.zoneId);
        npc.fact = Knowledge::PlaceOfService(index, service);
        break;
    }
    return npc;
}

// LC18b: who a person is. The bots of the record's known bots by name; the people of the world by their template:
// the service NPCs of the planner index and the people the bot sees. Loaded stores only, no query; a pass over the
// index's services for a name, on a rare request.
void ReadWho(Player* bot, PlayerbotAI* ai, std::string const& argument, std::vector<BotStateItem>& items)
{
    std::shared_ptr<Planner::PlannerIndexes const> const index = Planner::Indexes();
    if (!index)
        return Knowledge::LookupPending(items);
    std::string const key = NameKey(argument);
    std::vector<BotStateItem> botLines;
    uint32 const self = bot->GetGUID().GetCounter();
    uint32 const now = static_cast<uint32>(GameTime::GetGameTime().count());
    for (RecordWords::Entry const& entry : RecordWords::KnownBots(
             BotRecordMgr::Instance().Rows(self), self, now, GameLookup(), std::numeric_limits<std::size_t>::max()))
        if (Knowledge::NameFits(key, entry.Name))
            botLines.push_back(Knowledge::LookupLine(Knowledge::LookupRow::Bot, entry.Name, entry.Text));
    std::vector<Knowledge::NpcFact> people;
    std::vector<uint32> entries;
    auto const add = [&](uint32 entry, bool seen)
    {
        CreatureTemplate const* creature = sObjectMgr->GetCreatureTemplate(entry);
        if (!creature || std::find(entries.begin(), entries.end(), entry) != entries.end() ||
            !Knowledge::NameFits(key, creature->Name))
            return;
        entries.push_back(entry);
        people.push_back(NpcOf(*index, *creature, seen));
    };
    for (ObjectGuid const& guid : ai->GetAiObjectContext()->GetValue<GuidVector>("nearest npcs")->Get())
        if (Unit* unit = ObjectAccessor::GetUnit(*bot, guid); unit && unit->IsCreature())
            add(unit->GetEntry(), true);
    for (Planner::Service const& service : index->services)
        if (!service.IsObject())
            add(service.entry, false);
    Knowledge::WhoItems(KnowledgeOf(bot), std::move(botLines), people, items);
}

// The quests in the log as the quests topic walks them: the template of each quest the bot has
std::vector<Quest const*> LogQuestTemplates(Player* bot)
{
    std::vector<Quest const*> quests;
    for (uint16 slot = 0; slot < bot->GetQuestLogSize(); ++slot)
        if (uint32 const questId = bot->GetQuestSlotQuestId(slot))
            if (Quest const* quest = sObjectMgr->GetQuestTemplate(questId))
                quests.push_back(quest);
    return quests;
}

// A quest as the lookup rule's fact: its level (the scaling -1 takes the minimum), whose by its giver's faction group
// or else its races, the creature that gives it and where that one stands (a service spawn of the index), what the
// bot has of it
Knowledge::QuestFact QuestOf(Planner::PlannerIndexes const& index, Player* bot, Quest const& quest)
{
    Knowledge::QuestFact fact;
    fact.title = quest.GetTitle();
    fact.level = quest.GetQuestLevel() > 0 ? static_cast<uint32>(quest.GetQuestLevel()) : quest.GetMinLevel();
    uint32 const id = quest.GetQuestId();
    bool const inLog = bot->FindQuestSlot(id) < bot->GetQuestLogSize();
    if (inLog)
        fact.state = Knowledge::QuestState::InLog;
    else if (bot->GetQuestRewardStatus(id))
        fact.state = Knowledge::QuestState::Done;
    for (auto const& [creatureEntry, questId] : *sObjectMgr->GetCreatureQuestRelationMap())
    {
        if (questId != id)
            continue;
        CreatureTemplate const* giver = sObjectMgr->GetCreatureTemplate(creatureEntry);
        if (!giver)
            continue;
        fact.giver = giver->Name;
        Knowledge::NpcFact const where = NpcOf(index, *giver, false);
        fact.place = where.place;
        fact.fact = where.fact;
        fact.side = where.side;
        break;
    }
    fact.side = Knowledge::SideOfQuest(fact.side, quest.GetAllowableRaces());
    return fact;
}

// LC18b: what an item or a quest is. A name matches the items the bot carries and the quests in its log by a part of
// the name (three letters on), and anything in the world by its exact name through the startup index.
void ReadWhat(Player* bot, std::string const& argument, std::vector<BotStateItem>& items)
{
    std::shared_ptr<Planner::PlannerIndexes const> const index = Planner::Indexes();
    NameIndex const* names = NameIndexNow();
    if (!index || !names)
        return Knowledge::LookupPending(items);
    std::string const key = NameKey(argument);
    std::vector<Knowledge::ItemFact> things;
    std::vector<uint32> itemIds;
    auto const addItem = [&](uint32 id, bool carried)
    {
        ItemTemplate const* itemTemplate = sObjectMgr->GetItemTemplate(id);
        if (!itemTemplate || std::find(itemIds.begin(), itemIds.end(), id) != itemIds.end())
            return;
        itemIds.push_back(id);
        things.push_back({itemTemplate->Name1, itemTemplate->Quality, itemTemplate->Class,
                          itemTemplate->RequiredLevel ? itemTemplate->RequiredLevel : itemTemplate->ItemLevel,
                          Knowledge::SideOfItem(itemTemplate->Flags2, static_cast<uint32>(itemTemplate->AllowableRace)),
                          carried});
    };
    for (NameCandidate const& carried : CarriedItemNames(bot))
        if (Knowledge::NameFits(key, carried.Name))
            addItem(static_cast<uint32>(carried.Id), true);
    if (uint32 const id = names->items.Find(argument))
        addItem(id, bot->HasItemCount(id, 1));
    std::vector<Knowledge::QuestFact> quests;
    std::vector<uint32> questIds;
    auto const addQuest = [&](Quest const* quest)
    {
        if (!quest || std::find(questIds.begin(), questIds.end(), quest->GetQuestId()) != questIds.end())
            return;
        questIds.push_back(quest->GetQuestId());
        quests.push_back(QuestOf(*index, bot, *quest));
    };
    for (Quest const* quest : LogQuestTemplates(bot))
        if (Knowledge::NameFits(key, quest->GetTitle()))
            addQuest(quest);
    if (uint32 const id = names->quests.Find(argument))
        addQuest(sObjectMgr->GetQuestTemplate(id));
    Knowledge::WhatItems(KnowledgeOf(bot), things, quests, items);
}

// LC18b: what a land is like. The lands of the planner index by area name; the towns it lists are its hubs' areas.
void ReadZone(Player* bot, std::string const& argument, std::vector<BotStateItem>& items)
{
    std::shared_ptr<Planner::PlannerIndexes const> const index = Planner::Indexes();
    if (!index)
        return Knowledge::LookupPending(items);
    std::string const key = NameKey(argument);
    std::vector<Knowledge::ZoneFact> zones;
    for (Planner::ZoneRecord const& record : index->zones)
    {
        std::string const name = AreaName(record.zoneId);
        if (!Knowledge::NameFits(key, name))
            continue;
        Knowledge::ZoneFact zone;
        zone.name = name;
        zone.side = Knowledge::SideOf(record.side);
        zone.low = record.low;
        zone.high = record.high;
        zone.fact.zoneId = record.zoneId;
        zone.fact.side = zone.side;
        zone.fact.lowLevel = record.low;
        zone.fact.at.mapId = record.mapId;
        bool first = true;
        for (Planner::Hub const& hub : index->hubs)
        {
            if (hub.zoneId != record.zoneId)
                continue;
            if (first)
            {
                zone.fact = Knowledge::PlaceOfHub(*index, hub);
                zone.fact.noSide = false;  // a land is judged by its level range, not by a town's side
            }
            first = false;
            if (std::string town = AreaName(hub.areaId); !town.empty())
                zone.towns.push_back({std::move(town), Knowledge::PlaceOfHub(*index, hub)});
        }
        zones.push_back(std::move(zone));
    }
    std::stable_sort(zones.begin(), zones.end(), [&key](Knowledge::ZoneFact const& a, Knowledge::ZoneFact const& b)
                     { return (NameKey(a.name) == key) > (NameKey(b.name) == key); });
    Knowledge::ZoneItems(KnowledgeOf(bot), zones, items);
}

// LC18c: what the bot can ride: its riding skill and the mount spells of its spellbook (a mount is a spell with the
// mounted aura; read at the request, never per tick)
void ReadMounts(Player* bot, std::vector<BotStateItem>& items)
{
    std::vector<std::string> mounts;
    for (auto const& [spellId, known] : bot->GetSpellMap())
    {
        if (!known || known->State == PLAYERSPELL_REMOVED || !known->Active)
            continue;
        SpellInfo const* spell = sSpellMgr->GetSpellInfo(spellId);
        if (spell && !spell->IsPassive() && spell->HasAura(SPELL_AURA_MOUNTED) && spell->SpellName[0])
            mounts.push_back(spell->SpellName[0]);
    }
    Own::MountItems(bot->GetPureSkillValue(SKILL_RIDING), std::move(mounts), items);
}

// LC18c, LC18f: what the bot can make of a craft or a thing: the crafts it has and the recipes it knows (one reader
// with the facts', BridgeBotFacts.cpp)
void ReadRecipes(Player* bot, std::string const& argument, std::vector<BotStateItem>& items)
{
    std::vector<Own::CraftFact> crafts;
    for (FactsRules::Craft const& craft : FactsRules::CRAFTS)
        crafts.push_back(
            {std::string(craft.Name), bot->HasSkill(craft.Skill)
                                          ? std::string(FactsRules::RankWord(bot->GetPureMaxSkillValue(craft.Skill)))
                                          : std::string()});
    std::vector<BotRecipe> recipes;
    ReadBotRecipes(bot, recipes);
    Own::RecipeItems(NameKey(argument), crafts, std::move(recipes), items);
}

static_assert(TopicTable[static_cast<std::size_t>(BotStateTopic::Mounts)].Limit == Own::MOUNTS_SHOWN &&
                  TopicTable[static_cast<std::size_t>(BotStateTopic::Recipes)].Limit == Own::RECIPES_SHOWN,
              "the rules cut at the topic rows' limits");

// WR18: the professions the bot has (its skill lines) and what its kept path (BotGoals::path, which `needs` reads on
// this thread too) works towards and lacks, worded by BridgeProfessionsTopic.h
void ReadProfessions(Player* bot, PlayerbotAI* ai, std::vector<BotStateItem>& items)
{
    Topics::ProfessionsInput in;
    in.governed = BotKind::KeepsPossessions(bot);
    if (in.governed)
    {
        SkillPath::Path const* const path = Planner::KeptPath(ai);
        SkillPath::Stretch const* const chosen =
            path && path->chosen >= 0 && static_cast<std::size_t>(path->chosen) < path->weighed.size()
                ? &path->weighed[path->chosen]
                : nullptr;
        bool making = false;
        bool rankStep = false;
        if (path)
        {
            for (SkillPath::Craft const& craft : path->queue)
                making = making || craft.forSkill;
            for (SkillPath::Purchase const& need : path->needs)
                rankStep = rankStep || need.kind == SkillPath::StepKind::Rank;
        }
        for (FactsRules::Craft const& craft : FactsRules::CRAFTS)
        {
            if (!bot->HasSkill(craft.Skill))
                continue;

            Topics::ProfessionLine line;
            line.name = std::string(craft.Name);
            line.rank = std::string(FactsRules::RankWord(bot->GetPureMaxSkillValue(craft.Skill)));
            if (chosen && chosen->skill == craft.Skill)
            {
                line.making = making;
                switch (chosen->milestone)
                {
                    case SkillPath::Milestone::Recipe:
                    case SkillPath::Milestone::HeldRecipe:
                        line.goal = rankStep ? Topics::ProfessionGoal::Rank : Topics::ProfessionGoal::Recipe;
                        break;
                    case SkillPath::Milestone::Node:
                        line.goal = Topics::ProfessionGoal::Node;
                        break;
                    case SkillPath::Milestone::Skinnable:
                        line.goal = Topics::ProfessionGoal::Skinnable;
                        break;
                }
            }
            if (path && path->quest.id && path->quest.skill == craft.Skill)
                if (Quest const* const quest = sObjectMgr->GetQuestTemplate(path->quest.id))
                    line.quest = quest->GetTitle();
            in.lines.push_back(std::move(line));
        }
        if (chosen)
        {
            auto const lack = [&in](Topics::ProfessionLack kind)
            {
                if (std::find(in.lacks.begin(), in.lacks.end(), kind) == in.lacks.end())
                    in.lacks.push_back(kind);
            };
            for (SkillPath::Purchase const& need : path->needs)
            {
                if (need.kind == SkillPath::StepKind::Learn)
                    lack(Topics::ProfessionLack::Recipe);
                else if (need.kind == SkillPath::StepKind::Rank)
                    lack(Topics::ProfessionLack::Rank);
                else if (need.kind == SkillPath::StepKind::Tool)
                    lack(Topics::ProfessionLack::Tool);
            }
            if (!path->wants.empty())
                lack(Topics::ProfessionLack::Materials);
        }
    }
    Topics::ProfessionsItems(in, items);
}

static_assert(TopicTable[static_cast<std::size_t>(BotStateTopic::Professions)].Limit == Topics::PROFESSIONS_SHOWN,
              "the rules cut at the topic row's limit");

// Groups-2 GR20: the bot's group as the group topic and the open keys tell it (BridgeGroupTopic.h): its members in
// group order, the purpose it serves (GroupPurposeMgr's view), a company's aim (its book entry: the readers run on the
// world thread) and the bot's own wish (CompanyWishes::Board). The member scan is the group's own list
Topics::GroupInput GroupInputOf(Player* bot)
{
    namespace L = BridgeTexts::Lookups;
    Topics::GroupInput in;
    Group* group = bot->GetGroup();
    // An invitation join_group can take. A bot inviting from no group holds one of its own making: not told
    if (Group const* invite = bot->GetGroupInvite(); invite && invite->GetLeaderGUID() != bot->GetGUID())
        if (Player const* leader = ObjectAccessor::FindPlayer(invite->GetLeaderGUID()))
            in.invitedTo = leader->GetName();
    if (group)
    {
        in.grouped = true;
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* member = ref->GetSource();
            if (!member)
                continue;
            Topics::GroupMember seat;
            seat.name = member->GetName();
            seat.cls = member->getClass();
            seat.level = member->GetLevel();
            seat.role = PlayerbotAI::IsTank(member)   ? L::GROUP_ROLE_TANK
                        : PlayerbotAI::IsHeal(member) ? L::GROUP_ROLE_HEALER
                                                      : L::GROUP_ROLE_DAMAGE;
            seat.leader = group->IsLeader(member->GetGUID());
            seat.person = !GET_PLAYERBOT_AI(member);
            seat.self = member == bot;
            in.members.push_back(std::move(seat));
        }
    }
    if (std::optional<GroupPurposeMgr::ViewEntry> const purpose = GroupPurposeMgr::Instance().PurposeOf(bot))
    {
        in.purpose = std::string(GroupPurposeRules::KindWord(purpose->kind));
        // Groups-3 GC13: a dungeon party with a person tells which one, who goes first and what it waits for
        std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue =
            purpose->withPerson ? DungeonCatalog::Current() : nullptr;
        if (DungeonCatalog::Entry const* entry = catalogue ? catalogue->Find(purpose->target) : nullptr)
        {
            in.dungeon = entry->name;
            in.outside = bot->GetMapId() != entry->mapId;
            if (purpose->run.first == bot->GetGUID().GetCounter())
                in.goesFirst = Topics::GOES_FIRST_SELF;
            else if (Player const* first =
                         ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(purpose->run.first)))
                in.goesFirst = first->GetName();
            in.waitsFor = DungeonCompanyRules::WaitWord(purpose->run.waits);
        }
    }
    GroupPurposeRules::Purpose const* company =
        group ? GroupPurposeMgr::Instance().ByGroup(group->GetGUID().GetCounter()) : nullptr;
    if (company && company->kind == GroupPurposeRules::Kind::Company)
    {
        if (company->origin == GroupPurposeRules::Kind::Questing)
            in.aim = BridgeTexts::Acts::GROUP_AIM_QUESTING;
        else if (Quest const* quest = company->origin == GroupPurposeRules::Kind::EliteQuest
                                          ? sObjectMgr->GetQuestTemplate(company->target)
                                          : nullptr)
        {
            in.aim = quest->GetTitle();
            in.aimQuest = company->target;
        }
    }
    if (std::optional<CompanyWishes::Board::Told> const told =
            CompanyWishes::Board::Instance().TellOf(bot->GetGUID().GetRawValue());
        told && told->wish.kind != CompanyRules::WishKind::None && told->wish.state != CompanyRules::WishState::None)
    {
        in.wishKind = CompanyRules::WishKindWord(told->wish.kind);
        in.wishReason = told->reason;
        in.wishState = CompanyRules::WishStateWord(told->wish.state);
        in.suggestion = CompanyRules::ClassOf(told->wish.kind) == CompanyRules::WishClass::GroupChoice;
    }
    return in;
}

static_assert(TopicTable[static_cast<std::size_t>(BotStateTopic::Group)].Limit == Topics::GROUP_SHOWN,
              "the group topic's row limit is its formatter's");

// Guilds WGU6c: the bot's guild as the guild topic tells it (BridgeGuildTopic.h). Aim, rank word, time in it and the
// meeting are told of a guild of the book only (Guilds::View has no row of a person's guild). The member scan for
// friends goes over the bot's friends, not the guild's members
Topics::GuildInput GuildInputOf(Player* bot)
{
    Topics::GuildInput in;
    Guild const* guild = sGuildMgr->GetGuildById(bot->GetGuildId());
    if (!guild)
        return in;

    uint32 const self = bot->GetGUID().GetCounter();
    in.name = guild->GetName();
    in.horde = bot->GetTeamId() == TEAM_HORDE;
    in.members = guild->GetMemberCount();
    in.leads = guild->GetLeaderGUID() == bot->GetGUID();
    sCharacterCache->GetCharacterNameByGuid(guild->GetLeaderGUID(), in.leader);
    std::shared_ptr<FriendRules::FriendView const> const friends = Friends::View();
    for (auto const& [mate, score] : friends->Of(self))
    {
        std::string name;
        if (score >= sPlayerbotAIConfig.Friends.FriendScore && guild->GetUnorderedMembers().contains(mate) &&
            sCharacterCache->GetCharacterNameByGuid(ObjectGuid::Create<HighGuid::Player>(mate), name))
            in.friends.push_back(std::move(name));
    }

    // Guilds WGU6g: what persons ordered from the bot
    std::shared_ptr<GuildOrderRules::BotOrders const> const orders = Guilds::OrdersOf(self);
    for (GuildOrderRules::Order const& order : orders->toMake)
    {
        using Stage = Topics::GuildOrderLine::Stage;
        ItemTemplate const* item = order.byPerson ? sObjectMgr->GetItemTemplate(order.item) : nullptr;
        Topics::GuildOrderLine line;
        if (!item ||
            !sCharacterCache->GetCharacterNameByGuid(ObjectGuid::Create<HighGuid::Player>(order.asker), line.asker))
            continue;
        line.item = item->Name1;
        line.units = order.units;
        if (order.state == GuildOrderRules::State::Asked)
            line.stage = order.kind == GuildOrderRules::Kind::Gather ? Stage::Gathering : Stage::Materials;
        else
            line.stage = order.state == GuildOrderRules::State::Sent ? Stage::Making : Stage::Owing;
        in.orders.push_back(std::move(line));
    }

    std::shared_ptr<Guilds::GuildView const> const view = Guilds::View();
    auto const booked = view->find(guild->GetId());
    if (booked == view->end())
        return in;

    in.aim = std::string(GuildRules::AimWord(booked->second.aim));
    auto const member = guild->GetUnorderedMembers().find(self);
    if (member != guild->GetUnorderedMembers().end() && member->second.GetRankId() < GuildRules::RANK_WORDS.size())
        in.rank = std::string(GuildRules::RANK_WORDS[member->second.GetRankId()]);
    uint32 const now = static_cast<uint32>(GameTime::GetGameTime().count());
    if (std::optional<uint32> const joined = GuildBook::Instance().JoinedAt(guild->GetId(), self))
        in.inFor = now > *joined ? now - *joined : 0;
    if (std::optional<Guilds::GuildMeeting> const meeting = Guilds::StandingMeeting(guild->GetId(), now))
    {
        in.meeting = std::string(GuildRules::MeetingKindWord(meeting->kind));
        in.place = PlayerbotAI::GetLocalizedAreaName(sAreaTableStore.LookupEntry(meeting->area));
        in.meetingIn = meeting->time.start > now ? meeting->time.start - now : 0;
    }
    return in;
}

static_assert(TopicTable[static_cast<std::size_t>(BotStateTopic::Guild)].Limit == Topics::GUILD_SHOWN,
              "the guild topic's row limit is its formatter's");

// WA9: what the bot has listed, looks for and has bid on, worded by BridgeAuctionTopic.h. The listings are a scan of
// the distinct houses' auctions by owner (AuctionIndex::Houses: one under the two-side switch, WAL1): O(all auctions)
// per ask, on demand only (the console or a wire ask, never a tick), and complete after a restart (the core's auctions
// persist; AuctionMemory forgets). The wants are the buy list priced as UpkeepNeeds' market lines are (a typical price
// known anywhere under the ceiling, WA.4), never a house's current offer
void ReadAuction(Player* bot, PlayerbotAI* ai, std::vector<BotStateItem>& items)
{
    Topics::AuctionInput in;
    in.governed = BotKind::KeepsPossessions(bot);
    if (in.governed)
    {
        auto const nameOf = [](uint32 entry)
        {
            ItemTemplate const* itemTemplate = sObjectMgr->GetItemTemplate(entry);
            return itemTemplate ? itemTemplate->Name1 : std::string();
        };
        for (AuctionHouseObject* const houseObject : AuctionIndex::Houses())
        {
            for (auto const& [id, auction] : houseObject->GetAuctions())
            {
                if (!auction || auction->owner != bot->GetGUID())
                    continue;
                Topics::AuctionListing listing;
                listing.name = nameOf(auction->item_template);
                listing.count = auction->itemCount;
                listing.buyout = auction->buyout != 0;
                listing.copper = listing.buyout ? auction->buyout : auction->startbid;
                listing.money = UpkeepNeeds::Money(listing.copper);
                in.listings.push_back(std::move(listing));
            }
        }
        std::shared_ptr<AuctionIndex::Snapshot const> const index = AuctionIndex::Current();
        for (AuctionRules::BuyLine const& line : Planner::BuyListOf(ai))
        {
            AuctionIndex::ItemEntry const* const entry = index ? index->Find(line.item) : nullptr;
            if (!entry || !AuctionRules::TypicalCopper(line, entry->typical.unitPrice))
                continue;
            Topics::AuctionWant want;
            want.name = nameOf(line.item);
            want.units = line.units;
            want.ceiling = AuctionRules::CeilingOf(line);
            want.money = UpkeepNeeds::Money(want.ceiling);
            in.wants.push_back(std::move(want));
        }
        if (index)
            in.openBids = AuctionRules::OpenBids(*index, bot->GetGUID().GetRawValue());
        in.bidsMax = sPlayerbotAIConfig.Auction.OpenBidsMax;
    }
    Topics::AuctionItems(in, items);
}

static_assert(TopicTable[static_cast<std::size_t>(BotStateTopic::Auction)].Limit == Topics::AUCTION_SHOWN,
              "the rules cut at the topic row's limit");

// WI10b: the bot's usable items, cooldowns, last uses and what it lacks for its role (ItemUse::ListUsable, the last-use
// ring in BotItems, ItemUse::BuildDemand), worded by BridgeItemsTopic.h. Per request, on the world thread
void ReadItems(Player* bot, PlayerbotAI* ai, std::vector<BotStateItem>& items)
{
    auto const nameOf = [](uint32 entry)
    {
        ItemTemplate const* itemTemplate = sObjectMgr->GetItemTemplate(entry);
        return itemTemplate ? itemTemplate->Name1 : std::string();
    };
    Topics::ItemsInput in;
    in.governed = BotKind::KeepsPossessions(bot);
    std::vector<ItemUse::UsableItem> const usable = ItemUse::ListUsable(bot);
    for (ItemUse::UsableItem const& item : usable)
    {
        std::string const name = nameOf(item.entry);
        in.carried.push_back({std::string(ItemUse::KindWord(static_cast<ItemUse::Kind>(item.kind))), name, item.count});
        if (item.cooldownMs)
            in.cooling.push_back({name, (item.cooldownMs + 999) / 1000});
    }
    std::stable_sort(in.cooling.begin(), in.cooling.end(),
                     [](Topics::ItemsCooling const& a, Topics::ItemsCooling const& b)
                     { return a.seconds > b.seconds; });
    if (ItemUse::BotItems const* kept = ai ? ai->botItems.get() : nullptr)
    {
        uint32 const now = getMSTime();
        for (std::size_t back = 1; back <= kept->lastCount; ++back)
        {
            ItemUse::LastUse const& use =
                kept->lastUses[(kept->lastHead + ItemUse::LAST_USES - back) % ItemUse::LAST_USES];
            in.used.push_back({nameOf(use.entry), use.result, getMSTimeDiff(use.atMs, now) / 1000});
        }
    }
    if (in.governed && ai)
    {
        ItemUse::DemandBuilt const built = ItemUse::BuildDemand(ai, bot);
        for (ItemUse::DemandLine const& line : built.answer.lines)
            if (line.wantedStock > line.held)
                in.lacks.push_back({std::string(ItemUse::DemandSlotWord(line.slot)), line.wantedStock - line.held});
    }
    Topics::ItemsItems(in, items);
}

// What a topic's reader gets
struct TopicSource
{
    Player* Bot;
    PlayerbotAI* Ai;
    std::string const& Argument;
};

using Items = std::vector<BotStateItem>;

struct TopicReader
{
    BotStateTopic Topic;
    void (*Read)(TopicSource const& source, Items& items);
};

// Each topic row's reader (BridgeAbilities.h TopicTable), in the rows' order
constexpr TopicReader Readers[] = {
    {BotStateTopic::Inventory, [](TopicSource const& in, Items& items) { ReadInventory(in.Bot, items); }},
    {BotStateTopic::Quests, [](TopicSource const& in, Items& items) { ReadQuests(in.Bot, items); }},
    {BotStateTopic::Cooldowns, [](TopicSource const& in, Items& items) { ReadCooldowns(in.Bot, items); }},
    {BotStateTopic::Strategies, [](TopicSource const& in, Items& items) { ReadStrategies(in.Ai, items); }},
    {BotStateTopic::Spells, [](TopicSource const& in, Items& items) { ReadSpells(in.Bot, items); }},
    {BotStateTopic::Plan,
     [](TopicSource const& in, Items& items) { Topics::PlanItems(PlanInputOf(in.Bot, in.Ai), items); }},
    {BotStateTopic::Options,
     [](TopicSource const& in, Items& items) { Topics::OptionsItems(PlanInputOf(in.Bot, in.Ai), items); }},
    {BotStateTopic::Route, [](TopicSource const& in, Items& items) { ReadRoute(in.Bot, in.Ai, in.Argument, items); }},
    {BotStateTopic::QuestPlan,
     [](TopicSource const& in, Items& items) { Topics::QuestPlanItems(PlanInputOf(in.Bot, in.Ai), items); }},
    {BotStateTopic::Bags, [](TopicSource const& in, Items& items) { ReadBags(in.Bot, in.Ai, items); }},
    {BotStateTopic::Places, [](TopicSource const& in, Items& items) { ReadPlaces(in.Bot, items); }},
    {BotStateTopic::History, [](TopicSource const& in, Items& items)
     { ReadRecord(in.Bot, &RecordWords::History, &RecordWords::HistoryWord, items); }},
    {BotStateTopic::Lately,
     [](TopicSource const& in, Items& items) { ReadRecord(in.Bot, &LatelyEntries, &RecordWords::DeedWord, items); }},
    {BotStateTopic::Known,
     [](TopicSource const& in, Items& items) { ReadRecord(in.Bot, &KnownEntries, &RecordWords::KnownWord, items); }},
    {BotStateTopic::Needs, [](TopicSource const& in, Items& items) { ReadNeeds(in.Bot, in.Ai, items); }},
    {BotStateTopic::Items, [](TopicSource const& in, Items& items) { ReadItems(in.Bot, in.Ai, items); }},
    {BotStateTopic::Where, [](TopicSource const& in, Items& items) { ReadWhere(in.Bot, in.Argument, items); }},
    {BotStateTopic::Who, [](TopicSource const& in, Items& items) { ReadWho(in.Bot, in.Ai, in.Argument, items); }},
    {BotStateTopic::What, [](TopicSource const& in, Items& items) { ReadWhat(in.Bot, in.Argument, items); }},
    {BotStateTopic::Zone, [](TopicSource const& in, Items& items) { ReadZone(in.Bot, in.Argument, items); }},
    {BotStateTopic::Mounts, [](TopicSource const& in, Items& items) { ReadMounts(in.Bot, items); }},
    {BotStateTopic::Recipes, [](TopicSource const& in, Items& items) { ReadRecipes(in.Bot, in.Argument, items); }},
    {BotStateTopic::Professions, [](TopicSource const& in, Items& items) { ReadProfessions(in.Bot, in.Ai, items); }},
    {BotStateTopic::Auction, [](TopicSource const& in, Items& items) { ReadAuction(in.Bot, in.Ai, items); }},
    {BotStateTopic::Group,
     [](TopicSource const& in, Items& items) { Topics::GroupItems(GroupInputOf(in.Bot), items); }},
    {BotStateTopic::Guild,
     [](TopicSource const& in, Items& items) { Topics::GuildItems(GuildInputOf(in.Bot), items); }}};

constexpr bool ReadersInOrder()
{
    for (std::size_t index = 0; index < std::size(Readers); ++index)
        if (Readers[index].Topic != TopicTable[index].Topic)
            return false;

    return std::size(Readers) == std::size(TopicTable);
}
static_assert(ReadersInOrder(), "one reader per topic row, in the rows' order");

// The service of a friendly NPC, the first of its flags in this order; nullptr for none.
char const* ServiceWord(Creature const* creature)
{
    static constexpr std::pair<NPCFlags, char const*> Services[] = {
        {UNIT_NPC_FLAG_INNKEEPER, BridgeTexts::Around::INNKEEPER},
        {UNIT_NPC_FLAG_FLIGHTMASTER, BridgeTexts::Around::FLIGHTMASTER},
        {UNIT_NPC_FLAG_BANKER, BridgeTexts::Around::BANKER},
        {UNIT_NPC_FLAG_AUCTIONEER, BridgeTexts::Around::AUCTIONEER},
        {UNIT_NPC_FLAG_TRAINER, BridgeTexts::Around::TRAINER},
        {UNIT_NPC_FLAG_REPAIR, BridgeTexts::Around::REPAIR},
        {UNIT_NPC_FLAG_VENDOR_MASK, BridgeTexts::Around::VENDOR}};
    for (auto const& [flag, word] : Services)
        if (creature->HasNpcFlag(flag))
            return word;

    return nullptr;
}

// A quest giver's task for the bot (its "can accept / turn in quest npc" values; a game object's qualifier is the
// negative entry): reward before quest; nullptr for none.
char const* TaskWord(AiObjectContext* context, int32 giver)
{
    if (context->GetValue<bool>("can turn in quest npc", giver)->Get())
        return BridgeTexts::Around::TASK_REWARD;
    if (context->GetValue<bool>("can accept quest npc", giver)->Get())
        return BridgeTexts::Around::TASK_QUEST;

    return nullptr;
}

// A perceived unit as a candidate: alive, visible and selectable; a hostile one with its danger, a person, a quest
// giver with a task, a friendly NPC with a service. False for anything else (a plain NPC, a pet, a trigger).
bool UnitCandidate(Player* bot, PlayerbotAI* ai, Unit* unit, float distance, std::vector<AroundCandidate>& out)
{
    if (!unit || unit == bot || !unit->IsAlive() || !Perceives(bot, unit) ||
        unit->HasUnitFlag(UNIT_FLAG_NOT_SELECTABLE))
        return false;
    Creature* creature = unit->ToCreature();
    if (creature && creature->IsTrigger())
        return false;

    std::string const name = unit->GetName();
    if (unit->IsHostileTo(bot) || unit == bot->GetVictim())
    {
        uint32 const rank = creature ? creature->GetCreatureTemplate()->rank : 0;
        std::string const type = creature ? TypeWord(creature->GetCreatureTemplate()->type) : "";
        out.push_back({name, AroundKind::Hostile,
                       HostileDetail(bot->GetLevel(), unit->GetLevel(), Acore::XP::GetGrayLevel(bot->GetLevel()), rank),
                       distance, type});
        return true;
    }
    if (Player* player = unit->ToPlayer())
    {
        PlayerbotAI* other = GET_PLAYERBOT_AI(player);
        char const* const detail = bot->GetGroup() && bot->GetGroup()->IsMember(player->GetGUID())
                                       ? BridgeTexts::Around::PERSON_GROUP
                                   : other && other->IsBotAI() ? BridgeTexts::Around::PERSON_BOT
                                                               : BridgeTexts::Around::PERSON_PLAYER;
        out.push_back({name, AroundKind::Person, detail, distance});
        return true;
    }
    if (!creature)
        return false;

    if (creature->HasNpcFlag(UNIT_NPC_FLAG_QUESTGIVER))
        if (char const* task = TaskWord(ai->GetAiObjectContext(), static_cast<int32>(creature->GetEntry())))
        {
            out.push_back({name, AroundKind::Task, task, distance});
            return true;
        }
    if (char const* service = ServiceWord(creature))
    {
        out.push_back({name, AroundKind::Service, service, distance});
        return true;
    }
    return false;
}

// SpellFocusObject.dbc ids
constexpr uint32 SpellFocusAnvil = 1;
constexpr uint32 SpellFocusForge = 3;
constexpr uint32 SpellFocusFire = 4;

// A useful object: a mailbox, an anvil, a forge or a fire (named by its word when it has no name, as most campfires),
// or a quest-giving object with a task.
void ObjectCandidate(Player* bot, PlayerbotAI* ai, GameObject* object, std::vector<AroundCandidate>& out)
{
    if (!object || !object->IsInWorld() || !object->isSpawned() || !bot->IsInMap(object) || !bot->InSamePhase(object))
        return;
    GameObjectTemplate const* info = object->GetGOInfo();
    char const* detail = nullptr;
    AroundKind kind = AroundKind::Object;
    if (info->type == GAMEOBJECT_TYPE_MAILBOX)
        detail = BridgeTexts::Around::OBJECT_MAILBOX;
    else if (info->type == GAMEOBJECT_TYPE_SPELL_FOCUS)
        detail = info->spellFocus.focusId == SpellFocusAnvil   ? BridgeTexts::Around::OBJECT_ANVIL
                 : info->spellFocus.focusId == SpellFocusForge ? BridgeTexts::Around::OBJECT_FORGE
                 : info->spellFocus.focusId == SpellFocusFire  ? BridgeTexts::Around::OBJECT_FIRE
                                                               : nullptr;
    else if (info->type == GAMEOBJECT_TYPE_QUESTGIVER)
    {
        kind = AroundKind::Task;
        detail = TaskWord(ai->GetAiObjectContext(), -static_cast<int32>(object->GetEntry()));
    }
    if (detail)
        out.push_back({object->GetName().empty() ? std::string(detail) : object->GetName(), kind, detail,
                       bot->GetExactDist(object)});
}

// P §3.3 "around you" from the bot's own values. Cost: five grid visits per state (the four unit lists recalculate on
// every read, the object list when a second old) and the quest values of each quest giver; a state is read at
// request rate (a chat turn, a wake) on the world thread with the maps idle, never from a trigger or per tick.
std::vector<AroundEntry> ReadAround(Player* bot, PlayerbotAI* ai)
{
    AiObjectContext* context = ai->GetAiObjectContext();
    std::vector<AroundCandidate> candidates;
    std::vector<ObjectGuid> seen;
    // The unit fought, then the selection, at distance 0: they lead their name; a unit in two lists counts once.
    for (Unit* own : {bot->GetVictim(), ObjectAccessor::GetUnit(*bot, bot->GetTarget())})
        if (own && std::find(seen.begin(), seen.end(), own->GetGUID()) == seen.end() &&
            UnitCandidate(bot, ai, own, 0.0f, candidates))
            seen.push_back(own->GetGUID());

    for (char const* list : {"possible targets", "nearest hostile npcs", "nearest npcs", "nearest friendly players"})
        for (ObjectGuid const& guid : context->GetValue<GuidVector>(list)->Get())
        {
            if (std::find(seen.begin(), seen.end(), guid) != seen.end())
                continue;
            seen.push_back(guid);
            if (Unit* unit = ObjectAccessor::GetUnit(*bot, guid))
                UnitCandidate(bot, ai, unit, bot->GetExactDist(unit), candidates);
        }

    for (ObjectGuid const& guid : context->GetValue<GuidVector>("nearest game objects")->Get())
        ObjectCandidate(bot, ai, ObjectAccessor::GetGameObject(*bot, guid), candidates);

    return SelectAround(std::move(candidates), bot->GetName());
}
}  // namespace

uint64_t FollowedBy(Player* bot)
{
    PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
    Player* master = ai ? ai->GetMaster() : nullptr;
    Group* group = bot->GetGroup();
    uint64 asked = 0;
    if (group)
    {
        uint32 const groupId = group->GetGUID().GetCounter();
        GroupPurposeRules::Purpose const* company = GroupPurposeMgr::Instance().ByGroupNow(groupId);
        if (company && company->kind == GroupPurposeRules::Kind::Company &&
            QuestGroupBoard::Instance().HasFollowReach(groupId))
            asked = ObjectGuid::Create<HighGuid::Player>(company->asker).GetRawValue();
    }
    return CompanyRules::Followed(GroupPurposeMgr::WhoIs(bot), master ? master->GetGUID().GetRawValue() : 0,
                                  group ? group->GetLeaderGUID().GetRawValue() : 0, asked);
}

bool ReadBotState(ObjectGuid const& botGuid, ObjectGuid const& partnerGuid, BotStateFacts& facts)
{
    facts = {};
    // Map threads change these values; only the world thread reads them while the maps are idle.
    if (std::this_thread::get_id() != PlayerbotThreadCheck::worldThread.load(std::memory_order_relaxed))
        return false;
    Player* bot = ObjectAccessor::FindConnectedPlayer(botGuid);
    PlayerbotAI* ai = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
    if (!bot || !bot->IsInWorld() || !ai || !ai->IsBotAI())
        return false;

    facts.healthPct = bot->GetHealthPct();
    Powers const power = bot->getPowerType();
    facts.powerType = static_cast<uint8_t>(power);
    facts.powerCurrent = bot->GetPower(power);
    facts.powerMax = bot->GetMaxPower(power);
    facts.level = bot->GetLevel();
    facts.alive = bot->IsAlive();
    facts.ghost = bot->HasPlayerFlag(PLAYER_FLAGS_GHOST);
    facts.inCombat = bot->IsInCombat() || ai->GetState() == BOT_STATE_COMBAT;
    if (Unit* victim = bot->GetVictim())
    {
        facts.victim = true;
        facts.victimVisible = Perceives(bot, victim);
        facts.victimName = victim->GetName();
        facts.victimLevel = victim->GetLevel();
        facts.victimHealthPct = victim->GetHealthPct();
        if (Creature const* creature = victim->ToCreature())
            facts.victimType = TypeWord(creature->GetCreatureTemplate()->type);
    }

    facts.flying = bot->IsInFlight();
    facts.casting = bot->IsNonMeleeSpellCast(false, false, true);
    AiObjectContext* context = ai->GetAiObjectContext();
    facts.looting = !context->GetValue<LootObject>("loot target")->Get().IsEmpty();
    facts.resting =
        bot->IsSitState() && (bot->HasAuraType(SPELL_AURA_MOD_REGEN) || bot->HasAuraType(SPELL_AURA_MOD_POWER_REGEN));
    // The trip the bot holds and the quest its status works on; at an order's start no quest may be picked yet
    facts.travelling = ai->GetTravel().Trip() != nullptr;
    if (auto const* doing = std::get_if<NewRpgInfo::DoQuest>(&ai->rpgInfo.data))
    {
        facts.working = !facts.travelling;
        if (Quest const* quest = sObjectMgr->GetQuestTemplate(doing->questId))
            facts.questTitle = quest->GetTitle();
    }

    facts.zone = PlaceName(bot, bot->GetZoneId());
    facts.area = PlaceName(bot, bot->GetAreaId());
    facts.mapId = bot->GetMapId();
    facts.x = bot->GetPositionX();
    facts.y = bot->GetPositionY();
    facts.z = bot->GetPositionZ();
    facts.mounted = bot->IsMounted();
    facts.swimming = bot->IsInWater();

    Group* group = bot->GetGroup();
    if (group)
    {
        facts.groupSize = group->GetMembersCount();
        facts.leads = group->GetLeaderGUID() == bot->GetGUID();
    }
    if (Player* master = ai->GetMaster(); master && master != bot)
        facts.masterName = master->GetName();
    // Both strategies are on by default; a random bot that follows nobody has them and still goes by its own plan
    bool const ownPlan = !CompanyRules::TakesMaster(GroupPurposeMgr::WhoIs(bot)) && !FollowedBy(bot);
    facts.follow = !ownPlan && ai->HasStrategy("follow", BOT_STATE_NON_COMBAT);
    facts.stay = ai->HasStrategy("stay", BOT_STATE_NON_COMBAT);
    facts.guard = ai->HasStrategy("guard", BOT_STATE_NON_COMBAT);
    facts.grind = !ownPlan && ai->HasStrategy("grind", BOT_STATE_NON_COMBAT);
    facts.passive = ai->HasStrategy("passive", BOT_STATE_NON_COMBAT);
    // Groups-2 GR20: the group's open keys (purpose, aim, wish, wish_state)
    facts.open = Topics::GroupKeys(GroupInputOf(bot));
    // The defaults are FormationValue's chaos formation; nothing is stored here.
    if (UntypedValue* formation = context->GetUntypedValue("formation"))
        facts.formation = formation->Save() != "chaos";
    if (Value<std::list<ObjectGuid>>* targets = context->GetValue<std::list<ObjectGuid>>("focus heal targets"))
        facts.focusHeal = !targets->Get().empty();
    facts.freeBagSlots = PlacesOf(bot).free;
    facts.money = bot->GetMoney();

    Player* partner = ObjectAccessor::FindConnectedPlayer(partnerGuid);
    if (partner && partner != bot && partner->IsInWorld())
    {
        facts.partnerOnline = true;
        facts.partnerInGroup = group && group->IsMember(partnerGuid);
        facts.partnerVisible = Perceives(bot, partner);
        facts.partnerZone = PlaceName(partner, partner->GetZoneId());
        facts.partnerSameMap = bot->IsInMap(partner) && bot->InSamePhase(partner);
        if (facts.partnerSameMap)
        {
            facts.partnerYards = bot->GetExactDist(partner);
            facts.partnerX = partner->GetPositionX();
            facts.partnerY = partner->GetPositionY();
            facts.partnerZ = partner->GetPositionZ();
        }
    }

    facts.around = ReadAround(bot, ai);
    if (Guardian* servant = bot->GetGuardianPet(); servant && servant->IsInWorld() && servant->IsAlive())
        facts.servantName = servant->GetName();
    Unit::AuraEffectList const& mounts = bot->GetAuraEffectsByType(SPELL_AURA_MOUNTED);
    if (!mounts.empty() && mounts.front()->GetSpellInfo()->SpellName[0])
        facts.mountName = mounts.front()->GetSpellInfo()->SpellName[0];
    else if (Unit* vehicle = bot->GetVehicleBase())
        facts.mountName = vehicle->GetName();
    uint32 const self = bot->GetGUID().GetCounter();
    facts.deeds = RecordWords::Deeds(BotRecordMgr::Instance().Rows(self), self,
                                     static_cast<uint32>(GameTime::GetGameTime().count()), GameLookup());
    return true;
}

bool ReadBotStateTopic(ObjectGuid const& botGuid, BotStateTopic topic, std::vector<BotStateItem>& items)
{
    return ReadBotStateTopic(botGuid, topic, std::string(), items);
}

bool ReadBotStateTopic(ObjectGuid const& botGuid, BotStateTopic topic, std::string const& argument,
                       std::vector<BotStateItem>& items)
{
    items.clear();
    if (std::this_thread::get_id() != PlayerbotThreadCheck::worldThread.load(std::memory_order_relaxed))
        return false;
    Player* bot = ObjectAccessor::FindConnectedPlayer(botGuid);
    PlayerbotAI* ai = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
    if (!bot || !bot->IsInWorld() || !ai || !ai->IsBotAI() || !FindTopic(topic))
        return false;

    Readers[static_cast<std::size_t>(topic)].Read({bot, ai, argument}, items);
    if (items.size() > BotStateTopicMaxItems)
        items.resize(BotStateTopicMaxItems);
    return true;
}

std::optional<NamedPlace> ResolvePlace(Player* bot, std::string const& text)
{
    if (std::optional<TravelRoute::Point> const literal = TravelPlaces::ParseLiteral(text))
        return NamedPlace{
            literal->mapId, literal->x, literal->y, literal->z, BridgeTexts::Lookups::ROUTE_LITERAL_PLACE, text};

    Knowledge::MapPoint const from = PointOf(bot);
    std::vector<NameCandidate> candidates;
    for (TravelPlaces::Place const& place : TravelPlaces::All())
    {
        float const yards = place.at.mapId == from.mapId
                                ? Knowledge::Yards(from, {place.at.mapId, place.at.x, place.at.y, place.at.z})
                                : 1.0e9f;
        candidates.push_back({place.name, candidates.size(), yards});
    }
    if (NameResult const match = ResolveName(text, candidates); match.Kind != NameMatch::None)
    {
        TravelPlaces::Place const& place = TravelPlaces::All()[match.Index];
        return NamedPlace{place.at.mapId, place.at.x, place.at.y, place.at.z, place.name, place.name};
    }

    std::shared_ptr<Planner::PlannerIndexes const> const index = Planner::Indexes();
    if (!index)
        return std::nullopt;
    std::optional<Knowledge::MapPoint> tripEnd;
    if (PlayerbotAI* ai = GET_PLAYERBOT_AI(bot))
        if (HeldTrip const* held = ai->GetTravel().Trip())
            tripEnd = {held->dest.GetMapId(), held->dest.GetPositionX(), held->dest.GetPositionY(),
                       held->dest.GetPositionZ()};
    std::optional<Knowledge::TownMatch> const town = Knowledge::TownSpot(
        KnowledgeOf(bot), Knowledge::TownCandidates(*index, from, &AreaName, tripEnd), from, text, tripEnd);
    if (!town)
        return std::nullopt;
    return NamedPlace{town->at.mapId, town->at.x, town->at.y, town->at.z, town->name, town->literal};
}

std::vector<NameCandidate> CarriedItemNames(Player* bot)
{
    std::vector<NameCandidate> candidates;
    auto const add = [&candidates](Item* item)
    {
        if (item)
            candidates.push_back({item->GetTemplate()->Name1, item->GetEntry(), 0.0f});
    };
    for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
        add(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot));
    for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
        add(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot));
    for (uint8 bagSlot = INVENTORY_SLOT_BAG_START; bagSlot < INVENTORY_SLOT_BAG_END; ++bagSlot)
        if (Bag* bag = bot->GetBagByPos(bagSlot))
            for (uint32 slot = 0; slot < bag->GetBagSize(); ++slot)
                add(bag->GetItemByPos(static_cast<uint8>(slot)));
    return candidates;
}

std::vector<NameCandidate> KnownSpellNames(Player* bot)
{
    std::vector<NameCandidate> candidates;
    for (auto const& [spellId, known] : bot->GetSpellMap())
    {
        if (!known || known->State == PLAYERSPELL_REMOVED || !known->Active || !known->IsInSpec(bot->GetActiveSpec()))
            continue;
        SpellInfo const* spell = sSpellMgr->GetSpellInfo(spellId);
        if (!spell || spell->IsPassive() || spell->HasAttribute(SPELL_ATTR0_DO_NOT_DISPLAY) ||
            spell->SpellFamilyName == SPELLFAMILY_GENERIC || !spell->SpellName[0])
            continue;
        SpellInfo const* next = spell->GetNextRankSpell();
        if (next && bot->HasSpell(next->Id))
            continue;
        candidates.push_back({spell->SpellName[0], spellId, 0.0f});
    }
    return candidates;
}

bool ReadPastEvent(ObjectGuid const& botGuid, uint32_t eventId, PastEvent& event)
{
    event = PastEvent{};
    if (std::this_thread::get_id() != PlayerbotThreadCheck::worldThread.load(std::memory_order_relaxed) ||
        !botGuid.IsPlayer())
        return false;

    uint32 const self = botGuid.GetCounter();
    std::vector<RecordRules::Row> const rows = BotRecordMgr::Instance().Rows(self);
    auto const row = std::find_if(rows.begin(), rows.end(), [eventId](RecordRules::Row const& held)
                                  { return held.EventId == eventId && !held.Expires; });
    if (row == rows.end())
        return false;

    GameLookup lookup;
    uint32 const now = static_cast<uint32>(GameTime::GetGameTime().count());
    event.eventId = eventId;
    event.kind = RecordRules::Word(row->EventKind);
    event.text = RecordWords::Sentence(*row, self, lookup);
    event.daysAgo = RecordWords::Age(row->Time, now) / RecordWords::SECONDS_PER_DAY;
    // The participants are the event's bots (one event id for all of them); a real player of the row is none
    std::vector<uint32> guids{self};
    for (RecordWords::Token const& token : RecordWords::Tokens(row->Others))
        if (token.Type == 'b' && std::find(guids.begin(), guids.end(), token.Id) == guids.end())
            guids.push_back(token.Id);
    for (uint32 const guid : guids)
    {
        std::optional<RecordWords::Person> const person = lookup.Character(guid);
        if (!person)
            continue;

        ObjectGuid const whoGuid = ObjectGuid::Create<HighGuid::Player>(guid);
        PastParticipant who;
        who.guid = whoGuid.GetRawValue();
        who.name = person->Name;
        BotPersonality personality;
        if (ReadBotPersonality(whoGuid, personality))
            who.traits = std::move(personality.words);
        std::vector<PastRules::Colour> const colours = BotPastMgr::Instance().Colours(guid);
        if (PastRules::Colour const* colour = PastRules::ColourOf(colours, eventId))
            who.colour = colour->Text;
        event.participants.push_back(std::move(who));
    }
    return true;
}
}  // namespace PlayerbotBridge
