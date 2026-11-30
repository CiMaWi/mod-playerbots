/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GrindTargetValue.h"

#include <memory>

#include "Awareness.h"
#include "KillValues.h"
#include "NewRpgInfo.h"
#include "NewRpgHelpers.h"
#include "Playerbots.h"
#include "ReputationMgr.h"
#include "ServerFacade.h"
#include "SharedDefines.h"
#include "Timer.h"
#include "WorldLog.h"

namespace
{
// How often grind asks whether the bot's log changed since its kill values were built (questing-2 QS25b)
constexpr uint32 VALUES_CHECK_MS = 5000;
}  // namespace

Unit* GrindTargetValue::Calculate()
{
    KeepValues();
    uint32 memberCount = 1;
    Group* group = bot->GetGroup();
    if (group)
        memberCount = group->GetMembersCount();

    Unit* target = nullptr;
    uint32 assistCount = 0;
    while (!target && assistCount < memberCount)
    {
        target = FindTargetForGrinding(assistCount++);
    }

    return target;
}

Unit* GrindTargetValue::FindTargetForGrinding(uint32 assistCount)
{
    Group* group = bot->GetGroup();
    Player* master = GetMaster();

    if (master && (master == bot || master->GetMapId() != bot->GetMapId() || master->IsBeingTeleported() ||
                   !GET_PLAYERBOT_AI(master)))
        master = nullptr;

    GuidVector attackers = context->GetValue<GuidVector>("attackers")->Get();
    for (ObjectGuid const guid : attackers)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (!unit || !unit->IsAlive())
            continue;

        return unit;
    }

    GuidVector targets = *context->GetValue<GuidVector>("possible targets");
    if (targets.empty())
        return nullptr;

    std::shared_ptr<Planner::QuestFields::KillValues const> const values = botAI->planner.killValues;
    float distance = 0.0f;
    bool valued = false;
    Unit* result = nullptr;
    NewRpgInfo::DoQuest const* const quest = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data);
    bool const onOrder = quest && quest->order;
    bool const judged = !bot->InBattleground();

    for (ObjectGuid const guid : targets)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (!unit)
            continue;

        if (!unit->IsInWorld() || unit->IsDuringRemoveFromWorld())
            continue;

        if (unit->ToCreature() && !unit->ToCreature()->GetCreatureTemplate()->lootid &&
            bot->GetReactionTo(unit) >= REP_NEUTRAL)
            continue;

        if (!bot->IsHostileTo(unit) && unit->GetNpcFlags() != UNIT_NPC_FLAG_NONE)
            continue;

        if (!bot->isHonorOrXPTarget(unit))
            continue;

        if (abs(bot->GetPositionZ() - unit->GetPositionZ()) > INTERACTION_DISTANCE)
            continue;

        if (!bot->InBattleground() && GetTargetingPlayerCount(unit) > assistCount)
            continue;

        // if (!bot->InBattleground() && master && master->GetDistance(unit) >= sPlayerbotAIConfig.GrindDistance &&
        // !sRandomPlayerbotMgr.IsRandomBot(bot)) continue;

        // Bots in bot-groups no have a more limited range to look for grind target
        if (!bot->InBattleground() && master && botAI->HasStrategy("follow", BotState::BOT_STATE_NON_COMBAT) &&
            ServerFacade::instance().GetDistance2d(master, unit) > sPlayerbotAIConfig.LootDistance)
        {
            if (botAI->HasStrategy("debug grind", BotState::BOT_STATE_NON_COMBAT))
                botAI->TellMaster(chat->FormatWorldobject(unit) + " ignored (far from master).");
            continue;
        }

        if (!bot->IsWithinLOSInMap(unit))
        {
            continue;
        }

        bool inactiveGrindStatus =
            botAI->rpgInfo.GetStatus() != RPG_WANDER_RANDOM && botAI->rpgInfo.GetStatus() != RPG_IDLE;

        float aggroRange = 30.0f;
        if (unit->ToCreature())
            aggroRange = std::min(30.0f, unit->ToCreature()->GetAggroRange(bot) + 10.0f);
        bool outOfAggro = unit->ToCreature() && bot->GetDistance(unit) > aggroRange;
        bool const hasValue = values && unit->ToCreature() &&
                              values->Of(Planner::FieldKind::Creature, unit->GetEntry()) > 0.0f;
        // questing WQ20: a bot on an order takes a quest target beyond aggro reach only by its executor's rule (the
        // order's place, the way's allowance); what comes at it is fought as before. Questing-2 QS25b: off an order,
        // beyond aggro reach only a kind worth something to the bot's quests
        if (inactiveGrindStatus && outOfAggro && (onOrder || !hasValue))
            continue;

        // Grind's order (QS.25): a kind with a value first, then the nearest, to the bot or in a group to the nearest
        // living member
        float newDistance = 0.0f;
        bool measured = false;
        if (group)
        {
            Group::MemberSlotList const& groupSlot = group->GetMemberSlots();
            for (Group::member_citerator itr = groupSlot.begin(); itr != groupSlot.end(); itr++)
            {
                Player* member = ObjectAccessor::FindPlayer(itr->guid);
                if (!member || !member->IsAlive())
                    continue;

                float const d = member->GetDistance(unit);
                if (!measured || d < newDistance)
                {
                    newDistance = d;
                    measured = true;
                }
            }
        }
        else
        {
            newDistance = bot->GetDistance(unit);
            measured = true;
        }

        if (!measured || (result && !Planner::QuestFields::GrindBefore(hasValue, newDistance, valued, distance)))
            continue;

        // AW14: only a candidate that would win is judged; a fight the bot's side cannot take is left (outside a
        // battleground, which has no rule of its own)
        if (judged && !Takes(unit))
            continue;

        distance = newDistance;
        valued = hasValue;
        result = unit;
    }

    if (result)
        NotePick(result, valued);
    return result;
}

