/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <cmath>
#include <list>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "BotTravel.h"
#include "Creature.h"
#include "Event.h"
#include "Item.h"
#include "ItemTemplate.h"
#include "ItemUse.h"
#include "ItemUseIndex.h"
#include "Log.h"
#include "LootObjectStack.h"
#include "NewRpgAction.h"
#include "NewRpgErrandInternal.h"
#include "NewRpgInfo.h"
#include "NewRpgInternal.h"
#include "ObjectDefines.h"
#include "ObjectGuid.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "PlannerIndexViews.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "QuestBringRules.h"
#include "QuestDef.h"
#include "QuestExecRules.h"
#include "QuestFieldExec.h"
#include "QuestIndex.h"
#include "QuestUseExecRules.h"
#include "Steering.h"
#include "Timer.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"
#include "WorldPacket.h"
#include "WorldSession.h"

// Questing-coverage (`item_after_activation`): an item whose creature or container no spawn holds. The bot does the act
// that brings the source out (QuestBringRules.h), then kills or opens what came as any other source. Each look asks
// for the sources first, so a source that is there already, also another player's leaving, needs no act. An act that
// gives the item itself, bought from a vendor or made in the bags, has no source to wait for
namespace
{
using Planner::BringHow;
using Planner::QuestBrings::Turn;

constexpr float BRING_NEAR_YARDS = 2.0f;                           // up to the creature whose sight brings it
constexpr float BRING_ACCEPT_YARDS = INTERACTION_DISTANCE - 2.0f;  // the giver's talk
constexpr uint32 BRING_NEAR_HOLD_MS = 5 * IN_MILLISECONDS;         // beside a creature that brings nothing out
constexpr float WEAR_YARDS = 30.0f;                                // a quest's disguise is put on this near to the work
constexpr uint32 WEAR_ASK_MS = 10 * 1000;
constexpr uint32 BRING_ASK_MS = 1500;  // between two asks for a refused item use

// A quest_exec decision row (world-log.md): ref is the quest
void Trace(Player* bot, std::string_view choice, std::string_view reason, float value, uint32 questId,
           WorldLogFormat::Alternatives const& alternatives = {})
{
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestExec, choice, reason, value, alternatives, questId);
}

// The objective being worked; `index` keeps it alive for the tick. Null without the index
Planner::QuestObjective const* WorkedObjective(NewRpgInfo::DoQuest const& data,
                                               std::shared_ptr<Planner::QuestIndex const>& index)
{
    index = Planner::Quests();
    Planner::QuestRecord const* const record = index ? index->Find(data.questId) : nullptr;
    uint32 const objective = Planner::QuestExec::ObjectiveOf(data.place);
    return record && objective < Planner::QuestExec::ObjectiveCount(*record)
               ? &Planner::QuestExec::ObjectiveAt(*record, objective)
               : nullptr;
}

// What the acts gained so far: the items, or a kill objective's credits
uint32 GainedNow(Player* bot, uint32 questId, Planner::QuestObjective const& objective)
{
    return objective.kind == Planner::ObjectiveKind::Kill
               ? bot->GetReqKillOrCastCurrentCount(questId, static_cast<int32>(objective.target))
               : bot->GetItemCount(objective.target);
}

// Whether the bags hold every part of what the objective's item is made of
bool HoldsParts(Player* bot, uint32 questId, Planner::QuestIndex const& index, Planner::QuestObjective const& objective)
{
    Planner::QuestRecord const* const record = index.Find(questId);
    return record && std::all_of(objective.bring.parts.begin(), objective.bring.parts.end(),
                                 [&](std::int32_t slot)
                                 {
                                     for (Planner::QuestObjective const& part : record->objectives)
                                         if (part.poiIndex == slot)
                                             return bot->GetItemCount(part.target) >= part.count;
                                     return true;
                                 });
}

Turn TurnNow(NewRpgInfo::DoQuest const& data, BringHow how)
{
    return Planner::QuestBrings::TurnOf(how, data.broughtAt != 0,
                                        data.broughtAt ? GetMSTimeDiffToNow(data.broughtAt) : 0);
}

