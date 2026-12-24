/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */
#ifndef PLAYERBOTS_SIEGETASKACTION_H
#define PLAYERBOTS_SIEGETASKACTION_H

#include "AttackAction.h"

class Creature;
class GameObject;

// What Strand's and Wintergrasp's task actions share: engines and guns are boarded and gates shot in the same way
class SiegeTaskAction : public AttackAction
{
protected:
    using AttackAction::AttackAction;

    // From the mount, and out of a form that hands cannot be used in
    void GetOff();
    // Walks to an empty engine or gun and takes its driver's seat
    bool Board(Creature* engine);
    bool IsEmpty(Creature const* engine) const;
    // The driver's own shot at a building; the engine stands within its reach. A shot flies flat and the first on foot
    // in its way stops it, friend or foe; with a lob, an angle in radians, it flies over their heads
    bool Shoot(GameObject const& building, uint32 shot, std::optional<float> lob = {});
    // As a player's click does, where no lock asks for a spell
    bool Use(GameObject const& object);
    // Where one does: the spell a click casts then
    bool Click(GameObject* object, uint32 opens);
};

#endif
