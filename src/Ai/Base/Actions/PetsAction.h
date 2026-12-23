/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PETSACTION_H
#define PLAYERBOTS_PETSACTION_H

#include "Action.h"
#include <string>

class Guardian;
class PlayerbotAI;

// CF.307 (3): the autocast rule's inputs now (PetRules::Inputs: the pet, an able tank, the fight's held bit, the focus
// its taunt needs)
uint64 PetAutocastInputs(PlayerbotAI* botAI);
// Toggles the pets' and guardians' autocasts whose state differs from the rule and stores the inputs applied; true when
// one changed
bool ApplyPetAutocast(PlayerbotAI* botAI);

// A unit the pet bar orders with this pet: the pet itself, or a guardian of the same kind (Feral Spirit's two wolves,
// Force of Nature's three treants), as the core's own pet bar handler reads it. The other guardians (a gargoyle, the
// army, the elementals) have no pet bar; their own scripts pick the target
bool TakesPetOrders(Guardian const* pet, Unit const* unit);

// CF.336: the react state of `Playerbots.DefaultPetStance` (0 passive, 1 defensive, 2 aggressive; else defensive) and
// its text; the one mapping the stance command and the new-pet rule share
ReactStates DefaultPetReact(std::string* text = nullptr);
// A bot's pet that has come out (summoned, at login, brought back) is told apart from the last one seen by its guid,
// one compare; when it is passive it is set to the default stance. The pull's and the world-PvP leave's own passive
// spells act on a pet that is already out and are not touched; one that comes out while the leave lasts stays passive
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
