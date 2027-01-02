/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GroupIntentsBot.h"

#include <algorithm>
#include <memory>

#include "BotTactics.h"
#include "GroupClaims.h"
#include "MatchTrace.h"
#include "MatchTraceRules.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "ThreatManager.h"
#include "Timer.h"

namespace
{
GroupClaims::Store& StoreOf(PlayerbotAI* botAI)
{
    if (!botAI->groupClaims)
        botAI->groupClaims = std::make_unique<GroupClaims::Store>();
    return *botAI->groupClaims;
}

// A goal begun or confirmed; a traced arena keeps a new one
void WriteGoal(PlayerbotAI* botAI, GroupClaims::Intent intent, ObjectGuid unit,
               uint32 keepMs = GroupClaims::INTENT_KEEP_MS)
{
    if (StoreOf(botAI).WriteIntent(intent, unit.GetRawValue(), getMSTime(), keepMs))
        MatchTrace::OnClaim(botAI->GetBot(), MatchTraceRules::ClaimIndex(intent), unit, 0);
}
}  // namespace

Unit* GroupIntents::EnemyPlayerOf(Player* reader, Player* player)
{
    if (!player->IsInCombat())
        return nullptr;

    auto const fights = [reader, player](Unit* unit)
    {
        return unit && unit->IsPlayer() && ReachRule::InReach(reader, unit) && unit->IsAlive() &&
               !player->IsInSameRaidWith(unit->ToPlayer()) && player->IsValidAttackTarget(unit);
    };
    if (Unit* const selected = player->GetSelectedUnit(); fights(selected))
        return selected;
    Unit* const victim = player->GetVictim();
    return fights(victim) ? victim : nullptr;
}

ObjectGuid GroupIntents::FoughtBy(Player* reader, Player* member)
{
    if (IsRealPlayer(member) || IsSelfBot(member))
    {
        Unit* const enemy = EnemyPlayerOf(reader, member);
        return enemy ? enemy->GetGUID() : ObjectGuid::Empty;
    }
    PlayerbotAI* const memberAI = GET_PLAYERBOT_AI(member);
    GroupClaims::Goal const* const goal =
        memberAI && memberAI->groupClaims ? memberAI->groupClaims->IntentOf(GroupClaims::Intent::Target, getMSTime())
                                          : nullptr;
    return goal ? ObjectGuid(goal->unit) : ObjectGuid::Empty;
}

Unit* GroupIntents::CreatureFoughtBy(Player* reader, Player* person)
{
    if (!person->IsInCombat())
        return nullptr;
    if (Unit* const victim = person->GetVictim())
        return victim->IsCreature() && victim->IsAlive() ? victim : nullptr;
    Unit* const selected = person->GetSelectedUnit();
    return selected && selected->IsCreature() && ReachRule::InReach(reader, selected) && selected->IsAlive() &&
                   selected->GetThreatMgr().IsThreatenedBy(person, true)
               ? selected
               : nullptr;
}

void GroupIntents::WriteTarget(PlayerbotAI* botAI, Unit* enemy)
{
    if (enemy)
    {
        if (botAI->GetBot()->GetGroup())
            WriteGoal(botAI, GroupClaims::Intent::Target, enemy->GetGUID());
    }
    else if (botAI->groupClaims)
        botAI->groupClaims->EndIntent(GroupClaims::Intent::Target, GroupClaims::IntentEnd::Dropped);
}

void GroupIntents::WriteBurst(PlayerbotAI* botAI, Unit* enemy, uint32 shownMs)
{
    if (enemy && botAI->GetBot()->GetGroup())
        WriteGoal(botAI, GroupClaims::Intent::Burst, enemy->GetGUID(), std::max(shownMs, GroupClaims::INTENT_KEEP_MS));
}

void GroupIntents::WriteHold(PlayerbotAI* botAI, Unit* healer)
{
    constexpr uint32 KEEP_MS = 1000;  // it is confirmed four times a second; the press claims the control by itself
    if (healer)
        WriteGoal(botAI, GroupClaims::Intent::Hold, healer->GetGUID(), KEEP_MS);
    else if (botAI->groupClaims)
        botAI->groupClaims->EndIntent(GroupClaims::Intent::Hold, GroupClaims::IntentEnd::Dropped);
}

