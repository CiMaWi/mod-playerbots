/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "LootRollAction.h"

#include <algorithm>

#include "CompanyRules.h"
#include "Event.h"
#include "GearWorthInput.h"
#include "Group.h"
#include "GroupPurposeMgr.h"
#include "ItemUsageValue.h"
#include "LootAction.h"
#include "ObjectMgr.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "SkillPathLive.h"
#include "WorldLog.h"

namespace
{
char const* RollWord(RollVote vote)
{
    switch (vote)
    {
        case NEED:
            return "need";
        case GREED:
            return "greed";
        case DISENCHANT:
            return "disenchant";
        default:
            return "pass";
    }
}

bool CanUse(Player* player, ItemTemplate const* proto)
{
    uint32 const skill = proto->GetSkill();
    return player->CanUseItem(proto) == EQUIP_ERR_OK && (!skill || player->GetSkillValue(skill));
}

// A person within the bot's reach that is in the roll, has not passed and can use the item
bool PersonCanUse(Player* bot, Group::RollSnapshot const& roll, ItemTemplate const* proto)
{
    return std::any_of(roll.PlayerVote.begin(), roll.PlayerVote.end(),
                       [bot, proto](auto const& vote)
                       {
                           Player* const member =
                               vote.second != PASS ? ObjectAccessor::GetPlayer(*bot, vote.first) : nullptr;
                           return member && ReachRule::InReach(bot, member) &&
                                  GroupPurposeMgr::WhoIs(member) == CompanyRules::Who::Person && CanUse(member, proto);
                       });
}
}  // namespace

