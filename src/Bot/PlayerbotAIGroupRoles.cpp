/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The roles of the members of a group: who tanks, heals and deals damage, and each one's index in its role.

#include "AiFactory.h"
#include "ChunkPass.h"
#include "DruidAiObjectContext.h"
#include "Group.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "TankRules.h"

namespace
{
constexpr uint32 SPELL_DK_FROST_PRESENCE = 48263;

// Whether the role of a group member may be read for a question about `player`: the member is within the reach of
// `player`, and of the bot that asks. The bot may ask about another member (the victim of a creature), and in a
// chunk task a member near that one but far from the bot is another thread's. A role comes from the strategies of a
// bot, and from the talents and auras of a person.
bool CountsForRoles(Player const* player, Player const* member)
{
    return ReachRule::InReach(player, member) && !ChunkPass::PlayerOutOfTask(*member->GetMap(), *member);
}
}  // namespace

// If true, indexLivingOnly excludes dead group members from the index, meaning living members shift
// up to fill the gap. Example: if assist heal 0 dies, then assist heal 1 becomes assist heal 0.
// By default, it is false, meaning roles remain stable across deaths.
bool PlayerbotAI::IsAssistHealOfIndex(Player* player, uint8 index, bool indexLivingOnly)
{
    if (!IsHeal(player))
        return false;

    if (indexLivingOnly && !player->IsAlive())
        return false;

    Group* group = player->GetGroup();
    if (!group)
        return false;

    uint8 totalAssistants = 0;
    uint8 assistantsBeforePlayer = 0;
    uint8 nonAssistantsBeforePlayer = 0;
    bool playerFound = false;

    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();
        if (!CountsForRoles(player, member) || (indexLivingOnly && !member->IsAlive()) || !IsHeal(member))
            continue;

        bool isAssistant = group->IsAssistant(member->GetGUID());

        if (isAssistant)
            totalAssistants++;

        if (member == player)
            playerFound = true;
        else if (!playerFound)
        {
            if (isAssistant)
                assistantsBeforePlayer++;
            else
                nonAssistantsBeforePlayer++;
        }
    }

    if (!playerFound)
        return false;

    // If the player is an assistant, their index is just the number of assistants before them.
    // If they are a non-assistant, their index is shifted by the total number of assistants.
    uint8 playerIndex = group->IsAssistant(player->GetGUID())
        ? assistantsBeforePlayer : (totalAssistants + nonAssistantsBeforePlayer);

    return playerIndex == index;
}

// If true, indexLivingOnly excludes dead group members from the index, meaning living members shift
// up to fill the gap. Example: if assist ranged dps 0 dies, then assist ranged dps 1 becomes assist
// ranged dps 0. By default, it is false, meaning roles remain stable across deaths.
bool PlayerbotAI::IsAssistRangedDpsOfIndex(Player* player, uint8 index, bool indexLivingOnly)
{
    if (!IsRangedDps(player))
        return false;

    if (indexLivingOnly && !player->IsAlive())
        return false;

    Group* group = player->GetGroup();
    if (!group)
        return false;

    uint8 totalAssistants = 0;
    uint8 assistantsBeforePlayer = 0;
    uint8 nonAssistantsBeforePlayer = 0;
    bool playerFound = false;

    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();
        if (!CountsForRoles(player, member) || (indexLivingOnly && !member->IsAlive()) || !IsRangedDps(member))
            continue;

        bool isAssistant = group->IsAssistant(member->GetGUID());

        if (isAssistant)
            totalAssistants++;

        if (member == player)
            playerFound = true;
        else if (!playerFound)
        {
            if (isAssistant)
                assistantsBeforePlayer++;
            else
                nonAssistantsBeforePlayer++;
        }
    }

    if (!playerFound)
        return false;

    // If the player is an assistant, their index is just the number of assistants before them.
    // If they are a non-assistant, their index is shifted by the total number of assistants.
    uint8 playerIndex = group->IsAssistant(player->GetGUID())
        ? assistantsBeforePlayer : (totalAssistants + nonAssistantsBeforePlayer);

    return playerIndex == index;
}

