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

    // KE5c: the raise's own order (RaiseOrderRules), within one rank the bot's subgroup first
    Player* const master = GetMaster();
    bool const inFight = bot->IsInCombat();
    Player* pick = nullptr;
    int best = 0;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* const player = ref->GetSource();
        if (!player || !ReachRule::InReach(bot, player) || !finder.Check(player) || !Check(player))
            continue;

        int const rank = 2 * RaiseOrderRules::Rank(player == master, RaisesInFight(player), PlayerbotAI::IsTank(player),
                                                   PlayerbotAI::IsHeal(player), inFight) +
                         (ref->getSubGroup() != bot->GetSubGroup() ? 1 : 0);
        if (!pick || rank < best)
        {
            pick = player;
            best = rank;
        }
    }
    return pick;
}
