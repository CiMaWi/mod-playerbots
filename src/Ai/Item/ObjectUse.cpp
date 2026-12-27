/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ObjectUse.h"

#include <array>

#include "BotMotion.h"
#include "DBCStores.h"
#include "GameObject.h"
#include "Item.h"
#include "ItemUse.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotMgr.h"
#include "PlayerbotSpellRepository.h"
#include "SharedDefines.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Steering.h"
#include "WorldPacket.h"
#include "WorldSession.h"

namespace ObjectUse
{
namespace
{
using Planner::QuestExec::LockCase;
using Planner::QuestExec::ObjectOpening;
using Planner::QuestExec::ObjectWay;

// The key's own use casts at a lock (the core's HasOpenLockUseSpell)
bool OpensLocks(std::uint32_t keyEntry)
{
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(keyEntry);
    if (!proto)
        return false;
    for (_Spell const& use : proto->Spells)
    {
        if (use.SpellId <= 0 || use.SpellTrigger != ITEM_SPELLTRIGGER_ON_USE)
            continue;
        SpellInfo const* info = sSpellMgr->GetSpellInfo(use.SpellId);
        if (info && info->HasEffect(SPELL_EFFECT_OPEN_LOCK))
            return true;
    }
    return false;
}

// The opening spell of a lock type, 0 none: every character knows the common ones (skill 183), so a known one first
std::uint32_t OpeningSpell(Player const* bot, std::uint32_t lockType)
{
    std::vector<uint32> const& spells = PlayerbotSpellRepository::Instance().GetOpeningSpells(lockType);
    for (uint32 const spellId : spells)
        if (bot->HasSpell(spellId))
            return spellId;
    return spells.empty() ? 0 : spells.front();
}

// The way, and with it the opening spell or the key's entry
ObjectWay Read(Player const* bot, GameObject const* go, std::uint32_t& id)
{
    id = 0;
    std::array<LockCase, MAX_LOCK_CASE> cases{};
    std::uint32_t const lockId = go->GetGOInfo()->GetLockId();
    LockEntry const* lock = lockId ? sLockStore.LookupEntry(lockId) : nullptr;
    for (std::uint8_t i = 0; lock && i < MAX_LOCK_CASE; ++i)
    {
        LockCase& entry = cases[i];
        std::uint32_t const index = lock->Index[i];
        switch (lock->Type[i])
        {
            case LOCK_KEY_NONE:
                break;
            case LOCK_KEY_ITEM:
                entry.kind = LockCase::Kind::Key;
                entry.held = index && bot->HasItemCount(index, 1);
                entry.opensLocks = entry.held && OpensLocks(index);
                break;
            case LOCK_KEY_SKILL:
                entry.kind = LockCase::Kind::Skill;
                entry.needsSkill = SkillByLockType(LockType(index)) != SKILL_NONE;
                entry.hasSpell = !entry.needsSkill && OpeningSpell(bot, index);
                break;
            default:
                entry.kind = LockCase::Kind::Other;
                break;
        }
    }
    ObjectOpening const opening = Planner::QuestExec::OpeningOf(cases);
    if (opening.way == ObjectWay::Spell)
        id = OpeningSpell(bot, lock->Index[opening.slot]);
    else if (opening.way == ObjectWay::Key)
        id = lock->Index[opening.slot];
    return opening.way;
}

Result Cast(Player* bot, GameObject* go, Result result)
{
    PlayerbotAI* botAI = PlayerbotsMgr::instance().GetPlayerbotAI(bot);
    SpellInfo const* info = sSpellMgr->GetSpellInfo(result.id);
    result.state = State::Refused;
    if (!info || !botAI)
        return result;
    if (bot->isMoving())
        BotMotion::Stop(botAI, *bot);
    if (bot->IsMounted())
        bot->RemoveAurasByType(SPELL_AURA_MOUNTED);
    if (!bot->IsStandState())
        bot->SetStandState(UNIT_STAND_STATE_STAND);
    if (info->CheckShapeshift(bot->GetShapeshiftForm()) != SPELL_CAST_OK)
        bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);

    SpellCastResult const cast = bot->CastSpell(go, result.id, false);
    if (cast != SPELL_CAST_OK)
    {
        result.cause = cast;
        return result;
    }
    Spell* const running = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
    if (!running || running->GetSpellInfo()->Id != result.id)
    {
        result.state = State::Done;  // an instant one
        return result;
    }
    botAI->WaitForSpellCast(running);
    result.state = State::Casting;
    return result;
}
}  // namespace

ObjectWay WayOf(Player* bot, GameObject const* go)
{
    std::uint32_t id = 0;
    return bot && go ? Read(bot, go, id) : ObjectWay::Locked;
}

Result Use(Player* bot, GameObject* go, ItemUse::Caller caller)
{
    Result result;
    if (!bot || !go)
        return result;
    result.way = Read(bot, go, result.id);
    switch (result.way)
    {
        case ObjectWay::Use:
        {
            // The handler a client's click reaches: a goober's credit, its script or its linked trap
            WorldPacket packet(CMSG_GAMEOBJ_USE, 8);
            packet << go->GetGUID();
            bot->GetSession()->HandleGameObjectUseOpcode(packet);
            result.state = State::Done;
            break;
        }
        case ObjectWay::Spell:
            return Cast(bot, go, result);
        case ObjectWay::Key:
        {
            ItemUse::UseResult const use =
                ItemUse::Use(bot, ItemUse::OnObject(bot->GetItemByEntry(result.id), go, caller));
            result.cause = static_cast<std::uint32_t>(use.cause);
            result.state = use.outcome == ItemUse::Outcome::Used      ? State::Done
                           : use.outcome == ItemUse::Outcome::Pending ? State::Pending
                                                                      : State::Refused;
            break;
        }
        case ObjectWay::Locked:
            break;
    }
    return result;
}
}  // namespace ObjectUse