int32 PlayerbotAI::GetAssistTankIndex(Player* player)
{
    Group* group = player->GetGroup();
    if (!group)
    {
        return -1;
    }

    int counter = 0;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();
        if (!CountsForRoles(player, member))
        {
            continue;
        }

        if (player == member)
        {
            return counter;
        }

        if (IsTank(member, true) && group->IsAssistant(member->GetGUID()))
        {
            counter++;
        }
    }

    return 0;
}

int32 PlayerbotAI::GetGroupSlotIndex(Player* player)
{
    Group* group = bot->GetGroup();
    if (!group)
    {
        return -1;
    }
    int counter = 0;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();

        if (!CountsForRoles(player, member))
        {
            continue;
        }

        if (player == member)
        {
            return counter;
        }
        counter++;
    }
    return 0;
}

int32 PlayerbotAI::GetRangedIndex(Player* player)
{
    if (!IsRanged(player))
    {
        return -1;
    }
    Group* group = bot->GetGroup();
    if (!group)
    {
        return -1;
    }
    int counter = 0;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();

        if (!CountsForRoles(player, member))
        {
            continue;
        }

        if (player == member)
        {
            return counter;
        }
        if (IsRanged(member))
        {
            counter++;
        }
    }
    return 0;
}

int32 PlayerbotAI::GetClassIndex(Player* player, uint8 cls)
{
    if (player->getClass() != cls)
    {
        return -1;
    }
    Group* group = bot->GetGroup();
    if (!group)
    {
        return -1;
    }
    int counter = 0;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();

        if (!CountsForRoles(player, member))
        {
            continue;
        }

        if (player == member)
        {
            return counter;
        }
        if (member->getClass() == cls)
        {
            counter++;
        }
    }
    return 0;
}
int32 PlayerbotAI::GetRangedDpsIndex(Player* player)
{
    if (!IsRangedDps(player))
    {
        return -1;
    }
    Group* group = bot->GetGroup();
    if (!group)
    {
        return -1;
    }
    int counter = 0;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();

        if (!CountsForRoles(player, member))
        {
            continue;
        }

        if (player == member)
        {
            return counter;
        }
        if (IsRangedDps(member))
        {
            counter++;
        }
    }
    return 0;
}

int32 PlayerbotAI::GetMeleeIndex(Player* player)
{
    if (IsRanged(player))
    {
        return -1;
    }
    Group* group = bot->GetGroup();
    if (!group)
    {
        return -1;
    }
    int counter = 0;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();

        if (!CountsForRoles(player, member))
        {
            continue;
        }

        if (player == member)
        {
            return counter;
        }
        if (!IsRanged(member))
        {
            counter++;
        }
    }
    return 0;
}

bool PlayerbotAI::IsTank(Player* player, bool bySpec)
{
    PlayerbotAI* botAi = GET_PLAYERBOT_AI(player);
    if (!bySpec && botAi)
        return botAi->ContainsStrategy(STRATEGY_TYPE_TANK);

    static_assert(TankRules::Warrior == CLASS_WARRIOR && TankRules::Paladin == CLASS_PALADIN &&
                  TankRules::DeathKnight == CLASS_DEATH_KNIGHT && TankRules::Druid == CLASS_DRUID);
    static_assert(TankRules::WarriorProtection == WARRIOR_TAB_PROTECTION &&
                  TankRules::PaladinProtection == PALADIN_TAB_PROTECTION &&
                  TankRules::DeathKnightBlood == DEATH_KNIGHT_TAB_BLOOD && TankRules::DruidFeral == DRUID_TAB_FERAL);

    TankRules::Build build;
    build.cls = player->getClass();
    build.tab = AiFactory::GetPlayerSpecTab(player);
    build.bot = botAi != nullptr;
    if (build.cls == CLASS_DEATH_KNIGHT)
        build.frostPresence = player->HasAura(SPELL_DK_FROST_PRESENCE);
    else if (build.cls == CLASS_DRUID)
    {
        build.bearForm = player->GetShapeshiftForm() == FORM_BEAR || player->GetShapeshiftForm() == FORM_DIREBEAR;
        build.playsCat = druid::PlaysCat(player);
    }
    return TankRules::TankByBuild(build);
}

