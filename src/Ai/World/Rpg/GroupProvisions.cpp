/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GroupProvisions.h"

#include <algorithm>
#include <utility>
#include <vector>

#include "AiObjectContext.h"
#include "Bag.h"
#include "BankMailState.h"
#include "CellImpl.h"
#include "Creature.h"
#include "Event.h"
#include "EventLogFormat.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Group.h"
#include "InventorySlots.h"
#include "ItemUseIndex.h"
#include "ItemUseKinds.h"
#include "NewRpgErrandInternal.h"
#include "PlannerIndexViews.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "UpkeepIndex.h"
#include "UpkeepNeedRules.h"
#include "WorldLog.h"

namespace
{
constexpr int32 PROVISION_CHECK_SECONDS = 5;

// The food or water a bag item counts for: level-usable and restoring something (upkeep's StockKinds rule)
Planner::StockMask KindsOf(Player const* bot, ItemTemplate const* proto)
{
    if (!proto || proto->RequiredLevel > bot->GetLevel())
        return 0;
    Planner::UpkeepItemFacts facts;
    facts.item = proto->ItemId;
    facts.itemClass = proto->Class;
    facts.subClass = proto->SubClass;
    facts.spellCategory = proto->Spells[0].SpellCategory;
    facts.restores = ItemUse::Restores(ItemUseIndex::Get().OfItem(proto->ItemId));
    return Planner::StockKinds(facts) &
           (Planner::StockBit(Planner::UpkeepStock::Food) | Planner::StockBit(Planner::UpkeepStock::Water));
}

// The searcher's check of the "nearest npcs" list (live non-player units in the sight range) with the interaction
// distance of Player::GetNPCIfCanInteractWith in front of the line-of-sight ray: all tests are pure
class VendorReachCheck
{
public:
    VendorReachCheck(Player* bot, float range) : _bot(bot), _inRange(bot, range) {}

    bool operator()(Unit* unit)
    {
        return !unit->IsPlayer() && _inRange(unit) && _bot->IsWithinDistInMap(unit, INTERACTION_DISTANCE);
    }

private:
    Player* _bot;
    Acore::AnyUnitInObjectRangeCheck _inRange;
};

// The vendors the bot can talk to from where it stands: the units "nearest npcs" lists, in its order, that are within
// interaction distance, seen (the same ray) and open to a talk (logic cost LG9: the ray runs only for these)
GuidVector VendorsInReach(PlayerbotAI* botAI)
{
    Player* bot = botAI->GetBot();
    float const range = sPlayerbotAIConfig.SightDistance;
    VendorReachCheck check(bot, range);
    std::list<Unit*> inReach;
    Acore::UnitListSearcher<VendorReachCheck> searcher(bot, inReach, check);
    Cell::VisitObjects(bot, searcher, range);
    GuidVector vendors;
    for (Unit* unit : inReach)
        if (bot->IsWithinLOSInMap(unit) && bot->GetNPCIfCanInteractWith(unit->GetGUID(), UNIT_NPC_FLAG_VENDOR))
            vendors.push_back(unit->GetGUID());
    return vendors;
}

std::vector<Planner::VendorOffer> OffersAt(Planner::UpkeepIndex const& index, Planner::UpkeepStock kind,
                                           uint32 vendorEntry)
{
    std::vector<Planner::VendorOffer> offers;
    for (Planner::VendorOffer const& offer : index.Offers(kind))
        if (offer.vendorEntry == vendorEntry)
            offers.push_back(offer);
    return offers;
}

// What this vendor sells of the kinds the bot is short of; a vendor without them buys nothing
bool BuyAt(Player* bot, Creature* vendor, Planner::UpkeepIndex const& index)
{
    VendorItemData const* rows = vendor->GetVendorItems();
    if (!rows || !rows->GetItemCount())
        return false;

    std::pair<uint32, uint32> const held = Provisions::Held(bot);
    UpkeepNeeds::ProvisionBot input;
    input.cls = bot->getClass();
    input.race = bot->getRace();
    input.level = static_cast<uint8>(std::min<uint32>(bot->GetLevel(), 255));
    input.grouped = Provisions::Grouped(bot);
    input.inCombat = bot->IsInCombat();
    input.money = bot->GetMoney();
    input.food = held.first;
    input.water = held.second;
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot);
    if (botAI)
        input.refusedStock = BankMail::RefusedKinds(botAI->bankMail.unspent.shop, WorldTravel::FreeGeneralSlots(bot),
                                                    [bot](uint32 item, uint32 units)
                                                    {
                                                        ItemPosCountVec room;
                                                        return bot->CanStoreNewItem(NULL_BAG, NULL_SLOT, room, item,
                                                                                    units) == EQUIP_ERR_OK;
                                                    });
    std::vector<Planner::VendorOffer> const food = OffersAt(index, Planner::UpkeepStock::Food, vendor->GetEntry());
    std::vector<Planner::VendorOffer> const water = OffersAt(index, Planner::UpkeepStock::Water, vendor->GetEntry());

    bool bought = false;
    for (UpkeepNeeds::ProvisionLine const& line : UpkeepNeeds::PlanProvisions(input, food, water))
    {
        if (!line.offer)
            continue;  // this vendor sells none of the kind
        char const* const word = UpkeepNeeds::ShopWord(line.kind);
        uint32 const have = line.target - line.units;
        if (!line.lots)
        {
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "skip", "budget",
                               static_cast<float>(line.offer->PriceFor(line.units)),
                               {{word, static_cast<float>(line.units)}, {"gold", static_cast<float>(bot->GetMoney())}},
                               line.offer->item);
            continue;
        }

