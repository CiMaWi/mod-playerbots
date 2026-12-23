/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_DRINKRULES_H
#define PLAYERBOTS_DRINKRULES_H

#include <cstddef>
#include <cstdint>
#include <string_view>

// PvP survival (VR10): a drink or a meal in a fight that goes on, as a state with phases: go to a hidden place, let the
// combat end, sit until it paid, leave. Pure: the game side reads the facts, walks and drinks
namespace DrinkRules
{
constexpr float HEALER_PCT = 60.0f;          // the mana under which a healer wants a drink
constexpr float OTHER_PCT = 40.0f;           // and everybody else
constexpr float MEAL_PCT = 60.0f;            // the health under which one whom nobody heals wants a meal
constexpr float FULL_PCT = 85.0f;            // it leaves
constexpr float PARTNER_SECONDS = 12.0f;     // the group must live this long to begin
constexpr float PARTNER_LAST = 6.0f;         // under this the bot stands up
constexpr float PARTNER_PAID = 8.0f;         // the same once it gave mana or health: it costs less to leave
constexpr float ARENA_FIRST_SECONDS = 4.0f;  // the first mana in an arena; elsewhere it comes at once
constexpr std::uint32_t CLEAR_MS = 8000;     // the wait for the end of the combat
constexpr std::uint32_t WALK_MS = 6000;      // the way to the place
constexpr std::uint32_t SIT_MS = 2000;       // the drink runs by then, or it never does
constexpr std::uint32_t REFUSE_MS = 10000;   // no new plan after one that gave nothing

struct Facts
{
    std::uint32_t nowMs = 0;
    float manaPct = 100.0f;
    float healthPct = 100.0f;
    bool healer = false;
    bool preparation = false;  // the match has not begun
    bool arena = false;
    bool drink = false;  // a drink is in the bags
    bool food = false;   // food is, and nobody heals the bot
    bool place = false;  // a place hidden from all the known enemies, or the bot is at one
    bool atPlace = false;
    bool inCombat = false;
    bool seated = false;          // the drink runs
    bool enemyOn = false;         // an enemy comes for the bot, or hit it
    float enemySeconds = 60.0f;   // until the nearest free enemy is at the bot
    float mateSeconds = 3600.0f;  // the shortest life among the mates
    float ownSeconds = 3600.0f;   // and the bot's own
};

enum class Phase : std::uint8_t
{
    None = 0,
    Walk,   // to the place
    Clear,  // no direct heal, until the combat ends
    Sit,
    Count
};

enum class End : std::uint8_t
{
    None = 0,
    Full,    // enough mana and health
    Enemy,   // one comes
    Mate,    // a mate needs the bot
    Combat,  // it did not end
    Place,   // no way there in time
    Used,    // the drink is over, or it never ran
    Left,    // no fight to drink in any more, or the bot flees
    Count
};

constexpr std::string_view Word(End end)
{
    constexpr std::string_view WORDS[] = {"none", "full", "enemy", "mate", "combat", "place", "used", "left"};
    static_assert(sizeof(WORDS) / sizeof(WORDS[0]) == static_cast<std::size_t>(End::Count));
    return end < End::Count ? WORDS[static_cast<std::size_t>(end)] : std::string_view("none");
}

constexpr bool WantsMana(Facts const& facts)
{
    return facts.drink && facts.manaPct < (facts.healer ? HEALER_PCT : OTHER_PCT);
}

constexpr bool WantsHealth(Facts const& facts) { return facts.food && facts.healthPct < MEAL_PCT; }

class State
{
public:
    Phase Step(Facts const& facts)
    {
        if (_phase == Phase::None)
        {
            if (Begins(facts))
            {
                _paid = false;
                _sat = false;
                _startMana = facts.manaPct;
                _startHealth = facts.healthPct;
                Enter(facts.atPlace ? Phase::Clear : Phase::Walk, facts.nowMs);
            }
            return _phase;
        }
        _paid = _paid || (_phase == Phase::Sit && (facts.manaPct >= _startMana + 2.0f ||
                                                   (facts.food && facts.healthPct >= _startHealth + 2.0f)));
        if (End const end = EndOf(facts); end != End::None)
        {
            Close(end, facts.nowMs);
            return _phase;
        }
        if (_phase == Phase::Walk && facts.atPlace)
            Enter(Phase::Clear, facts.nowMs);
        if (_phase == Phase::Clear && facts.atPlace && !facts.inCombat)
            Enter(Phase::Sit, facts.nowMs);
        _sat = _sat || (_phase == Phase::Sit && facts.seated);
        return _phase;
    }