bool LootRollAction::Execute(Event /*event*/)
{
    Group* group = bot->GetGroup();
    if (!group)
        return false;

    bool voted = false;
    for (Group::RollSnapshot const& roll : group->GetRollSnapshots())
    {
        auto voteItr = roll.PlayerVote.find(bot->GetGUID());
        if (voteItr == roll.PlayerVote.end() || voteItr->second != NOT_EMITED_YET)
            continue;

        ObjectGuid guid = roll.ItemGuid;
        uint32 itemId = roll.ItemId;
        int32 randomProperty = 0;
        if (roll.ItemRandomPropId)
            randomProperty = roll.ItemRandomPropId;
        else if (roll.ItemRandomSuffix)
            randomProperty = -((int)roll.ItemRandomSuffix);

        RollVote vote = PASS;
        uint32 worthCopper = 0;
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(itemId);
        if (!proto)
            continue;

        std::string itemUsageParam;
        if (randomProperty != 0)
            itemUsageParam = std::to_string(itemId) + "," + std::to_string(randomProperty);
        else
            itemUsageParam = std::to_string(itemId);

        ItemUsage usage = AI_VALUE2(ItemUsage, "item usage", itemUsageParam);

        // Armor Tokens are classed as MISC JUNK (Class 15, Subclass 0), luckily no other items I found have class bits and epic quality.
        if (proto->Class == ITEM_CLASS_MISC && proto->SubClass == ITEM_SUBCLASS_JUNK && proto->Quality == ITEM_QUALITY_EPIC)
        {
            if (CanBotUseToken(proto, bot))
                vote = NEED; // Eligible for "Need"
            else
                vote = GREED; // Not eligible, so "Greed"
        }
        else if (usage == ITEM_USAGE_DISENCHANT)
            vote = sPlayerbotAIConfig.LootRollDisenchant ? DISENCHANT : GREED;
        else
        {
            switch (proto->Class)
            {
                case ITEM_CLASS_WEAPON:
                case ITEM_CLASS_ARMOR:
                {
                    bool const upgrade = usage == ITEM_USAGE_EQUIP || usage == ITEM_USAGE_REPLACE;
                    if (upgrade)
                    {
                        std::optional<GearWorth::LiveInput> const input =
                            GearWorth::ReadInput(botAI, proto, randomProperty);
                        worthCopper = input ? GearWorth::Worth(input->worth) : 0;
                    }

                    GearWorth::RollChoice const choice =
                        GearWorth::RollOf({upgrade, worthCopper, usage != ITEM_USAGE_NONE});
                    if (choice == GearWorth::RollChoice::Need)
                    {
                        if (!RollUniqueCheck(proto, bot))
                            vote = NEED;
                        else if (sPlayerbotAIConfig.LootRollDisenchant && CanBotDisenchant(proto, bot))
                            vote = DISENCHANT;
                        else
                            vote = GREED;
                    }
                    else if (choice == GearWorth::RollChoice::Greed)
                        vote = GREED;
                    break;
                }
                case ITEM_CLASS_RECIPE:
                    if (!sPlayerbotAIConfig.LootRollRecipe)
                        vote = PASS;
                    else if (usage == ITEM_USAGE_SKILL)
                        vote = NEED;  // Bot can learn this recipe
                    else if (proto->Bonding != BIND_WHEN_PICKED_UP)
                        vote = GREED;  // BoE recipe bot can't learn - GREED for AH/trade
                    break;
                default:
                    if (StoreLootAction::IsLootAllowed(itemId, botAI))
                        vote = CalculateRollVote(proto, usage);
                    break;
            }
        }
        if (vote != PASS && CompanyRules::LeavesRoll(vote == NEED, CanUse(bot, proto), PersonCanUse(bot, roll, proto)))
            vote = PASS;
        if (vote == NEED)
        {
            if (sPlayerbotAIConfig.LootNeedRollLevel == 0)
                vote = PASS;
            else if (sPlayerbotAIConfig.LootNeedRollLevel == 1)
                vote = GREED;
        }
        else if (vote == GREED && !sPlayerbotAIConfig.LootGreedRollLevel)
            vote = PASS;

        // A refused Need becomes Greed. A refused Disenchant follows LootGreedRollLevel.
        if (!roll.IsVoteAllowed(bot->GetGUID(), vote))
            vote = (vote == NEED || sPlayerbotAIConfig.LootGreedRollLevel) ? GREED : PASS;

        switch (group->GetLootMethod())
        {
            case MASTER_LOOT:
            case FREE_FOR_ALL:
                group->CountRollVote(bot->GetGUID(), guid, PASS);
                break;
            default:
                group->CountRollVote(bot->GetGUID(), guid, vote);
                if (proto->Class == ITEM_CLASS_WEAPON || proto->Class == ITEM_CLASS_ARMOR)
                    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Gear, "roll", RollWord(vote),
                                       static_cast<float>(worthCopper), {}, itemId);
                break;
        }
        voted = true;
    }

    return voted;
}

namespace
{
// Professions WR12: the bot's skill path wants units of the item beyond what the bot holds
bool WantsMaterial(Player* bot, ItemTemplate const* proto)
{
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI || !botAI->KeepsPossessions())
        return false;
    SkillPath::Path const* path = Planner::KeptPath(botAI);
    SkillPath::Material const* material = path ? SkillPath::MaterialOf(*path, proto->ItemId) : nullptr;
    return material && material->wanted > 0;
}
}  // namespace

RollVote LootRollAction::CalculateRollVote(ItemTemplate const* proto, ItemUsage usage)
{
    if (usage == ITEM_USAGE_NONE)
    {
        std::ostringstream out;
        out << proto->ItemId;
        usage = AI_VALUE2(ItemUsage, "item usage", out.str());
    }

    RollVote needVote = PASS;
    switch (usage)
    {
        case ITEM_USAGE_EQUIP:
        case ITEM_USAGE_REPLACE:
        case ITEM_USAGE_GUILD_TASK:
        case ITEM_USAGE_BAD_EQUIP:
        case ITEM_USAGE_QUEST:
            needVote = NEED;
            break;
        case ITEM_USAGE_SKILL:
            // A persistent bot needs only a material its skill path still wants; the rest it greeds
            needVote = WantsMaterial(bot, proto) ? NEED : GREED;
            break;
        case ITEM_USAGE_USE:
        case ITEM_USAGE_AH:
        case ITEM_USAGE_VENDOR:
        case ITEM_USAGE_BANK:
        // What the bot keeps or shoots is of use to it, but no upgrade (groups-3 GC19)
        case ITEM_USAGE_KEEP:
        case ITEM_USAGE_AMMO:
            needVote = GREED;
            break;
        case ITEM_USAGE_DISENCHANT:
            needVote = sPlayerbotAIConfig.LootRollDisenchant ? DISENCHANT : GREED;
            break;
        default:
            break;
    }

    return StoreLootAction::IsLootAllowed(proto->ItemId, GET_PLAYERBOT_AI(bot)) ? needVote : PASS;
}

