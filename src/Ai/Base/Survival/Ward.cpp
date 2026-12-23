/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Ward.h"

#include <vector>

#include "Battleground.h"
#include "Group.h"
#include "Live.h"
#include "PartyMemberValue.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "SurvivalPick.h"
#include "WardRules.h"

namespace
{
constexpr float WARD_YARDS = 40.0f;
constexpr float HALF_ARMOR = 15232.5f;  // the armor that halves a blow of level 80

float Toughness(Player const* player)
{
    return static_cast<float>(player->GetMaxHealth()) * (1.0f + static_cast<float>(player->GetArmor()) / HALF_ARMOR);
}
}  // namespace

Unit* WardValue::Calculate()
{
    if (!bot->GetGroup() || (!bot->InBattleground() && !Live::FightsPlayers(bot)))
    {
        ward.Clear();
        return AI_VALUE(Unit*, "main tank");
    }

    bool const mates = getQualifier() == WardQualifier(WardOf::Mate);
    uint32 const nowMs = getMSTime();
    std::vector<Player*> players;
    std::vector<WardRules::Member> members;
    for (Player* const player : ReachRule::MembersInReach(bot))
    {
        if (!player || !player->IsAlive() || !player->IsInWorld() || player->GetMap() != bot->GetMap() ||
            (mates && player->getClass() == CLASS_SHAMAN))
            continue;
        WardRules::Member member;
        member.ward = player->GetGUID() == ward;
        member.seen =
            player == bot || (bot->IsWithinDistInMap(player, WARD_YARDS) && PartyMemberValue::CastSees(bot, player));
        // a ward out of sight counts as left alone: after a moment another one takes its place
        member.enemies = member.seen ? Survival::PlayersOn(player) : 0;
        member.toughness = Toughness(player);
        if (member.ward)
        {
            if (member.enemies)
                aimedAtMs = nowMs;
            member.aloneMs = getMSTimeDiff(aimedAtMs, nowMs);
        }
        players.push_back(player);
        members.push_back(member);
    }

    std::size_t const pick = WardRules::Pick(members);
    if (pick == members.size())
        return nullptr;
    if (players[pick]->GetGUID() != ward)
    {
        ward = players[pick]->GetGUID();
        aimedAtMs = nowMs;
    }
    return players[pick];
}

bool WardBareTrigger::IsActive()
{
    Battleground const* const bg = bot->GetBattleground();
    return bg && (bg->isArena() || bg->GetStatus() == STATUS_WAIT_JOIN) && bot->GetGroup() && BuffTrigger::IsActive();
}

bool GatesOpenSoonTrigger::IsActive()
{
    // a stealthed rogue is done: its stealth action would cast again (it asks no aura in an arena)
    Battleground const* const bg = bot->GetBattleground();
    return bg && bg->isArena() && !bot->HasStealthAura() && bg->GetStatus() == STATUS_WAIT_JOIN &&
           bg->GetStartDelayTime() > 0 && bg->GetStartDelayTime() <= LAST_MS;
}
