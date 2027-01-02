/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "NewRpgHelpers.h"

#include <algorithm>
#include <optional>
#include <utility>
#include <variant>

#include "BlockedWayTypes.h"
#include "BotTravel.h"
#include "Creature.h"
#include "DBCStores.h"
#include "FarTaste.h"
#include "Formulas.h"
#include "GameEventMgr.h"
#include "GameObject.h"
#include "GoalInterface.h"
#include "GossipDef.h"
#include "ItemAnswerLive.h"
#include "ItemUsageValue.h"
#include "NewRpgInfo.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "ObjectiveQuests.h"
#include "PlannerBotState.h"
#include "PlannerIndexViews.h"
#include "PlannerQuestTrade.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "PossibleRpgTargetsValue.h"
#include "PvpCover.h"
#include "QuestDef.h"
#include "QuestExecRules.h"
#include "QuestFailRecord.h"
#include "QuestFieldExec.h"
#include "QuestFields.h"
#include "QuestLevelRules.h"
#include "QuestLogRules.h"
#include "RoomCandidates.h"
#include "RpgMemos.h"
#include "StatsWeightCalculator.h"
#include "Steering.h"
#include "TestConstraints.h"
#include "TravelLegRules.h"
#include "World.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"

namespace NewRpgHelpers
{
bool OnOrder(PlayerbotAI* botAI) { return botAI && std::holds_alternative<NewRpgInfo::DoQuest>(botAI->rpgInfo.data); }

bool SitsInOrderWait(PlayerbotAI* botAI)
{
    if (!botAI)
        return false;
    auto const* doing = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data);
    Player* const bot = botAI->GetBot();
    return doing && doing->order.wait.sitting && bot && !bot->IsInCombat();
}

bool QuestKeepsOnFoot(PlayerbotAI* botAI)
{
    if (!botAI)
        return false;
    QuestSceneMemo const& scene = botAI->rpgMemos.scene;
    if (scene.quest && scene.end != WorldPosition())
        return true;
    auto const* doing = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data);
    return doing && Planner::QuestFieldExec::KeepsOnFoot(doing->order, getMSTime());
}

bool QuestWorksOnFoot(PlayerbotAI* botAI)
{
    namespace Field = Planner::QuestFieldExec;
    Player* const bot = botAI ? botAI->GetBot() : nullptr;
    auto const* doing = bot ? std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data) : nullptr;
    if (!doing)
        return false;
    HeldTrip const* const trip = botAI->GetTravel().Trip();
    // A held target the trip does not carry the bot to is walked to beside the trip (QuestFieldExec::YieldOf)
    bool const toTarget = !doing->held.targetGuid.IsEmpty() && doing->held.targetPos != WorldPosition() &&
                          !(trip && doing->held.tripCarried == doing->held.targetGuid);
    WorldPosition const aim = toTarget ? doing->held.targetPos : (trip ? trip->dest : doing->walkDest);
    std::optional<float> yards;
    if (aim != WorldPosition())
    {
        yards = Field::OrderYards(aim.GetMapId() == bot->GetMapId(), bot->GetExactDist(aim));
        // The way round counts, not only the straight line
        if (trip && !toTarget)
            yards = std::max(*yards, TravelLegs::YardsAhead(trip->trip,
                                                            {bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(),
                                                             bot->GetPositionZ()},
                                                            Field::RIDE_YARDS));
    }
    return Field::WorksOnFoot(doing->order.arrivedAt != 0, yards);
}

void NoteOrderShutBy(PlayerbotAI* botAI, std::vector<BlockedWay::Spot> const& shut)
{
    auto* const doing = botAI ? std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data) : nullptr;
    if (!doing)
        return;
    auto const note = [doing](std::uint64_t id)
    {
        if (ObjectGuid const guid(id); guid.IsCreatureOrVehicle())
            Planner::QuestFieldExec::NoteShutBy(doing->order, guid.GetEntry());
    };
    note(Steering::WalkCreature(botAI));
    for (BlockedWay::Spot const& spot : shut)
        note(spot.id);
}

void StandFromOrderWait(PlayerbotAI* botAI, char const* why)
{
    auto* const doing = botAI ? std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data) : nullptr;
    if (!doing || !doing->order.wait.sitting)
        return;
    Player* const bot = botAI->GetBot();
    uint32 const sat = Planner::QuestFieldExec::StoodUp(doing->order, getMSTime(), false);
    if (!bot->IsStandState())
        bot->SetStandState(UNIT_STAND_STATE_STAND);
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestExec, "stand_up", why, sat / 1000.0f, {},
                       doing->questId);
}

