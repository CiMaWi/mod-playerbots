/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */
#include "ObjectiveTokens.h"

#include <algorithm>
#include <limits>
#include <map>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

#include "BuyPriceRules.h"
#include "Creature.h"
#include "DBCStores.h"
#include "Formulas.h"
#include "GearWorthInput.h"
#include "GearWorthRules.h"
#include "LoadoutBuy.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "ObjectiveBoard.h"
#include "ObjectiveMemory.h"
#include "PlannerIndexes.h"
#include "PlannerIndexViews.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PvpCatalogue.h"
#include "QuestDef.h"
#include "ThreadCheck.h"
#include "Timer.h"
#include "WorldLog.h"

using namespace Objectives;

namespace
{
constexpr uint32 WANTS_MS = 10 * MINUTE * IN_MILLISECONDS;  // what it wears and the vendors near it change slowly
constexpr uint32 WEAR_MS = 2 * MINUTE * IN_MILLISECONDS;    // after a purchase: until the new piece is worn
constexpr uint32 LEVELS_BELOW = 10;  // a piece for a bot this far below is no goal any more

struct Offer
{
    uint32 item;
    TokenPrice price;
    std::vector<uint32> vendors;
};
std::vector<Offer> _offers;   // written once at startup
std::vector<uint32> _tokens;  // sorted
// Written once at startup: a token and the pieces it buys, of every area and raid (the loot roll's, WPE42)
std::unordered_map<uint32, std::vector<ObjectiveTokens::GearPiece>> _pieces;

bool IsGear(ItemTemplate const* proto)
{
    return proto && (proto->Class == ITEM_CLASS_WEAPON || proto->Class == ITEM_CLASS_ARMOR);
}

// A part that is gear itself (the piece an upgrade is traded in for) is no token
void IndexPieces(uint32 piece, TokenPrice const& price)
{
    for (TokenPart const& part : price.parts)
    {
        ItemTemplate const* const token = part.item ? sObjectMgr->GetItemTemplate(part.item) : nullptr;
        if (!token || IsGear(token))
            continue;
        std::vector<ObjectiveTokens::GearPiece>& pieces = _pieces[part.item];
        auto const known = std::find_if(pieces.begin(), pieces.end(),
                                        [piece](ObjectiveTokens::GearPiece const& one) { return one.item == piece; });
        if (known == pieces.end())
            pieces.push_back({piece, part.count});
        else
            known->units = std::min(known->units, part.count);
    }
}

// Every token an area pays: for a kill or for its quests
std::vector<uint32> FindTokens()
{
    std::vector<uint32> tokens;
    for (AreaRow const& row : AREAS)
    {
        for (uint8 side : {SIDE_ALLIANCE, SIDE_HORDE})
            if (uint32 const token = KillToken(row.area, side))
                tokens.push_back(token);
        for (ObjectiveQuest const& entry : row.quests)
            if (Quest const* const quest = sObjectMgr->GetQuestTemplate(entry.id))
                for (uint32 const item : quest->RewardItemId)
                    if (item)
                        tokens.push_back(item);
    }
    std::sort(tokens.begin(), tokens.end());
    tokens.erase(std::unique(tokens.begin(), tokens.end()), tokens.end());
    return tokens;
}

bool IsToken(uint32 item) { return std::binary_search(_tokens.begin(), _tokens.end(), item); }

// The price of a vendor's row; none when it asks for arena points or a rating
std::optional<TokenPrice> PriceOf(uint32 costId)
{
    ItemExtendedCostEntry const* const cost = costId ? sItemExtendedCostStore.LookupEntry(costId) : nullptr;
    if (!cost || cost->reqarenapoints || cost->reqpersonalarenarating)
        return std::nullopt;
    TokenPrice price;
    price.honor = cost->reqhonorpoints;
    for (std::size_t at = 0; at < TOKEN_PARTS; ++at)
        price.parts[at] = {cost->reqitem[at], cost->reqitem[at] ? cost->reqitemcount[at] : 0};
    return price;
}

bool Same(TokenPrice const& a, TokenPrice const& b)
{
    return a.honor == b.honor && std::equal(a.parts.begin(), a.parts.end(), b.parts.begin(),
                                            [](TokenPart const& one, TokenPart const& other)
                                            { return one.item == other.item && one.count == other.count; });
}

bool IsTown(uint32 zone)
{
    AreaRow const* const row = RowOfZone(zone);
    return row && row->work == Work::Town;
}

// The nearest of the vendors on the bot's map that trades with it, and its zone
std::pair<uint32, uint32> VendorNear(Player* bot, std::vector<uint32> const& vendors)
{
    std::shared_ptr<Planner::PlannerIndexes const> const indexes =
        Planner::IndexesReady() ? Planner::Indexes() : nullptr;
    std::pair<uint32, uint32> best;
    float nearest = std::numeric_limits<float>::max();
    if (!indexes)
        return best;
    for (Planner::Service const& service : indexes->services)
    {
        if (service.mapId != bot->GetMapId() || !(service.npcFlags & UNIT_NPC_FLAG_VENDOR) ||
            std::find(vendors.begin(), vendors.end(), service.entry) == vendors.end() ||
            !Planner::Usable(bot, service.factionTemplate, service.zoneId))
            continue;
        if (float const yards = bot->GetExactDist2d(service.x, service.y); yards < nearest)
        {
            nearest = yards;
            best = {service.entry, service.zoneId};
        }
    }
    return best;
}

// The upgrade in minutes of play; 0 for a piece it cannot wear yet, has outgrown or would not put on
float WorthMinutes(Player* bot, GearWorth::InputReader const& reader, ItemTemplate const* proto)
{
    if (!proto || proto->RequiredLevel + LEVELS_BELOW <= bot->GetLevel() || bot->CanUseItem(proto) != EQUIP_ERR_OK ||
        bot->HasItemCount(proto->ItemId, 1, true))
        return 0.0f;
    std::optional<GearWorth::LiveInput> const input = reader.Read(proto, 0);
    return input ? static_cast<float>(GearWorth::Gain(input->worth) * GearWorth::FIGHT_SHARE *
                                      WorldTravel::MINUTES_PER_HOUR * GearWorth::HoursWorn(input->worth))
                 : 0.0f;
}

std::vector<TokenWant> const& WantsOf(PlayerbotAI* botAI)
{
    Memory& memory = botAI->objectiveMemory;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    Player* const bot = botAI->GetBot();
    if (memory.wantsMs && memory.wantsMap == bot->GetMapId() && getMSTimeDiff(memory.wantsMs, now) < WANTS_MS)
        return memory.wants;
    memory.wantsMs = now;
    memory.wantsMap = bot->GetMapId();
    memory.wants.clear();
    GearWorth::InputReader const reader(botAI);
    for (Offer const& offer : _offers)
    {
        ItemTemplate const* const proto = sObjectMgr->GetItemTemplate(offer.item);
        float const worth = WorthMinutes(bot, reader, proto);
        if (worth <= 0.0f)
            continue;
        auto const [vendor, zone] = VendorNear(bot, offer.vendors);
        memory.wants.push_back(
            {offer.item, offer.price, worth, vendor,
             BuyPriceRules::GoldCharged(proto->BuyPrice, 1.0f, true, proto->HasFlag2(ITEM_FLAG2_DONT_IGNORE_BUY_PRICE)),
             IsTown(zone)});
    }
    // Honor's goods are the loadouts' catalogue, whose tiers follow the server's progress; only for a bot that buys
    // there, and not what its PvP set holds as good already
    std::optional<std::vector<Loadout::SetPiece>> const set = Loadout::HonorSetOf(bot->GetGUID().GetCounter());
    if (!set)
        return memory.wants;
    auto const covered = [&set](ItemTemplate const* proto)
    {
        return std::any_of(set->begin(), set->end(), [proto](Loadout::SetPiece const& piece)
                           { return piece.invType == proto->InventoryType && piece.itemLevel >= proto->ItemLevel; });
    };
    PvpCatalogue& gear = PvpCatalogue::Instance();
    gear.ForLevel(bot->GetLevel(),
                  [&](PvpCatalogue::CatalogueItem const& item)
                  {
                      if (!item.Honor || item.ArenaPoints || item.TokenCost || item.Rating || !gear.CanWear(bot, item))
                          return;
                      ItemTemplate const* const proto = sObjectMgr->GetItemTemplate(item.Entry);
                      if (!proto || covered(proto))
                          return;
                      if (float const worth = WorthMinutes(bot, reader, proto); worth > 0.0f)
                          memory.wants.push_back({item.Entry, {.honor = item.Honor}, worth});
                  });
    return memory.wants;
}

auto HeldBy(Player* bot)
{
    // The bags are read once per token, whatever the number of pieces that cost it
    std::vector<uint32> counts;
    counts.reserve(_tokens.size());
    for (uint32 const token : _tokens)
        counts.push_back(bot->GetItemCount(token));
    return [bot, counts = std::move(counts)](uint32 item)
    {
        auto const at = std::lower_bound(_tokens.begin(), _tokens.end(), item);
        return at != _tokens.end() && *at == item ? counts[static_cast<std::size_t>(at - _tokens.begin())]
                                                  : bot->GetItemCount(item);
    };
}
}  // namespace

