/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_POSSIBLERPGTARGETSVALUE_H
#define PLAYERBOTS_POSSIBLERPGTARGETSVALUE_H

#include <utility>
#include <vector>

#include "NearestGameObjects.h"
#include "NearestUnitsValue.h"
#include "PlayerbotAIConfig.h"
#include "SharedDefines.h"

class PlayerbotAI;

class PossibleRpgTargetsValue : public NearestUnitsValue
{
public:
    PossibleRpgTargetsValue(PlayerbotAI* botAI, float range = 70.0f);

    static const std::vector<uint32> allowedNpcFlags;

protected:
    void FindUnits(std::list<Unit*>& targets) override;
    bool AcceptUnit(Unit* unit) override;
};

class PossibleNewRpgTargetsValue : public NearestUnitsValue
{
public:
    PossibleNewRpgTargetsValue(PlayerbotAI* botAI);

    // Candidate-cache radius: Playerbots.RpgTargetSearchDistance above 0, otherwise the map visibility range.
    static float GetSearchRange(Player* bot);

    static const std::vector<uint32> allowedNpcFlags;
    // The list Calculate keeps, each creature with the bot's exact distance to it, sorted nearest first; the giver
    // search reads it without the value's copies (logic-cost LG7)
    static void Candidates(Player* bot, std::vector<std::pair<ObjectGuid, float>>& candidates);
    // AcceptUnit's tests, the cheap NPC-flag test first
    static bool Accepts(Player* bot, Unit* unit);
    GuidVector Calculate() override;
protected:
    void FindUnits(std::list<Unit*>& targets) override;
    bool AcceptUnit(Unit* unit) override;
};

class PossibleNewRpgGameObjectsValue : public ObjectGuidListCalculatedValue
{
public:
    PossibleNewRpgGameObjectsValue(PlayerbotAI* botAI, bool ignoreLos = true)
        : ObjectGuidListCalculatedValue(botAI, "possible new rpg game objects"), ignoreLos(ignoreLos)
    {
    }

    static const std::vector<GameobjectTypes> allowedGOFlags;
    // The list Calculate keeps (ignoreLos as the value's), each game object with the bot's exact distance to it,
    // sorted nearest first (logic-cost LG7)
    static void Candidates(Player* bot, bool ignoreLos, std::vector<std::pair<ObjectGuid, float>>& candidates);
    GuidVector Calculate() override;

private:
    bool ignoreLos;
};

#endif
