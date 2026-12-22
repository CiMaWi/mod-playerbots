/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PETSACTION_H
#define PLAYERBOTS_PETSACTION_H

#include "Action.h"
#include <string>

class PlayerbotAI;

// CF.307 (3): the autocast rule's inputs now (PetRules::Inputs: an able tank, the fight's held bit, the focus
// its taunt needs)
uint8 PetAutocastInputs(PlayerbotAI* botAI);
// Toggles the pets' and guardians' autocasts whose state differs from the rule and stores the inputs applied; true when
// one changed
bool ApplyPetAutocast(PlayerbotAI* botAI);

// CF.336: the react state of `Playerbots.DefaultPetStance` (0 passive, 1 defensive, 2 aggressive; else defensive) and
// its text; the one mapping the stance command and the new-pet rule share
ReactStates DefaultPetReact(std::string* text = nullptr);
// A bot's pet that has come out (summoned, at login, brought back) is told apart from the last one seen by its guid,
// one compare; when it is passive it is set to the default stance. The pull's and the world-PvP leave's own passive
// spells act on a pet that is already out and are not touched
void NoteBotPet(Player* bot, ObjectGuid& petSeen);

class PetsAction : public Action
{
public:
    PetsAction(PlayerbotAI* botAI, std::string const& defaultCmd = "") : Action(botAI, "pet"), defaultCmd(defaultCmd) {}

    bool Execute(Event event) override;

private:
    std::string defaultCmd;
};

class TogglePetSpellAutoCastAction : public Action
{
public:
    TogglePetSpellAutoCastAction(PlayerbotAI* botAI) : Action(botAI, "toggle pet spell") {}
    virtual bool Execute(Event event) override;
};

class PetAttackAction : public Action
{
public:
    PetAttackAction(PlayerbotAI* botAI) : Action(botAI, "pet attack target") {}
    virtual bool Execute(Event event) override;
};

class SetPetStanceAction : public Action
{
public:
    SetPetStanceAction(PlayerbotAI* botAI) : Action(botAI, "set pet stance") {}

    bool Execute(Event event) override;
};

#endif
