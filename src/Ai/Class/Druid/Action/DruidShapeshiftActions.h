/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_DRUIDSHAPESHIFTACTIONS_H
#define PLAYERBOTS_DRUIDSHAPESHIFTACTIONS_H

#include "GenericSpellActions.h"

class PlayerbotAI;

namespace druid
{
// The step out of the bot's form that a spell needs (combat-foundation INTERFACE 15.37): none where the form allows
// the spell (the game's own test), `cancel tree form` in tree form, `caster form` in any other form. None either while
// the cast at `target` (null: the bot itself) would be refused out of the form too (the bot walks or turns first, the
// target is out of range): it stays in its form until the cast can start, so no exit loses the form's power for
// nothing (class combat 2, KD7)
std::vector<NextAction> LeaveFormFor(PlayerbotAI* botAI, std::string const& spell, Unit* target = nullptr);

// Whether the bot's mana pays for the spell and the form it steps out of for it, so the form's row can take the form
// back after the cast (KC.219); true where the form allows the spell
bool CoversFormReturn(PlayerbotAI* botAI, std::string const& spell);
}  // namespace druid

class CastBearFormAction : public CastBuffSpellAction
{
public:
    CastBearFormAction(PlayerbotAI* botAI) : CastBuffSpellAction(botAI, "bear form") {}

    bool isUseful() override;
    bool isPossible() override;
    std::vector<NextAction> getPrerequisites() override;
};

class CastDireBearFormAction : public CastBuffSpellAction
{
public:
    CastDireBearFormAction(PlayerbotAI* botAI) : CastBuffSpellAction(botAI, "dire bear form") {}

    std::vector<NextAction> getPrerequisites() override;
    std::vector<NextAction> getAlternatives() override;
};

class CastCatFormAction : public CastBuffSpellAction
{
public:
    CastCatFormAction(PlayerbotAI* botAI) : CastBuffSpellAction(botAI, "cat form") {}

    std::vector<NextAction> getPrerequisites() override;
};

class CastTreeFormAction : public CastBuffSpellAction
{
public:
    CastTreeFormAction(PlayerbotAI* botAI) : CastBuffSpellAction(botAI, "tree of life") {}

    bool isUseful() override;
};

class CastMoonkinFormAction : public CastBuffSpellAction
{
public:
    CastMoonkinFormAction(PlayerbotAI* botAI) : CastBuffSpellAction(botAI, "moonkin form") {}

    std::vector<NextAction> getPrerequisites() override;
};

class CastAquaticFormAction : public CastBuffSpellAction
{
public:
    CastAquaticFormAction(PlayerbotAI* botAI) : CastBuffSpellAction(botAI, "aquatic form") {}
};

// No spell of its own: leaves whatever form the bot is in (the combat-names check lists a spell action with no spell)
class CastCasterFormAction : public Action
{
public:
    CastCasterFormAction(PlayerbotAI* botAI) : Action(botAI, "caster form") {}

    bool Execute(Event event) override;
    bool isUseful() override;
    bool isPossible() override { return true; }
};

// The bot's form cancelled and cast again (KC.222): every shapeshift frees the bot of its roots and snares that are not
// crowd control (the core's RemoveAurasByShapeShift). Useful in that form while the mana pays for it and ReshiftRules.h
// agrees; the table's Free row asks when a hold is long and costs the fight
class CastReshiftAction : public CastBuffSpellAction
{
public:
    // `word`: the form's word in the action's name, where it is not the spell's
    CastReshiftAction(PlayerbotAI* botAI, std::string const& form, uint32 formAura, std::string const& word = "")
        : CastBuffSpellAction(botAI, form), actionName("reshift " + (word.empty() ? form : word)), formAura(formAura)
    {
    }

    std::string const& getName() override { return actionName; }
    bool Execute(Event event) override;
    bool isUseful() override;

private:
    std::string const actionName;
    uint32 const formAura;
    uint32 shiftedMs = 0;  // the last one, in getMSTime(); 0: none yet
};

class CastReshiftCatFormAction : public CastReshiftAction
{
public:
    CastReshiftCatFormAction(PlayerbotAI* botAI) : CastReshiftAction(botAI, "cat form", 768) {}
};

class CastReshiftBearFormAction : public CastReshiftAction
{
public:
    CastReshiftBearFormAction(PlayerbotAI* botAI) : CastReshiftAction(botAI, "bear form", 5487) {}
};

class CastReshiftDireBearFormAction : public CastReshiftAction
{
public:
    CastReshiftDireBearFormAction(PlayerbotAI* botAI) : CastReshiftAction(botAI, "dire bear form", 9634) {}
};

class CastReshiftMoonkinFormAction : public CastReshiftAction
{
public:
    CastReshiftMoonkinFormAction(PlayerbotAI* botAI) : CastReshiftAction(botAI, "moonkin form", 24858) {}
};

class CastReshiftTreeFormAction : public CastReshiftAction
{
public:
    CastReshiftTreeFormAction(PlayerbotAI* botAI) : CastReshiftAction(botAI, "tree of life", 33891, "tree form") {}
};

// Cancels one form's aura; no spell of its own
class CastCancelDruidAction : public Action
{
public:
    CastCancelDruidAction(PlayerbotAI* botAI, std::string const& actionName, std::string const& auraName, uint32 auraId)
        : Action(botAI, actionName), auraName(auraName), auraId(auraId)
    {
    }

    bool Execute(Event event) override;
    bool isUseful() override;
    bool isPossible() override { return true; }

private:
    std::string auraName;
    uint32 auraId;
};

class CastCancelTreeFormAction : public CastCancelDruidAction
{
public:
    CastCancelTreeFormAction(PlayerbotAI* botAI)
        : CastCancelDruidAction(botAI, "cancel tree form", "tree of life", 33891)
    {
    }
};

class CastCancelTravelFormAction : public CastCancelDruidAction
{
public:
    CastCancelTravelFormAction(PlayerbotAI* botAI)
        : CastCancelDruidAction(botAI, "cancel travel form", "travel form", 783)
    {
    }
};

class CastCancelBearFormAction : public CastCancelDruidAction
{
public:
    CastCancelBearFormAction(PlayerbotAI* botAI) : CastCancelDruidAction(botAI, "cancel bear form", "bear form", 5487) {}
};

class CastCancelDireBearFormAction : public CastCancelDruidAction
{
public:
    CastCancelDireBearFormAction(PlayerbotAI* botAI)
        : CastCancelDruidAction(botAI, "cancel dire bear form", "dire bear form", 9634)
    {
    }
};

class CastCancelCatFormAction : public CastCancelDruidAction
{
public:
    CastCancelCatFormAction(PlayerbotAI* botAI) : CastCancelDruidAction(botAI, "cancel cat form", "cat form", 768) {}
};

class CastCancelMoonkinFormAction : public CastCancelDruidAction
{
public:
    CastCancelMoonkinFormAction(PlayerbotAI* botAI)
        : CastCancelDruidAction(botAI, "cancel moonkin form", "moonkin form", 24858)
    {
    }
};

class CastCancelAquaticFormAction : public CastCancelDruidAction
{
public:
    CastCancelAquaticFormAction(PlayerbotAI* botAI)
        : CastCancelDruidAction(botAI, "cancel aquatic form", "aquatic form", 1066)
    {
    }
};

#endif
