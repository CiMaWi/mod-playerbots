/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "Bag.h"
#include "GearWorthInput.h"
#include "GoalInterface.h"
#include "GuildOrderAsk.h"
#include "GuildOrderBoard.h"
#include "ItemUsageValue.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "PlannerIndexViews.h"
#include "PlannerInternal.h"
#include "PlannerPool.h"
#include "PlannerQuestTrade.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "QuestPlaceGate.h"
#include "QuestTakeRules.h"
#include "RandomItemMgr.h"
#include "ReputationMgr.h"
#include "SkillPathTypes.h"
#include "StrengthRead.h"
#include "Timer.h"

// What a snapshot holds of the quests the bot could take: the one its skill path chose, the game's answer, the ones
// whose items the bags hold and the gear their rewards improve, each asked again only when what it depends on changed
namespace Planner
{
std::uint32_t TriedQuestOf(Player* bot)
{
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    GoalApply::BotGoals const* const goals = botAI ? botAI->planner.goals.get() : nullptr;
    return goals ? GoalApply::TriedQuestOf(*goals) : 0;
}

std::uint32_t CraftQuestOf(Player* bot)
{
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    GoalApply::BotGoals const* const goals = botAI ? botAI->planner.goals.get() : nullptr;
    std::uint32_t const id = goals && goals->path ? SkillPath::ReadyQuest(*goals->path) : 0;
    Quest const* const quest = id ? sObjectMgr->GetQuestTemplate(id) : nullptr;
    return quest && bot->SatisfyQuestSkill(quest, false) ? id : 0;
}

namespace
{
bool HasStanding(Player* bot, Quest const& quest)
{
    uint32 const faction = quest.GetRepObjectiveFaction();
    return !faction || bot->GetReputationMgr().GetReputation(faction) >= quest.GetRepObjectiveValue();
}
}  // namespace

bool StandingInReach(Player* bot, QuestRecord const& record, Quest const& quest)
{
    if (HasStanding(bot, quest))
        return true;
    uint32 const faction = quest.GetRepObjectiveFaction();
    TeamId const team = bot->GetTeamId(true);
    uint32 const rank = bot->GetReputationRank(faction);
    // A kill's standing, as Player::RewardReputation gives it
    auto const raises = [faction, team, rank](std::uint32_t entry)
    {
        ReputationOnKillEntry const* const kill = sObjectMgr->GetReputationOnKilEntry(entry);
        return kill && ((kill->RepFaction1 == faction && kill->RepValue1 > 0.0f && rank <= kill->ReputationMaxCap1 &&
                         (!kill->TeamDependent || team == TEAM_ALLIANCE)) ||
                        (kill->RepFaction2 == faction && kill->RepValue2 > 0.0f && rank <= kill->ReputationMaxCap2 &&
                         (!kill->TeamDependent || team == TEAM_HORDE)));
    };
    return Take::StandingInReach(record, bot->GetReputationMgr().GetReputation(faction), quest.GetRepObjectiveValue(),
                                 raises);
}

bool SkillsInReach(Player* bot, QuestRecord const& record)
{
    return !SkillBars(
        record, static_cast<std::uint8_t>(bot->GetTeamId()),
        [bot](std::uint16_t skill, std::uint16_t rank) { return bot->GetSkillValue(skill) >= rank; },
        [bot](std::uint32_t item, std::uint32_t count) { return bot->GetItemCount(item) >= count; });
}

// The game's answer (questing WQ41a, decision WQ.47): the planner reads it at any distance, on every map. The filter
// before the ask only saves work: the core refuses a quest of the other side or below its minimum level itself, and
// a grey quest (Take::IsGrey) is refused by the plan and the accept alike. A quest whose availability reads
// the world's events or states is not asked (QuestRecord::worldState, CONTRACT C3); the index walks in id order, so the
// answer is sorted. questing-4 QU5: the record's race mask is not the core's own where the index narrowed a class
// quest version to its home's races, so that test (QuestRecord::AllowsRaces, as the accept's) decides; it covers the
// side
void FillTakeable(Player* bot, Snapshot& snapshot)
{
    if (PlannerPool::IsWorkerThread())
        LOG_ERROR("playerbots", "Thread check: planner take set built on a worker");
    RowTimer const timer("planner take set");
    snapshot.takeable.clear();
    std::shared_ptr<QuestIndex const> const quests = QuestsReady() ? Quests() : nullptr;
    if (!quests)
        return;
    std::uint8_t const level = bot->GetLevel();
    std::uint32_t const races = bot->getRaceMask();
    for (QuestRecord const& record : quests->quests)
    {
        if (record.minLevel > level || record.worldState || !record.AllowsRaces(races))
            continue;
        if (Take::IsGrey(record, level, snapshot.craftQuest))
            continue;
        if (Quest const* quest = sObjectMgr->GetQuestTemplate(record.id);
            quest && bot->CanTakeQuest(quest, false) && PlaceGate::GiverOpen(bot, *quests, record) &&
            StandingInReach(bot, record, *quest) && SkillsInReach(bot, record) && ItemsInReach(bot, record, *quest))
            snapshot.takeable.push_back(record.id);
    }
}

std::vector<std::uint32_t> SuppliedOf(Player* bot, QuestIndex const& quests, std::span<std::uint32_t const> takeable,
                                      SkillPath::Path const* path)
{
    std::vector<std::uint32_t> const items = Take::BroughtItems(quests, takeable);
    if (items.empty())
        return {};
    std::vector<std::uint32_t> units(items.size());
    auto const count = [&items, &units](Item const* item)
    {
        if (!item)
            return;
        auto const found = std::lower_bound(items.begin(), items.end(), item->GetEntry());
        if (found != items.end() && *found == item->GetEntry())
            units[static_cast<std::size_t>(found - items.begin())] += item->GetCount();
    };
    for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
        count(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot));
    for (uint8 bagSlot = INVENTORY_SLOT_BAG_START; bagSlot < INVENTORY_SLOT_BAG_END; ++bagSlot)
        if (Bag const* bag = bot->GetBagByPos(bagSlot))
            for (uint32 slot = 0; slot < bag->GetBagSize(); ++slot)
                count(bag->GetItemByPos(static_cast<uint8>(slot)));
    // What it holds for a guild order's craft is not its own to hand in (guilds WGU4c)
    std::shared_ptr<GuildOrderRules::BotOrders const> const orders = Guilds::OrdersOf(bot->GetGUID().GetCounter());
    for (std::size_t i = 0; i < items.size(); ++i)
        units[i] = GuildOrderRules::OwnOf(units[i], GuildOrderRules::HeldForCrafts(*orders, items[i]));
    std::vector<std::uint32_t> supplied = Take::Supplied(
        quests, takeable, [&items, &units](std::uint32_t item)
        { return units[static_cast<std::size_t>(std::lower_bound(items.begin(), items.end(), item) - items.begin())]; },
        [path](std::uint32_t quest, std::uint32_t item)
        { return path ? SkillPath::UsedBeside(*path, quest, item) : 0u; });
    // The core completes a quest only with its price and its standing too (Player::CanCompleteQuest)
    std::erase_if(supplied,
                  [bot](std::uint32_t id)
                  {
                      Quest const* quest = sObjectMgr->GetQuestTemplate(id);
                      if (!quest)
                          return true;
                      int32 const money = quest->GetRewOrReqMoney();
                      return (money < 0 && !bot->HasEnoughMoney(-money)) || !HasStanding(bot, *quest);
                  });
    return supplied;
}

