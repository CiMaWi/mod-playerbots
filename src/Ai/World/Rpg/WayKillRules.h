/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_WAYKILLRULES_H
#define _PLAYERBOT_WAYKILLRULES_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

#include "GatherRules.h"
#include "SkillPathTypes.h"

// The kill on the way (economy EC9b, DECISIONS EC.18, questing WQ.45 point 4) after GatherRules.h KillOnTheWay offered
// a creature: the bot holds it as its one named pick, walks to it, attacks it, waits for the corpse's loot and hide,
// and goes on. Every hold ends (Next). Pure; the live side is GatherPassBy (LookForKill, NextWayStep)
namespace Gather
{
// A material the skill path lacks (SkillPath::Material::wanted above 0) with a price. `heldThen` is what the bot
// carried when the list was made, so units taken since then count before the next plan does
struct WayLack
{
    std::uint32_t item{0};
    std::uint16_t skill{0};
    std::uint32_t wanted{0};
    std::uint32_t copperEach{0};
    std::uint32_t heldThen{0};
};

template <typename Held>
std::vector<WayLack> LackedBy(std::vector<SkillPath::Material> const& materials, Held&& held)
{
    std::vector<WayLack> lacks;
    for (SkillPath::Material const& material : materials)
        if (material.wanted > 0 && material.copperEach > 0)
            lacks.push_back({material.item, material.skill, material.wanted, material.copperEach, held(material.item)});
    return lacks;
}

inline std::uint32_t StillLacking(WayLack const& lack, std::uint32_t heldNow)
{
    std::uint32_t const taken = heldNow > lack.heldThen ? heldNow - lack.heldThen : 0;
    return lack.wanted > taken ? lack.wanted - taken : 0;
}

// A yield that counts for a kill only by what the path still lacks of it: no vendor or market price, so no other
// loot starts a fight
inline Yield LackingYield(std::uint32_t item, double perKill, std::vector<WayLack> const& stillLacked)
{
    auto const lack = std::find_if(stillLacked.begin(), stillLacked.end(),
                                   [item](WayLack const& candidate) { return candidate.item == item; });
    return {item, perKill, lack != stillLacked.end() ? lack->copperEach : 0, 0, 0};
}

enum class WayStep : std::uint8_t
{
    None,    // no pick, or its fight runs
    Walk,    // to the creature
    Attack,  // it is in reach and in sight
    Loot,    // it is dead: the loot pipeline takes the corpse and the hide
    End      // the pick is over
};

enum class WayEnd : std::uint8_t
{
    None,
    Done,      // killed, and the corpse has no more for the bot
    Taken,     // another fights or killed it
    Gone,      // despawned, or the bot is on another map
    TimedOut,  // no kill within WAY_KILL_MS
    Held,      // the bot may start no fight now (sick, nofight, an instance, a follower)
    Refused,   // the walk or the attack failed WAY_REFUSALS times
    Crowded    // the awareness pick no longer takes the fight
};
constexpr std::size_t WAY_ENDS = 8;
constexpr std::array<std::string_view, WAY_ENDS> WAY_END_WORDS = {"none",      "done", "taken",   "gone",
                                                                  "timed_out", "held", "refused", "crowded"};

constexpr std::uint32_t WAY_KILL_MS = 60000;      // from the pick to the kill
constexpr std::uint32_t WAY_LOOT_MS = 30000;      // from the kill to the end of its loot and skin
constexpr std::uint32_t WAY_SKIN_WAIT_MS = 8000;  // a looted corpse that keeps its hide this long is left
constexpr std::uint32_t WAY_LOOK_MS = 2000;       // between two looks for a creature
constexpr std::uint32_t WAY_PASS_MS = 300000;     // a creature whose pick ended without a kill is not picked again
constexpr std::uint32_t WAY_PET_WAIT_MS = 8000;   // in the fight the pet lets the bot hit first for this long at most
constexpr std::uint8_t WAY_REFUSALS = 10;         // failed walk or attack orders
constexpr float WAY_ENGAGE_YARDS = 30.0f;         // questing's engage range
constexpr std::size_t WAY_CANDIDATES = 8;         // the nearest creatures one look judges

// The one named pick; target 0: none
struct WayHold
{
    std::uint64_t target{0};
    std::uint32_t entry{0};
    std::uint32_t item{0};
    std::uint16_t skill{0};
    std::uint32_t sinceMs{0};
    std::uint32_t killedMs{0};  // 0: alive
    std::uint32_t skinSeenMs{0};
    std::uint32_t fightMs{0};  // the bot's last attack order on it, or the combat it met without one; 0: neither
    std::uint8_t refusals{0};
    bool hit{false};        // the bot itself damaged it
    bool attacking{false};  // the attack action runs now on this target
};

// The bot's pet is held passive from the pick to the bot's own hit: the core gives loot only for a creature the player
// itself damaged (Creature::IsDamageEnoughForLootingAndReward), and a pet kills a weak one before the bot's first shot
// lands. The core sends a pet that is not passive by itself (at its owner's cast or swing). elsewhere: the bot or the
// pet fights something else, where the pet is needed
inline bool HoldsPet(WayHold const& hold, bool elsewhere, std::uint32_t nowMs)
{
    return hold.target && !hold.killedMs && !hold.hit && !elsewhere && nowMs - hold.sinceMs < WAY_KILL_MS &&
           (!hold.fightMs || nowMs - hold.fightMs < WAY_PET_WAIT_MS);
}

constexpr std::uint8_t PET_PASSIVE = 0;      // REACT_PASSIVE
constexpr std::uint8_t NO_PET_REACT = 0xFF;  // no react state

// The react state to set on the pet now (NO_PET_REACT: leave it). saved: the state the hold took, given back once to
// a pet that is still passive; it waits for a pet that is away (a pet's react state is saved with it)
inline std::uint8_t PetOrder(bool held, bool hasPet, std::uint8_t react, std::uint8_t& saved)
{
    if (!hasPet || (held && react == PET_PASSIVE))
        return NO_PET_REACT;
    if (held)
    {
        saved = react;
        return PET_PASSIVE;
    }
    std::uint8_t const back = saved;
    saved = NO_PET_REACT;
    return react == PET_PASSIVE ? back : NO_PET_REACT;
}

struct WayFacts
{
    bool mayFight{false};  // GoalApply::WayPickAllowed
    bool inCombat{false};
    bool exists{false};
    bool alive{false};
    bool mine{false};    // tapped by the bot
    bool others{false};  // tapped by another, or in a fight without the bot
    bool lootable{false};
    bool skinnable{false};  // the hide is there and the bot skins
    float yards{0.0f};
    bool inSight{false};
};

struct WayAnswer
{
    WayStep step{WayStep::None};
    WayEnd end{WayEnd::None};
    bool killed{false};  // the kill is seen now, for the first time
};

// The next step of the pick. It changes only the hold's clocks; the caller clears the hold at an End
inline WayAnswer Next(WayHold& hold, WayFacts const& facts, std::uint32_t nowMs)
{
    if (!hold.target)
        return {};
    auto const since = [nowMs](std::uint32_t then) { return nowMs - then; };
    auto const over = [](WayEnd end) { return WayAnswer{WayStep::End, end, false}; };
    if (hold.killedMs)
    {
        if (facts.exists && facts.skinnable && !hold.skinSeenMs)
            hold.skinSeenMs = std::max<std::uint32_t>(nowMs, 1);
        bool const hide = facts.skinnable && since(hold.skinSeenMs) < WAY_SKIN_WAIT_MS;
        bool const more = facts.exists && !facts.alive && (facts.lootable || hide);
        if (!more || since(hold.killedMs) >= WAY_LOOT_MS)
            return over(WayEnd::Done);
        return {facts.inCombat ? WayStep::None : WayStep::Loot, WayEnd::None, false};
    }
    if (!facts.exists)
        return over(WayEnd::Gone);
    if (!facts.alive)
    {
        if (!facts.mine)
            return over(WayEnd::Taken);
        hold.killedMs = std::max<std::uint32_t>(nowMs, 1);
        return {WayStep::Loot, WayEnd::None, true};
    }
    if (facts.others)
        return over(WayEnd::Taken);
    if (facts.inCombat)
        return {};
    if (!facts.mayFight)
        return over(WayEnd::Held);
    if (since(hold.sinceMs) >= WAY_KILL_MS)
        return over(WayEnd::TimedOut);
    if (hold.refusals >= WAY_REFUSALS)
        return over(WayEnd::Refused);
    bool const reach = facts.yards <= WAY_ENGAGE_YARDS && facts.inSight;
    return {reach ? WayStep::Attack : WayStep::Walk, WayEnd::None, false};
}

// The creatures whose pick ended without a kill
struct WayPassed
{
    struct Entry
    {
        std::uint64_t target{0};
        std::uint32_t atMs{0};
    };
    std::array<Entry, WAY_CANDIDATES> ring{};
    std::size_t next{0};

