/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "EnemyPetFacts.h"

#include <algorithm>

#include "Pet.h"
#include "Player.h"
#include "ReachRule.h"
#include "SpellAuraEffects.h"

namespace
{
bool OfOwnSide(Player* bot, Unit const* unit)
{
    Player* const player = unit ? unit->GetCharmerOrOwnerPlayerOrPlayerItself() : nullptr;
    return player && (player == bot || player->IsInSameRaidWith(bot));
}

// Someone of the bot's side strikes it, looks at it to cast, or has damage over time on it
bool Attacked(Player* bot, Unit* pet)
{
    if (std::any_of(pet->getAttackers().begin(), pet->getAttackers().end(),
                    [bot](Unit const* attacker) { return OfOwnSide(bot, attacker); }))
        return true;
    for (Player const* member : ReachRule::MembersInReach(bot))
        if (member->IsAlive() && member->GetTarget() == pet->GetGUID())
            return true;
    Unit::AuraEffectList const& harms = pet->GetAuraEffectsByType(SPELL_AURA_PERIODIC_DAMAGE);
    return std::any_of(harms.begin(), harms.end(),
                       [bot](AuraEffect const* harm) { return OfOwnSide(bot, harm->GetCaster()); });
}
}  // namespace

EnemyPetRules::Facts EnemyPetFacts::Of(Player* bot, Unit* pet)
{
    EnemyPetRules::Facts facts;
    Unit const* const owner = pet->GetOwner();
    facts.kind = EnemyPetRules::KindOf(pet->GetEntry(), pet->IsPet() && owner && owner->getClass() == CLASS_HUNTER);
    facts.health = pet->GetHealthPct() / 100.0f;
    facts.fights = pet->GetVictim() != nullptr;
    facts.attacked = Attacked(bot, pet);
    return facts;
}