void NoteBrought(Player* bot, NewRpgInfo::DoQuest& data, BringHow how, uint32 entry)
{
    data.broughtAt = std::max<uint32>(getMSTime(), 1);
    data.broughtQuest = data.questId;
    data.broughtObjective = Planner::QuestExec::ObjectiveOf(data.place);
    Trace(bot, "brought", Planner::BringHowName(how), 0.0f, data.questId, {{"entry", static_cast<float>(entry)}});
}
}  // namespace

ItemUse::Request NewRpgInternal::RequestAtSelf(Player* bot, Item* item)
{
    for (ItemUse::Record const& record : ItemUseIndex::Get().OfItem(item->GetEntry()))
        if (Planner::QuestExec::AimOf(record.shape) == Planner::QuestExec::UseAim::Spot)
        {
            ItemUse::Request request = ItemUse::AtSpot(item, *bot, ItemUse::Caller::Quest);
            request.spellId = record.spellId;
            return request;
        }
    return ItemUse::OnSelf(item, ItemUse::Caller::Quest);
}

namespace
{
// The vendor's list lacks the item: no wait mends that, so it alone gives the quest up
constexpr std::string_view NOT_SOLD = "not_sold";

// Buys what the objective still lacks at the vendor the bot stands at; full bags are sold empty there first, as on any
// visit to a vendor. The word that ends the need, null when bought
char const* BuyLacking(PlayerbotAI* botAI, Player* bot, Creature* vendor, Planner::QuestObjective const& objective)
{
    uint32 const held = bot->GetItemCount(objective.target);
    ItemTemplate const* const item = sObjectMgr->GetItemTemplate(objective.target);
    VendorItemData const* const list = vendor->GetVendorItems();
    if (!item || !list || held >= objective.count)
        return nullptr;
    for (std::size_t slot = 0; slot < list->m_items.size(); ++slot)
    {
        VendorItem const* const offer = list->m_items[slot];
        if (!offer || offer->item != objective.target || offer->ExtendedCost)
            continue;
        uint32 const lot = std::max<uint32>(item->BuyCount, 1);
        uint32 const lots = std::min<uint32>((objective.count - held + lot - 1) / lot, 255);
        ItemPosCountVec room;
        if (bot->CanStoreNewItem(NULL_BAG, NULL_SLOT, room, objective.target, lots * lot) != EQUIP_ERR_OK)
            botAI->DoSpecificAction("sell", Event("sell", vendor->GetGUID()), true);
        if (NewRpgInternal::BuyLots(bot, vendor, static_cast<uint32>(slot), objective.target, lots))
            return nullptr;
        return bot->HasEnoughMoney(static_cast<int32>(item->BuyPrice)) ? "not_bought" : "no_money";
    }
    return NOT_SOLD.data();
}

// Opens the container item; its loot comes through the bot's loot path, as of any opened item (OpenItemAction)
void OpenContainer(PlayerbotAI* botAI, Player* bot, Item* container)
{
    ObjectGuid const guid = container->GetGUID();
    WorldPacket packet(CMSG_OPEN_ITEM, 2);
    packet << container->GetBagSlot() << container->GetSlot();
    bot->GetSession()->HandleOpenItemOpcode(packet);
    LootObject loot;
    loot.guid = guid;
    botAI->GetAiObjectContext()->GetValue<LootObject>("loot target")->Set(loot);
}
}  // namespace

bool NewRpgDoQuestAction::LootsBrought(NewRpgInfo::DoQuest const& data)
{
    return data.broughtAt && (botAI->GetTravel().HasLootInteraction() || AI_VALUE(bool, "has available loot"));
}

