/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_TACTICSTRATEGYCHECKS_H
#define _PLAYERBOT_TACTICSTRATEGYCHECKS_H

#include <format>
#include <string>

#include "TacticIds.h"
#include "TacticStrategies.h"

// CF.335: the tactics' strategies by the bot's mask and the engine's build context (TacticRowWanted), and the gate
// with the base scopes (TacticOnHere, each id's default scope). check(ok, what) and say(line) as TacticChecks.h's
// TacticCheck and TacticSay.
template <typename Check, typename Say>
void RunStrategyChecks(Check const& check, Say const& say)
{
    auto const rowsOf = [](uint32 mask, TacticContext built, bool cleanser, TacticEngine engine)
    {
        uint32 rows = 0;
        for (uint32 index = 0; index < TACTIC_STRATEGY_ROWS.size(); ++index)
        {
            TacticStrategyRow const& row = TACTIC_STRATEGY_ROWS[index];
            if (row.Engine == engine && TacticRowWanted(row, mask, built, cleanser))
                rows |= 1u << index;
        }

        return rows;
    };
    auto const rowBits = [](uint32 tactics, TacticEngine engine, bool cleanser)
    {
        uint32 rows = 0;
        for (uint32 index = 0; index < TACTIC_STRATEGY_ROWS.size(); ++index)
        {
            TacticStrategyRow const& row = TACTIC_STRATEGY_ROWS[index];
            if (row.Engine == engine && (row.Tactics & tactics) && (cleanser || !row.Cleanser))
                rows |= 1u << index;
        }

        return rows;
    };

    // An empty mask: the control rows only (base scope) in the combat engine of an arena or a battleground, else none
    std::string firstEmptyWrong;
    for (uint32 context = 0; context < TACTIC_CONTEXT_COUNT; ++context)
    {
        TacticContext const built = static_cast<TacticContext>(context);
        for (bool const cleanser : {false, true})
        {
            bool const based = built == TacticContext::Arena || built == TacticContext::Battleground;
            uint32 const expected = based ? rowBits(TACTICS_CC, TacticEngine::Combat, cleanser) : 0;
            if ((rowsOf(0, built, cleanser, TacticEngine::Combat) != expected ||
                 rowsOf(0, built, cleanser, TacticEngine::NonCombat) != 0) &&
                firstEmptyWrong.empty())
                firstEmptyWrong = std::format("context {} cleanser {}", TACTIC_CONTEXT_NAMES[context], cleanser);
        }
    }

    check(firstEmptyWrong.empty(),
          "an empty mask adds the control rows in arenas and battlegrounds and nothing elsewhere " + firstEmptyWrong);

    // One tactic in the mask: exactly its rows (with the base's where it holds), the cleanser row only for a cleanser;
    // the ids without a strategy add none
    std::string firstOneWrong;
    uint32 withRows = 0;
    for (uint32 index = 0; index < TACTIC_COUNT; ++index)
    {
        uint32 const bit = TacticBit(static_cast<TacticId>(index));
        withRows += rowBits(bit, TacticEngine::Combat, true) != 0 ? 1 : 0;
        for (uint32 context = 0; context < TACTIC_CONTEXT_COUNT; ++context)
        {
            TacticContext const built = static_cast<TacticContext>(context);
            bool const arena = built == TacticContext::Arena;
            bool const based = arena || built == TacticContext::Battleground;
            for (bool const cleanser : {false, true})
            {
                uint32 const base = (based ? TACTICS_CC : 0) | (arena ? TACTICS_COVER : 0);
                for (TacticEngine const engine : {TacticEngine::Combat, TacticEngine::NonCombat})
                {
                    if (rowsOf(bit, built, cleanser, engine) != rowBits(bit | base, engine, cleanser) &&
                        firstOneWrong.empty())
                        firstOneWrong = std::format("{} context {} cleanser {}", TACTIC_DEFINITIONS[index].Name,
                                                    TACTIC_CONTEXT_NAMES[context], cleanser);
                }
            }
        }
    }

    check(firstOneWrong.empty(), "a mask of one tactic adds that tactic's rows " + firstOneWrong);
    check(withRows == 5,
          std::format("5 ids have strategies (cc, owncc, dispel, interrupt, search), {} found", withRows));

    // The row's undo (CF.342): back to the empty mask, the control rows stay in an arena's and a battleground's engine
    uint32 const arenaAll = rowsOf(TACTIC_ALL_MASK, TacticContext::Arena, true, TacticEngine::Combat);
    uint32 const arenaNone = rowsOf(0, TacticContext::Arena, true, TacticEngine::Combat);
    check((arenaAll & arenaNone) == arenaNone && arenaNone == rowBits(TACTICS_CC, TacticEngine::Combat, true) &&
              rowsOf(0, TacticContext::Battleground, true, TacticEngine::Combat) == arenaNone,
          "the undo leaves the control rows in an arena's and a battleground's engine");

    // CF.338 with CF.335: the gate. Control in an arena and a battleground, the healers' cover in an arena: on with an
    // empty mask; in PvE: never without it. Every other id: no base scope, in an arena off without its bit.
    auto const here = [](TacticId id, uint32 mask, TacticContext context)
    { return TacticOnHere(TacticBaseScope(id), mask, id, TacticDefaultScope(id), context); };
    std::string firstGateWrong;
    auto const expect = [&](bool ok, TacticId id, char const* what)
    {
        if (!ok && firstGateWrong.empty())
            firstGateWrong = std::format("{}: {}", TACTIC_DEFINITIONS[static_cast<uint32>(id)].Name, what);
    };
    for (TacticId const id :
         {TacticId::Cc, TacticId::OwnCc, TacticId::Stand, TacticId::KeepOff, TacticId::Far28, TacticId::Hide})
    {
        uint32 const bit = TacticBit(id);
        expect(here(id, 0, TacticContext::Arena), id, "arena, empty mask: on");
        expect(here(id, 0, TacticContext::Battleground) == ((bit & TACTICS_CC) != 0), id,
               "battleground, empty mask: control only");
        expect(here(id, bit, TacticContext::Battleground), id, "battleground: on with the bit");
        expect(here(id, bit, TacticContext::OpenWorldPvp), id, "open-world PvP: on with the bit");
        expect(!here(id, 0, TacticContext::Pve) && !here(id, 0, TacticContext::OpenWorldPvp), id,
               "PvE and open-world PvP: never without the mask");
    }

    expect(!here(TacticId::Cc, TACTIC_ALL_MASK, TacticContext::Pve), TacticId::Cc,
           "PvE: never, its default scope leaves PvE out");
    constexpr uint32 BASE = TACTICS_CC | TACTICS_COVER;
    expect(TacticsWithBaseScope() == BASE && TacticsInBaseScope(TacticContext::Arena) == BASE &&
               TacticsInBaseScope(TacticContext::Battleground) == TACTICS_CC,
           TacticId::Cc, "control (arenas and battlegrounds) and the healers' cover (arenas) alone have a base scope");
    for (uint32 index = 0; index < TACTIC_COUNT; ++index)
    {
        TacticId const id = static_cast<TacticId>(index);
        if (TacticBit(id) & BASE)
            continue;

        bool const scoped = ScopeAllows(TacticDefaultScope(id), TacticContext::Arena);
        expect(!here(id, 0, TacticContext::Arena) && here(id, TacticBit(id), TacticContext::Arena) == scoped, id,
               "another id in an arena: off without its bit, by the mask and its scope with it");
    }

    check(firstGateWrong.empty(),
          "CF.338 gate: control every bot's rule in arenas and battlegrounds, cover in arenas " + firstGateWrong);

    // BotTactics::AnyOn: true exactly while one tactic's gate is open, for every context and every mask of no, one or
    // two tactics, their complements and the full mask
    std::string anyWrong;
    auto const anyRight = [&](uint32 mask, TacticContext context)
    {
        bool any = false;
        for (uint32 index = 0; index < TACTIC_COUNT; ++index)
            any = any || here(static_cast<TacticId>(index), mask, context);

        if (AnyTacticOnHere(mask, context) != any && anyWrong.empty())
            anyWrong = std::format("(mask {:#x}, {})", mask, TACTIC_CONTEXT_NAMES[static_cast<uint32>(context)]);
    };
    for (uint32 index = 0; index < TACTIC_CONTEXT_COUNT; ++index)
    {
        TacticContext const context = static_cast<TacticContext>(index);
        anyRight(0, context);
        anyRight(TACTIC_ALL_MASK, context);
        for (uint32 first = 0; first < TACTIC_COUNT; ++first)
        {
            for (uint32 second = first; second < TACTIC_COUNT; ++second)
            {
                uint32 const pair = TacticBit(static_cast<TacticId>(first)) | TacticBit(static_cast<TacticId>(second));
                anyRight(pair, context);
                anyRight(TACTIC_ALL_MASK & ~pair, context);
            }
        }
    }

    check(anyWrong.empty() && AnyTacticOnHere(0, TacticContext::Arena) &&
              AnyTacticOnHere(0, TacticContext::Battleground) && !AnyTacticOnHere(0, TacticContext::OpenWorldPvp) &&
              !AnyTacticOnHere(0, TacticContext::Pve),
          "the one test of the hooks agrees with every tactic's gate " + anyWrong);
    say(std::format("{} strategy rows, {} ids with strategies; the mask and the base scopes decide them",
                    TACTIC_STRATEGY_ROWS.size(), withRows));
}

#endif