void FillSupplied(Player* bot, Snapshot& snapshot, SkillPath::Path const* path)
{
    if (PlannerPool::IsWorkerThread())
        LOG_ERROR("playerbots", "Thread check: planner supplied quests read on a worker");
    RowTimer const timer("planner supplied");
    snapshot.supplied.clear();
    if (std::shared_ptr<QuestIndex const> const quests = QuestsReady() ? Quests() : nullptr)
        snapshot.supplied = SuppliedOf(bot, *quests, snapshot.takeable, path);
}

// questing-2 QS5 (d), strength SG9 (SG.5): the lag a reward item closes on its slot (Strength::ClosedLag, in tenths of
// a weighted level; the slot is the gear worth reader's, the item's level its template's, an heirloom's the reference),
// read for the reward items of the log's quests and the takeable ones (a red or grey quest is worth nothing); per
// quest its best item, fixed or chosen, as the reward choice takes one. An item the bot may wear once it has the level
// counts: the quest is done later. questing-4 QU12: also the best item further down each one's chain
// (Take::ChainUpgrade). The worn gear is read once per fill, and each quest's items once
void FillUpgrades(Player* bot, Snapshot& snapshot)
{
    if (PlannerPool::IsWorkerThread())
        LOG_ERROR("playerbots", "Thread check: planner upgrades read on a worker");
    RowTimer const timer("planner upgrades");
    snapshot.upgrades.clear();
    snapshot.chainUpgrades.clear();
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    std::shared_ptr<QuestIndex const> const quests = QuestsReady() ? Quests() : nullptr;
    if (!botAI || !quests)
        return;
    std::vector<std::uint32_t> asked = snapshot.takeable;
    for (QuestSlot const& slot : snapshot.quests)
        if (slot.quest)
            asked.push_back(slot.quest);
    std::sort(asked.begin(), asked.end());
    asked.erase(std::unique(asked.begin(), asked.end()), asked.end());
    std::optional<GearWorth::InputReader> reader;  // set up at the first item with an equipment slot
    Strength::GearReading const worn = Strength::ReadGear(bot);
    std::vector<std::pair<std::uint32_t, std::uint32_t>>
        scored;  // (quest, the lag its best item closes, in tenths): chains share quests
    auto const lagOf = [&](QuestRecord const& record) -> std::uint32_t
    {
        for (auto const& [id, tenths] : scored)
            if (id == record.id)
                return tenths;
        Quest const* quest = sObjectMgr->GetQuestTemplate(record.id);
        if (!quest)
            return 0;
        std::uint32_t best = 0;
        auto const read = [&](uint32 item)
        {
            ItemTemplate const* proto = item ? sObjectMgr->GetItemTemplate(item) : nullptr;
            if (!proto || proto->InventoryType == INVTYPE_NON_EQUIP)
                return;
            InventoryResult const use = bot->CanUseItem(proto);
            if (use != EQUIP_ERR_OK && use != EQUIP_ERR_CANT_EQUIP_LEVEL_I)
                return;
            // The core asks a template for no armour or weapon kind; an armour's is that of the level it is worn from
            if (proto->Class == ITEM_CLASS_WEAPON && !sRandomItemMgr.CanEquipWeapon(proto, bot->getClass()))
                return;
            uint32 const wornFrom = std::max<uint32>(bot->GetLevel(), proto->RequiredLevel);
            if (proto->Class == ITEM_CLASS_ARMOR &&
                !sRandomItemMgr.CanEquipArmorKind(proto, bot->getClass(), wornFrom,
                                                  ItemUsageValue::LighterArmorFits(bot, proto, wornFrom)))
                return;
            static_assert(Strength::INVENTORY_SHIELD == INVTYPE_SHIELD &&
                          Strength::INVENTORY_HOLDABLE == INVTYPE_HOLDABLE &&
                          Strength::INVENTORY_OFF_HAND_WEAPON == INVTYPE_WEAPONOFFHAND &&
                          Strength::SLOT_MAIN_HAND == EQUIPMENT_SLOT_MAINHAND);
            if (Strength::OffHandTaken(worn.gear, proto->InventoryType))
                return;
            if (!reader)
                reader.emplace(botAI);
            if (std::optional<GearWorth::LiveInput> const input = reader->Read(proto, 0))
            {
                std::uint32_t const itemLevel =
                    proto->ScalingStatDistribution ? Strength::ReferenceItemLevel(worn.gear.level) : proto->ItemLevel;
                std::uint8_t const slot = Strength::RewardSlot(input->slots, input->slot);
                float const closed = Strength::ClosedLag(worn.gear, slot, itemLevel);
                best = std::max(best, static_cast<std::uint32_t>(std::lround(closed * Take::LAG_UNITS)));
            }
        };
        for (uint32 const item : quest->RewardItemId)
            read(item);
        for (uint32 const item : quest->RewardChoiceItemId)
            read(item);
        scored.emplace_back(record.id, best);
        return best;
    };
    for (std::uint32_t const id : asked)
    {
        QuestRecord const* record = quests->Find(id);
        if (!record || !(Take::ColourShare(Take::ColourOf(*record, snapshot.level, snapshot.craftQuest)) > 0.0f))
            continue;
        if (std::uint32_t const tenths = lagOf(*record))
            snapshot.upgrades.emplace_back(id, tenths);
        if (std::uint32_t const tenths = Take::ChainUpgrade(*quests, *record, snapshot.level, snapshot.craftQuest,
                                                            snapshot.race, snapshot.cls, lagOf))
            snapshot.chainUpgrades.emplace_back(id, tenths);
    }
}