std::shared_ptr<Planner::QuestLog::Record const> OrderRecord(Player* bot, Planner::QuestOrderRun& run)
{
    return QuestFail::Reread(QuestFailRecord::Rows(), bot->GetGUID().GetCounter(), run.fails, run.failsVersion,
                             [](std::vector<std::pair<std::uint32_t, QuestFail::Row>> const& rows)
                             { return Planner::QuestLog::Read(rows); });
}

std::shared_ptr<Planner::QuestLog::Record const> OrderRecord(PlayerbotAI* botAI, Player* bot)
{
    auto* const doing = botAI ? std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data) : nullptr;
    if (doing)
        return OrderRecord(bot, doing->order);
    return std::make_shared<Planner::QuestLog::Record const>(
        Planner::QuestLog::Read(QuestFailRecord::RowsOf(bot->GetGUID().GetCounter())));
}

bool KeepsLogRule(PlayerbotAI* botAI)
{
    return botAI && (OnOrder(botAI) || Planner::Owns(botAI) || !ObjectiveQuests::OfVisit(botAI).empty());
}

bool HolidayRuns(Quest const* quest)
{
    uint16 const event = quest->GetEventIdForQuest();
    return event && Acore::EventCalendar::IsGoverned(event) && sGameEventMgr->IsActiveEvent(event);
}

bool HolidayEnded(Quest const* quest)
{
    uint16 const event = quest->GetEventIdForQuest();
    return event && !sGameEventMgr->IsActiveEvent(event);
}

std::uint32_t YellowTakes(Player* bot)
{
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot);
    Planner::GoalApply::BotGoals const* const goals = botAI ? botAI->planner.goals.get() : nullptr;
    return goals && goals->plan ? goals->plan->route.yellowTakes : 0;
}

namespace
{
// PN22: the green rule's work left of a quest of the bot's log (QuestLogRules' GreenWork); 0 while the index builds
float HeldGreenWork(Player* bot, uint32 questId, std::uint32_t craftQuest, HeldSlots& kept)
{
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    Planner::QuestRecord const* const record = index ? index->Find(questId) : nullptr;
    // the colour first: the log's slots are read only for a green quest
    if (!record || Planner::QuestLog::GreenWork(*record, bot->GetLevel(), craftQuest, 1.0f) == 0.0f)
        return 0.0f;
    if (!kept.filled)
    {
        kept.slots.clear();
        Planner::FillSlots(bot, kept.slots);
        kept.filled = true;
    }
    for (Planner::QuestSlot const& slot : kept.slots)
        if (slot.quest == questId)
            return Planner::QuestFields::WorkLeft(*record, slot);
    return 0.0f;
}
}  // namespace

Planner::QuestLog::Held LogHeld(Player* bot, Quest const* quest)
{
    HeldSlots kept;
    return LogHeld(bot, quest, kept);
}

Planner::QuestLog::Held LogHeld(Player* bot, Quest const* quest, HeldSlots& kept)
{
    QuestStatus const status = bot->GetQuestStatus(quest->GetQuestId());
    Planner::QuestLog::Held held{.id = quest->GetQuestId(),
                                 .level = quest->GetQuestLevel(),
                                 .ready = status == QUEST_STATUS_COMPLETE,
                                 .failed = status == QUEST_STATUS_FAILED,
                                 .holidayEnded = HolidayEnded(quest),
                                 .yellowTakes = YellowTakes(bot),
                                 .craftQuest = Planner::CraftQuestOf(bot)};
    // Runs at every tick of the giver search: nothing is read unless enough yellow takes are counted
    if (!held.ready && held.yellowTakes >= Planner::QuestLog::YELLOW_TAKES_IN_REACH)
        held.greenWork = HeldGreenWork(bot, held.id, held.craftQuest, kept);
    return held;
}

