/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_REACHTARGETACTIONS_H
#define PLAYERBOTS_REACHTARGETACTIONS_H

#include "GenericSpellActions.h"
#include "MovementActions.h"

class PlayerbotAI;

// The path a reach ordered for the fight ends where the bot stands, with its wait; another move goes on. For a target
// the bot no longer perceives (VP.1)
void StopReachPath(PlayerbotAI* botAI);

class ReachTargetAction : public MovementAction
{
public:
    ReachTargetAction(PlayerbotAI* botAI, std::string const name, float distance)
        : MovementAction(botAI, name), distance(distance)
    {
    }

    Steering::Raw WalkKind() const override { return Steering::Raw::Own; }
    bool Execute(Event event) override;
    bool isUseful() override;
    std::string const GetTargetName() override;
    bool MayGrant() override;

protected:
    float distance;
    // A permission in a fight (reach melee, spell, party member to heal, pull); the others move as before
    bool permission = true;
    // CF.122: its reach is a melee reach (reach melee): the bot walks there before it starts a cast a move breaks
    bool melee = false;
    // CF.326: a casttrace bot writes the branch each Execute ended in (the heal reach, the melee reach) as this row
    bool traceBranches = false;
    char const* traceLabel = "heal reach";

private:
    bool Reach(Unit* target);
    void TraceBranch(Unit* target, bool done);

    uint32 traceMs = 0;  // the next time a branch row may be written, at most one a second
};

class CastReachTargetSpellAction : public CastSpellAction
{
public:
    CastReachTargetSpellAction(PlayerbotAI* botAI, std::string const spell, float distance)
        : CastSpellAction(botAI, spell), distance(distance)
    {
    }

    bool isUseful() override;

protected:
    float distance;
};

class ReachMeleeAction : public ReachTargetAction
{
public:
    ReachMeleeAction(PlayerbotAI* botAI) : ReachTargetAction(botAI, "reach melee", sPlayerbotAIConfig.MeleeDistance)
    {
        melee = true;
        traceBranches = true;
        traceLabel = "melee reach";
    }
};

class ReachSpellAction : public ReachTargetAction
{
public:
    ReachSpellAction(PlayerbotAI* botAI);
};

// awareness-5 AX7d2: the walk to the creature the bot holds before the fight, a little into the hold's range. A plain
// move: the fight layer steers by the current target
class ReachHoldTargetAction : public ReachTargetAction
{
public:
    ReachHoldTargetAction(PlayerbotAI* botAI);

    bool Execute(Event event) override;
    bool isUseful() override;
    std::string const GetTargetName() override { return "hold target"; }
};

class ReachPartyMemberToHealAction : public ReachTargetAction
{
public:
    ReachPartyMemberToHealAction(PlayerbotAI* botAI);

    bool Execute(Event event) override;
    std::string const GetTargetName() override;
    // KC32: the last Execute was refused only because the walk this action ordered still runs (HealRules::ReachWalks);
    // the trace writes no failed reach then
    bool Walks() const;

private:
    uint32 _orderedMs = 0;  // the time of the last move this action ordered (LastMovement::msTime)
};

class ReachPartyMemberToResurrectAction : public ReachTargetAction
{
public:
    ReachPartyMemberToResurrectAction(PlayerbotAI* botAI);

    std::string const GetTargetName() override;
};

#endif
