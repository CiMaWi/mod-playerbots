/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "AttackersValue.h"

#include "CellImpl.h"
#include "CombatTarget.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "NewRpgInfo.h"
#include "NewRpgSoughtTarget.h"
#include "Playerbots.h"
#include "ReputationMgr.h"
#include "ServerFacade.h"

GuidVector AttackersValue::Calculate()
{
    std::unordered_set<Unit*> targets;

    GuidVector result;
    if (!botAI->AllowActivity(ALL_ACTIVITY))
        return result;

    AddAttackersOf(bot, targets);

    if (Group* group = bot->GetGroup())
        AddAttackersOf(group, targets);

    RemoveNonThreating(targets);

    // prioritized target
    GuidVector prioritizedTargets = AI_VALUE(GuidVector, "prioritized targets");
    for (ObjectGuid target : prioritizedTargets)
    {
        Unit* unit = botAI->GetUnit(target);
        if (unit && IsValidTarget(unit, bot))
            targets.insert(unit);
    }
    if (Group* group = bot->GetGroup())
    {
        ObjectGuid skullGuid = group->GetTargetIcon(7);
        Unit* skullTarget = botAI->GetUnit(skullGuid);
        if (skullTarget && IsValidTarget(skullTarget, bot))
            targets.insert(skullTarget);
    }

    for (Unit* unit : targets)
        result.push_back(unit->GetGUID());

    if (bot->duel && bot->duel->Opponent)
        result.push_back(bot->duel->Opponent->GetGUID());

    // players are never on threat lists: add valid enemy players in arenas, and within 40 yd in battlegrounds (the
    // distance an idle bot picks enemy players from)
    if (bot->InBattleground())
    {
        GuidVector possibleTargets = AI_VALUE(GuidVector, "possible targets");
        for (ObjectGuid const guid : possibleTargets)
        {
            Unit* unit = botAI->GetUnit(guid);
            if (unit && unit->IsPlayer() && IsValidTarget(unit, bot) &&
                (bot->InArena() || bot->IsWithinDist(unit, 40.0f)))
                result.push_back(unit->GetGUID());
        }
    }

    // The bits (CF.88, CF.169 (1)): a unit of this scan free of every control the predicate reads; one under a
    // control damage breaks, or the bot's own such control on its way (NoteHeld)
    bool const wasFree = freeEnemy;
    uint32 const nowMs = getMSTime();
    freeEnemy = false;
    heldEnemy = EngineRules::HeldNoteLive(heldNoteMs, heldNoteSpan, nowMs);
    for (ObjectGuid const guid : result)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (!unit)
            continue;
        bool const held = CombatTarget::BreakableControl(botAI, unit);
        heldEnemy = heldEnemy || held;
        freeEnemy = freeEnemy || EngineRules::FreeOfControl(held, unit->HasUnitState(UNIT_STATE_ISOLATED));
        if (freeEnemy && heldEnemy)
            break;
    }
    if (freeEnemy && !wasFree)
        freeOnMs = nowMs;

    return result;
}

bool AttackersValue::FreeEnemy(PlayerbotAI* botAI)
{
    AttackersValue* value =
        dynamic_cast<AttackersValue*>(botAI->GetAiObjectContext()->GetValue<GuidVector>("attackers"));
    if (!value)
        return false;
    value->Get();
    return value->freeEnemy;
}

namespace
{
AttackersValue* AttackersOf(PlayerbotAI* botAI)
{
    return dynamic_cast<AttackersValue*>(botAI->GetAiObjectContext()->GetValue<GuidVector>("attackers"));
}
}  // namespace

bool AttackersValue::HeldAndFree(PlayerbotAI* botAI)
{
    AttackersValue* value = AttackersOf(botAI);
    if (!value)
        return false;
    value->Get();
    return value->heldEnemy && value->freeEnemy;
}

int64 AttackersValue::StoredFreeAge(PlayerbotAI* botAI, uint32 nowMs)
{
    AttackersValue* value = botAI ? AttackersOf(botAI) : nullptr;
    if (!value || !value->freeEnemy)
        return -1;
    return getMSTimeDiff(value->freeOnMs, nowMs);
}

void AttackersValue::StoredBits(PlayerbotAI* botAI, bool& heldBit, bool& freeBit)
{
    AttackersValue* value = botAI ? AttackersOf(botAI) : nullptr;
    heldBit = value && value->heldEnemy;
    freeBit = value && value->freeEnemy;
}