namespace
{
// The offer as the one accept reads it; its repeat kinds are the quest index's (PlannerQuests.cpp FlagsOf)
Planner::QuestLog::Offer OfferOf(Player* bot, Quest const* quest, Planner::QuestIndex const* index,
                                 std::uint32_t craftQuest)
{
    Planner::QuestRecord const* record = index ? index->Find(quest->GetQuestId()) : nullptr;
    float const greenWork = record ? Planner::QuestLog::GreenWork(*record, bot->GetLevel(), craftQuest,
                                                                  Planner::QuestFields::WorkLeft(*record, {}))
                                   : 0.0f;
    // WPC44b: a quest listed for items alone is open while the bot holds them
    std::vector<std::uint32_t> supplied;
    if (record && record->impossible == Planner::ITEMS_CAUSE)
    {
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
        auto const* goals = botAI ? botAI->planner.goals.get() : nullptr;
        std::uint32_t const id = record->id;
        supplied = Planner::SuppliedOf(bot, *index, {&id, 1}, goals ? goals->path.get() : nullptr);
    }
    return {.id = quest->GetQuestId(),
            .level = quest->GetQuestLevel(),
            .repeats = (quest->IsDaily() || quest->IsWeekly() || quest->IsRepeatable()) &&
                       !(record && (record->partnerOf || record->starts)),
            .starts = record ? record->starts : 0,
            .holidayEnded = HolidayEnded(quest),
            // questing-4 QU5: and the index's race mask, which keeps a class quest version for its home's races
            .gameAllows = bot->CanTakeQuest(quest, false) &&
                          (!record ||
                           (record->AllowsRaces(bot->getRaceMask()) && Planner::StandingInReach(bot, *record, *quest) &&
                            Planner::SkillsInReach(bot, *record) && Planner::ItemsInReach(bot, *record, *quest))),
            .listed = record && Planner::ListedFor(*record, supplied),
            .greenWork = greenWork,
            .specialises = record && record->Has(Planner::QuestFlag::SPECIALISATION)};
}
}  // namespace

Planner::QuestLog::Refusal LogAccept::Refuses(Quest const* quest)
{
    if (!_built)
    {
        _built = true;
        _grayLevel = Acore::XP::GetGrayLevel(_bot->GetLevel());
        _givenUp = OrderRecord(GET_PLAYERBOT_AI(_bot), _bot)->givenUp;
        _index = Planner::Quests();
        _yellowTakes = YellowTakes(_bot);
        _craftQuest = Planner::CraftQuestOf(_bot);
        if (_objectiveQuests.empty())
            _objectiveQuests = ObjectiveQuests::OfVisit(GET_PLAYERBOT_AI(_bot));
    }
    // Where it stands at the giver decides (a follow-up an ender offers too): FarTaste::TakesIn
    // While the index builds no class quest is taken abroad
    Planner::QuestRecord const* record = _index ? _index->Find(quest->GetQuestId()) : nullptr;
    if (!Planner::FarTaste::TakesIn(_bot->GetZoneId(), _bot->getRace(), _bot->GetLevel(),
                                    quest->GetRequiredClasses() != 0,
                                    record && (record->abroadRaces & _bot->getRaceMask()), HolidayRuns(quest)))
        return Planner::QuestLog::Refusal::Abroad;
    Planner::QuestLog::Facts const facts{.grayLevel = _grayLevel,
                                         .givenUp = _givenUp,
                                         .yellowTakes = _yellowTakes,
                                         .objectiveQuests = _objectiveQuests,
                                         .craftQuest = _craftQuest};
    return Planner::QuestLog::Refuses(OfferOf(_bot, quest, _index.get(), _craftQuest), facts);
}

bool LogAccept::Allows(Quest const* quest) { return Refuses(quest) == Planner::QuestLog::Refusal::None; }

bool LogAccepts(PlayerbotAI* botAI, Player* bot, Quest const* quest)
{
    if (!KeepsLogRule(botAI))
        return !SpecialisesUnchosen(bot, quest);
    LogAccept take(bot);
    return take.Allows(quest);
}

bool SpecialisesUnchosen(Player* bot, Quest const* quest)
{
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    Planner::QuestRecord const* const record = index ? index->Find(quest->GetQuestId()) : nullptr;
    return record && record->Has(Planner::QuestFlag::SPECIALISATION) &&
           Planner::QuestLog::SpecialisesUnchosen(record->id, true, Planner::CraftQuestOf(bot));
}

bool FreeBotTakes(Player* bot, Quest const* quest)
{
    return bot->CanTakeQuest(quest, false) && bot->CanAddQuest(quest, false) && IsQuestWorthDoing(bot, quest) &&
           IsQuestCapableDoing(bot, quest) && !SpecialisesUnchosen(bot, quest);
}

