/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PossibleRpgTargetsValue.h"
#include "CellImpl.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "NearestGameObjects.h"
#include "ObjectGuid.h"
#include "Playerbots.h"
#include "ServerFacade.h"
#include "SharedDefines.h"
#include <unordered_set>

const std::vector<uint32> PossibleRpgTargetsValue::allowedNpcFlags = {
    UNIT_NPC_FLAG_INNKEEPER,
    UNIT_NPC_FLAG_GOSSIP,
    UNIT_NPC_FLAG_QUESTGIVER,
    UNIT_NPC_FLAG_FLIGHTMASTER,
    UNIT_NPC_FLAG_BANKER,
    UNIT_NPC_FLAG_GUILD_BANKER,
    UNIT_NPC_FLAG_TRAINER_CLASS,
    UNIT_NPC_FLAG_TRAINER_PROFESSION,
    UNIT_NPC_FLAG_VENDOR_AMMO,
    UNIT_NPC_FLAG_VENDOR_FOOD,
    UNIT_NPC_FLAG_VENDOR_POISON,
    UNIT_NPC_FLAG_VENDOR_REAGENT,
    UNIT_NPC_FLAG_AUCTIONEER,
    UNIT_NPC_FLAG_STABLEMASTER,
    UNIT_NPC_FLAG_PETITIONER,
    UNIT_NPC_FLAG_TABARDDESIGNER,
    UNIT_NPC_FLAG_BATTLEMASTER,

    UNIT_NPC_FLAG_TRAINER,
    UNIT_NPC_FLAG_VENDOR,
    UNIT_NPC_FLAG_REPAIR,
};

PossibleRpgTargetsValue::PossibleRpgTargetsValue(PlayerbotAI* botAI, float range)
    : NearestUnitsValue(botAI, "possible rpg targets", range, true)
{
}

void PossibleRpgTargetsValue::FindUnits(std::list<Unit*>& targets)
{
    Acore::AnyUnitInObjectRangeCheck u_check(bot, range);
    Acore::UnitListSearcher<Acore::AnyUnitInObjectRangeCheck> searcher(bot, targets, u_check);
    Cell::VisitObjects(bot, searcher, range);
}

bool PossibleRpgTargetsValue::AcceptUnit(Unit* unit)
{
    if (!unit || !unit->IsInWorld() || unit->IsDuringRemoveFromWorld())
        return false;

    if (unit->IsHostileTo(bot) || unit->IsPlayer())
        return false;

    if (ServerFacade::instance().GetDistance2d(bot, unit) <= sPlayerbotAIConfig.TooCloseDistance)
        return false;

    if (unit->HasNpcFlag(UNIT_NPC_FLAG_SPIRITHEALER))
        return false;

    for (uint32 npcFlag : allowedNpcFlags)
    {
        if (unit->HasNpcFlag(static_cast<NPCFlags>(npcFlag)))
            return true;
    }

    TravelTarget* travelTarget = context->GetValue<TravelTarget*>("travel target")->Get();
    if (travelTarget && travelTarget->getDestination() &&
        static_cast<uint32>(travelTarget->getDestination()->getEntry()) == unit->GetEntry())
        return true;

    if (urand(1, 100) < 25 && unit->IsFriendlyTo(bot))
        return true;

    if (urand(1, 100) < 5)
        return true;

    return false;
}

const std::vector<uint32> PossibleNewRpgTargetsValue::allowedNpcFlags = {
    UNIT_NPC_FLAG_INNKEEPER,
    UNIT_NPC_FLAG_GOSSIP,
    UNIT_NPC_FLAG_QUESTGIVER,
    UNIT_NPC_FLAG_FLIGHTMASTER,
    UNIT_NPC_FLAG_BANKER,
    UNIT_NPC_FLAG_GUILD_BANKER,
    UNIT_NPC_FLAG_TRAINER_CLASS,
    UNIT_NPC_FLAG_TRAINER_PROFESSION,
    UNIT_NPC_FLAG_VENDOR_AMMO,
    UNIT_NPC_FLAG_VENDOR_FOOD,
    UNIT_NPC_FLAG_VENDOR_POISON,
    UNIT_NPC_FLAG_VENDOR_REAGENT,
    UNIT_NPC_FLAG_AUCTIONEER,
    UNIT_NPC_FLAG_STABLEMASTER,
    UNIT_NPC_FLAG_PETITIONER,
    UNIT_NPC_FLAG_TABARDDESIGNER,
    UNIT_NPC_FLAG_BATTLEMASTER,

    UNIT_NPC_FLAG_TRAINER,
    UNIT_NPC_FLAG_VENDOR,
    UNIT_NPC_FLAG_REPAIR,
};

float PossibleNewRpgTargetsValue::GetSearchRange(Player* bot)
{
    float const configuredRange = sPlayerbotAIConfig.RpgTargetSearchDistance;
    return configuredRange > 0.0f ? configuredRange : bot->GetVisibilityRange();
}

// Sparse starting zones where the default scan range is insufficient for WANDER_NPC (requires >= 3 NPCs)
static const std::unordered_set<uint32> rpgRangeOverrideAreaIds = { 3526 /* Ammen Vale */, 2117 /* Deathknell */ };

PossibleNewRpgTargetsValue::PossibleNewRpgTargetsValue(PlayerbotAI* botAI)
    : NearestUnitsValue(botAI, "possible new rpg targets", sPlayerbotAIConfig.RpgTargetSearchDistance, true)
{
}

