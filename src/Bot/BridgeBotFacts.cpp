/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BridgeBotFacts.h"

#include <algorithm>
#include <thread>

#include "AiFactory.h"
#include "BotCircleMgr.h"
#include "BotPastMgr.h"
#include "BotRecordMgr.h"
#include "BridgeBotFactsRules.h"
#include "CharacterCache.h"
#include "ChatHelper.h"
#include "DBCStores.h"
#include "GameTime.h"
#include "Guild.h"
#include "GuildMgr.h"
#include "ObjectAccessor.h"
#include "ObjectGuid.h"
#include "ObjectMgr.h"
#include "PerfMonitor.h"
#include "Pet.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "ReputationMgr.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "WorldThread.h"

namespace PlayerbotBridge
{
namespace
{
constexpr std::size_t MAX_CIRCLE_OTHERS = 2;  // The wire's bound

void AddServant(std::vector<std::string>& servants, std::string const& name)
{
    if (!name.empty() && std::find(servants.begin(), servants.end(), name) == servants.end())
        servants.push_back(name);
}

// LC20f: the bot's circle and the others in it, from the character cache (offline bots too); one without an entry is
// left out. `statements` is the copy `before` is built from.
void ReadCircle(uint32 guid, std::vector<PastRules::Statement> const& statements, std::optional<BotCircle>& circle)
{
    std::optional<BotCircleMgr::Row> const row = BotCircleMgr::Instance().Find(guid);
    if (!row)
        return;

    BotCircle read;
    read.id = row->CircleId;
    read.kind = CircleRules::KindWord(row->Of);
    read.shared = PastRules::SharedCount(statements, row->CircleId);
    for (uint32 const member : BotCircleMgr::Instance().Members(row->CircleId))
    {
        if (member == guid || read.members.size() == MAX_CIRCLE_OTHERS)
            continue;

        ObjectGuid const memberGuid = ObjectGuid::Create<HighGuid::Player>(member);
        CharacterCacheEntry const* character = sCharacterCache->GetCharacterCacheByGuid(memberGuid);
        if (!character)
            continue;

        read.members.push_back({memberGuid.GetRawValue(), character->Name, ChatHelper::FormatRace(character->Race),
                                std::string(FactsRules::ClassWord(character->Class)),
                                character->Sex == GENDER_FEMALE ? "female" : "male"});
    }
    circle = std::move(read);
}

void ReadServants(Player* bot, std::vector<std::string>& servants)
{
    // Out now: the pet and the guardian beside it
    if (Pet* pet = bot->GetPet())
        AddServant(servants, pet->GetName());
    if (Guardian* guardian = bot->GetGuardianPet())
        AddServant(servants, guardian->GetName());

    // A hunter's beasts: the one it calls and the stabled ones
    if (PetStable const* stable = bot->GetPetStable())
    {
        if (stable->CurrentPet)
            AddServant(servants, stable->CurrentPet->Name);
        for (Optional<PetStable::PetInfo> const& stabled : stable->StabledPets)
            if (stabled)
                AddServant(servants, stabled->Name);
        for (PetStable::PetInfo const& unslotted : stable->UnslottedPets)
            AddServant(servants, unslotted.Name);
    }

    // The rest are called by a spell the bot knows: a warlock's demons, a mage's elemental, a death knight's ghoul
    for (FactsRules::Servant const& servant : FactsRules::SERVANTS)
        if (servant.Class == bot->getClass() && bot->HasSpell(servant.Spell))
            AddServant(servants, std::string(servant.Name));
}

void ReadStanding(Player* bot, std::vector<std::pair<std::string, std::string>>& standing)
{
    ReputationMgr const& reputation = bot->GetReputationMgr();
    struct Marked
    {
        int distance;
        std::string name;
        std::string word;
    };
    std::vector<Marked> marked;
    for (auto const& [id, state] : reputation.GetStateList())
    {
        if (!(state.Flags & FACTION_FLAG_VISIBLE))
            continue;

        FactionEntry const* entry = sFactionStore.LookupEntry(state.ID);
        if (!entry)
            continue;

        std::size_t const rank = static_cast<std::size_t>(reputation.GetRank(entry));
        if (rank == FactsRules::NEUTRAL_STANDING || rank >= FactsRules::STANDINGS)
            continue;

        int const distance = rank > FactsRules::NEUTRAL_STANDING
                                 ? static_cast<int>(rank - FactsRules::NEUTRAL_STANDING)
                                 : static_cast<int>(FactsRules::NEUTRAL_STANDING - rank);
        marked.push_back({distance, entry->name[0], std::string(FactsRules::StandingWord(rank))});
    }

    std::sort(marked.begin(), marked.end(), [](Marked const& a, Marked const& b)
              { return a.distance != b.distance ? a.distance > b.distance : a.name < b.name; });
    for (Marked const& m : marked)
    {
        if (standing.size() >= FactsRules::MAX_STANDINGS)
            break;
        standing.emplace_back(m.name, m.word);
    }
}

std::string DbcText(char const* text) { return text ? text : ""; }

std::string MapName(MapEntry const* map) { return map ? DbcText(map->name[0]) : std::string(); }

// LC41: the land a dungeon's door lies in: the continent its entrance map is, and for a door on Outland's map the one
// its zone counts to. The DBC zone rectangles place the door (no terrain is loaded).
MapEntry const* DoorLand(MapEntry const& dungeon)
{
    if (dungeon.entrance_map < 0)
        return nullptr;

    uint32 const door = static_cast<uint32>(dungeon.entrance_map);
    if (door == MAP_OUTLAND)
    {
        for (AreaTableEntry const* area : sAreaTableStore)
        {
            if (area->mapid != door || area->zone != 0)
                continue;

            float x = dungeon.entrance_x;
            float y = dungeon.entrance_y;
            Map2ZoneCoordinates(x, y, area->ID);
            // a zone without a rectangle leaves the point as it was
            if ((x == dungeon.entrance_x && y == dungeon.entrance_y) || x < 0.f || x > 100.f || y < 0.f || y > 100.f)
                continue;

            if (std::optional<uint32> const land = ContinentOfZone(door, area->ID); land && *land != door)
                return sMapStore.LookupEntry(*land);
        }
    }

    MapEntry const* land = sMapStore.LookupEntry(door);
    return land && land->IsContinent() ? land : nullptr;
}

// LC18e: a Visit row's place by the game's name and, for a zone or a dungeon, the continent it lies on
std::pair<std::string, std::string> VisitPlaceNames(RecordRules::Row const& row, RecordRules::VisitPlace place)
{
    MapEntry const* map = sMapStore.LookupEntry(row.Map);
    if (place == RecordRules::VisitPlace::Continent)
        return {MapName(map), std::string()};

    if (place == RecordRules::VisitPlace::Zone)
    {
        AreaTableEntry const* zone = sAreaTableStore.LookupEntry(row.Zone);
        std::optional<uint32> const land = ContinentOfZone(row.Map, row.Zone);
        return {zone ? DbcText(zone->area_name[0]) : std::string(),
                land ? MapName(sMapStore.LookupEntry(*land)) : std::string()};
    }

    return {MapName(map), map ? MapName(DoorLand(*map)) : std::string()};
}
}  // namespace

void ReadBotRecipes(Player* bot, std::vector<BotRecipe>& recipes)
{
    recipes.clear();
    for (auto const& [spellId, known] : bot->GetSpellMap())
    {
        if (!known || !FactsRules::KnownSpell(known->State == PLAYERSPELL_REMOVED, known->Active))
            continue;
        SpellInfo const* spell = sSpellMgr->GetSpellInfo(spellId);
        if (!spell)
            continue;
        SkillLineAbilityMapBounds const bounds = sSpellMgr->GetSkillLineAbilityMapBounds(spellId);
        // A spell has one skill line entry per way of learning it; the recipe asks for the highest of their ranks.
        FactsRules::Craft const* craft = nullptr;
        uint32 required = 0;
        for (auto it = bounds.first; it != bounds.second; ++it)
        {
            auto const found =
                std::find_if(FactsRules::CRAFTS.begin(), FactsRules::CRAFTS.end(),
                             [skill = it->second->SkillLine](FactsRules::Craft const& c) { return c.Skill == skill; });
            if (found == FactsRules::CRAFTS.end() || !bot->HasSkill(found->Skill) || (craft && craft != &*found))
                continue;
            craft = &*found;
            required = std::max(required, it->second->MinSkillLineRank);
        }
        if (!craft)
            continue;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            if (spell->Effects[i].Effect != SPELL_EFFECT_CREATE_ITEM)
                continue;
            ItemTemplate const* item = sObjectMgr->GetItemTemplate(spell->Effects[i].ItemType);
            if (!item || item->Name1.empty())
                continue;
            std::string materials;
            for (uint8 reagent = 0; reagent < MAX_SPELL_REAGENTS; ++reagent)
            {
                ItemTemplate const* needed =
                    spell->Reagent[reagent] > 0 ? sObjectMgr->GetItemTemplate(spell->Reagent[reagent]) : nullptr;
                if (needed)
                    materials += (materials.empty() ? "" : ", ") + std::to_string(spell->ReagentCount[reagent]) + ' ' +
                                 needed->Name1;
            }
            recipes.push_back(
                {std::string(craft->Name), item->Name1, item->Class, item->SubClass, required, std::move(materials)});
        }
    }
}