bool NewRpgDoQuestAction::SeekBring(NewRpgInfo::DoQuest& data, float maxYards, uint32 only)
{
    std::shared_ptr<Planner::QuestIndex const> index;
    Planner::QuestObjective const* const objective = WorkedObjective(data, index);
    if (!objective)
        return false;
    Planner::QuestBring const& bring = objective->bring;
    bool const picksAct = Planner::QuestFieldExec::Lists(bring.entries, only);
    data.bringing = false;
    if (bring.first && TurnNow(data, bring.how) != Turn::Wait)
        return false;
    if (SeekObject(data, maxYards, picksAct ? 0 : only) || SeekTarget(data, maxYards, picksAct ? 0 : only))
        return true;

    // A look on an order names the target it picked; one of a source that is out of the seek's rules is no act
    if (!Planner::BringsAtTarget(bring.how) || (only && !picksAct) || LootsBrought(data))
        return false;
    Turn const turn = TurnNow(data, bring.how);
    if (turn == Turn::Wait)
        return false;
    if (turn == Turn::Again)
    {
        for (ObjectGuid& passed : data.passed)
            if (!passed.IsEmpty() && passed.IsGameObject() == (bring.how == BringHow::Object) &&
                Planner::QuestFieldExec::Lists(bring.entries, passed.GetEntry()))
                passed = ObjectGuid::Empty;
        data.broughtAt = 0;  // forgotten once: what is passed over from here on stays so until after the next act
    }
    data.bringing = true;
    if (bring.how == BringHow::Object)
        return SeekObject(data, maxYards, only);
    if (bring.how == BringHow::Kill)
        return SeekTarget(data, maxYards, only);

    float const range = std::min(maxYards, sPlayerbotAIConfig.SightDistance);
    std::list<Creature*> creatures;
    bot->GetCreatureListWithEntryInGrid(creatures, bring.entries, range);
    std::shared_ptr<Planner::NodeTargets const> const nodes = data.order ? Planner::Nodes() : nullptr;
    Creature* nearest = nullptr;
    float nearestYards = range;
    for (Creature* creature : creatures)
    {
        float const yards = bot->GetDistance(creature);
        if (yards >= nearestYards || !creature->IsInWorld() || !creature->IsAlive() ||
            Planner::QuestExec::Remembered(data.passed, creature->GetGUID()) || SkipListed(data, creature) ||
            !OnOrder(data, creature, nodes.get()) || LeavesCovered(creature))
            continue;
        nearest = creature;
        nearestYards = yards;
    }
    if (!nearest)
        return false;
    data.targetGuid = nearest->GetGUID();
    data.askMs = 0;  // a target taken ends the look's asking (AV8c)
    data.targetPos =
        WorldPosition(bot->GetMapId(), nearest->GetPositionX(), nearest->GetPositionY(), nearest->GetPositionZ());
    data.engagedMs = 0;
    data.ticking = false;
    data.actedAt = 0;
    ResetWalk(data);
    Trace(bot, "hold", "bring", nearestYards, data.questId,
          {{"entry", static_cast<float>(nearest->GetEntry())}, {"candidates", static_cast<float>(creatures.size())}});
    return true;
}

bool NewRpgDoQuestAction::EngageBring(NewRpgInfo::DoQuest& data)
{
    // A fight first; the combat actions fight
    if (bot->IsInCombat())
        return false;
    std::shared_ptr<Planner::QuestIndex const> index;
    Planner::QuestObjective const* const objective = WorkedObjective(data, index);
    uint32 const sinceLast = data.lastEngage ? GetMSTimeDiffToNow(data.lastEngage) : 0;
    data.lastEngage = getMSTime();
    uint32 const entry = data.targetGuid.GetEntry();
    Unit* const unit = botAI->GetUnit(data.targetGuid);
    Creature* const creature = unit ? unit->ToCreature() : nullptr;
    if (!objective || !creature || !creature->IsAlive())
    {
        // The creature that a walk up to it brings the source out of dies with that (npc_the_scourge_cauldron)
        if (objective && objective->bring.how == BringHow::Near)
            NoteBrought(bot, data, BringHow::Near, entry);
        ClearTarget(data);
        return true;
    }
    bool const buys = objective->bring.how == BringHow::Buy;
    bool const accepts = buys || objective->bring.how == BringHow::Accept;  // both talk to it
    float const reach = accepts ? BRING_ACCEPT_YARDS : BRING_NEAR_YARDS;
    float const yards = bot->GetDistance(creature);
    bool const there = yards <= reach && (!accepts || bot->IsWithinLOSInMap(creature));
    Planner::QuestExec::Pursue(data.engagedMs, data.ticking, false, there, sinceLast);
    if (Planner::QuestExec::PursuitOver(data.engagedMs))
    {
        PassOver(data, "clock");
        return true;
    }
    if (!there)
    {
        data.targetPos = WorldPosition(bot->GetMapId(), creature->GetPositionX(), creature->GetPositionY(),
                                       creature->GetPositionZ());
        return WalkOn(data, data.targetPos, yards, true, entry, reach);
    }
    ResetWalk(data);
    if (!accepts)
    {
        // Beside it: the source comes, or the creature serves another quest's field
        if (data.engagedMs >= BRING_NEAR_HOLD_MS)
            PassOver(data, "nothing");
        return true;
    }
    if (creature->IsInCombat())
        return true;  // the giver fights what an earlier accept brought out; the pursuit clock bounds the wait
    if (bot->isMoving() && !Steering::Refuses(botAI))
        bot->StopMoving();
    if (!Steering::Refuses(botAI, Steering::Raw::Turn))
        bot->SetFacingToObject(creature);
    if (buys)
    {
        char const* const word = BuyLacking(botAI, bot, creature, *objective);
        Trace(bot, word ? "not_bought" : "bought", word ? word : "vendor",
              static_cast<float>(bot->GetItemCount(objective->target)), data.questId,
              {{"entry", static_cast<float>(entry)}, {"item", static_cast<float>(objective->target)}});
        // An empty shelf or an empty purse passes by itself: the need closes for this order, and the quest is not given
        // up
        if (word)
            return CloseWorked(data, word, std::string_view(word) == NOT_SOLD);
        StandWorked(data);
        ClearTarget(data);
        return true;
    }
    Quest const* const quest = sObjectMgr->GetQuestTemplate(data.questId);
    if (!quest || !RestartQuest(quest, data.targetGuid))
    {
        PassOver(data, "refused");
        return true;
    }
    StandWorked(data);
    NoteBrought(bot, data, BringHow::Accept, entry);
    ClearTarget(data);
    return true;
}