    // The bot is dead, mounted or in flight, or the match is over: no fact counts any more
    void Leave(std::uint32_t nowMs)
    {
        if (_phase != Phase::None)
            Close(End::Left, nowMs);
    }

    // No plan begins now, whatever the facts
    bool Refused(std::uint32_t nowMs) const
    {
        return _refused && static_cast<std::int32_t>(_refuseUntilMs - nowMs) > 0;
    }

    Phase Now() const { return _phase; }
    End LastEnd() const { return _end; }
    bool Paid() const { return _paid; }

private:
    // What the plan costs before the first mana, and a little of it
    static constexpr float CostSeconds(Facts const& facts) { return (facts.arena ? ARENA_FIRST_SECONDS : 0.0f) + 2.0f; }

    bool Begins(Facts const& facts) const
    {
        if (facts.preparation || !facts.place || facts.enemyOn || Refused(facts.nowMs) ||
            !(WantsMana(facts) || WantsHealth(facts)))
            return false;
        return facts.mateSeconds > PARTNER_SECONDS && facts.ownSeconds > PARTNER_SECONDS &&
               facts.enemySeconds > CostSeconds(facts);
    }

    End EndOf(Facts const& facts) const
    {
        if (facts.enemyOn || facts.ownSeconds < PARTNER_LAST)
            return End::Enemy;
        if (facts.mateSeconds < (_paid ? PARTNER_PAID : PARTNER_LAST))
            return End::Mate;
        std::uint32_t const ageMs = facts.nowMs - _sinceMs;
        switch (_phase)
        {
            case Phase::Walk:
                return !facts.place || ageMs >= WALK_MS ? End::Place : End::None;
            case Phase::Clear:
                if (!facts.place)
                    return End::Place;
                return ageMs >= CLEAR_MS ? End::Combat : End::None;
            case Phase::Sit:
                if ((!facts.drink || facts.manaPct >= FULL_PCT) && (!facts.food || facts.healthPct >= FULL_PCT))
                    return End::Full;
                // before the first mana only an enemy who is there before it ends the drink
                if (!_paid && facts.enemySeconds < FirstManaIn(facts, ageMs))
                    return End::Enemy;
                if (_paid && facts.enemySeconds < 1.0f)
                    return End::Enemy;
                return !facts.seated && (_sat || ageMs >= SIT_MS) ? End::Used : End::None;
            default:
                return End::None;
        }
    }

    static constexpr float FirstManaIn(Facts const& facts, std::uint32_t ageMs)
    {
        float const left = (facts.arena ? ARENA_FIRST_SECONDS : 0.0f) - static_cast<float>(ageMs) / 1000.0f;
        return left > 0.0f ? left : 0.0f;
    }

    void Enter(Phase phase, std::uint32_t nowMs)
    {
        _phase = phase;
        _sinceMs = nowMs;
    }

    void Close(End end, std::uint32_t nowMs)
    {
        _phase = Phase::None;
        _end = end;
        _refused = !_paid;
        _refuseUntilMs = nowMs + REFUSE_MS;
    }

    Phase _phase = Phase::None;
    End _end = End::None;
    bool _paid = false;  // it gave mana or health
    bool _sat = false;   // the drink ran
    bool _refused = false;
    float _startMana = 0.0f;
    float _startHealth = 0.0f;
    std::uint32_t _sinceMs = 0;
    std::uint32_t _refuseUntilMs = 0;
};
}  // namespace DrinkRules

#endif
