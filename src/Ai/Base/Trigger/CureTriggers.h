/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_CURETRIGGERS_H
#define PLAYERBOTS_CURETRIGGERS_H

#include "GenericTriggers.h"

class PlayerbotAI;
class Unit;

class NeedCureTrigger : public SpellTrigger
{
public:
    NeedCureTrigger(PlayerbotAI* botAI, std::string const spell, uint32 dispelType)
        : SpellTrigger(botAI, spell, 1 * IN_MILLISECONDS), dispelType(dispelType)
    {
    }

    std::string const GetTargetName() override { return "self target"; }
    bool IsActive() override;
    // Another bot's live Dispel claim covers the trigger's target and type (CF.290): read by the Dispel row in every
    // check, never through this trigger's answer cached for its interval
    bool Claimed();
    // A dispel is a timed reaction (G0h2): at the natural cadence's interval while it runs, else once a second, and
    // at once while the answer to an aura is due or a friend has a new one (ReactionKeys::LookAtAuras)
    bool IsReactionTrigger() override { return true; }

protected:
    uint32 dispelType;
};

// An enemy's buff on the bot's target (CF.279): one of the type the harm tiers count (the lowest only with the mana for
// it, KC.265, and while no patient is critical, KC.266) that its owner does not put back (CF.280 (1)); the claim of
// another bot's press is read by the row
class TargetAuraDispelTrigger : public NeedCureTrigger
{
public:
    TargetAuraDispelTrigger(PlayerbotAI* botAI, std::string const spell, uint32 dispelType)
        : NeedCureTrigger(botAI, spell, dispelType)
    {
    }

    std::string const GetTargetName() override { return "current target"; }
    bool IsActive() override;
};

// The member the action's own pick names, `party member to dispel` with the action's qualifier "<type> <spell>"
// (CF.282 (1)): one value for trigger and action, a unit within the spell's range; asked again for another bot's
// press, since the pick is cached for a second (CF.281 (2)); the row reads the claim itself (CF.290). A pick of the
// lowest tier waits while the healer's patient is critical (KC.266)
class PartyMemberNeedCureTrigger : public NeedCureTrigger
{
public:
    PartyMemberNeedCureTrigger(PlayerbotAI* botAI, std::string const spell, uint32 dispelType)
        : NeedCureTrigger(botAI, spell, dispelType)
    {
    }

    Value<Unit*>* GetTargetValue() override;
    bool IsActive() override;

private:
    Value<Unit*>* pick = nullptr;
};

class NeedWorldBuffTrigger : public Trigger
{
public:
    NeedWorldBuffTrigger(PlayerbotAI* botAI) : Trigger(botAI) {}

    bool IsActive() override;
};

#endif