bool CanInteractWithQuestGiver(Player* bot, Object* questGiver)
{
    // This is a variant of Player::CanInteractWithQuestGiver
    // that removes the distance check and keeps all other checks
    switch (questGiver->GetTypeId())
    {
        case TYPEID_UNIT:  // Player::GetNPCIfCanInteractWith
        {
            ObjectGuid guid = questGiver->GetGUID();

            // unit checks
            if (!guid)
                return false;

            if (!bot->IsInWorld() || bot->IsDuringRemoveFromWorld())
                return false;

            if (bot->IsInFlight())
                return false;

            // exist (we need look pets also for some interaction (quest/etc)
            Creature* creature = ObjectAccessor::GetCreatureOrPetOrVehicle(*bot, guid);
            if (!creature)
                return false;

            // Deathstate checks
            if (!bot->IsAlive() &&
                !(creature->GetCreatureTemplate()->type_flags & CREATURE_TYPE_FLAG_VISIBLE_TO_GHOSTS))
                return false;

            // alive or spirit healer
            if (!creature->IsAlive() &&
                !(creature->GetCreatureTemplate()->type_flags & CREATURE_TYPE_FLAG_INTERACT_WHILE_DEAD))
                return false;

            // appropriate npc type
            if (!creature->HasNpcFlag(UNIT_NPC_FLAG_QUESTGIVER))
                return false;

            // not allow interaction under control, but allow with own pets
            if (creature->GetCharmerGUID())
                return false;

            // xinef: perform better check
            if (creature->GetReactionTo(bot) <= REP_UNFRIENDLY)
                return false;

            return true;
        }
        case TYPEID_GAMEOBJECT:  // Player::GetGameObjectIfCanInteractWith
        {
            ObjectGuid guid = questGiver->GetGUID();

            if (GameObject* go = bot->GetMap()->GetGameObject(guid))
            {
                if (go->GetGoType() == GAMEOBJECT_TYPE_QUESTGIVER)
                {
                    // Players cannot interact with gameobjects that use the "Point" icon
                    if (go->GetGOInfo()->IconName == "Point")
                        return false;

                    return true;
                }
            }

            return false;
        }
        // unused for now
        // case TYPEID_PLAYER:
        //     return bot->IsAlive() && questGiver->ToPlayer()->IsAlive();
        // case TYPEID_ITEM:
        //     return bot->IsAlive();
        default:
            break;
    }
    return false;
}

bool RoomRefusesReward(Player* bot, Quest const* quest, uint32 choice)
{
    bool full = false;
    // one list of taken places for all rewards, as Player::CanRewardQuest: two that each fit alone may not both fit
    ItemPosCountVec dest;
    auto const stores = [bot, &full, &dest](uint32 itemId, uint32 count)
    {
        if (!itemId)
            return true;
        InventoryResult const result = bot->CanStoreNewItem(NULL_BAG, NULL_SLOT, dest, itemId, count);
        full = full || result == EQUIP_ERR_INVENTORY_FULL;
        return result == EQUIP_ERR_OK || result == EQUIP_ERR_INVENTORY_FULL;
    };
    if (quest->GetRewChoiceItemsCount() > 0 && choice < QUEST_REWARD_CHOICES_COUNT &&
        !stores(quest->RewardChoiceItemId[choice], quest->RewardChoiceItemCount[choice]))
        return false;
    for (uint32 i = 0; i < QUEST_REWARDS_COUNT; ++i)
        if (!stores(quest->RewardItemId[i], quest->RewardItemIdCount[i]))
            return false;
    return full;
}

bool CarriesChoice(Player* bot, Quest const* quest, uint32 choice)
{
    ItemPosCountVec dest;
    InventoryResult const result = bot->CanStoreNewItem(NULL_BAG, NULL_SLOT, dest, quest->RewardChoiceItemId[choice],
                                                        quest->RewardChoiceItemCount[choice]);
    return result == EQUIP_ERR_OK || result == EQUIP_ERR_INVENTORY_FULL;
}

uint32 AskedChoice(Player* bot, Quest const* quest)
{
    for (uint32 i = 0; i < quest->GetRewChoiceItemsCount(); ++i)
        if (CarriesChoice(bot, quest, i))
            return i;
    return 0;
}

