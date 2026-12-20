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

// CS25a: TacticStrategyWanted (TacticIds.h) for every tactic id, the master, the tactic's own switch and the harness
// switch. The expected value is written here apart from the predicate: the system on, and the own switch or the
// harness, except that Los and Jump (marked "does not work yet") are not added by the harness. check(ok, what) and
// say(line) as TacticChecks.h's TacticCheck and TacticSay.
template <typename Check, typename Say>
void RunStrategyChecks(Check const& check, Say const& say)
{
    uint32 cells = 0;
    uint32 wanted = 0;
    uint32 changed = 0;
    std::string firstWrong;
    std::string firstMasterOff;
    std::string firstOwnOff;
    for (uint32 index = 0; index < TACTIC_COUNT; ++index)
    {
        TacticId const id = static_cast<TacticId>(index);
        for (uint32 bits = 0; bits < 8; ++bits)
        {
            bool const master = (bits & 1) != 0;
            bool const own = (bits & 2) != 0;
            bool const harness = (bits & 4) != 0;
            bool const notYet = id == TacticId::Los || id == TacticId::Jump;
            bool const expected = master && (own || (harness && !notYet));
            bool const old = master && (own || harness);
            if (expected != old)
            {
                ++changed;
                say(std::format("change 1 cell: {} master 1 own 0 harness 1: wanted {} -> {}",
                                TACTIC_DEFINITIONS[index].Name, old, expected));
            }

            bool const got = TacticStrategyWanted(master, id, own, harness);
            ++cells;
            if (got)
                ++wanted;

            std::string const cell =
                std::format("{} master {} own {} harness {}", TACTIC_DEFINITIONS[index].Name, master, own, harness);
            if (got != expected && firstWrong.empty())
                firstWrong = cell;

            if (!master && got && firstMasterOff.empty())
                firstMasterOff = cell;

            if (master && own && !got && firstOwnOff.empty())
                firstOwnOff = cell;
        }
    }

    check(cells == TACTIC_COUNT * 8, "every tactic id x master x own x harness cell ran");
    check(firstWrong.empty(),
          "every cell is the master and (the own switch or, if it works, the harness) " + firstWrong);
    check(changed == 2, "change 1 alone differs from the old clause: Los and Jump, own off, harness on");
    check(firstMasterOff.empty(), "with the master off no tactic's strategy is wanted " + firstMasterOff);
    check(firstOwnOff.empty(), "with the master and the tactic's own switch on the strategy is wanted " + firstOwnOff);

    // The two-tactic sites (Hold or Plan, Cc or OwnCc) read the or of two tactics under the one master
    std::string firstPairWrong;
    for (uint32 bits = 0; bits < 32; ++bits)
    {
        bool const master = (bits & 1) != 0;
        bool const first = (bits & 2) != 0;
        bool const second = (bits & 4) != 0;
        bool const harness = (bits & 8) != 0;
        bool const old = master && (first || second || harness);  // Hold, Plan, Cc and OwnCc are not "not yet"
        bool const holdPlan = TacticStrategyWanted(master, TacticId::Hold, first, harness) ||
                              TacticStrategyWanted(master, TacticId::Plan, second, harness);
        bool const ccOwnCc = TacticStrategyWanted(master, TacticId::Cc, first, harness) ||
                             TacticStrategyWanted(master, TacticId::OwnCc, second, harness);
        if ((holdPlan != old || ccOwnCc != old) && firstPairWrong.empty())
            firstPairWrong = std::format("master {} first {} second {} harness {}", master, first, second, harness);
    }

    check(firstPairWrong.empty(),
          "the Hold or Plan and Cc or OwnCc sites keep their one-clause meaning " + firstPairWrong);

    // CF.338: the gate with the base scopes (TacticOnHere, each id's default scope). Cc and OwnCc in an arena: on with
    // the master off and an empty mask; in a battleground: off, on with the mask bit and the master; in PvE: never
    // without the mask. Every other id: no base scope, in an arena off without its bit.
    auto const here = [](TacticId id, bool master, uint32 mask, TacticContext context)
    {
        return TacticOnHere(TacticBaseScope(id), master, mask, id,
                            TACTIC_DEFINITIONS[static_cast<uint32>(id)].DefaultScope, context);
    };
    std::string firstGateWrong;
    auto const expect = [&](bool ok, TacticId id, char const* what)
    {
        if (!ok && firstGateWrong.empty())
            firstGateWrong = std::format("{}: {}", TACTIC_DEFINITIONS[static_cast<uint32>(id)].Name, what);
    };
    for (TacticId const id : {TacticId::Cc, TacticId::OwnCc})
    {
        uint32 const bit = TacticBit(id);
        expect(here(id, false, 0, TacticContext::Arena) && here(id, true, 0, TacticContext::Arena), id,
               "arena, empty mask: on whatever the master");
        expect(!here(id, false, 0, TacticContext::Battleground) && !here(id, true, 0, TacticContext::Battleground), id,
               "battleground without the bit: off");
        expect(here(id, true, bit, TacticContext::Battleground) && !here(id, false, bit, TacticContext::Battleground),
               id, "battleground: on with the bit and the master only");
        expect(!here(id, false, 0, TacticContext::Pve) && !here(id, true, 0, TacticContext::Pve) &&
                   !here(id, false, TACTIC_ALL_MASK, TacticContext::Pve) &&
                   !here(id, false, 0, TacticContext::OpenWorldPvp),
               id, "PvE and open-world PvP: never without the mask and the master");
    }

    expect(!here(TacticId::Cc, true, TACTIC_ALL_MASK, TacticContext::Pve), TacticId::Cc,
           "PvE: never, its default scope leaves PvE out");
    uint32 baseIds = 0;
    for (uint32 index = 0; index < TACTIC_COUNT; ++index)
    {
        TacticId const id = static_cast<TacticId>(index);
        bool const based = id == TacticId::Cc || id == TacticId::OwnCc;
        baseIds += TacticBaseScope(id) != 0 ? 1 : 0;
        expect(TacticInBaseScope(id, TacticContext::Arena) == based &&
                   !TacticInBaseScope(id, TacticContext::Battleground) &&
                   !TacticInBaseScope(id, TacticContext::OpenWorldPvp) && !TacticInBaseScope(id, TacticContext::Pve),
               id, "the base scope is the arena for cc and owncc and nothing for the others");
        if (based)
            continue;

        bool const scoped = ScopeAllows(TACTIC_DEFINITIONS[index].DefaultScope, TacticContext::Arena);
        expect(!here(id, false, 0, TacticContext::Arena) && !here(id, true, 0, TacticContext::Arena) &&
                   here(id, true, TacticBit(id), TacticContext::Arena) == scoped,
               id, "another id in an arena: off without its bit, by the mask and its scope with it");
    }

    check(firstGateWrong.empty() && baseIds == 2,
          std::format("CF.338 gate: cc and owncc every bot's rule in arenas only, {} ids with a base scope {}", baseIds,
                      firstGateWrong));
    say(std::format("{} cells over {} tactics, {} wanted; every cell equals master and (own or, if it works, harness)",
                    cells, static_cast<uint32>(TACTIC_COUNT), wanted));
}

#endif