namespace
{
// What the game's answer depends on, as the plan text names it (WQ41a): the level, the log (its quests and their
// states), the path's quest, the rewarded quests, the skills (every skill a quest asks for is a snapshot skill) and the
// standings, and the index it walks. The full pass costs more than the snapshot's other gathers together (lab13, run
// scenario-1795758758745: 628 of 839 us per snapshot), so it runs only when this key changed. What else the game
// reads (items, auras, the bot's zone or area, spells, achievements, the daily and weekly resets) waits for the next
// change, at most TAKE_ANSWER_MS (WQ41b: every answer has an exit), or an order's end at a giver (AskTakesAgain); the
// accept at the giver stays the authority
constexpr uint32 TAKE_ANSWER_MS = 5 * MINUTE * IN_MILLISECONDS;

std::uint64_t TakeKey(Player* bot, Snapshot const& snapshot, QuestIndex const* quests)
{
    std::uint64_t key = 14695981039346656037ull;  // FNV-1a over 64-bit words
    auto const mix = [&key](std::uint64_t value)
    {
        key ^= value;
        key *= 1099511628211ull;
    };
    mix(reinterpret_cast<std::uintptr_t>(quests));
    mix(snapshot.level);
    mix(snapshot.craftQuest);  // a grey one is asked for as soon as the path has it ready
    for (QuestSlot const& slot : snapshot.quests)
        mix((static_cast<std::uint64_t>(slot.quest) << 32) | slot.state);
    mix(snapshot.rewardedQuests.size());
    for (std::uint32_t const quest : snapshot.rewardedQuests)
        mix(quest);
    for (Skill const& skill : snapshot.skills)
        mix((static_cast<std::uint64_t>(skill.id) << 16) | skill.value);
    for (auto const& [listId, faction] : bot->GetReputationMgr().GetStateList())
        mix((static_cast<std::uint64_t>(faction.ID) << 32) | static_cast<std::uint32_t>(faction.Standing));
    return key;
}

}  // namespace