bool RefusedBeyondRoom(Player* bot, Quest const* quest)
{
    if (!bot->CanRewardQuest(quest, false))
        return true;
    uint32 const choice = AskedChoice(bot, quest);
    return !bot->CanRewardQuest(quest, choice, false) && !RoomRefusesReward(bot, quest, choice);
}

std::optional<uint32> OutletChoice(PlayerbotAI* botAI, Quest const* quest)
{
    if (!botAI->KeepsPossessions())
        return std::nullopt;

    Player* bot = botAI->GetBot();
    AiObjectContext* context = botAI->GetAiObjectContext();
    std::vector<uint8> carried;
    for (uint8 i = 0; i < quest->GetRewChoiceItemsCount(); ++i)
    {
        if (!CarriesChoice(bot, quest, i))
            continue;

        ItemUsage const usage = AI_VALUE2(ItemUsage, "item usage", quest->RewardChoiceItemId[i]);
        if (usage == ITEM_USAGE_EQUIP || usage == ITEM_USAGE_REPLACE || usage == ITEM_USAGE_BAD_EQUIP)
            return std::nullopt;
        carried.push_back(i);
    }
    if (carried.empty())
        return std::nullopt;

    ItemAnswer::LiveReader reader(botAI);
    StatsWeightCalculator calc(bot);
    std::vector<Planner::QuestExec::RewardChoice> choices;
    for (uint8 const i : carried)
    {
        uint32 const itemId = quest->RewardChoiceItemId[i];
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(itemId);
        if (!proto)
            continue;

        uint32 const worth = WorldTravel::WorthOfUnits(reader, itemId, 0, quest->RewardChoiceItemCount[i], false);
        choices.push_back(
            {i, calc.CalculateItem(itemId, 0, botAI->FindEquipSlot(proto, NULL_SLOT, true)), proto->SellPrice, worth});
    }
    return Planner::QuestExec::PickReward(choices);
}

bool HandInRewardable(Player* bot, Quest const* quest, uint32 choice, TestConstraints::Set constraints)
{
    if (bot->CanRewardQuest(quest, choice, false))
        return true;
    return KeepsLogRule(GET_PLAYERBOT_AI(bot)) && TestConstraints::DestroysForSpace(constraints) &&
           bot->CanRewardQuest(quest, false) && RoomRefusesReward(bot, quest, choice);
}

bool HasQuestToAcceptOrReward(Player* bot, WorldObject* object, TestConstraints::Set constraints, LogAccept* take)
{
    ObjectGuid guid = object->GetGUID();
    bot->PrepareQuestMenu(guid);
    QuestMenu const& menu = bot->PlayerTalkClass->GetQuestMenu();
    if (menu.Empty())
        return false;

    for (uint8 idx = 0; idx < menu.GetMenuItemCount(); idx++)
    {
        QuestMenuItem const& item = menu.GetItem(idx);
        Quest const* quest = sObjectMgr->GetQuestTemplate(item.QuestId);
        if (!quest)
            continue;
        // A full bot's ender is sought too when the room rule makes room there (questing WQ43)
        QuestStatus const& status = bot->GetQuestStatus(item.QuestId);
        if (status == QUEST_STATUS_COMPLETE && HandInRewardable(bot, quest, AskedChoice(bot, quest), constraints))
        {
            return true;
        }
    }
    std::optional<LogAccept> own;
    if (!take && KeepsLogRule(GET_PLAYERBOT_AI(bot)))
        take = &own.emplace(bot);
    for (uint8 idx = 0; idx < menu.GetMenuItemCount(); idx++)
    {
        QuestMenuItem const& item = menu.GetItem(idx);
        Quest const* quest = sObjectMgr->GetQuestTemplate(item.QuestId);
        if (!quest || bot->GetQuestStatus(item.QuestId) != QUEST_STATUS_NONE)
            continue;

        bool const offered = take ? take->Allows(quest) && bot->CanAddQuest(quest, false) : FreeBotTakes(bot, quest);
        if (offered)
            return TestConstraints::GiverSought(false, true, constraints);
    }
    return false;
}

bool IsQuestWorthDoing(Player* bot, Quest const* quest)
{
    bool isLowLevelQuest =
        bot->GetLevel() > (bot->GetQuestLevel(quest) + sWorld->getIntConfig(CONFIG_QUEST_LOW_LEVEL_HIDE_DIFF));

    if (isLowLevelQuest)
        return false;

    if (quest->IsRepeatable())
        return false;

    if (quest->IsSeasonal() && !HolidayRuns(quest))
        return false;

    return true;
}