bool MasterLootRollAction::isUseful() { return !IsRealPlayer(botAI->GetMaster()); }

bool MasterLootRollAction::Execute(Event event)
{
    Player* bot = QueryItemUsageAction::botAI->GetBot();

    WorldPacket p(event.getPacket());  // WorldPacket packet for CMSG_LOOT_ROLL, (8+4+1)
    ObjectGuid creatureGuid;
    uint32 mapId;
    uint32 itemSlot;
    uint32 itemId;
    uint32 randomSuffix;
    uint32 randomPropertyId;
    uint32 count;
    uint32 timeout;

    p.rpos(0);              // reset packet pointer
    p >> creatureGuid;      // creature guid what we're looting
    p >> mapId;             /// 3.3.3 mapid
    p >> itemSlot;          // the itemEntryId for the item that shall be rolled for
    p >> itemId;            // the itemEntryId for the item that shall be rolled for
    p >> randomSuffix;      // randomSuffix
    p >> randomPropertyId;  // item random property ID
    p >> count;             // items in stack
    p >> timeout;           // the countdown time to choose "need" or "greed"

    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(itemId);
    if (!proto)
        return false;

    Group* group = bot->GetGroup();
    if (!group)
        return false;

    group->CountRollVote(bot->GetGUID(), creatureGuid, CalculateRollVote(proto));

    return true;
}

bool CanBotUseToken(ItemTemplate const* proto, Player* bot)
{
    // Get the bitmask for the bot's class
    uint32 botClassMask = (1 << (bot->getClass() - 1));

    // Check if the bot's class is allowed to use the token
    if (proto->AllowableClass & botClassMask)
        return true; // Bot's class is eligible to use this token

    return false; // Bot's class cannot use this token
}

bool RollUniqueCheck(ItemTemplate const* proto, Player* bot)
{
    if (proto->HasFlag(ITEM_FLAG_UNIQUE_EQUIPPABLE) || proto->MaxCount == 1)
        return (bot->GetItemCount(proto->ItemId, true) > 0);

    return false;
}

bool CanBotDisenchant(ItemTemplate const* proto, Player* bot)
{
    // A DE win on an item without DisenchantID destroys it
    return proto->DisenchantID && proto->Bonding == BIND_WHEN_PICKED_UP && bot->HasSkill(SKILL_ENCHANTING) &&
           bot->GetSkillValue(SKILL_ENCHANTING) >= proto->RequiredDisenchantSkill;
}

bool RollAction::Execute(Event event)
{
    std::string link = event.getParam();

    if (link.empty())
    {
        bot->DoRandomRoll(1, 100);
        return false;
    }
    ItemIds itemIds = chat->parseItems(link);
    if (itemIds.empty())
        return false;
    uint32 itemId = *itemIds.begin();
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(itemId);
    if (!proto)
        return false;

    if (RollUniqueCheck(proto, bot))
        return false;

    std::string itemUsageParam;
    itemUsageParam = std::to_string(itemId);

    ItemUsage usage = AI_VALUE2(ItemUsage, "item usage", itemUsageParam);
    switch (proto->Class)
    {
        case ITEM_CLASS_WEAPON:
        case ITEM_CLASS_ARMOR:
        if (usage == ITEM_USAGE_EQUIP || usage == ITEM_USAGE_REPLACE || usage == ITEM_USAGE_BAD_EQUIP)
            bot->DoRandomRoll(1, 100);
    }
    return true;
}