bool NewRpgDoQuestAction::PutOn(NewRpgInfo::DoQuest& data, float yards)
{
    if (yards > WEAR_YARDS || bot->IsInCombat())
        return false;
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    Planner::QuestRecord const* const record = index ? index->Find(data.questId) : nullptr;
    if (!record || !record->wearItem || bot->HasAura(record->wearAura))
        return false;
    if (ItemUse::Pending(bot))
        return true;
    // A refused use leaves the work its turn until the next ask
    if (data.wearAskedAt && GetMSTimeDiffToNow(data.wearAskedAt) < WEAR_ASK_MS)
        return false;
    data.wearAskedAt = getMSTime();
    Item* const item = bot->GetItemByEntry(record->wearItem);
    if (!item)
        return false;
    if (bot->isMoving() && !Steering::Refuses(botAI))
        bot->StopMoving();
    if (bot->IsMounted())
        bot->RemoveAurasByType(SPELL_AURA_MOUNTED);
    ItemUse::UseResult const result = ItemUse::Use(bot, ItemUse::OnSelf(item, ItemUse::Caller::Quest));
    bool const used = result.outcome == ItemUse::Outcome::Used || result.outcome == ItemUse::Outcome::Pending;
    Trace(bot, "wear", used ? "used" : ItemUse::CauseWord(result.cause), yards, data.questId,
          {{"item", static_cast<float>(record->wearItem)}});
    return used;
}

bool NewRpgDoQuestAction::MakesHere(NewRpgInfo::DoQuest const& data)
{
    std::shared_ptr<Planner::QuestIndex const> index;
    Planner::QuestObjective const* const objective = WorkedObjective(data, index);
    return objective && objective->bring.how == BringHow::Make && !objective->bring.entries.empty() &&
           bot->GetItemCount(objective->bring.entries.front()) && HoldsParts(bot, data.questId, *index, *objective);
}

