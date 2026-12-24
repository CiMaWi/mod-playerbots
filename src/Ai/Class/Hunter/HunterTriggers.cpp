/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "HunterTriggers.h"
#include "GenericSpellActions.h"
#include "GenericTriggers.h"
#include "HunterActions.h"
#include "Live.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "SharedDefines.h"
#include "SurvivalPick.h"
#include "TargetValue.h"
#include "Upkeep.h"

bool HunterAspectOfTheDragonhawkTrigger::IsActive()
{
    Unit* target = GetTarget();
    if (!target)
        return false;

    if (!SpellTrigger::IsActive())
        return false;

    if (botAI->HasAura("aspect of the hawk", target) ||
        botAI->HasAura("aspect of the dragonhawk", target))
        return false;

    if (botAI->HasAura("aspect of the viper", target))
        return AI_VALUE2(uint8, "mana", "self target") >= 60;

    return true;
}

bool MastersCallOnPartyTrigger::IsActive()
{
    // the member search is a scan of the group with line of sight: not every tick of a PvE fight
    if (!bot->InBattleground() && !Live::FightsPlayers(bot))
        return false;
    Unit* const target = GetTarget();
    Player* const mate = target ? target->ToPlayer() : nullptr;
    if (!mate || !Live::FightsPlayers(mate) || !bot->IsWithinDistInMap(mate, YARDS) ||
        !botAI->CanCastSpell("master's call", mate))
        return false;
    Unit const* const victim = mate->GetVictim();
    return Survival::PlayersOn(mate) || (victim && !mate->IsWithinMeleeRange(victim));
}

bool IntimidationTrigger::IsActive() { return BuffTrigger::IsActive() && !AI_VALUE(bool, "able tank"); }

bool HuntersPetDeadTrigger::IsActive()
{
    // Revive Pet casts for ten seconds: under attack it is broken and would begin again until the hunter dies
    return bot->getAttackers().empty() && AI_VALUE(bool, "pet dead") && !AI_VALUE2(bool, "mounted", "self target");
}

bool HuntersPetMediumHealthTrigger::IsActive()
{
    Unit* pet = AI_VALUE(Unit*, "pet target");
    return pet && AI_VALUE2(uint8, "health", "pet target") < sPlayerbotAIConfig.MediumHealth &&
           !AI_VALUE2(bool, "dead", "pet target") && !AI_VALUE2(bool, "mounted", "self target");
}

bool HunterPetNotHappy::IsActive()
{
    return !AI_VALUE(bool, "pet happy") && !AI_VALUE2(bool, "mounted", "self target");
}

bool HunterAspectOfThePackTrigger::IsActive()
{
    return BuffTrigger::IsActive() && !botAI->HasAura("aspect of the cheetah", GetTarget());
};

bool HunterLowAmmoTrigger::IsActive()
{
    uint32 ammoCount = AI_VALUE2(uint32, "item count", "ammo");
    return bot->GetGroup() && ammoCount > 0 && ammoCount < 100;
}

bool HunterNoAmmoTrigger::IsActive()
{
    // FindAmmo is the item usage's own test (a projectile of the ranged weapon's kind the bot can use; EQUIP while no
    // ammo is equipped), so the equip action takes what it finds
    return !Upkeep::EquippedAmmoId(bot) && botAI->FindAmmo();
}

// Valid targets for "Improved Tracking".
// Optional/Utility targets (uncomment for SelfBot).
bool NoTrackTrigger::IsActive()
{
    std::vector<std::string> track_list = {
        "track beasts",
        "track demons",
        "track dragonkin",
        "track elementals",
        "track giants",
        "track humanoids",
        "track undead",
        // "track hidden",
        // "find herbs",
        // "find minerals",
        // "find fish",
        // "find treasure",
    };

    for (auto &track: track_list)
    {
        if (botAI->HasAura(track, bot))
            return false;
    }

    return true;
}