bool PlayerbotAI::IsHeal(Player* player, bool bySpec)
{
    PlayerbotAI* botAi = GET_PLAYERBOT_AI(player);
    if (!bySpec && botAi)
        return botAi->ContainsStrategy(STRATEGY_TYPE_HEAL);

    int tab = AiFactory::GetPlayerSpecTab(player);
    switch (player->getClass())
    {
        case CLASS_PRIEST:
            if (tab == PRIEST_TAB_DISCIPLINE || tab == PRIEST_TAB_HOLY)
            {
                return true;
            }
            break;
        case CLASS_DRUID:
            if (tab == DRUID_TAB_RESTORATION)
            {
                return true;
            }
            break;
        case CLASS_SHAMAN:
            if (tab == SHAMAN_TAB_RESTORATION)
            {
                return true;
            }
            break;
        case CLASS_PALADIN:
            if (tab == PALADIN_TAB_HOLY)
            {
                return true;
            }
            break;
    }
    return false;
}

bool PlayerbotAI::IsDps(Player* player, bool bySpec)
{
    PlayerbotAI* botAi = GET_PLAYERBOT_AI(player);
    if (!bySpec && botAi)
        return botAi->ContainsStrategy(STRATEGY_TYPE_DPS);

    int tab = AiFactory::GetPlayerSpecTab(player);
    switch (player->getClass())
    {
        case CLASS_MAGE:
        case CLASS_WARLOCK:
        case CLASS_HUNTER:
        case CLASS_ROGUE:
            return true;
        case CLASS_PRIEST:
            if (tab == PRIEST_TAB_SHADOW)
            {
                return true;
            }
            break;
        case CLASS_DRUID:
            if (tab == DRUID_TAB_BALANCE)
            {
                return true;
            }
            if (tab == DRUID_TAB_FERAL && !IsTank(player, bySpec))
            {
                return true;
            }
            break;
        case CLASS_SHAMAN:
            if (tab != SHAMAN_TAB_RESTORATION)
            {
                return true;
            }
            break;
        case CLASS_PALADIN:
            if (tab == PALADIN_TAB_RETRIBUTION)
            {
                return true;
            }
            break;
        case CLASS_DEATH_KNIGHT:
            if (tab != DEATH_KNIGHT_TAB_BLOOD)
            {
                return true;
            }
            break;
        case CLASS_WARRIOR:
            if (tab != WARRIOR_TAB_PROTECTION)
            {
                return true;
            }
            break;
    }
    return false;
}

ObjectGuid PlayerbotAI::GetMainTankGuid(Player* player)
{
    Group* group = player ? player->GetGroup() : nullptr;
    if (!group)
        return ObjectGuid::Empty;

    Group::MemberSlotList const& slots = group->GetMemberSlots();
    for (Group::member_citerator itr = slots.begin(); itr != slots.end(); ++itr)
    {
        if (itr->flags & MEMBER_FLAG_MAINTANK)
            return itr->guid;
    }

    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();
        if (CountsForRoles(player, member) && IsTank(member) && member->IsAlive())
            return member->GetGUID();
    }

    return ObjectGuid::Empty;
}

ObjectGuid PlayerbotAI::GetMainTankGuid(Group* group)
{
    GroupReference* first = group ? group->GetFirstMember() : nullptr;
    return GetMainTankGuid(first ? first->GetSource() : nullptr);
}

bool PlayerbotAI::IsMainTank(Player* player)
{
    if (!player->GetGroup())
        return IsTank(player);

    ObjectGuid const mainTankGuid = GetMainTankGuid(player);
    return !mainTankGuid.IsEmpty() && player->GetGUID() == mainTankGuid;
}