void AnswerTakes(Player* bot, Snapshot& snapshot, GoalApply::BotGoals& goals)
{
    std::shared_ptr<QuestIndex const> const quests = QuestsReady() ? Quests() : nullptr;
    std::uint64_t key = 0;
    {
        RowTimer const timer("planner take key");
        key = TakeKey(bot, snapshot, quests.get());
    }
    uint32 const nowMs = getMSTime();
    if (key == goals.takeKey && getMSTimeDiff(goals.takeMs, nowMs) < TAKE_ANSWER_MS)
    {
        snapshot.takeable = goals.takeable;
        return;
    }
    FillTakeable(bot, snapshot);
    goals.takeKey = key;
    goals.takeMs = nowMs;
    goals.takeable = snapshot.takeable;
}

namespace
{
// What the reward upgrades depend on: the level, the path's quest, the worn items, the quests asked (the log's and the
// takeable). The earn rate and the proficiencies wait for the next change, at most TAKE_ANSWER_MS
std::uint64_t UpgradeKey(Player* bot, Snapshot const& snapshot)
{
    std::uint64_t key = 14695981039346656037ull;  // FNV-1a over 64-bit words
    auto const mix = [&key](std::uint64_t value)
    {
        key ^= value;
        key *= 1099511628211ull;
    };
    mix(snapshot.level);
    mix(snapshot.craftQuest);  // its colour's share
    for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
    {
        Item const* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
        mix(item ? (static_cast<std::uint64_t>(item->GetEntry()) << 32) |
                       static_cast<std::uint32_t>(item->GetInt32Value(ITEM_FIELD_RANDOM_PROPERTIES_ID))
                 : 0);
    }
    for (QuestSlot const& slot : snapshot.quests)
        mix(slot.quest);
    mix(snapshot.takeable.size());
    for (std::uint32_t const quest : snapshot.takeable)
        mix(quest);
    return key;
}

}  // namespace

void AnswerUpgrades(Player* bot, Snapshot& snapshot, GoalApply::BotGoals& goals)
{
    std::uint64_t const key = UpgradeKey(bot, snapshot);
    uint32 const nowMs = getMSTime();
    if (key == goals.upgradeKey && getMSTimeDiff(goals.upgradeMs, nowMs) < TAKE_ANSWER_MS)
    {
        snapshot.upgrades = goals.upgrades;
        snapshot.chainUpgrades = goals.chainUpgrades;
        return;
    }
    FillUpgrades(bot, snapshot);
    goals.upgradeKey = key;
    goals.upgradeMs = nowMs;
    goals.upgrades = snapshot.upgrades;
    goals.chainUpgrades = snapshot.chainUpgrades;
}
void AskTakesAgain(PlayerbotAI* botAI)
{
    if (botAI && botAI->planner.goals)
        botAI->planner.goals->takeKey = 0;
}
}  // namespace Planner
