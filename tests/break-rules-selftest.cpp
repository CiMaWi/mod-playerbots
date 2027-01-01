/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// PvP survival VR5 (BreakRules.h): when a freeing tool is spent on a hold, reason by reason.

#include <cstdint>
#include <iostream>
#include <string>

#include "BreakRules.h"

using namespace BreakRules;

namespace
{
int passed = 0;
int failed = 0;

void Is(Facts const& facts, Reason expected, std::string const& what)
{
    Reason const reason = Decide(facts);
    if (reason == expected)
        ++passed;
    else
    {
        ++failed;
        std::cout << "FAIL: " << what << ": " << Word(reason) << " instead of " << Word(expected) << "\n";
    }
}

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::cout << "FAIL: " << what << "\n";
    }
}

Facts Hold(float leftS)
{
    Facts facts;
    facts.leftS = leftS;
    return facts;
}

Facts With(Facts facts, void (*change)(Facts&))
{
    change(facts);
    return facts;
}
}  // namespace

int main()
{
    Is(Hold(8.0f), Reason::Calm, "nobody in danger");
    Is(With(Hold(3.0f), [](Facts& f) { f.shortTool = true; }), Reason::Cheap, "a tool that comes back soon");
    Is(With(Hold(2.5f), [](Facts& f) { f.shortTool = true; }), Reason::Calm, "a short tool, a short hold");
    Facts const mate = With(Hold(6.0f), [](Facts& f) { f.mateLiveS = 3.0f; });
    Is(mate, Reason::NoAnswer, "a member dies and the bot could do nothing");
    Facts const saves = With(mate, [](Facts& f) { f.mateAnswer = true; });
    Is(saves, Reason::Save, "a member dies and the bot has a heal");
    Is(With(saves, [](Facts& f) { f.leftS = 1.9f; }), Reason::Short, "the hold is nearly over");
    Is(With(saves, [](Facts& f) { f.leftS = 3.0f; }), Reason::Calm,
       "the hold ends before the death: a half-length one");
    Is(With(saves, [](Facts& f) { f.leftS = -1.0f; }), Reason::Save, "a hold without an end");
    Is(With(saves, [](Facts& f) { f.endsByHit = true; }), Reason::Hit, "the next hit ends it");
    Is(With(saves, [](Facts& f) { f.dispelComes = true; }), Reason::Dispel, "a dispel is under way");
    Is(With(saves, [](Facts& f) { f.fightAgeS = 10.0f; }), Reason::Save, "early, but far nearer than the hold's end");
    Is(With(saves,
            [](Facts& f)
            {
                f.fightAgeS = 10.0f;
                f.mateLiveS = 5.0f;
            }),
       Reason::Reserve, "early, and only just before the hold's end");

    Facts const self = With(Hold(5.0f), [](Facts& f) { f.selfLiveS = 2.0f; });
    Is(self, Reason::NoAnswer, "the bot dies and has nothing");
    Is(With(self, [](Facts& f) { f.selfAnswer = true; }), Reason::Save, "the bot dies and has an answer once free");
    Is(With(self, [](Facts& f) { f.selfAnswer = f.selfTool = true; }), Reason::Tool, "an answer works in the hold");
    Is(With(self,
            [](Facts& f)
            {
                f.selfTool = f.mateAnswer = true;
                f.mateLiveS = 2.0f;
            }),
       Reason::Save, "the own tool does not help the member");

    Facts const kill = With(Hold(6.0f),
                            [](Facts& f)
                            {
                                f.targetPct = 20.0f;
                                f.targetLiveS = 4.0f;
                                f.targetHealed = false;
                            });
    Is(kill, Reason::Kill, "a kill without a healer");
    Is(With(kill, [](Facts& f) { f.targetHealed = true; }), Reason::Calm, "a kill with a free healer");
    Is(With(kill, [](Facts& f) { f.targetPct = 30.0f; }), Reason::Calm, "a target not low enough");

    Facts const fire = With(Hold(5.0f), [](Facts& f) { f.underFire = true; });
    Is(fire, Reason::Fire, "a real hold on one who fights, enemies at its side");
    Is(With(fire, [](Facts& f) { f.heals = true; }), Reason::Calm, "a healer keeps it for a death");
    Is(With(fire, [](Facts& f) { f.leftS = 2.5f; }), Reason::Calm, "under fire, a hold nearly over");
    Is(With(fire, [](Facts& f) { f.fightAgeS = 3.0f; }), Reason::Calm, "under fire, a hold of the opening");
    Is(With(fire, [](Facts& f) { f.movementOnly = true; }), Reason::Calm, "under fire, only a root");

    Facts const root = With(Hold(8.0f), [](Facts& f) { f.movementOnly = true; });
    Is(root, Reason::Calm, "a root alone");
    Is(With(root, [](Facts& f) { f.selfLiveS = 3.0f; }), Reason::Calm, "a root in danger: the bot can act");
    Is(With(root,
            [](Facts& f)
            {
                f.selfLiveS = 3.0f;
                f.fleeing = true;
            }),
       Reason::Flight, "a root on the run");
    Is(With(root, [](Facts& f) { f.keptFromTarget = true; }), Reason::Calm, "kept from the target: no long tool");
    Is(With(root, [](Facts& f) { f.keptFromTarget = f.shortTool = true; }), Reason::Reach,
       "kept from the target: a short tool");

    // pvp-2 VZ7: a walk away from the melee attacker is worth a short tool, and nothing longer
    Facts const walks = With(root, [](Facts& f) { f.walkFrees = f.shortTool = true; });
    Is(walks, Reason::Away, "the way is free: a short tool");
    Is(With(walks, [](Facts& f) { f.walkFrees = false; }), Reason::Calm, "no way to walk");
    // not short: the trinket (2 min), a tool of 2 minutes, one of 1 minute
    for (char const* tool : {"the trinket", "a tool of two minutes", "a tool of one minute"})
        Is(With(walks, [](Facts& f) { f.shortTool = false; }), Reason::Calm, std::string("the way is free: ") + tool);
    Is(With(walks,
            [](Facts& f)
            {
                f.selfLiveS = 3.0f;
                f.fleeing = true;
            }),
       Reason::Flight, "on the run: flight comes first");
    Is(With(walks, [](Facts& f) { f.keptFromTarget = true; }), Reason::Reach,
       "kept from the target: reach comes first");
    Is(With(walks, [](Facts& f) { f.leftS = 1.5f; }), Reason::Short, "a slow nearly over");
    Is(With(walks, [](Facts& f) { f.movementOnly = false; }), Reason::Cheap, "a stun is judged as before");
    Check(Breaks(Reason::Away), "away breaks");
    Check(Word(Reason::Away) == "away", "its word");

    // one draw per hold: who takes 6 s for 4 does not break for a death in 5
    Facts const near = With(saves, [](Facts& f) { f.mateLiveS = 5.0f; });
    Is(near, Reason::Save, "judged as it is");
    Is(With(near, [](Facts& f) { f.judged = 0.7f; }), Reason::Calm, "judged too short");

    std::cout << "break-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