// Questing-2 QS25b: the kill values kept fresh off an order too (on one, the order's count also builds them), the log
// read at most every VALUES_CHECK_MS and the values built anew only when it changed
void GrindTargetValue::KeepValues()
{
    uint32 const now = getMSTime();
    if (_valuesCheckMs && getMSTimeDiff(_valuesCheckMs, now) < VALUES_CHECK_MS)
        return;
    _valuesCheckMs = now;
    NewRpgHelpers::KeepLogKillValues(botAI, bot, _valuesLog);
}

// Questing-2 QS25b: `decision target grind <value|plain>`, the creature entry as its value, when grind's pick changes
// to another target: `value` when its kind is worth something to the bot's quests
void GrindTargetValue::NotePick(Unit* unit, bool valued)
{
    uint64 const guid = unit->GetGUID().GetRawValue();
    if (guid == _pickRow)
        return;
    _pickRow = guid;
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Target, "grind", valued ? "value" : "plain",
                       static_cast<float>(unit->GetEntry()));
}

// Awareness::JudgeTarget's answer (INTERFACE.md §3.8): take, or leave with its reason. A candidate the picture does
// not hold is left this tick without a row (AW.4: what is unknown never makes an answer bolder); a left one writes
// `decision target left <strong|many>`, the fight's strength as its value, at most once per candidate and minute
bool GrindTargetValue::Takes(Unit* unit)
{
    uint64 const guid = unit->GetGUID().GetRawValue();
    AwarenessRules::TargetAnswer const answer = Awareness::JudgeTarget(botAI, guid);
    if (answer.take)
        return true;

    if (answer.reason == AwarenessRules::TargetReason::Unknown)
        return false;

    std::time_t const now = std::time(nullptr);
    auto const last = _leftRows.find(guid);
    if (!AwarenessRules::RowDue(last == _leftRows.end() ? 0 : static_cast<std::int64_t>(last->second), now))
        return false;

    std::erase_if(_leftRows, [now](auto const& row) { return AwarenessRules::RowDue(row.second, now); });
    _leftRows[guid] = now;
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Target, "left", AwarenessRules::Word(answer.reason),
                       static_cast<float>(answer.weight) / 1000.0f);
    return false;
}

uint32 GrindTargetValue::GetTargetingPlayerCount(Unit* unit)
{
    Group* group = bot->GetGroup();
    if (!group)
        return 0;

    uint32 count = 0;
    Group::MemberSlotList const& groupSlot = group->GetMemberSlots();
    for (Group::member_citerator itr = groupSlot.begin(); itr != groupSlot.end(); itr++)
    {
        Player* member = ObjectAccessor::FindPlayer(itr->guid);
        if (!member || !member->IsAlive() || member == bot)
            continue;

        PlayerbotAI* botAI = GET_PLAYERBOT_AI(member);
        if ((botAI && *botAI->GetAiObjectContext()->GetValue<Unit*>("current target") == unit) ||
            (!botAI && member->GetTarget() == unit->GetGUID()))
            ++count;
    }

    return count;
}
