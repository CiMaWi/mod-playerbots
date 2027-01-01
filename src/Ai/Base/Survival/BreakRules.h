/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_BREAKRULES_H
#define PLAYERBOTS_BREAKRULES_H

#include <algorithm>
#include <cstdint>
#include <string_view>

// PvP survival (VR5): whether a bot spends a freeing tool (a racial, a class tool, the PvP trinket) on what holds it in
// a fight with players. Against creatures FreeRules decides as before. A hold is broken when somebody would die in it
// and the bot, once free, can do something about it, or when it costs a kill; else the tool is kept. Pure:
// SurvivalBreak.cpp reads the facts; the selftest `break-rules` decides the cases
namespace BreakRules
{
constexpr float LEAST_SECONDS = 2.0f;     // a hold with less left ends about as soon as the tool works
constexpr float CHEAP_SECONDS = 3.0f;     // a short tool pays from this much left
constexpr float FIRE_SECONDS = 3.0f;      // under fire one who does not heal breaks a hold with this much left
constexpr float FIRE_FIGHT_S = 5.0f;      // but not a hold of the opening
constexpr float RESERVE_SECONDS = 1.5f;   // while a longer hold may come, a death must be this much nearer
constexpr float RESERVE_FIGHT_S = 30.0f;  // so long into a fight an unseen tool counts as ready
constexpr float KILL_PCT = 25.0f;         // the target is nearly dead below this
constexpr float NO_END_SECONDS = 10.0f;   // a hold without an end counts as this long

enum class Reason : std::uint8_t
{
    // break
    Save,      // somebody would die in the hold
    Kill,      // the target would live through it
    Flight,    // the bot runs for its life and cannot
    Fire,      // a real hold on one who fights, while enemies are at its side
    Reach,     // a melee bot is kept from its target; a short tool only
    Cheap,     // a tool that comes back soon, against a real loss of control
    Away,      // a short tool, and free the bot walks away from the melee attacker (pvp-2 VZ7)
               // keep
    Short,     // it ends soon
    Hit,       // the next hit ends it
    Dispel,    // a member is about to take it off
    Tool,      // the bot has an answer that works in the hold
    NoAnswer,  // somebody dies, but the bot could do nothing about it
    Reserve,   // near, but a longer hold may still come
    Calm,      // nobody is in danger
    Count
};

constexpr std::string_view Word(Reason reason)
{
    constexpr std::string_view WORDS[] = {"save",  "kill", "flight", "fire", "reach",     "cheap",   "away",
                                          "short", "hit",  "dispel", "tool", "no_answer", "reserve", "calm"};
    static_assert(sizeof(WORDS) / sizeof(WORDS[0]) == static_cast<std::size_t>(Reason::Count));
    return reason < Reason::Count ? WORDS[static_cast<std::size_t>(reason)] : std::string_view("calm");
}

constexpr bool Breaks(Reason reason) { return reason <= Reason::Away; }

struct Facts
{
    float leftS = 0.0f;         // the hold's time left; negative: no end
    bool movementOnly = false;  // a root or a slow: the bot can act
    bool endsByHit = false;     // it breaks on damage, and somebody hits the bot
    bool dispelComes = false;   // a member's dispel for it is seen under way
    float selfLiveS = 3600.0f;
    bool selfTool = false;      // an own answer that works in the hold is ready
    bool selfAnswer = false;    // an own answer is ready once free
    float mateLiveS = 3600.0f;  // the shortest-lived member in reach
    bool mateAnswer = false;    // a heal, a protection or a hold for him is ready once free
    bool fleeing = false;
    bool keptFromTarget = false;  // a melee bot whose target is out of reach
    bool shortTool = false;       // the tool comes back within a minute or so
    // a melee enemy that attacks the bot is slowed, held or out of reach now, and the walk on free feet has a place
    bool walkFrees = false;
    float targetPct = 100.0f;
    float targetLiveS = 3600.0f;
    bool targetHealed = true;  // a free healer stands by the target
    bool heals = false;        // the bot heals: its tool is kept for a death
    bool underFire = false;    // an enemy player is at the bot or at a mate
    float fightAgeS = 3600.0f;
    float judged = 1.0f;  // how the bot misjudges the hold's length, one draw per hold; 1: it does not
};

constexpr Reason Decide(Facts const& facts)
{
    float const leftS = (facts.leftS < 0.0f ? NO_END_SECONDS : facts.leftS) * std::max(facts.judged, 0.0f);
    if (leftS < LEAST_SECONDS)
        return Reason::Short;
    if (facts.endsByHit)
        return Reason::Hit;
    if (facts.dispelComes)
        return Reason::Dispel;

    if (facts.movementOnly)
    {
        // the bot can press what it has: only the way counts
        if (facts.fleeing && facts.selfLiveS < leftS)
            return Reason::Flight;
        if (facts.keptFromTarget && facts.shortTool)
            return Reason::Reach;
        return facts.walkFrees && facts.shortTool ? Reason::Away : Reason::Calm;
    }

    bool const selfDies = facts.selfLiveS < leftS;
    bool const mateDies = facts.mateLiveS < leftS;
    if (selfDies || mateDies)
    {
        // what works in the hold comes first
        if (selfDies && facts.selfTool && !(mateDies && facts.mateAnswer))
            return Reason::Tool;
        bool const selfSaved = selfDies && facts.selfAnswer;
        bool const mateSaved = mateDies && facts.mateAnswer;
        if (!selfSaved && !mateSaved)
            return Reason::NoAnswer;
        float const soonest = std::min(selfSaved ? facts.selfLiveS : 3600.0f, mateSaved ? facts.mateLiveS : 3600.0f);
        if (facts.fightAgeS < RESERVE_FIGHT_S && soonest > leftS - RESERVE_SECONDS)
            return Reason::Reserve;
        return Reason::Save;
    }
    if (facts.targetPct < KILL_PCT && facts.targetLiveS < leftS && !facts.targetHealed)
        return Reason::Kill;
    if (!facts.heals && facts.underFire && leftS >= FIRE_SECONDS && facts.fightAgeS >= FIRE_FIGHT_S)
        return Reason::Fire;
    return facts.shortTool && leftS >= CHEAP_SECONDS ? Reason::Cheap : Reason::Calm;
}
}  // namespace BreakRules

#endif