bool NewRpgDoQuestAction::BringHere(NewRpgInfo::DoQuest& data, WorldPosition const& place)
{
    if (bot->IsInCombat() || ItemUse::Pending(bot) || LootsBrought(data))
        return false;
    std::shared_ptr<Planner::QuestIndex const> index;
    Planner::QuestObjective const* const objective = WorkedObjective(data, index);
    if (!objective || Planner::BringsAtTarget(objective->bring.how) || objective->bring.entries.empty())
        return false;
    Planner::QuestBring const& bring = objective->bring;
    uint32 const held = GainedNow(bot, data.questId, *objective);
    bool const gained = held > data.broughtHeld;
    if (data.broughtAt && !bring.first &&
        Planner::QuestBrings::ActOver((bring.how == BringHow::Item || (bring.how == BringHow::Make && !bring.opens)) &&
                                          ItemUse::LastInterrupted(bot, bring.entries.front()),
                                      gained, GetMSTimeDiffToNow(data.broughtAt)))
        data.broughtAt = 0;
    if (TurnNow(data, bring.how) == Turn::Wait)
        return false;
    float const yards = bot->GetDistance(place);
    bool const first = !data.broughtAt;
    uint32 via = bring.entries.front();
    if (bring.how == BringHow::Trigger)
    {
        // The area trigger at the place, of the objective's
        AreaTrigger const* trigger = nullptr;
        for (Planner::AreaPoint const& area : objective->areas)
            if (AreaTrigger const* at = area.trigger ? sObjectMgr->GetAreaTrigger(area.trigger) : nullptr)
                if (!trigger || place.GetExactDist2d(at->x, at->y) < place.GetExactDist2d(trigger->x, trigger->y))
                    trigger = at;
        if (!trigger)
            return false;
        if (!bot->IsInAreaTriggerRadius(trigger))
        {
            float const size =
                Planner::QuestExec::TriggerSize(trigger->radius, trigger->length, trigger->width, trigger->height);
            return WalkOn(data, place, yards, false, data.place, Planner::QuestExec::TriggerReach(size, 0.0f));
        }
        via = trigger->entry;
        WorldPacket packet(CMSG_AREATRIGGER, 4);
        packet << via;
        bot->GetSession()->HandleAreaTriggerOpcode(packet);
    }
    else
    {
        // An order arrives far from the place, and a fight draws a bot off it; what is made in the bags has no place
        float const reach = bring.reach > 0.0f ? bring.reach : Planner::QuestFieldExec::POINT_YARDS;
        if (bring.how != BringHow::Make && yards > reach)
            return WalkOn(data, place, yards, false, data.place, reach);
        if (data.useAskedAt && GetMSTimeDiffToNow(data.useAskedAt) < std::max(BRING_ASK_MS, data.useWaitMs))
            return false;
        if (bring.how == BringHow::Make && !HoldsParts(bot, data.questId, *index, *objective))
        {
            // The parts are used up and more items are wanted: an order's next count drops this, a lone quest takes its
            // next step, the next parts
            if (data.order)
                return false;
            LeavePlace(data);
            return true;
        }
        data.useAskedAt = getMSTime();
        data.useWaitMs = 0;
        Item* const item = bot->GetItemByEntry(via);
        if (!item)
        {
            // A spent item's source may still be there for a look
            return first && CloseWorked(data, Planner::QuestExec::NO_ITEM);
        }
        if (bot->isMoving() && !Steering::Refuses(botAI))
            bot->StopMoving();
        if (bot->IsMounted())
            bot->RemoveAurasByType(SPELL_AURA_MOUNTED);
        bool const opens = bring.how == BringHow::Make && bring.opens;
        // The core calls every item locked that no spell unlocked, one without a lock too
        bool const locked = opens && item->GetTemplate()->LockID && item->IsLocked();
        Item* const key = locked ? bot->GetItemByEntry(bring.key) : nullptr;
        ItemUse::UseResult result;
        if (opens && !key)
        {
            if (locked)
                return first && CloseWorked(data, Planner::QuestExec::NO_ITEM);
            OpenContainer(botAI, bot, item);
            result.outcome = ItemUse::Outcome::Used;
        }
        else
            result = ItemUse::Use(bot, key ? ItemUse::OnItem(key, item, ItemUse::Caller::Quest)
                                           : NewRpgInternal::RequestAtSelf(bot, item));
        if (key && (result.outcome == ItemUse::Outcome::Used || result.outcome == ItemUse::Outcome::Pending))
            return true;  // unlocked, it is opened at the next ask
        if (result.outcome != ItemUse::Outcome::Used && result.outcome != ItemUse::Outcome::Pending)
        {
            LOG_DEBUG("playerbots", "[New RPG] {} quest {}: item {} refused, cause {}", bot->GetName(), data.questId,
                      via, ItemUse::CauseWord(result.cause));
            // The item's cooldown is waited out
            if (result.cause == ItemUse::Cause::NotReady)
                data.useWaitMs = ItemUse::CooldownLeftMs(bot, result.spellId, via);
            if (Planner::QuestExec::RefusalOf(result.cause) != Planner::QuestExec::Refusal::GiveUp)
                return false;
            return CloseWorked(data, Planner::QuestExec::GiveUpWord(result.cause));
        }
    }
    // The first act, and one after a source that gave its item, gives the place a new look round; the others do not, so
    // the place ends when nothing comes
    if (first || (bring.first && gained))
        data.lastEngage = getMSTime();
    data.broughtHeld = held;
    ResetWalk(data);
    StandWorked(data);
    NoteBrought(bot, data, bring.how, via);
    return true;
}