void ObjectiveTokens::Load()
{
    PLAYERBOT_CHECK_WORLD_THREAD("ObjectiveTokens::Load");
    _tokens = FindTokens();
    _offers.clear();
    _pieces.clear();
    std::map<std::pair<uint32, uint32>, std::size_t> known;  // item and extended cost -> its offer
    for (auto const& [creature, data] : *sObjectMgr->GetCreatureTemplates())
        if (VendorItemData const* const rows = sObjectMgr->GetNpcVendorItemList(creature))
            for (VendorItem const* row : rows->m_items)
            {
                std::optional<TokenPrice> const price = row ? PriceOf(row->ExtendedCost) : std::nullopt;
                ItemTemplate const* const proto = price ? sObjectMgr->GetItemTemplate(row->item) : nullptr;
                if (!IsGear(proto))
                    continue;
                IndexPieces(row->item, *price);
                if (std::none_of(price->parts.begin(), price->parts.end(),
                                 [](TokenPart const& part) { return part.item && IsToken(part.item); }))
                    continue;
                auto const [found, first] = known.try_emplace({row->item, row->ExtendedCost}, _offers.size());
                if (first)
                    _offers.push_back({row->item, *price, {}});
                _offers[found->second].vendors.push_back(creature);
            }
    LOG_INFO("server.loading", "Outdoor PvP objectives: {} tokens buy {} pieces", _tokens.size(), _offers.size());
    LOG_INFO("server.loading", "Loot rolls: {} tokens buy gear", _pieces.size());
}