    void Note(std::uint64_t target, std::uint32_t nowMs)
    {
        ring[next] = {target, nowMs};
        next = (next + 1) % ring.size();
    }

    [[nodiscard]] bool Has(std::uint64_t target, std::uint32_t nowMs) const
    {
        return std::any_of(ring.begin(), ring.end(), [target, nowMs](Entry const& entry)
                           { return entry.target && entry.target == target && nowMs - entry.atMs < WAY_PASS_MS; });
    }
};

// A bot's kills on the way: the pick and what the look keeps between looks (the lacks and their creature kinds of one
// plan's path in one zone, so a look reads no index)
struct WayKills
{
    WayHold hold;
    WayPassed passed;
    std::uint8_t petReact{NO_PET_REACT};  // the held pet's own react state (PetOrder)
    std::uint32_t lookMs{0};
    std::shared_ptr<SkillPath::Path const> path;  // the path the lists were made from; null: none
    std::uint32_t zone{0};
    bool skins{false};
    std::vector<WayLack> lacks;
    std::vector<std::uint32_t> rows;     // Recipes::RecipeIndex::Drops() positions that give a lack here
    std::vector<std::uint32_t> entries;  // their creature kinds, each once
    std::string_view traced;             // a test bot's last trace of a look, so that only a change is written
    std::uint32_t tracedKind{0};
};
}  // namespace Gather

#endif
