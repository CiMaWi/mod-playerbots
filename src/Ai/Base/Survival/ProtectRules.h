/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PROTECTRULES_H
#define PLAYERBOTS_PROTECTRULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "AnswerRules.h"
#include "LiveRules.h"

// PvP survival (VR6), fights with creatures too (KE.3): whom a bot protects with a tool: the mate who dies first among
// those it helps, who dies even with the heals that land in time. Pure: SurvivalProtect.cpp reads the facts
namespace ProtectRules
{
constexpr float DANGER_SECONDS = 4.0f;    // a mate who lives longer needs no tool
constexpr float CONTROL_SECONDS = 2.0f;   // while a mate lives longer, a ready control on his attacker goes first
constexpr float OWN_HEAL_SHARE = 0.2f;    // the health a healer's own next heal gives
constexpr float OWN_HEAL_SECONDS = 1.7f;  // and when it lands: a short cast and the bot's reaction

struct Mate
{
    float liveS = LiveRules::NO_LOSS_SECONDS;  // with the heals that are under way
    float lossShare = 0.0f;                    // the health lost per second
    float physicalShare = 0.5f;
    bool guessed = false;     // a fight with creatures alone, and no damage measured yet: liveS is an expectation
    float covered = 0.0f;     // the share of the damage that running protections take away
    bool attacksWell = true;  // he fights with weapons: a tool that stops attacks stops his work
    bool tank = false;
    bool flagCarrier = false;
    bool claimed = false;       // another saver is on him or on its way (Saved)
    bool controlReady = false;  // a control of the asker on who is on him is due now
};

// The savers that end by themselves only after longer than a claim lasts, one rank each
constexpr std::array<std::uint32_t, 2> LASTING_SAVERS = {33206, 47788};  // Pain Suppression, Guardian Spirit

// Whether a mate needs no second saver: another bot just claimed him, or one runs on him, whoever cast it.
// `has(spell)`: its aura is on him. A cast that failed leaves no aura, a used up or dispelled one ends at once
template <typename Has>
constexpr bool Saved(bool claimed, Has&& has)
{
    return claimed || std::any_of(LASTING_SAVERS.begin(), LASTING_SAVERS.end(), has);
}

struct Asker
{
    bool heals = false;  // the bot is a healer who can cast
};

enum class Verdict : std::uint8_t
{
    Press = 0,
    Safe,      // he lives without it
    Drops,     // the tool takes a tank's enemies or a carrier's flag
    School,    // it does not stop what hits him
    Covered,   // a protection runs
    Claimed,   // a mate does it
    Work,      // it would stop his attacks, and he does not die yet
    Attacker,  // the control on his attacker goes first
    Count
};

// The seconds the mate lives when the bot does nothing but heal
constexpr float LivesHealed(Mate const& mate, Asker const& asker)
{
    if (!asker.heals || mate.liveS <= OWN_HEAL_SECONDS || mate.lossShare <= 0.0f)
        return mate.liveS;
    return mate.liveS + OWN_HEAL_SHARE / mate.lossShare;
}

constexpr Verdict Decide(Mate const& mate, AnswerRules::Tool const& tool, Asker const& asker)
{
    float const liveS = LivesHealed(mate, asker);
    if (mate.guessed || liveS >= DANGER_SECONDS)
        return Verdict::Safe;
    // what makes a unit immune drops its flag, and its enemies turn away
    bool const immune = tool.share >= 1.0f;
    if (immune && (mate.tank || mate.flagCarrier))
        return Verdict::Drops;
    if (!AnswerRules::Fits(tool, mate.physicalShare))
        return Verdict::School;
    if (mate.covered >= AnswerRules::STRONG_SHARE)
        return Verdict::Covered;
    if (mate.claimed)
        return Verdict::Claimed;
    if (tool.stops && mate.attacksWell && liveS >= CONTROL_SECONDS)
        return Verdict::Work;
    if (mate.controlReady && liveS >= CONTROL_SECONDS)
        return Verdict::Attacker;
    return Verdict::Press;
}

constexpr std::size_t NOBODY = static_cast<std::size_t>(-1);

// The mate who dies first among those the tool is for; `can(i)`: the cast is possible, asked last
template <typename Can>
constexpr std::size_t Pick(std::span<Mate const> mates, AnswerRules::Tool const& tool, Asker const& asker, Can&& can)
{
    std::size_t best = NOBODY;
    for (std::size_t i = 0; i < mates.size(); ++i)
        if ((best == NOBODY || mates[i].liveS < mates[best].liveS) && Decide(mates[i], tool, asker) == Verdict::Press &&
            can(i))
            best = i;
    return best;
}
}  // namespace ProtectRules

#endif
