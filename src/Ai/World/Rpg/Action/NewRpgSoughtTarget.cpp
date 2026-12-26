/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "NewRpgSoughtTarget.h"

#include <algorithm>
#include <list>
#include <utility>
#include <variant>
#include <vector>

#include "Creature.h"
#include "NewRpgInfo.h"
#include "Player.h"
#include "Timer.h"

namespace SoughtTarget
{
bool Open(Player* bot, Creature* creature)
{
    if (!creature || !creature->IsInWorld() || !creature->IsAlive())
        return false;
    if (creature->hasLootRecipient() && !creature->isTappedBy(bot))
        return false;
    return !bot->IsFriendlyTo(creature);
}

bool Turned(Player* bot, Unit const* unit)
{
    constexpr uint32 CLOSED_FLAGS = UNIT_FLAG_NON_ATTACKABLE | UNIT_FLAG_IMMUNE_TO_PC | UNIT_FLAG_NOT_SELECTABLE;
    if (bot->IsHostileTo(unit))
        return true;
    Creature const* const creature = unit->ToCreature();
    return creature && (creature->GetCreatureTemplate()->unit_flags & CLOSED_FLAGS) &&
           bot->IsValidAttackTarget(creature);
}

Creature* Nearest(Player* bot, std::vector<uint32> const& entries, float range,
                  std::function<bool(Creature*)> const& valid, std::size_t& candidates)
{
    return Nearest(bot, entries, range, valid, [](Creature*) { return true; }, candidates);
}

Creature* Nearest(Player* bot, std::vector<uint32> const& entries, float range,
                  std::function<bool(Creature*)> const& valid, std::function<bool(Creature*)> const& take,
                  std::size_t& candidates)
{
    std::list<Creature*> creatures;
    bot->GetCreatureListWithEntryInGrid(creatures, entries, range);
    candidates = creatures.size();
    std::vector<std::pair<float, Creature*>> open;
    for (Creature* creature : creatures)
    {
        if (!valid(creature))
            continue;
        float const yards = bot->GetDistance(creature);
        if (yards < range)
            open.emplace_back(yards, creature);
    }
    // ties keep the grid's order, as the single pass did
    std::stable_sort(open.begin(), open.end(),
                     [](std::pair<float, Creature*> const& a, std::pair<float, Creature*> const& b)
                     { return a.first < b.first; });
    for (auto const& [yards, creature] : open)
        if (take(creature))
            return creature;
    return nullptr;
}

ObjectGuid Held(NewRpgInfo const& info)
{
    if (auto const* quest = std::get_if<NewRpgInfo::DoQuest>(&info.data))
        return quest->useFoe.IsEmpty() ? quest->held.targetGuid : quest->useFoe;
    if (auto const* gather = std::get_if<NewRpgInfo::DoGather>(&info.data))
        return gather->targetGuid;
    return ObjectGuid::Empty;
}

bool Engaging(NewRpgInfo const& info, ObjectGuid guid)
{
    auto const* quest = std::get_if<NewRpgInfo::DoQuest>(&info.data);
    return quest && !guid.IsEmpty() && quest->held.targetGuid == guid &&
           (!quest->held.attackedAt || GetMSTimeDiffToNow(quest->held.attackedAt) < ENGAGE_MS);
}
}  // namespace SoughtTarget
