/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PartyMemberWithoutItemValue.h"

#include "Group.h"
#include "GroupProvisions.h"
#include "ItemOfferRules.h"
#include "Playerbots.h"

std::vector<Item*> Handout::Stacks(PlayerbotAI* botAI, Planner::UpkeepStock kind)
{
    bool const water = kind == Planner::UpkeepStock::Water;
    uint32 const category = water ? 59 : 11;
    std::vector<Item*> stacks;
    // "conjured water" falls back to any food when the bot holds no drink: only the kind's category counts
    for (Item* item : botAI->GetAiObjectContext()
                          ->GetValue<std::vector<Item*>>("inventory items", water ? "conjured water" : "conjured food")
                          ->Get())
        if (item->GetTemplate()->Spells[0].SpellCategory == category)
            stacks.push_back(item);
    return stacks;
}

Player* Handout::Next(PlayerbotAI* botAI, Planner::UpkeepStock kind)
{
    Player* bot = botAI->GetBot();
    Group* group = bot->GetGroup();
    if (!group || bot->IsInCombat())
        return nullptr;

    std::vector<Item*> const stacks = Stacks(botAI, kind);
    std::vector<Player*> players;
    std::vector<UpkeepNeeds::HandoutMember> members;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* player = ref->GetSource();
        if (!player || player == bot || !player->IsInWorld() || player->GetMap() != bot->GetMap())
            continue;

        UpkeepNeeds::HandoutMember member;
        member.cls = player->getClass();
        member.bot = GET_PLAYERBOT_AI(player) && !IsSelfBot(player);
        member.reach =
            player->IsAlive() && !player->isMoving() && bot->GetDistance(player) <= sPlayerbotAIConfig.SpellDistance;
        if (!member.bot || !member.reach || !UpkeepNeeds::ProvidesFor(member.cls, kind))
            continue;

        // A mage without a stack conjures its own first: what the member can use shows once it holds one
        member.takes = stacks.empty();
        for (Item* item : stacks)
        {
            ItemPosCountVec dest;
            if (player->CanUseItem(item->GetTemplate()) == EQUIP_ERR_OK &&
                player->CanStoreItem(NULL_BAG, NULL_SLOT, dest, item, false) == EQUIP_ERR_OK)
            {
                member.takes = true;
                break;
            }
        }
        std::pair<uint32, uint32> const held = Provisions::Held(player);
        member.held = kind == Planner::UpkeepStock::Food ? held.first : held.second;
        member.healer = PlayerbotAI::IsHeal(player);
        players.push_back(player);
        members.push_back(member);
    }

    std::size_t const next = UpkeepNeeds::NextHandout(kind, members);
    return next < players.size() ? players[next] : nullptr;
}

Item* Handout::Stone(PlayerbotAI* botAI)
{
    for (Item* item :
         botAI->GetAiObjectContext()->GetValue<std::vector<Item*>>("inventory items", "healthstone")->Get())
        if (item->GetTemplate()->ItemLimitCategory == ItemUse::HEALTHSTONE_LIMIT_CATEGORY)
            return item;
    return nullptr;
}

namespace
{
constexpr uint32 SOUL_SHARD = 6265;
}

Player* Handout::NextStone(PlayerbotAI* botAI)
{
    Player* bot = botAI->GetBot();
    Group* group = bot->GetGroup();
    if (!group || bot->IsInCombat())
        return nullptr;

    Item* stone = Stone(botAI);
    if (!stone)
        return nullptr;

    // CP6: the shards the warlock's own soulstone and its pet's resummon need stay (ItemUse::ShardReserve)
    bool const shardPet = !botAI->HasStrategy("imp", BOT_STATE_NON_COMBAT) && botAI->HasSpell("summon voidwalker");
    if (!ItemUse::StoneSpare(bot->GetItemCount(SOUL_SHARD, false),
                             ItemUse::ShardReserve(botAI->HasSpell("create soulstone"), shardPet)))
        return nullptr;

    std::vector<Player*> players;
    std::vector<ItemUse::StoneMember> members;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* player = ref->GetSource();
        if (!player || player == bot || !player->IsInWorld() || player->GetMap() != bot->GetMap())
            continue;

        ItemUse::StoneMember member;
        member.yards = bot->GetDistance(player);
        member.alive = player->IsAlive();
        member.moving = player->isMoving();
        member.bot = GET_PLAYERBOT_AI(player) && !IsSelfBot(player);
        member.healer = PlayerbotAI::IsHeal(player);
        member.holds = player->GetItemCountWithLimitCategory(ItemUse::HEALTHSTONE_LIMIT_CATEGORY) > 0;
        ItemPosCountVec dest;
        member.takes = !member.holds && player->CanUseItem(stone->GetTemplate()) == EQUIP_ERR_OK &&
                       player->CanStoreItem(NULL_BAG, NULL_SLOT, dest, stone, false) == EQUIP_ERR_OK;
        players.push_back(player);
        members.push_back(member);
    }

    std::size_t const next = ItemUse::NextStone(members, sPlayerbotAIConfig.SpellDistance);
    return next < players.size() ? players[next] : nullptr;
}

Unit* PartyMemberWithoutHealthstoneValue::Calculate() { return Handout::NextStone(botAI); }

Unit* PartyMemberWithoutItemValue::Calculate()
{
    if (Handout::Stacks(botAI, kind).size() < UpkeepNeeds::HANDOUT_STACKS)
        return nullptr;

    return Handout::Next(botAI, kind);
}