bool PlayerbotAI::IsExplicitMainTank(Player* player)
{
    Group* group = player->GetGroup();
    if (!group)
        return false;

    for (Group::member_citerator itr = group->GetMemberSlots().begin(); itr != group->GetMemberSlots().end(); ++itr)
    {
        if (itr->flags & MEMBER_FLAG_MAINTANK)
            return player->GetGUID() == itr->guid;
    }
    return false;
}

bool PlayerbotAI::IsBotMainTank(Player* player)
{
    if (!player || !player->IsInWorld() || player->IsDuringRemoveFromWorld())
        return false;

    WorldSession* session = player->GetSession();
    if (!session || !session->IsHeadless())
        return false;

    if (!IsTank(player))
        return false;

    if (IsMainTank(player))
        return true;

    Group* group = player->GetGroup();
    if (!group)
        return true;

    int32 botAssistTankIndex = GetAssistTankIndex(player);
    if (botAssistTankIndex == -1)
        return false;

    for (GroupReference* gref = group->GetFirstMember(); gref; gref = gref->next())
    {
        Player* member = gref->GetSource();
        if (!CountsForRoles(player, member))
            continue;

        int32 memberAssistTankIndex = GetAssistTankIndex(member);
        if (memberAssistTankIndex == -1)
            continue;

        if (memberAssistTankIndex == botAssistTankIndex && player == member)
            return true;

        if (memberAssistTankIndex < botAssistTankIndex && member->GetSession()->IsHeadless())
            return false;
    }

    return false;
}

uint32 PlayerbotAI::GetGroupTankNum(Player* player)
{
    Group* group = player->GetGroup();
    if (!group)
        return 0;

    uint32 result = 0;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();

        if (!CountsForRoles(player, member))
            continue;

        if (IsTank(member) && member->IsAlive())
            result++;
    }

    return result;
}

bool PlayerbotAI::IsAssistTank(Player* player)
{
    if (!IsTank(player))
        return false;

    if (!player->GetGroup())
        return false;

    return player->GetGUID() != GetMainTankGuid(player);
}

// If true, indexLivingOnly excludes dead group members from the index, meaning living members shift
// up to fill the gap. Example: if assist tank 0 dies, then assist tank 1 becomes assist tank 0.
// By default, it is false, meaning roles remain stable across deaths.
bool PlayerbotAI::IsAssistTankOfIndex(Player* player, uint8 index, bool indexLivingOnly)
{
    if (!IsTank(player))
        return false;

    Group* group = player->GetGroup();
    if (!group)
        return false;

    ObjectGuid const mainTankGuid = GetMainTankGuid(player);

    if (player->GetGUID() == mainTankGuid)
        return false;

    if (indexLivingOnly && !player->IsAlive())
        return false;

    uint8 totalAssistants = 0;
    uint8 assistantsBeforePlayer = 0;
    uint8 nonAssistantsBeforePlayer = 0;
    bool playerFound = false;

    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();
        if (!CountsForRoles(player, member) || (indexLivingOnly && !member->IsAlive()) || !IsTank(member) ||
            member->GetGUID() == mainTankGuid)
        {
            continue;
        }

        bool isAssistant = group->IsAssistant(member->GetGUID());

        if (isAssistant)
            totalAssistants++;

        if (member == player)
            playerFound = true;
        else if (!playerFound)
        {
            if (isAssistant)
                assistantsBeforePlayer++;
            else
                nonAssistantsBeforePlayer++;
        }
    }

    if (!playerFound)
        return false;

    // If the player is an assistant, their index is just the number of assistants before them.
    // If they are a non-assistant, their index is shifted by the total number of assistants.
    uint8 playerIndex = group->IsAssistant(player->GetGUID())
        ? assistantsBeforePlayer : (totalAssistants + nonAssistantsBeforePlayer);

    return playerIndex == index;
}