void AttackersValue::NoteHeld(PlayerbotAI* botAI, uint32 castMs)
{
    if (AttackersValue* value = AttackersOf(botAI))
    {
        value->heldEnemy = true;
        value->heldNoteMs = getMSTime();
        value->heldNoteSpan = castMs + EngineRules::HELD_NOTE_GRACE_MS;
    }
}

void AttackersValue::AddAttackersOf(Group* group, std::unordered_set<Unit*>& targets)
{
    Group::MemberSlotList const& groupSlot = group->GetMemberSlots();
    for (Group::member_citerator itr = groupSlot.begin(); itr != groupSlot.end(); itr++)
    {
        Player* member = ObjectAccessor::FindPlayer(itr->guid);
        if (!member || !member->IsAlive() || member == bot || member->GetMapId() != bot->GetMapId() ||
            ServerFacade::instance().GetDistance2d(bot, member) > sPlayerbotAIConfig.SightDistance)
            continue;

        AddAttackersOf(member, targets);
    }
}

struct AddGuardiansHelper
{
    explicit AddGuardiansHelper(std::vector<Unit*>& units) : units(units) {}

    void operator()(Unit* target) const { units.push_back(target); }

    std::vector<Unit*>& units;
};

void AttackersValue::AddAttackersOf(Player* player, std::unordered_set<Unit*>& targets)
{
    if (!player || !player->IsInWorld() || player->IsBeingTeleported())
        return;

    for (auto const& [guid, ref] : player->GetThreatMgr().GetThreatenedByMeList())
    {
        Unit* attacker = ref->GetOwner();
        if (!attacker)
            continue;

        if (player->IsValidAttackTarget(attacker) && player->GetDistance2d(attacker) < sPlayerbotAIConfig.SightDistance)
            targets.insert(attacker);
    }
}

void AttackersValue::RemoveNonThreating(std::unordered_set<Unit*>& targets)
{
    for (std::unordered_set<Unit*>::iterator tIter = targets.begin(); tIter != targets.end();)
    {
        Unit* unit = *tIter;
        if (bot->GetMapId() != unit->GetMapId() || !hasRealThreat(unit) || !IsValidTarget(unit, bot))
        {
            std::unordered_set<Unit*>::iterator tIter2 = tIter;
            ++tIter;
            targets.erase(tIter2);
        }
        else
            ++tIter;
    }
}

bool AttackersValue::hasRealThreat(Unit* attacker)
{
    // A controlled unit stays an attacker like any other (CF.88): the predicate and the picks leave it alone
    return attacker && attacker->IsInWorld() && attacker->IsAlive() && !attacker->IsFriendlyTo(bot);
}

bool AttackersValue::IsPossibleTarget(Unit* attacker, Player* bot, float /*range*/)
{
    return CombatTarget::PossibleRefusal(attacker, bot) == EngineRules::Refusal::None;
}

bool AttackersValue::IsValidTarget(Unit* attacker, Player* bot)
{
    return CombatTarget::ValidRefusal(attacker, bot) == EngineRules::Refusal::None;
}

bool PossibleAddsValue::Calculate()
{
    GuidVector possible = botAI->GetAiObjectContext()->GetValue<GuidVector>("possible targets no los")->Get();
    GuidVector attackers = botAI->GetAiObjectContext()->GetValue<GuidVector>("attackers")->Get();

    for (ObjectGuid const guid : possible)
    {
        if (find(attackers.begin(), attackers.end(), guid) != attackers.end())
            continue;
        Unit* add = botAI->GetUnit(guid);
        if (!add || !add->IsInWorld() || add->IsDuringRemoveFromWorld())
            continue;

        if (!add->GetTarget() && !add->GetThreatMgr().GetLastVictim() && add->IsHostileTo(bot))
        {
            for (ObjectGuid const attackerGUID : attackers)
            {
                Unit* attacker = botAI->GetUnit(attackerGUID);
                if (!attacker)
                    continue;

                float dist = ServerFacade::instance().GetDistance2d(attacker, add);
                if (ServerFacade::instance().IsDistanceLessOrEqualThan(dist, sPlayerbotAIConfig.AoeRadius * 1.5f))
                    continue;

                if (ServerFacade::instance().IsDistanceLessOrEqualThan(dist, sPlayerbotAIConfig.AggroDistance))
                    return true;
            }
        }
    }

    return false;
}
