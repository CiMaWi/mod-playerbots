/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ATTACKACTION_H
#define PLAYERBOTS_ATTACKACTION_H

#include "MovementActions.h"

class PlayerbotAI;

class AttackAction : public MovementAction
{
public:
    AttackAction(PlayerbotAI* botAI, std::string const name) : MovementAction(botAI, name) {}

    Steering::Raw WalkKind() const override { return Steering::Raw::Own; }
    bool Execute(Event event) override;
    bool ExecuteExactTarget(Unit* target);
    // The engine rule's way into the combat engine (EngineRules.h, CF9e): Attack with its wait for attack honoured
    bool EnterFight(Unit* target);
    // EnterFight for an attacker beside the bot that may be out of its sight (EngineRules::FoughtBeside, awareness-8
    // BA9): the door lets a refusal pass that a held target keeps too, the reach actions walk into the sight
    bool StepUp(Unit* target);

protected:
    bool Attack(Unit* target, bool with_pet = true, bool immediate = false);
    // Attack's last step before the attack starts, after every refusal: false is no attack
    virtual bool NoteStart(Unit* /*target*/) { return true; }
    // Attack swings at a target in melee reach, a melee bot at any distance
    bool ShouldMelee(Unit* target) const;
    // Attack's "already attacking" test (CF.80): the target is the current target and the bot's victim, the bot is in
    // combat and its melee state matches shouldMelee; the melee filler is useless while it holds
    bool AlreadyAttacking(Unit* target, Unit* currentTarget, bool shouldMelee) const;

private:
    bool _stepsUp = false;
};

class AttackMyTargetAction : public AttackAction
{
public:
    AttackMyTargetAction(PlayerbotAI* botAI, std::string const name = "attack my target") : AttackAction(botAI, name) {}

    bool Execute(Event event) override;
};

class AttackDuelOpponentAction : public AttackAction
{
public:
    AttackDuelOpponentAction(PlayerbotAI* botAI, std::string const name = "attack duel opponent")
        : AttackAction(botAI, name)
    {
    }

public:
    bool Execute(Event event) override;
    bool isUseful() override;
};

class MeleeAction : public AttackAction
{
public:
    MeleeAction(PlayerbotAI* botAI) : AttackAction(botAI, "melee") {}

    std::string const GetTargetName() override { return "current target"; }
    bool isUseful() override;
};

#endif
