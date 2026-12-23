/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "EnemyPetFacts.h"

#include <algorithm>

#include "Player.h"

EnemyPetRules::Facts EnemyPetFacts::Of(Player* bot, Unit* pet)
{
    EnemyPetRules::Facts facts;
    Player const* const owner = pet->GetCharmerOrOwnerPlayerOrPlayerItself();
    facts.kind = EnemyPetRules::KindOf(pet->GetEntry(), owner && owner->getClass() == CLASS_HUNTER);
    facts.health = pet->GetHealthPct() / 100.0f;
    facts.fights = pet->GetVictim() != nullptr;
    facts.attacked = std::any_of(pet->getAttackers().begin(), pet->getAttackers().end(),
                                 [bot](Unit const* attacker)
                                 {
                                     Player const* const mate = attacker->ToPlayer();
                                     return mate && (mate == bot || mate->IsInSameRaidWith(bot));
                                 });
    return facts;
}