bool IsQuestCapableDoing(Player* bot, Quest const* quest)
{
    bool highLevelQuest = bot->GetLevel() + QUEST_MAX_LEVELS_ABOVE_BOT < bot->GetQuestLevel(quest);
    if (highLevelQuest)
        return false;

    // Elite quest and dungeon quest etc
    if (quest->GetType() != 0)
        return false;

    // now we only capable of doing solo quests
    if (quest->GetSuggestedPlayers() >= 2)
        return false;

    return true;
}

ObjectGuid FindQuestGiver(PlayerbotAI* botAI, float distanceLimit)
{
    Player* bot = botAI->GetBot();
    uint32 const now = getMSTime();
    // One accept's facts serve the whole search of a bot the log's rule covers (WQ34)
    std::optional<LogAccept> take;
    if (KeepsLogRule(botAI))
        take.emplace(bot);

    // The nearest giver of both caches that offers, on an order and off it
    std::optional<std::pair<ObjectGuid, float>> nearest;
    WorldObject* object = nullptr;  // the giver yardsTo measured, for offers
    // World PvP WP67b: closed to a bot that can be attacked there (ClosedByThreat)
    WorldPvp::Cover const cover = bot->IsPvP() ? WorldPvp::LookForCover(botAI) : WorldPvp::Cover();
    auto yardsTo = [&](ObjectGuid const& guid) -> std::optional<float>
    {
        if (Planner::GiverRefused(botAI, guid))
            return std::nullopt;

        object = ObjectAccessor::GetWorldObject(*bot, guid);
        if (!object || !object->IsInWorld())
            return std::nullopt;

        if (distanceLimit && bot->GetDistance(object) > distanceLimit)
            return std::nullopt;

        if (cover.count && WorldPvp::ClosedByThreat(botAI, cover, object))
            return std::nullopt;

        return bot->GetExactDist(object);
    };
    auto offers = [&](ObjectGuid const&)
    {
        return CanInteractWithQuestGiver(bot, object) &&
               HasQuestToAcceptOrReward(bot, object, botAI->testConstraints, take ? &*take : nullptr);
    };
    // The giver the bot walks to stays its giver, also past the limit and past a nearer one (QuestExec::GiverHeld)
    RpgMemos const& memo = botAI->rpgMemos;
    if (distanceLimit && !memo.questGiver.IsEmpty() && Planner::QuestExec::GiverHeld(memo.questGiverLastTry, now) &&
        !Planner::GiverRefused(botAI, memo.questGiver))
    {
        object = ObjectAccessor::GetWorldObject(*bot, memo.questGiver);
        if (object && object->IsInWorld() && offers(memo.questGiver))
            return memo.questGiver;
    }
    // QuestExec::TakeNearer over one cache's list (logic-cost LG7): the list is sorted by the exact distance yardsTo
    // returns, so once an entry is not nearer than the best none after it is, and no yardsTo or offers is asked of the
    // rest
    std::vector<std::pair<ObjectGuid, float>> candidates;
    auto const takeNearer = [&]()
    {
        for (auto entry = candidates.begin(); entry != candidates.end(); ++entry)
        {
            if (nearest && entry->second >= nearest->second)
                return;
            std::optional<float> const yards = yardsTo(entry->first);
            if (yards && (!nearest || *yards < nearest->second) && offers(entry->first))
                nearest.emplace(entry->first, *yards);
        }
    };
    // The lists of "possible new rpg targets" and "possible new rpg game objects" (the value's ignoreLos), in that
    // order, without the values' copies
    PossibleNewRpgTargetsValue::Candidates(bot, candidates);
    takeNearer();
    candidates.clear();
    PossibleNewRpgGameObjectsValue::Candidates(bot, true, candidates);
    takeNearer();

    return nearest ? nearest->first : ObjectGuid();
}
}  // namespace NewRpgHelpers

bool NewRpgHelpers::RealShapeshift(Player* bot)
{
    ShapeshiftForm const form = bot->GetShapeshiftForm();
    SpellShapeshiftFormEntry const* shape = form != FORM_NONE ? sSpellShapeshiftFormStore.LookupEntry(form) : nullptr;
    return form != FORM_NONE && !(shape && (shape->flags1 & SHAPESHIFT_FLAG_STANCE));
}
