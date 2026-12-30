/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "NewRpgStrategy.h"

#include "NewRpgMultipliers.h"
#include "NewRpgQuestGuard.h"

NewRpgStrategy::NewRpgStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

std::vector<NextAction> NewRpgStrategy::getDefaultActions()
{
    // the releavance should be greater than grind
    return {
        NextAction("new rpg status update", 11.0f)
    };
}

void NewRpgStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    // The steps below are fresh pushes: each is kept only for the tick its trigger asked for it. A step left over from
    // the tick before a loot window opened walked on or handed a quest in inside it (planner PX3)
    triggers.push_back(
        new TriggerNode(
            "go grind status",
            {
                NextAction("new rpg go grind", 3.0f, true)
            }
        )
    );
    triggers.push_back(
        new TriggerNode(
            "go camp status",
            {
                NextAction("new rpg go camp", 3.0f, true)
            }
        )
    );
    triggers.push_back(
        new TriggerNode(
            "wander random status",
            {
                NextAction("new rpg wander random", 3.0f, true)
            }
        )
    );
    triggers.push_back(
        new TriggerNode(
            "wander npc status",
            {
                NextAction("new rpg wander npc", 3.0f, true)
            }
        )
    );
    triggers.push_back(
        new TriggerNode(
            "do quest status",
            {
                NextAction("new rpg do quest", 3.0f, true)
            }
        )
    );
    triggers.push_back(
        new TriggerNode(
            "travel flight status",
            {
                NextAction("new rpg travel flight", 3.0f, true)
            }
        )
    );
    triggers.push_back(
        new TriggerNode(
            "outdoor pvp status",
            {
                NextAction("new rpg outdoor pvp", 3.0f, true)
            }
        )
    );
    triggers.push_back(
        new TriggerNode(
            "do gather status",
            {
                NextAction("new rpg do gather", 3.0f, true)
            }
        )
    );
    triggers.push_back(
        new TriggerNode(
            "do fish status",
            {
                NextAction("new rpg do fish", 3.0f, true)
            }
        )
    );
    triggers.push_back(
        new TriggerNode(
            "do join status",
            {
                NextAction("new rpg do join", 3.0f, true)
            }
        )
    );
    triggers.push_back(
        new TriggerNode(
            "errands status",
            {
                NextAction("new rpg errands", 3.0f, true)
            }
        )
    );
    // Ahead of the holder's executor (3.0): the follower is a held trip's one stepper (WT64b)
    triggers.push_back(
        new TriggerNode(
            "trip held",
            {
                NextAction("new rpg travel", 3.1f, true)
            }
        )
    );
    // Economy EC9b: below the loot looks (5.0) and the loot actions, above the grind pick (4.0) and every status action
    triggers.push_back(new TriggerNode("kill on the way", {NextAction("kill on the way", 4.5f, true)}));
    // No action: the trigger tells the planner that a need rose
    triggers.push_back(new TriggerNode("inventory pressure", {}));
    // A running mailbox, bank or craft visit holds the bot until it ends: above the errand start and the status update
    // (a bot runs one visit at a time)
    triggers.push_back(
        new TriggerNode(
            "visit active",
            {
                NextAction("new rpg visit", 13.0f)
            }
        )
    );
    // Below the loot (6 to 8), above the meals (4), which it leaves the bot while the giver is near
    triggers.push_back(new TriggerNode("quest scene", {NextAction("guard quest scene", 5.5f)}));
}

void NewRpgStrategy::InitMultipliers(std::vector<Multiplier*>& multipliers)
{
    multipliers.push_back(new NewRpgGrindMultiplier(botAI));
    multipliers.push_back(new QuestSceneMultiplier(botAI));
}
