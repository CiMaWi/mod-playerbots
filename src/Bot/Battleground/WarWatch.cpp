/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "WarWatch.h"

#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "Battlefield.h"
#include "BattlefieldMgr.h"
#include "GameTime.h"
#include "Group.h"
#include "LoadoutSwap.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "Playerbots.h"
#include "RandomPlayerbotMgr.h"
#include "SidePlan.h"

namespace
{
constexpr char const* WAR = "war";
// As in a battleground: what a bot does for itself waits, and nobody runs from a fight
constexpr char const* COMBAT = "+war,-world pvp,-retreat,-duel";
constexpr char const* NON_COMBAT =
    "+war,+pvp,+dps assist,+attack tagged,+food,+use buffs,+buff,+force rebuff,+mount,-world pvp,-retreat,-duel,"
    "-start duel,-grind,-new rpg,-rpg,-travel,-move random,-quest,-loot,-gather,-follow,-lfg,-bg";

std::unordered_set<ObjectGuid> fighters;
// Whose gear and talents are still to change, and to which group: 1 for the war, 0 after it
std::unordered_map<ObjectGuid, uint8> changing;

// A bot of a person's, or in a person's group, goes where its person goes
bool Joins(Player* bot, Battlefield const& war)
{
    auto const isAway = [&](Player* player)
    { return player && IsPersonPlayer(player) && !war.IsPlayerInBattlefield(player->GetGUID()); };
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI || IsSelfBot(bot) || bot->IsBeingTeleported())
        return false;

    if (Group* const group = bot->GetGroup())
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
            if (isAway(ref->GetSource()))
                return false;

    return !isAway(botAI->GetMaster());
}

void TakeInvitations(Battlefield& war)
{
    constexpr time_t offered = 20;  // seconds an invitation stands
    constexpr uint32 reads = 2;
    constexpr uint32 spread = 8;
    time_t const now = GameTime::GetGameTime().count();
    std::vector<Player*> ready;
    for (TeamId const team : {TEAM_ALLIANCE, TEAM_HORDE})
    {
        for (auto const& [guid, endsAt] : war.GetInvitedPlayersMap(team))
        {
            Player* const player = ObjectAccessor::FindPlayer(guid);
            if (player && Joins(player, war) && endsAt - now <= offered - time_t(reads + guid.GetCounter() % spread))
                ready.push_back(player);
        }
    }

    for (Player* const player : ready)
        war.PlayerAcceptInviteToWar(player);
}

// A reset takes the war's strategies away, so they are looked at every time
void KeepFighting(Player* bot)
{
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI || IsSelfBot(bot))
        return;

    if (!botAI->HasStrategy(WAR, BOT_STATE_COMBAT))
        botAI->ChangeStrategy(COMBAT, BOT_STATE_COMBAT);

    if (!botAI->HasStrategy(WAR, BOT_STATE_NON_COMBAT))
    {
        botAI->ChangeStrategy(NON_COMBAT, BOT_STATE_NON_COMBAT);
        if (Player* const master = botAI->GetMaster(); master && IsPersonPlayer(master))
            botAI->ChangeStrategy("+follow", BOT_STATE_NON_COMBAT);
    }

    if (fighters.insert(bot->GetGUID()).second)
        changing[bot->GetGUID()] = 1;
}

void Release(Battlefield const& war)
{
    std::erase_if(fighters,
                  [&](ObjectGuid const& guid)
                  {
                      if (war.IsEnabled() && war.IsPlayerInBattlefield(guid))
                          return false;

                      // One between two maps is asked again
                      Player* const player = ObjectAccessor::FindConnectedPlayer(guid);
                      if (player && !player->IsInWorld())
                          return false;

                      if (PlayerbotAI* const botAI = player ? GET_PLAYERBOT_AI(player) : nullptr)
                          botAI->ResetStrategies();

                      changing[guid] = 0;

                      return true;
                  });
}

// Nobody changes while dead or in a fight
void ChangeLoadouts()
{
    // Of both sides, each time: a whole war that changes at once would hold up the world
    constexpr uint32 most = 20;
    uint32 changed = 0;
    std::erase_if(changing,
                  [&](auto const& entry)
                  {
                      if (changed >= most)
                          return false;

                      // One that is gone changes back at its next login, or here when it is dead by then
                      Player* const player = ObjectAccessor::FindConnectedPlayer(entry.first);
                      if (!player)
                          return entry.second != 0;

                      if (!Loadout::ConvergeWhenAble(player, entry.second))
                          return false;

                      ++changed;
                      return true;
                  });
}
}  // namespace

void WarWatch::Update(uint32 diff)
{
    static uint32 waited = 0;
    waited += diff;
    if (waited < IN_MILLISECONDS)
        return;

    waited = 0;
    Battlefield* const war = sBattlefieldMgr->GetBattlefieldByBattleId(BATTLEFIELD_BATTLEID_WG);
    if (!war)
        return;

    if (war->IsEnabled() && war->IsWarTime())
    {
        TakeInvitations(*war);
        for (TeamId const team : {TEAM_ALLIANCE, TEAM_HORDE})
            for (ObjectGuid const& guid : war->GetPlayersInWarSet(team))
                if (Player* const player = ObjectAccessor::FindPlayer(guid); player && !player->IsBeingTeleported())
                    KeepFighting(player);
    }

    SidePlans::UpdateWar(*war);
    Release(*war);
    ChangeLoadouts();
}