bool NewRpgDoQuestAction::WorkBring(NewRpgInfo::DoQuest& data)
{
    Planner::QuestOrderRun const& run = *data.order;
    std::shared_ptr<Planner::QuestIndex const> const index = run.arrivedAt ? Planner::Quests() : nullptr;
    if (!index)
        return false;
    std::shared_ptr<Planner::NodeTargets const> const nodes = Planner::Nodes();
    float const reach = Planner::QuestFieldExec::ViewOf(nodes.get()).reachYards;
    // The objective of a need this can still work, with the order's nearest area of it; nullptr for none
    Planner::QuestObjective const* objective = nullptr;
    auto const areaOf = [&](Planner::QuestOrderOpen const& open) -> Planner::AreaPoint const*
    {
        Planner::QuestRecord const* const record = index->Find(open.quest);
        if (!open.left || Planner::QuestFieldExec::StandClosed(open.refusals) || !record ||
            open.objective >= Planner::QuestExec::ObjectiveCount(*record))
            return nullptr;
        objective = &Planner::QuestExec::ObjectiveAt(*record, open.objective);
        if (objective->bring.how == BringHow::None)
            return nullptr;
        Planner::AreaPoint const* nearest = nullptr;
        float nearestYards = reach;
        for (Planner::AreaPoint const& area : objective->areas)
            if (float const yards = std::hypot(area.x - run.order.x, area.y - run.order.y);
                area.mapId == run.order.mapId && yards <= nearestYards)
            {
                nearest = &area;
                nearestYards = yards;
            }
        return nearest;
    };
    auto const acted = [&data](Planner::QuestOrderOpen const& open)
    { return data.broughtAt && open.quest == data.broughtQuest && open.objective == data.broughtObjective; };
    // broughtAt and broughtHeld belong to the need that acted last: while its act is waited for, only that one is
    // asked: an act at a target as long as the bot stays for it (StayMs), another until it is due again
    bool const alone = std::any_of(run.open.begin(), run.open.end(),
                                   [&](Planner::QuestOrderOpen const& open)
                                   {
                                       return acted(open) && areaOf(open) &&
                                              GetMSTimeDiffToNow(data.broughtAt) <
                                                  (Planner::BringsAtTarget(objective->bring.how)
                                                       ? Planner::QuestBrings::StayMs(objective->bring.how)
                                                       : Planner::QuestBrings::AGAIN_MS);
                                   });
    for (std::size_t need = 0; need < run.open.size(); ++need)
    {
        Planner::QuestOrderOpen& open = data.order->open[need];
        if (alone && !acted(open))
            continue;
        Planner::AreaPoint const* const nearest = areaOf(open);
        if (!nearest || Planner::BringsAtTarget(objective->bring.how) || !PickNeed(data, static_cast<uint32>(need)))
            continue;
        // Another need's act is over once this one acts: its count is not compared with this one's
        uint32 const broughtByOther = data.broughtAt && !acted(open) ? data.broughtAt : 0;
        if (broughtByOther)
            data.broughtAt = 0;
        // Each need waits for its own item only
        uint32 const askedAt = std::exchange(data.useAskedAt, open.askedAt);
        uint32 const waitMs = std::exchange(data.useWaitMs, open.waitMs);
        bool const worked = BringHere(data, WorldPosition(nearest->mapId, nearest->x, nearest->y, nearest->z));
        // A failed walk ends the status: data and the need are gone
        if (!std::holds_alternative<NewRpgInfo::DoQuest>(botAI->rpgInfo.data))
            return true;
        open.askedAt = std::exchange(data.useAskedAt, askedAt);
        open.waitMs = std::exchange(data.useWaitMs, waitMs);
        if (worked)
            return true;
        // A need that cannot act passes its turn on
        if (broughtByOther && !data.broughtAt)
            data.broughtAt = broughtByOther;
    }
    return false;
}