namespace
{
float NewRpgTargetRange(Player* bot)
{
    float const searchRange = PossibleNewRpgTargetsValue::GetSearchRange(bot);
    return rpgRangeOverrideAreaIds.count(bot->GetAreaId()) && searchRange < 200.0f ? 200.0f : searchRange;
}

// The creature list's tests in one, inside the visit: AcceptUnit's, then the searcher's own
// (AnyUnitInObjectRangeCheck). All are pure, so their order changes no answer; a creature that fails is not stored
class NewRpgTargetCheck
{
public:
    NewRpgTargetCheck(Player* bot, float range) : _bot(bot), _range(range) {}

    bool operator()(Unit* unit) const
    {
        return PossibleNewRpgTargetsValue::Accepts(_bot, unit) && unit->IsAlive() &&
               _bot->IsWithinDistInMap(unit, _range);
    }

private:
    Player* _bot;
    float _range;
};

// The game object list's tests in one, inside the visit: the type test, then AnyGameObjectInObjectRangeCheck
class NewRpgGiverObjectCheck
{
public:
    NewRpgGiverObjectCheck(Player* bot, float range) : _inRange(bot, range) {}

    bool operator()(GameObject* go)
    {
        bool typeCheck = false;
        for (GameobjectTypes const type : PossibleNewRpgGameObjectsValue::allowedGOFlags)
        {
            if (go->GetGoType() == type)
            {
                typeCheck = true;
                break;
            }
        }
        return typeCheck && _inRange(go);
    }

private:
    AnyGameObjectInObjectRangeCheck _inRange;
};

// Nearest first; std::sort over the same sequence as before, so equal distances keep the order they had
void SortByDistance(std::vector<std::pair<ObjectGuid, float>>& candidates)
{
    std::sort(candidates.begin(), candidates.end(), [](auto const& a, auto const& b) { return a.second < b.second; });
}
}  // namespace

void PossibleNewRpgTargetsValue::Candidates(Player* bot, std::vector<std::pair<ObjectGuid, float>>& candidates)
{
    float const range = NewRpgTargetRange(bot);
    // Creatures only (planner PN46); the value is built with ignoreLos, so no ray
    NewRpgTargetCheck check(bot, range);
    std::vector<Creature*> targets;
    Acore::CreatureListSearcher<NewRpgTargetCheck> searcher(bot, targets, check);
    Cell::VisitObjects(bot, searcher, range);

    candidates.reserve(candidates.size() + targets.size());
    for (Creature* unit : targets)
        candidates.emplace_back(unit->GetGUID(), bot->GetExactDist(unit));
    SortByDistance(candidates);
}

GuidVector PossibleNewRpgTargetsValue::Calculate()
{
    range = NewRpgTargetRange(bot);  // FindUnits' radius, as before
    std::vector<std::pair<ObjectGuid, float>> candidates;
    Candidates(bot, candidates);

    GuidVector results;
    results.reserve(candidates.size());
    for (auto const& pair : candidates)
        results.push_back(pair.first);
    return results;
}

void PossibleNewRpgTargetsValue::FindUnits(std::list<Unit*>& targets)
{
    // Planner PN46: creatures only, the same answer (AcceptUnit takes NPC flags alone) without a crowd's players
    Acore::AnyUnitInObjectRangeCheck u_check(bot, range);
    Acore::CreatureListSearcher<Acore::AnyUnitInObjectRangeCheck> searcher(bot, targets, u_check);
    Cell::VisitObjects(bot, searcher, range);
}

bool PossibleNewRpgTargetsValue::AcceptUnit(Unit* unit) { return Accepts(bot, unit); }

bool PossibleNewRpgTargetsValue::Accepts(Player* bot, Unit* unit)
{
    if (!unit)
        return false;

    // The flag tests first: most creatures in range have none (logic-cost LG7)
    bool flagged = false;
    for (uint32 npcFlag : allowedNpcFlags)
    {
        if (unit->HasNpcFlag(static_cast<NPCFlags>(npcFlag)))
        {
            flagged = true;
            break;
        }
    }
    if (!flagged || unit->HasNpcFlag(UNIT_NPC_FLAG_SPIRITHEALER))
        return false;

    if (!unit->IsInWorld() || unit->IsDuringRemoveFromWorld())
        return false;

    return !unit->IsPlayer() && !unit->IsHostileTo(bot);
}

const std::vector<GameobjectTypes> PossibleNewRpgGameObjectsValue::allowedGOFlags = {
    GAMEOBJECT_TYPE_QUESTGIVER,
};

void PossibleNewRpgGameObjectsValue::Candidates(Player* bot, bool ignoreLos,
                                                std::vector<std::pair<ObjectGuid, float>>& candidates)
{
    float const range = PossibleNewRpgTargetsValue::GetSearchRange(bot);

    NewRpgGiverObjectCheck check(bot, range);
    std::vector<GameObject*> targets;
    Acore::GameObjectListSearcher<NewRpgGiverObjectCheck> searcher(bot, targets, check);
    Cell::VisitObjects(bot, searcher, range);

    candidates.reserve(candidates.size() + targets.size());
    for (GameObject* go : targets)
    {
        if (!ignoreLos && !bot->IsWithinLOSInMap(go))
            continue;

        candidates.emplace_back(go->GetGUID(), bot->GetExactDist(go));
    }
    SortByDistance(candidates);
}

GuidVector PossibleNewRpgGameObjectsValue::Calculate()
{
    std::vector<std::pair<ObjectGuid, float>> candidates;
    Candidates(bot, ignoreLos, candidates);

    GuidVector results;
    results.reserve(candidates.size());
    for (auto const& pair : candidates)
        results.push_back(pair.first);
    return results;
}