        uint32 lots = line.lots;
        uint32 slot = rows->GetItemCount();  // the vendor's own row of the item, payable in gold
        for (uint32 at = 0; at < rows->GetItemCount(); ++at)
        {
            VendorItem const* row = rows->GetItem(at);
            if (!row || row->item != line.offer->item || row->ExtendedCost)
                continue;
            if (row->maxcount)
                lots = std::min(lots, vendor->GetVendorItemCurrentCount(row) / line.lotSize);
            slot = at;
            break;
        }
        uint32 const moneyBefore = bot->GetMoney();
        uint32 const got = slot < rows->GetItemCount() && lots
                               ? NewRpgInternal::BuyLots(bot, vendor, slot, line.offer->item, lots)
                               : 0;
        if (!got)
        {
            // Sold out, or the core refused (the bags full, a vendor condition)
            if (!lots)
            {
                WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "skip", "sold_out",
                                   static_cast<float>(line.copper), {{word, static_cast<float>(line.units)}},
                                   line.offer->item);
                continue;
            }
            // With the bags full the kind is not asked again until a lot fits (the errand's shop record)
            uint32 const free = WorldTravel::FreeGeneralSlots(bot);
            if (botAI)
                BankMail::ShopRefused(botAI->bankMail.unspent.shop,
                                      {Planner::StockBit(line.kind), line.offer->item, line.lotSize}, free);
            WorldLog::Decision(
                bot, WorldLogFormat::DecisionKind::Upkeep, "skip", "refused", static_cast<float>(line.copper),
                {{word, static_cast<float>(line.units)}, {"free_slots", static_cast<float>(free)}}, line.offer->item);
            continue;
        }
        uint32 const paid = moneyBefore > bot->GetMoney() ? moneyBefore - bot->GetMoney() : 0;
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "buy", "grouped", static_cast<float>(paid),
                           {{word, static_cast<float>(got * line.lotSize)},
                            {"held", static_cast<float>(have)},
                            {"target", static_cast<float>(line.target)}},
                           line.offer->item);
        bought = true;
    }
    return bought;
}
}  // namespace

bool Provisions::Grouped(Player const* bot)
{
    Group const* group = bot ? bot->GetGroup() : nullptr;
    return group && group->GetMembersCount() > 1;
}

std::pair<uint32, uint32> Provisions::Held(Player* bot)
{
    std::pair<uint32, uint32> held{0, 0};
    auto const add = [bot, &held](Item const* item)
    {
        Planner::StockMask const kinds = item ? KindsOf(bot, item->GetTemplate()) : 0;
        if (kinds & Planner::StockBit(Planner::UpkeepStock::Food))
            held.first += item->GetCount();
        else if (kinds & Planner::StockBit(Planner::UpkeepStock::Water))
            held.second += item->GetCount();
    };
    for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
        add(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot));
    for (uint8 bagSlot = INVENTORY_SLOT_BAG_START; bagSlot < INVENTORY_SLOT_BAG_END; ++bagSlot)
        if (Bag const* bag = bot->GetBagByPos(bagSlot))
            for (uint32 slot = 0; slot < bag->GetBagSize(); ++slot)
                add(bag->GetItemByPos(static_cast<uint8>(slot)));
    return held;
}

bool Provisions::Provisioned(Player* bot)
{
    std::pair<uint32, uint32> const held = Provisions::Held(bot);
    return UpkeepNeeds::ProvisionedOf(bot->getClass(), held.first, held.second);
}

ProvisionVendorTrigger::ProvisionVendorTrigger(PlayerbotAI* botAI)
    : Trigger(botAI, "provision vendor", PROVISION_CHECK_SECONDS)
{
}

bool ProvisionVendorTrigger::IsActive()
{
    Player* bot = botAI->GetBot();
    if (!Provisions::Grouped(bot) || bot->IsInCombat() ||
        !UpkeepNeeds::ProvidesFor(bot->getClass(), Planner::UpkeepStock::Food))
        return false;
    GuidVector const vendors = VendorsInReach(botAI);
    // A vendor the bot left is met anew
    std::erase_if(_visited, [&vendors](ObjectGuid const& guid)
                  { return std::find(vendors.begin(), vendors.end(), guid) == vendors.end(); });
    return std::any_of(vendors.begin(), vendors.end(), [this](ObjectGuid const& guid)
                       { return std::find(_visited.begin(), _visited.end(), guid) == _visited.end(); });
}

bool BuyProvisionsAction::Execute(Event /*event*/)
{
    std::shared_ptr<Planner::UpkeepIndex const> const index =
        Planner::UpkeepIndexReady() ? Planner::CurrentUpkeepIndex() : nullptr;
    if (!index)
        return false;
    // Every vendor in reach: the first may sell no food or water
    bool bought = false;
    GuidVector const vendors = VendorsInReach(botAI);
    if (auto* const trigger = dynamic_cast<ProvisionVendorTrigger*>(context->GetTrigger("provision vendor")))
        trigger->Dealt(vendors);
    for (ObjectGuid const& guid : vendors)
        if (Creature* vendor = bot->GetNPCIfCanInteractWith(guid, UNIT_NPC_FLAG_VENDOR))
            bought = BuyAt(bot, vendor, *index) || bought;
    return bought;
}
