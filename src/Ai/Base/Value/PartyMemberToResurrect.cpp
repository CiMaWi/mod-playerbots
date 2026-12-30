/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PartyMemberToResurrect.h"
#include "Battleground.h"
#include "GroupPurposeMgr.h"
#include "Playerbots.h"
#include "RaiseOrderRules.h"
#include "ReachRule.h"

class IsTargetOfResurrectSpell : public SpellEntryPredicate
{
public:
    bool Check(SpellInfo const* spellInfo) override
    {
        for (uint8 i = 0; i < 3; ++i)
        {
            if (spellInfo->Effects[i].Effect == SPELL_EFFECT_RESURRECT ||
                spellInfo->Effects[i].Effect == SPELL_EFFECT_RESURRECT_NEW ||
                spellInfo->Effects[i].Effect == SPELL_EFFECT_SELF_RESURRECT)
                return true;
        }

        return false;
    }
};

namespace
{
// Only a druid's Rebirth raises another in a fight; it is learned at level 20
bool RaisesInFight(Player const* player) { return player->getClass() == CLASS_DRUID && player->GetLevel() >= 20; }

// A bot under "wait here"; a person's own character under AI follows no such order
bool Waits(Player* player)
{
    PlayerbotAI* const ai = GET_PLAYERBOT_AI(player);
    return ai && ai->GetMaster() != player && ai->HasStrategy("stay", BOT_STATE_NON_COMBAT);
}
}  // namespace

class FindDeadPlayer : public FindPlayerPredicate
{
public:
    FindDeadPlayer(PartyMemberValue* value) : value(value) {}

    bool Check(Unit* unit) override
    {
        Player* player = unit->ToPlayer();
        return player && !player->isResurrectRequested() && player->getDeathState() == DeathState::Corpse &&
               !GroupPurposeMgr::Instance().HadItsRaise(player) && !value->IsTargetOfSpellCast(player, predicate);
    }

private:
    PartyMemberValue* value;
    IsTargetOfResurrectSpell predicate;
};

Unit* PartyMemberToResurrect::Calculate()
{
    Battleground* bg = bot->GetBattleground();
    if (bg && !bg->isArena())  // Spirit healers revive the dead in battlegrounds; arenas have none
        return nullptr;

    FindDeadPlayer finder(this);
    Group* const group = bot->GetGroup();
    if (!group)
        return FindPartyMember(finder);

    bool const inDungeon = bot->GetMap()->IsDungeon();
    if (!RaiseOrderRules::MayRaise(inDungeon, Waits(bot), false))
        return nullptr;

    // KE5c: the raise's own order (RaiseOrderRules), within one rank the bot's subgroup first
    Player* const master = GetMaster();
    bool const inFight = bot->IsInCombat();

    // Dungeons WJ20a: in a party of five's fight Rebirth is kept for who saves the run
    bool const partyFight = inFight && bot->getClass() == CLASS_DRUID && !group->isRaidGroup();
    bool tankAlive = false;
    bool healerAlive = false;
    if (partyFight)
    {
        GuidVector const attackers = AI_VALUE(GuidVector, "attackers");
        Unit* const last = attackers.size() == 1 ? botAI->GetUnit(attackers.front()) : nullptr;
        if (last && RaiseOrderRules::FightNearlyOver(attackers.size(), last->GetHealthPct()))
            return nullptr;

        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* const member = ref->GetSource();
            if (!member || !member->IsInWorld() || member->GetMap() != bot->GetMap() || !member->IsAlive())
                continue;
            tankAlive = tankAlive || PlayerbotAI::IsTank(member);
            healerAlive = healerAlive || PlayerbotAI::IsHeal(member);
        }
    }

    Player* pick = nullptr;
    int best = 0;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* const player = ref->GetSource();
        if (!player || !ReachRule::InReach(bot, player) || !finder.Check(player) || !Check(player) ||
            !RaiseOrderRules::MayRaise(inDungeon, false, Waits(player)))
            continue;

        bool const isTank = PlayerbotAI::IsTank(player);
        bool const isHeal = PlayerbotAI::IsHeal(player);
        int const order = partyFight
                              ? RaiseOrderRules::FightRank(player == master, isTank, isHeal, tankAlive, healerAlive)
                              : RaiseOrderRules::Rank(player == master, RaisesInFight(player), isTank, isHeal, inFight);
        if (order == RaiseOrderRules::NO_RAISE)
            continue;

        int const rank = 2 * order + (ref->getSubGroup() != bot->GetSubGroup() ? 1 : 0);
        if (!pick || rank < best)
        {
            pick = player;
            best = rank;
        }
    }
    return pick;
}
