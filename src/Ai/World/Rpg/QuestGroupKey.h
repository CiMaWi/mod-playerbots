/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTGROUPKEY_H
#define _PLAYERBOT_QUESTGROUPKEY_H

#include <cstdint>
#include <vector>

#include "GoalModel.h"
#include "PlannerSnapshot.h"
#include "QuestExecRules.h"
#include "QuestFields.h"
#include "QuestIndex.h"
#include "QuestOrderTypes.h"
#include "QuestPlanTypes.h"

// Groups and guilds WS17b (plan 3.11 point 1, WS.48): what of a member's inputs marks its group's shared plan old, as
// one key (QuestGroupBoard::Write). Its level, map and zone, each quest's state and its objectives open or done,
// its given-up and set-aside quests, its node memory (dry, shut, emptied, danger) and its sickness. Not its place, a
// counter that stays open or its running order's node: walking and a credit short of an objective's count ask no new
// plan (run 1 of WS13a-2: idle members' moments asked a plan each). Pure; tests/quest-group-rules-selftest.cpp
// proves it
namespace Planner
{
namespace QuestGroupKey
{
class Mix
{
public:
    void operator()(std::uint64_t value) { _key = (_key ^ value) * 1099511628211ull; }
    std::uint64_t Key() const { return _key; }

private:
    std::uint64_t _key = 1469598103934665603ull;
};

// The quest's worked objectives still open (bit i: QuestExec::ObjectiveAt(quest, i)); 0 for a complete quest
inline std::uint32_t OpenObjectives(QuestRecord const& quest, QuestSlot const& slot)
{
    if (slot.state & QuestPlan::SLOT_COMPLETE)
        return 0;
    std::uint32_t open = 0;
    for (std::uint32_t at = 0; at < QuestExec::ObjectiveCount(quest) && at < 32; ++at)
        if (QuestFields::Detail::Worked(quest, at) &&
            QuestFields::Detail::LeftOf(QuestExec::ObjectiveAt(quest, at), slot) > 0)
            open |= 1u << at;
    return open;
}

inline void MixDanger(Mix& mix, Goals::Situation const& situation)
{
    for (DangerNode const& entry : situation.remembered.danger)
    {
        mix(entry.node);
        mix(entry.strength);
        mix(entry.level);
    }
    mix(situation.remembered.danger.size());
    for (std::uint32_t const creature : situation.remembered.creatures)
        mix(creature);
    mix(situation.remembered.creatures.size());
}

// `index`: the published quest index, which knows each objective's count; a quest it lacks (or no index) counts by
// its state alone
inline std::uint64_t InputsKey(Snapshot const& snapshot, Goals::Situation const& situation, QuestIndex const* index)
{
    Mix mix;
    mix(snapshot.level);
    mix(snapshot.position.map);
    mix(snapshot.zone);
    for (QuestSlot const& slot : snapshot.quests)
    {
        mix(slot.quest);
        mix(slot.state);
        QuestRecord const* const quest = index ? index->Find(slot.quest) : nullptr;
        mix(quest ? OpenObjectives(*quest, slot) : 0xffffffffull);
    }
    mix(snapshot.quests.size());
    for (std::uint32_t const quest : situation.givenUpQuests)
        mix(quest);
    mix(situation.givenUpQuests.size());
    for (std::uint32_t const quest : situation.setAsideQuests)
        mix(quest);
    mix(situation.setAsideQuests.size());
    for (std::uint32_t const quest : situation.companyQuests)
        mix(quest);
    mix(situation.companyQuests.size());
    for (std::uint32_t const node : situation.remembered.dry)
        mix(node);
    mix(situation.remembered.dry.size());
    for (std::uint32_t const node : situation.remembered.shut)
        mix(node);
    mix(situation.remembered.shut.size());
    for (std::uint32_t const node : situation.remembered.lone)
        mix(node);
    mix(situation.remembered.lone.size());
    for (EmptiedNode const& emptied : situation.remembered.emptied)
        mix(emptied.node);
    mix(situation.remembered.emptied.size());
    // Groups-guilds WS16d-3: a member's new danger entry marks the plan old, so the group's next plan weighs it (the
    // stop the member alone does not hold becomes a party stop)
    MixDanger(mix, situation);
    mix(situation.sickSafePlace ? 1 : 0);
    mix(situation.onlyQuest);  // CN.74: its needs are that quest's alone while set
    // Groups-guilds WS18g (WS.65): the errands due (Goals::GroupErrandsOf's bits), not the free slots: a due errand
    // asks the group's service stop and its end lets the plan go on; every loot would replan by the counts
    mix(Goals::GroupErrandsOf(snapshot, situation).due);
    return mix.Key();
}

// The part of the danger entries and of the creatures' alone (Write: a new entry marks the plan old on a fetch too)
inline std::uint64_t DangerKey(Goals::Situation const& situation)
{
    Mix mix;
    MixDanger(mix, situation);
    return mix.Key();
}

// Logic cost LI19: a member's share of its group's plan as one key: its stops in order, whom to wait for and the quests
// it takes from others; no walk time, stay or worth, which drift with each estimate
template <typename Shared>
std::uint64_t ShareKey(std::vector<QuestOrder> const& orders, std::uint32_t wait, std::uint32_t waitNode,
                       std::uint32_t away, Shared const& quests)
{
    Mix mix;
    for (QuestOrder const& order : orders)
    {
        mix(static_cast<std::uint64_t>(order.word));
        mix(order.mapId);
        mix(order.node ? order.node : order.cell);
    }
    mix(orders.size());
    mix(wait);
    mix(waitNode);
    mix(away);
    for (auto const& shared : quests)
    {
        mix(shared.quest);
        mix(shared.holder);
    }
    mix(quests.size());
    return mix.Key();
}
}  // namespace QuestGroupKey
}  // namespace Planner

#endif
