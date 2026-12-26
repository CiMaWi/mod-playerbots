/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_NEWRPGQUESTGUARD_H
#define PLAYERBOTS_NEWRPGQUESTGUARD_H

#include "AttackAction.h"
#include "Multiplier.h"
#include "Trigger.h"

class Creature;
class Quest;

// Questing-coverage WQC1 `escort`: the scene a quest's giver plays from the accept on (QuestGuardRules.h). It is no
// RPG status: it holds the bot beside the giver whatever its status or order is, and that goes on when the scene ends
namespace QuestGuard
{
// The accept's hook: a quest the executor works by Work::Escort begins its guard at the giver. O(1)
void Begin(PlayerbotAI* botAI, Quest const* quest, ObjectGuid giver);
}  // namespace QuestGuard

class QuestSceneTrigger : public Trigger
{
public:
    QuestSceneTrigger(PlayerbotAI* botAI) : Trigger(botAI, "quest scene") {}
    bool IsActive() override;
};

// Follows the scene's giver, or leads one that follows the bot, and attacks what attacks it
class GuardQuestSceneAction : public AttackAction
{
public:
    GuardQuestSceneAction(PlayerbotAI* botAI) : AttackAction(botAI, "guard quest scene") {}
    bool Execute(Event event) override;

private:
    Unit* FoeOf(Creature* giver) const;
    void Beside(Creature* giver);
    // False: the bot finds no way to where the quest ends
    bool Lead();
    void Rouse(Creature* giver);
    void End(char const* reason, float yards);
};

// While a scene runs the RPG's own actions and the grind's pick wait, and the loot as QuestGuard::MayLoot says
class QuestSceneMultiplier : public Multiplier
{
public:
    QuestSceneMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, "quest scene") {}
    float GetValue(Action* action) override;
};

#endif
