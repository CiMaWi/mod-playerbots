/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ESTIMATEDLIFETIMEVALUE_H
#define PLAYERBOTS_ESTIMATEDLIFETIMEVALUE_H

#include "NamedObjectContext.h"
#include "PossibleTargetsValue.h"
#include "TargetValue.h"
#include "Value.h"

class PlayerbotAI;
class Unit;

// What a life estimate reads of the fight, whichever enemy it is for: read once by who asks for several
struct LifeReading
{
    float groupDps = 0.0f;
    float othersDps = 0.0f;  // of it, without the bot's own share
    uint32 attackers = 0;
};
LifeReading ReadLife(PlayerbotAI* botAI);
float EstimatedLifeSeconds(LifeReading const& reading, Unit* target, bool othersOnly = false);

// The seconds `target` still lives by "estimated group dps" (LifeRules.h); every reader of a life asks here. That
// number is made for creatures: against a player (or what a player owns), who moves, holds, heals and is held, the bots
// do about a quarter of it (level 80, 2026-12-23: 350 to 900 a second where it says 2,400), and with the whole of it no
// lasting effect was ever worth its cast. `othersOnly` leaves the bot's own share out (the cast veto: it deals none
// while it casts)
float EstimatedLifeSeconds(PlayerbotAI* botAI, Unit* target, bool othersOnly = false);

// EstimatedLifeSeconds of the qualifier's target
class EstimatedLifetimeValue : public FloatCalculatedValue, public Qualified
{
public:
    EstimatedLifetimeValue(PlayerbotAI* botAI) : FloatCalculatedValue(botAI, "estimated lifetime") {}

public:
    float Calculate() override;
};

class EstimatedGroupDpsValue : public FloatCalculatedValue
{
public:
    EstimatedGroupDpsValue(PlayerbotAI* botAI)
        : FloatCalculatedValue(botAI, "estimated group dps", 20 * IN_MILLISECONDS)
    {
    }

public:
    float Calculate() override;
    // The bot's own share of the last estimate (the cast veto, CF.82, takes the others' damage)
    float OwnDps() const { return ownDps; }

protected:
    float GetBasicGs(uint32 level);

    float ownDps = 0.0f;
};

#endif
