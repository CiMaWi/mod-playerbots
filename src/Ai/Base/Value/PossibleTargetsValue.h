/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_POSSIBLETARGETSVALUE_H
#define PLAYERBOTS_POSSIBLETARGETSVALUE_H

#include <cstdint>

#include "NearestUnitsValue.h"
#include "PlayerbotAIConfig.h"
#include "StepKeptValue.h"

class PlayerbotAI;

namespace AwarenessRules
{
enum class GridReason : std::uint8_t;
struct Picture;
}  // namespace AwarenessRules

class PossibleTargetsValue : public NearestUnitsValue
{
public:
    PossibleTargetsValue(PlayerbotAI* botAI, std::string const name = "possible targets",
                         float range = sPlayerbotAIConfig.SightDistance, bool ignoreLos = false)
        : NearestUnitsValue(botAI, name, range, ignoreLos)
    {
    }

protected:
    void FindUnits(std::list<Unit*>& targets) override;
    bool AcceptUnit(Unit* unit) override;
    // A player by the sight the bot's role needs to act (Steering::SeesToAct), as the attack door asks it. Creatures
    // are looked for by the full sight, which the picture's list has asked already
    bool SeesUnit(Unit* unit) override;
};

class AllTargetsValue : public PossibleTargetsValue
{
public:
    AllTargetsValue(PlayerbotAI* botAI, float range = sPlayerbotAIConfig.SightDistance)
        : PossibleTargetsValue(botAI, "all targets", range, true)
    {
    }
};

// Logic cost LG6 (LG.10): "possible targets" and "possible targets no los" (ValueContext) keep their list while the
// step stamp stands (StepKeptValue.h); "all targets" and the enemy players' list compute at every read as before
using KeptPossibleTargetsValue = StepKeptValue<GuidVector, PossibleTargetsValue>;

// Awareness AU62a/AU62b (§3.10): "possible targets" alone (the creator in ValueContext). On an open-world map it reads
// the picture's list (FromPicture); in an instance, or where the picture cannot answer, the grid's
class PictureTargetsValue : public PossibleTargetsValue
{
public:
    using PossibleTargetsValue::PossibleTargetsValue;

    GuidVector Calculate() override;

private:
    // The picture's possible targets through the same checks as the grid's (AcceptUnit; inSight for the sight, and
    // SeesUnit for a player out of it), or the reason it cannot answer and the grid must (out is then left empty)
    AwarenessRules::GridReason FromPicture(AwarenessRules::Picture const& picture, GuidVector& out);
};

using KeptPictureTargetsValue = StepKeptValue<GuidVector, PictureTargetsValue>;

class PossibleTriggersValue : public NearestUnitsValue
{
public:
    PossibleTriggersValue(PlayerbotAI* botAI, std::string const name = "possible triggers", float range = 15.0f,
                          bool ignoreLos = true)
        : NearestUnitsValue(botAI, name, range, ignoreLos, 1 * IN_MILLISECONDS)
    {
    }

protected:
    void FindUnits(std::list<Unit*>& targets) override;
    bool AcceptUnit(Unit* unit) override;
};
#endif