std::span<ObjectiveTokens::GearPiece const> ObjectiveTokens::PiecesFor(std::uint32_t token)
{
    auto const found = _pieces.find(token);
    return found == _pieces.end() ? std::span<GearPiece const>{} : std::span<GearPiece const>{found->second};
}

float ObjectiveTokens::MinutesOf(PlayerbotAI* botAI, AreaRow const& row, std::span<std::uint32_t const> quests)
{
    Player* const bot = botAI->GetBot();
    TokenGain gain;
    gain.honor = KILLS_PER_VISIT * Acore::Honor::hk_honor_at_level(bot->GetLevel());
    if (uint32 const token = KillToken(row.area, static_cast<uint8>(bot->GetTeamId())))
        gain.Add(token, KILLS_PER_VISIT);
    for (std::uint32_t const id : quests)
        if (Quest const* const quest = sObjectMgr->GetQuestTemplate(id))
        {
            gain.honor += quest->CalculateHonorGain(bot->GetLevel());
            for (std::size_t at = 0; at < QUEST_REWARDS_COUNT; ++at)
                if (quest->RewardItemId[at])
                    gain.Add(quest->RewardItemId[at], quest->RewardItemIdCount[at]);
        }
    return CurrencyMinutes(WantsOf(botAI), gain, HeldBy(bot), bot->GetHonorPoints());
}

std::optional<TokenWant> ObjectiveTokens::ToBuy(PlayerbotAI* botAI)
{
    Player* const bot = botAI->GetBot();
    if (std::none_of(_tokens.begin(), _tokens.end(), [bot](uint32 token) { return bot->HasItemCount(token); }))
        return std::nullopt;
    std::vector<TokenWant> const& wants = WantsOf(botAI);
    bool const townHeld =
        std::any_of(AREAS.begin(), AREAS.end(),
                    [botAI, bot](AreaRow const& row)
                    {
                        if (row.work != Work::Town)
                            return false;
                        std::optional<AreaState> const known = ObjectiveBoard::See(botAI, row.area);
                        return known && known->points[0].owner == static_cast<uint8>(bot->GetTeamId());
                    });
    std::optional<std::size_t> const best = Objectives::ToBuy(wants, HeldBy(bot), bot->GetHonorPoints(), townHeld);
    return best ? std::optional<TokenWant>(wants[*best]) : std::nullopt;
}

void ObjectiveTokens::BuyAt(PlayerbotAI* botAI, Creature* vendor)
{
    Player* const bot = botAI->GetBot();
    std::optional<TokenWant> const want = ToBuy(botAI);
    VendorItemData const* const rows = want ? vendor->GetVendorItems() : nullptr;
    for (uint32 at = 0; rows && at < rows->GetItemCount(); ++at)
    {
        VendorItem const* const row = rows->GetItem(at);
        std::optional<TokenPrice> const price =
            row && row->item == want->item ? PriceOf(row->ExtendedCost) : std::nullopt;
        if (!price || !Same(*price, want->price))
            continue;
        uint32 const before = bot->GetItemCount(want->item);
        bot->BuyItemFromVendorSlot(vendor->GetGUID(), at, want->item, 1, NULL_BAG, NULL_SLOT);
        bool const bought = bot->GetItemCount(want->item) > before;
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, bought ? "buy" : "skip",
                           bought ? "objective_token" : "token_refused", want->worthMinutes,
                           {{"tokens", static_cast<float>(want->price.parts[0].count)}}, want->item);
        // What it lacks now is another piece, known once it wears this one; a refusal is not asked for again until then
        Memory& memory = botAI->objectiveMemory;
        memory.wants.clear();
        if (bought)
            memory.wantsMs = std::max<uint32>(getMSTime() - WANTS_MS + WEAR_MS, 1);
        return;
    }
}

bool ObjectiveTokens::Saves(PlayerbotAI* botAI, std::uint32_t item)
{
    return IsToken(item) && Objectives::Saves(WantsOf(botAI), item);
}
