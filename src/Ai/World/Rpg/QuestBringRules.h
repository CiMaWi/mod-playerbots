/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTBRINGRULES_H
#define _PLAYERBOT_QUESTBRINGRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

// An item whose sources no spawn holds (questing-coverage, `item_after_activation`): the creature or the container that
// has the item comes into the world only after an act, such as a kill, a click or an accept. The world thread gathers
// these acts as facts (PlannerQuestBrings.cpp); the rules here pick the acts of an item objective, and what the bot
// does next. No game header: tests/quest-bring-selftest.cpp checks them
namespace Planner
{
// The act that brings a source out
enum class BringHow : std::uint8_t
{
    None,
    Object,   // a click on a gameobject
    Kill,     // the death of a creature
    Near,     // a walk up to a creature
    Trigger,  // a walk into an area trigger
    Accept,   // the quest taken at its giver
    Item,     // a quest item used at the objective's place
    Buy,      // the item bought from a vendor: nothing comes out, the act itself gives the item
    Make,     // the item put together from its parts in the bags, or taken out of a container there; so too
    Count
};
constexpr std::size_t BRING_HOWS = static_cast<std::size_t>(BringHow::Count);
constexpr std::array<char const*, BRING_HOWS> BRING_HOW_NAMES = {"none",   "object", "kill", "near", "trigger",
                                                                 "accept", "item",   "buy",  "make"};

inline char const* BringHowName(BringHow how) { return BRING_HOW_NAMES[static_cast<std::size_t>(how)]; }

// Whether the act is done at a creature or an object, which a look seeks; the other acts are done at a place
constexpr bool BringsAtTarget(BringHow how)
{
    return how == BringHow::Object || how == BringHow::Kill || how == BringHow::Near || how == BringHow::Accept ||
           how == BringHow::Buy;
}

// One act and one source that it brings out
struct BringFact
{
    BringHow how{BringHow::None};
    std::uint32_t via{0};     // the gameobject, the creature (the giver), the area trigger or the item
    std::uint32_t source{0};  // the creature or the container that comes
    bool sourceObject{false};
    std::uint32_t step{0};  // the creature that the act brings out and whose death leaves the source; 0: the act itself
    std::uint32_t quest{0};      // the one quest the act serves; 0: any
    std::uint8_t friendlyTo{0};  // Kill: 1 << team for each side that cannot attack the creature
    std::uint32_t mapId{0};      // Trigger: its place. Near: the one spawn of `via` that brings the source
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
    float radius{0.0f};  // Trigger: its size. Near: the spawn lies within this of x, y; 0: every spawn brings it
};

// A vendor of the item for gold alone: one that always has it, or one with a few of it now and then where no vendor
// always has it
struct SellFact
{
    std::uint32_t item{0};
    std::uint32_t vendor{0};
    std::uint8_t hostileTo{0};  // 1 << team for each side the vendor does not serve
};

// An item of the quest that the bot must have before it makes another, and its slot (POI_FIRST_FETCH..)
struct MakePart
{
    std::int32_t slot{0};
    std::uint32_t item{0};
    std::uint32_t count{1};
};

// How a quest's item is made in the bags: `via` used on the bot puts the parts together, or it is a container that is
// opened (with `key` used on it first where it has a lock). The parts are what the world must give; an item the quest
// gives when it is taken is none
struct MakeFact
{
    std::uint32_t quest{0};
    std::uint32_t item{0};
    std::uint32_t via{0};
    bool opens{false};
    std::uint32_t key{0};
    std::vector<MakePart> parts{};
};

// What an item objective keeps: the act and the entries it is done at (gameobjects for Object, creatures for Kill,
// Near, Accept and Buy, the trigger, the item). The sources that come are the objective's `seek` and `seekObjects`
struct QuestBring
{
    BringHow how{BringHow::None};
    std::vector<std::uint32_t> entries{};
    float reach{0.0f};  // Item: the spell focus's radius around the place; 0: at the place
    bool first{false};  // no source counts before the act: foes beside what the item brings (QuestHandBrings.h)
    // Make: whether the entry is a container to open, its key, and the slots of the parts it waits for
    bool opens{false};
    std::uint32_t key{0};
    std::vector<std::int32_t> parts{};
};

// The entry of a source that no spawn holds
struct HiddenSource
{
    std::uint32_t entry{0};
    bool isObject{false};
};

namespace QuestBrings
{
// A source comes at once or some seconds after the act (a script's delay); no second act before that
constexpr std::uint32_t SETTLE_MS = 10 * 1000;
// Nothing of it left in sight this long after the act (the bot died, another took it): the act is done again, also at
// the same target. Less than the look round of a place, so a place is not given up between two acts
constexpr std::uint32_t AGAIN_MS = 40 * 1000;
constexpr std::size_t ENTRIES = 8;  // the entries an objective keeps at most (SEEK_ENTRIES)
constexpr std::size_t VENDORS = 4;  // the vendors' places kept per side, the nearest to the quest's givers and enders

// The facts of one act for the quest that bring one of the hidden sources. The acts in the order of BringHow: a click
// before a kill, an act at a target before one at a place; `usable(fact)` says whether the act has a place
template <typename Usable>
std::vector<BringFact> Pick(std::vector<BringFact> const& facts, std::uint32_t quest,
                            std::vector<HiddenSource> const& hidden, Usable usable)
{
    std::vector<BringFact> picked;
    for (std::size_t how = 1; how < BRING_HOWS && picked.empty(); ++how)
        for (BringFact const& fact : facts)
            if (fact.how == static_cast<BringHow>(how) && (!fact.quest || fact.quest == quest) &&
                std::any_of(hidden.begin(), hidden.end(), [&fact](HiddenSource const& source)
                            { return source.entry == fact.source && source.isObject == fact.sourceObject; }) &&
                usable(fact))
                picked.push_back(fact);
    return picked;
}

// Whether a place of `via` is the one the fact names
inline bool AtPlace(BringFact const& fact, std::uint32_t mapId, float x, float y)
{
    return fact.radius <= 0.0f || (mapId == fact.mapId && std::hypot(x - fact.x, y - fact.y) <= fact.radius);
}

inline void AddEntry(std::vector<std::uint32_t>& entries, std::uint32_t entry)
{
    if (entries.size() < ENTRIES && std::find(entries.begin(), entries.end(), entry) == entries.end())
        entries.push_back(entry);
}

// What the bot does when no source is in sight. A click, a kill or a walk up to a creature goes on to the next target;
// an accept, a trigger and an item have one place, so they wait until the act is due again
enum class Turn : std::uint8_t
{
    Act,   // the act, at a target that this run has not passed over
    Wait,  // the last act's source may still come
    Again  // the source did not come or is gone: the act, and its targets passed over are free again
};

inline Turn TurnOf(BringHow how, bool brought, std::uint32_t sinceMs)
{
    if (!brought)
        return Turn::Act;
    if (sinceMs >= AGAIN_MS)
        return Turn::Again;
    bool const many = how == BringHow::Object || how == BringHow::Kill || how == BringHow::Near || how == BringHow::Buy;
    return sinceMs < SETTLE_MS || !many ? Turn::Wait : Turn::Act;
}

// Whether an act at a place is over, so that the next one is a first one: a fight broke it off, or its source gave its
// item. The settle time lets the bot see a second source of the same act first
inline bool ActOver(bool interrupted, bool gained, std::uint32_t sinceMs)
{
    return interrupted || (gained && sinceMs >= SETTLE_MS);
}

// How long the bot stays where it did the act before it walks on to a place. A creature that a walk up to another one
// or an accept brings out may wait there until the bot is ready for it, and a walk would lead past it
inline std::uint32_t StayMs(BringHow how)
{
    return how == BringHow::Near || how == BringHow::Accept ? AGAIN_MS : SETTLE_MS;
}

// The item that a spell's script puts together, half of the time another one: a skull that is tested (q5206), meat that
// is purified (q9361). No data names what they make; 0 for any other spell
constexpr std::uint32_t MadeByScript(std::uint32_t spell)
{
    constexpr std::pair<std::uint32_t, std::uint32_t> MAKES[] = {{17271, 13155}, {29200, 23248}};
    for (auto const& [making, item] : MAKES)
        if (making == spell)
            return item;
    return 0;
}
}  // namespace QuestBrings
}  // namespace Planner

#endif
