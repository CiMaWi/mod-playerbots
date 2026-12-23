/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_CASTBREAKRULES_H
#define PLAYERBOTS_CASTBREAKRULES_H

#include <array>
#include <cstdint>
#include <string_view>

#include "NaturalReaction.h"

// What may break the bot's own cast (combat-foundation CF11, CF.81; the user's P3, CF.87). The rows of a reaction kind
// (Defensive, Interrupt) are asked by the reaction engine while the bot casts or channels; a Defensive breaks the own
// cast, an Interrupt only where the user's note 1 says so; the base ends an area channel whose row's count no longer
// holds. I-C6: the bot's own cast stops only for a reason of the list below, each recorded on the trace's stopped row,
// and an answer the bot's pet casts stops none (CF.90)
namespace CastBreak
{
// The stopped row's `why` (MEASURES §6.1, world-log.md combat_cast): the index of the word. None: not an own stop
enum class Reason : std::uint8_t
{
    None,
    Defensive,
    Interrupt,
    TargetDead,
    HealNotNeeded,  // CF.269: the target needs less than a quarter of the heal and is not in danger
    Stuck,
    NonCombatCast,
    AreaEmpty,
    Other,
    AreaDanger,  // CF.117: the layer steps out of harmful ground (FightDanger) and stops the cast first
    Hide         // positioning VP17: a cast that takes control is about to end, and the bot steps out of its sight
};
constexpr std::array<std::string_view, 11> REASON_WORDS = {
    "none",       "defensive", "interrupt",   "target dead", "heal not needed", "stuck", "non-combat cast",
    "area empty", "other",     "area danger", "hide"};

constexpr std::string_view ReasonWord(Reason why) { return REASON_WORDS[static_cast<std::size_t>(why)]; }

// Who asks to break: a reaction row's kind, or the base's area rule
enum class Asker : std::uint8_t
{
    Defensive,
    Interrupt,
    Area
};

// The user's note 1 with the base's own parameters (ReactionReevalParams' defaults), always on: one rule, not restated
inline ReactionReevalParams KickParams()
{
    ReactionReevalParams params;
    params.Enable = true;
    return params;
}

// An Interrupt breaks the own cast when note 1 says finishing it would leave the kick too late. Where the natural busy
// stop is on (BotTactics::OnOwnCast), its own-cast hook keeps that decision and the reaction does not (one owner)
inline bool InterruptBreaks(bool naturalBusyStop, std::uint32_t enemyCastMs, std::uint32_t enemyLeftMs,
                            std::uint32_t ownLeftMs)
{
    return !naturalBusyStop && StopOwnCastForKick(KickParams(), enemyCastMs, enemyLeftMs, ownLeftMs);
}

// A break while the cast prepares ends its global cooldown (core Spell::cancel); a channel's runs on
constexpr bool BreakEndsGcd(bool channel) { return !channel; }

// The answer can be cast once the own cast is broken: it is off the GCD, no GCD runs, or the break ends it
constexpr bool AnswerCastable(bool channel, bool answerOnGcd, bool gcdRunning)
{
    return !answerOnGcd || !gcdRunning || BreakEndsGcd(channel);
}

// An area channel ends once its row's count (the AoE kind's rule) no longer holds
constexpr bool AreaEnds(bool channel, bool areaRowHolds) { return channel && !areaRowHolds; }

struct OwnCast
{
    bool channel = false;
    std::uint32_t leftMs = 0;
    bool gcdRunning = false;
};

struct Ask
{
    Asker asker = Asker::Defensive;
    bool answerOnGcd = false;
    std::uint32_t enemyCastMs = 0;  // an Interrupt's enemy cast, its whole time and its time left
    std::uint32_t enemyLeftMs = 0;
    bool naturalBusyStop = false;
    bool areaRowHolds = true;
    bool byPet = false;  // the answer is a spell the bot's pet casts: the pet's cast, beside the own (CF.90)
};

struct Verdict
{
    bool breaks = false;
    Reason why = Reason::None;
    bool gcdEnds = false;  // the break ends the own cast's global cooldown
};

// The decision for one ask while the bot casts or channels, as the engine takes it from the pieces above. An answer
// the pet casts breaks nothing, hard cast or channel (I-C6 as CF.90 amends it)
inline Verdict Decide(OwnCast const& own, Ask const& ask)
{
    Verdict verdict;
    if (ask.byPet)
        return verdict;
    switch (ask.asker)
    {
        case Asker::Defensive:
            verdict.breaks = AnswerCastable(own.channel, ask.answerOnGcd, own.gcdRunning);
            verdict.why = Reason::Defensive;
            break;
        case Asker::Interrupt:
            verdict.breaks = AnswerCastable(own.channel, ask.answerOnGcd, own.gcdRunning) &&
                             InterruptBreaks(ask.naturalBusyStop, ask.enemyCastMs, ask.enemyLeftMs, own.leftMs);
            verdict.why = Reason::Interrupt;
            break;
        case Asker::Area:
            verdict.breaks = AreaEnds(own.channel, ask.areaRowHolds);
            verdict.why = Reason::AreaEmpty;
            break;
    }
    if (!verdict.breaks)
        verdict.why = Reason::None;
    verdict.gcdEnds = verdict.breaks && BreakEndsGcd(own.channel);
    return verdict;
}

// The stopped row's reason: a stop the code named keeps its reason; any other own stop (the bot's own update stopped
// it, or the core says by itself) is `other`; a stop by someone else has none
constexpr Reason RowReason(Reason named, bool ownUpdate, bool bySelf)
{
    return named != Reason::None ? named : ((ownUpdate || bySelf) ? Reason::Other : Reason::None);
}
}  // namespace CastBreak

#endif