bool ReadBotFacts(ObjectGuid const& botGuid, BotFacts& facts)
{
    facts = {};
    // Map threads change this data; only the world thread reads it while the maps are idle.
    if (std::this_thread::get_id() != PlayerbotThreadCheck::worldThread.load(std::memory_order_relaxed))
        return false;
    Player* bot = ObjectAccessor::FindConnectedPlayer(botGuid);
    PlayerbotAI* ai = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
    if (!bot || !bot->IsInWorld() || !ai || !ai->IsBotAI())
        return false;

    PerfMonitorOperation* pmo = sPerfMonitor.start(PERF_MON_TOTAL, "Read bot facts");
    facts.phrase = FactsRules::Phrase(bot->getClass(), AiFactory::GetPlayerSpecTab(bot));

    for (FactsRules::Craft const& craft : FactsRules::CRAFTS)
    {
        if (!bot->HasSkill(craft.Skill))
            continue;

        facts.crafts.emplace_back(std::string(craft.Name),
                                  std::string(FactsRules::RankWord(bot->GetPureMaxSkillValue(craft.Skill))));
    }
    std::vector<BotRecipe> recipes;
    ReadBotRecipes(bot, recipes);
    facts.makes = FactsRules::MakesFacts(std::move(recipes));

    ReadServants(bot, facts.servants);
    ReadStanding(bot, facts.standing);
    if (bot->GetGuildId())
        if (Guild const* guild = sGuildMgr->GetGuildById(bot->GetGuildId()))
            facts.guild = guild->GetName();
    // One copy, so that `before` and the circle's `shared` agree
    std::vector<PastRules::Statement> const statements = BotPastMgr::Instance().Statements(bot->GetGUID().GetCounter());
    facts.before = PastRules::Before(statements);
    ReadCircle(bot->GetGUID().GetCounter(), statements, facts.circle);
    facts.visits = FactsRules::VisitFacts(BotRecordMgr::Instance().Visits(bot->GetGUID().GetCounter()),
                                          static_cast<uint32>(GameTime::GetGameTime().count()), VisitPlaceNames);

    if (pmo)
        pmo->finish();
    return true;
}
}  // namespace PlayerbotBridge