GroupClaims::Goal const* GroupIntents::GoalOf(Player* member, GroupClaims::Intent intent)
{
    PlayerbotAI* const memberAI = GET_PLAYERBOT_AI(member);
    return memberAI && memberAI->groupClaims ? memberAI->groupClaims->IntentOf(intent, getMSTime()) : nullptr;
}

void GroupIntents::WriteProtect(PlayerbotAI* botAI, Unit* mate)
{
    if (mate && botAI->GetBot()->GetGroup())
        WriteGoal(botAI, GroupClaims::Intent::Protect, mate->GetGUID());
}

void GroupIntents::WriteRetreat(PlayerbotAI* botAI, Unit* mate, uint32 keepMs)
{
    if (botAI->GetBot()->GetGroup())
        WriteGoal(botAI, GroupClaims::Intent::Retreat, mate ? mate->GetGUID() : ObjectGuid::Empty, keepMs);
}

bool GroupIntents::ProtectedByMate(PlayerbotAI* botAI, Unit const* mate)
{
    using GroupClaims::Intent;
    Player* const bot = botAI->GetBot();
    uint32 const nowMs = getMSTime();
    for (Player* member : ReachRule::MembersInReach(bot))
    {
        PlayerbotAI* const memberAI = member != bot && member->IsAlive() ? GET_PLAYERBOT_AI(member) : nullptr;
        if (!memberAI || !memberAI->groupClaims)
            continue;
        GroupClaims::Goal const* const goal = memberAI->groupClaims->IntentOf(Intent::Protect, nowMs);
        if (goal && goal->unit == mate->GetGUID().GetRawValue() &&
            !GroupClaims::MissesGoal(bot->GetGUID().GetCounter(), member->GetGUID().GetCounter(), Intent::Protect,
                                     *goal, botAI->GetBotSkill().GetSkillNoticeMissPercent(), botAI->IsSkillExempt()))
            return true;
    }
    return false;
}

uint32 GroupIntents::Seen::MatesOn(ObjectGuid enemy) const
{
    return static_cast<uint32>(
        std::count_if(mates.begin(), mates.begin() + count, [enemy](Mate const& mate) { return mate.enemy == enemy; }));
}

bool GroupIntents::Seen::BurstOn(ObjectGuid enemy) const
{
    return std::any_of(mates.begin(), mates.begin() + count,
                       [enemy](Mate const& mate) { return mate.burst && mate.enemy == enemy; });
}

GroupIntents::Seen GroupIntents::Read(PlayerbotAI* botAI)
{
    using GroupClaims::Intent;
    Seen seen;
    Player* const bot = botAI->GetBot();
    if (!bot->GetGroup())
        return seen;

    uint32 const nowMs = getMSTime();
    uint32 const missPercent = botAI->GetBotSkill().GetSkillNoticeMissPercent();
    bool const exempt = botAI->IsSkillExempt();
    uint64 const reader = bot->GetGUID().GetCounter();
    for (Player* member : ReachRule::MembersInReach(bot))
    {
        bool const human = IsRealPlayer(member) || IsSelfBot(member);
        seen.hasHuman = seen.hasHuman || human;
        if (member == bot || seen.count >= seen.mates.size() || !member->IsAlive())
            continue;
        if (human)
        {
            Unit* const enemy = EnemyPlayerOf(bot, member);
            seen.mates[seen.count++] = {enemy ? enemy->GetGUID() : ObjectGuid::Empty, member->GetGUID(), false};
            continue;
        }

        PlayerbotAI* const memberAI = GET_PLAYERBOT_AI(member);
        if (!memberAI || !memberAI->groupClaims)
            continue;
        GroupClaims::Store const& store = *memberAI->groupClaims;
        uint64 const mate = member->GetGUID().GetCounter();
        GroupClaims::Goal const* const target = store.IntentOf(Intent::Target, nowMs);
        if (!target || GroupClaims::MissesGoal(reader, mate, Intent::Target, *target, missPercent, exempt))
            continue;
        GroupClaims::Goal const* const burst = store.IntentOf(Intent::Burst, nowMs);
        seen.mates[seen.count++] = {
            ObjectGuid(target->unit), ObjectGuid::Empty,
            burst && burst->unit == target->unit &&
                !GroupClaims::MissesGoal(reader, mate, Intent::Burst, *burst, missPercent, exempt)};
    }
    return seen;
}
