/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the attack door's one answer (combat-foundation CF11c, CF.89):
//  1. CombatTarget::Cause::Word: the drop row's reason per clause (unavailable, nofight, left_alone, range, the
//  predicate's
//     own word, none without a cause) and the cause's truth.
//  2. I-C10 (the grep): the bodies of AttackAction::Attack and InvalidTargetValue::Calculate call
//     CombatTarget::InvalidCause, and neither calls CombatTarget::Refusal or IsUnavailableCombatTarget beside it
//     (comments and string literals blanked first; the scanner has its own cases).
//     VP3: the predicate's sight is the role's (Steering::SeesToAct), after its test of stealth, and the door asks no
//     sight beside it. The quest's engagement asks the same sight as the walk that opens it, and the picture's list of
//     targets asks it for the players the picture does not see.
//  3. CombatTarget::DropsHeld (CF.110): invalid target keeps the held target without a cause and through a loss of
//     sight, drops it for a clause before the predicate, for a unit the bot does not perceive (VP1b) and for every
//     other refusal unless it is the enemy player target, and drops nothing without a cause (I-C10 one way).
// Reads files relative to the current directory (the module root, as the selftests runner sets it).
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/Base/Value /I src/Bot/Engine tests/attack-door-selftest.cpp

#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

#include "CombatTarget.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, char const* what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::printf("FAIL %s\n", what);
    }
}

// The text with comments and string or character literals blanked (newlines kept)
std::string Blank(std::string const& text)
{
    std::string out = text;
    std::size_t i = 0;
    while (i < out.size())
    {
        if (out.compare(i, 2, "//") == 0)
        {
            while (i < out.size() && out[i] != '\n')
                out[i++] = ' ';
        }
        else if (out.compare(i, 2, "/*") == 0)
        {
            std::size_t const end = out.find("*/", i + 2);
            std::size_t const stop = end == std::string::npos ? out.size() : end + 2;
            for (; i < stop; ++i)
                if (out[i] != '\n')
                    out[i] = ' ';
        }
        else if (out[i] == '"' || out[i] == '\'')
        {
            char const quote = out[i++];
            while (i < out.size() && out[i] != quote)
            {
                if (out[i] == '\\' && i + 1 < out.size())
                    out[i++] = ' ';
                out[i++] = ' ';
            }
            ++i;
        }
        else
            ++i;
    }
    return out;
}

// The body of the function defined by `head` (its first brace to the matching one), empty when not found
std::string Body(std::string const& blanked, std::string const& head)
{
    std::size_t const at = blanked.find(head);
    if (at == std::string::npos)
        return {};
    std::size_t const open = blanked.find('{', at);
    if (open == std::string::npos)
        return {};
    int depth = 0;
    for (std::size_t i = open; i < blanked.size(); ++i)
    {
        if (blanked[i] == '{')
            ++depth;
        else if (blanked[i] == '}' && --depth == 0)
            return blanked.substr(open, i - open + 1);
    }
    return {};
}

// I-C10 for one body: the one function, and neither of its parts beside it
bool OneAnswer(std::string const& body)
{
    return !body.empty() && body.find("CombatTarget::InvalidCause(") != std::string::npos &&
           body.find("CombatTarget::Refusal(") == std::string::npos &&
           body.find("IsUnavailableCombatTarget(") == std::string::npos;
}

std::string ReadFile(char const* path)
{
    std::ifstream in(path, std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
}

void Words()
{
    using CombatTarget::Cause;
    using CombatTarget::Clause;
    using EngineRules::Refusal;

    Check(!Cause{}, "no cause is false");
    Check(std::strcmp(Cause{}.Word(), "none") == 0, "no cause: none");
    Check(static_cast<bool>(Cause{Clause::Unavailable}), "a cause is true");
    Check(std::strcmp(Cause{Clause::Unavailable}.Word(), "unavailable") == 0, "unavailable");
    Check(std::strcmp(Cause{Clause::NoFight}.Word(), "nofight") == 0, "nofight");
    Check(std::strcmp(Cause{Clause::LeftAlone}.Word(), "left_alone") == 0, "left_alone");
    Check(std::strcmp(Cause{Clause::Range}.Word(), "range") == 0, "range");
    Check(std::strcmp(Cause{Clause::Predicate, Refusal::Cc}.Word(), "cc") == 0, "predicate: cc");
    Check(std::strcmp(Cause{Clause::Predicate, Refusal::Dropped}.Word(), "dropped") == 0, "predicate: dropped");
    Check(std::strcmp(Cause{Clause::Predicate, Refusal::Unseen}.Word(), "unseen") == 0, "predicate: unseen");
    // A clause before the predicate names itself, whatever refusal the struct carries
    Check(std::strcmp(Cause{Clause::LeftAlone, Refusal::Cc}.Word(), "left_alone") == 0, "clause before predicate");
}

void Scanner()
{
    std::string const good = Blank(
        "bool A::F(int x)\n{\n    // CombatTarget::Refusal(bot, t) in a comment\n"
        "    if (CombatTarget::InvalidCause(botAI, t))\n        return false;\n"
        "    Say(\"IsUnavailableCombatTarget(\");\n    return true;\n}\n");
    Check(OneAnswer(Body(good, "bool A::F(")), "scanner: comment and string ignored");
    std::string const both = Blank(
        "bool A::F()\n{\n    if (IsUnavailableCombatTarget(bot, t))\n        return false;\n"
        "    if (CombatTarget::InvalidCause(botAI, t))\n        return false;\n}\n");
    Check(!OneAnswer(Body(both, "bool A::F(")), "scanner: a second call beside it fails");
    std::string const none = Blank("bool A::F()\n{\n    { return CombatTarget::Refusal(bot, t) != None; }\n}\n");
    Check(!OneAnswer(Body(none, "bool A::F(")), "scanner: no call of the function fails");
    std::string const nested = Blank(
        "bool A::F()\n{\n    if (x)\n    {\n        y();\n    }\n}\n"
        "void B() { CombatTarget::InvalidCause(a, b); }\n");
    Check(!OneAnswer(Body(nested, "bool A::F(")), "scanner: the body ends at its own brace");
}

void Grep()
{
    std::string const door = Blank(ReadFile("src/Ai/Base/Actions/AttackAction.cpp"));
    std::string const value = Blank(ReadFile("src/Ai/Base/Value/InvalidTargetValue.cpp"));
    Check(!Body(door, "bool AttackAction::Attack(").empty(), "I-C10: AttackAction::Attack found");
    Check(!Body(value, "bool InvalidTargetValue::Calculate(").empty(), "I-C10: InvalidTargetValue::Calculate found");
    Check(OneAnswer(Body(door, "bool AttackAction::Attack(")), "I-C10: the door asks the one function only");
    Check(OneAnswer(Body(value, "bool InvalidTargetValue::Calculate(")), "I-C10: invalid target asks it only");
    // VP3: one sight for the choice and the door
    std::string const predicate = Blank(ReadFile("src/Ai/Base/Value/CombatTarget.cpp"));
    std::string const sight = Body(predicate, "Refusal CombatTarget::ValidRefusal(");
    Check(sight.find("Steering::SeesToAct(") != std::string::npos, "VP3: the predicate asks the role's sight");
    Check(predicate.find("IsWithinLOS") == std::string::npos, "VP3: the predicate asks no other sight");
    Check(Body(door, "bool AttackAction::Attack(").find("IsWithinLOS") == std::string::npos,
          "VP3: the door asks no sight beside the predicate's");
    // A ray says nothing about stealth: the perception comes first, on the way of every target
    std::size_t const perceives = sight.find("PossibleRefusal(");
    Check(perceives != std::string::npos && perceives < sight.find("Steering::SeesToAct("),
          "VP3: the predicate's other tests come before its sight");
    Check(Body(predicate, "Refusal CombatTarget::PossibleRefusal(").find("bot->CanSeeOrDetect(") != std::string::npos,
          "VP3: the predicate asks whether the bot perceives the unit");
    std::string const refusal = Body(predicate, "Refusal CombatTarget::Refusal(");
    Check(refusal.find("return ValidRefusal(") != std::string::npos &&
              refusal.find("return Refusal::None") == std::string::npos,
          "VP3: no target is accepted before the predicate's last tests");
    // The pairs beside the door
    std::string const engage = Body(Blank(ReadFile("src/Ai/World/Rpg/Action/NewRpgQuestAttack.cpp")),
                                    "bool NewRpgDoQuestAction::EngageTarget(");
    std::string const opens = Body(Blank(ReadFile("src/Ai/Steering/Steering.cpp")), "bool AttackWalk(");
    Check(engage.find("Steering::SeesToAct(") != std::string::npos && engage.find("IsWithinLOS") == std::string::npos,
          "VP3: the quest's engagement asks the role's sight only");
    Check(opens.find("SeesToAct(") != std::string::npos && opens.find("IsWithinLOS") == std::string::npos,
          "VP3: the walk that opens it asks the same");
    Check(Body(Blank(ReadFile("src/Ai/Base/Value/PossibleTargetsValue.cpp")), "PictureTargetsValue::FromPicture(")
                  .find("SeesUnit(") != std::string::npos,
          "VP3: the picture's list asks the role's sight for a player");
}

// CF.110: invalid target's verdict on the held target over every cause, for the enemy player target and any other
void Held()
{
    using CombatTarget::Cause;
    using CombatTarget::Clause;
    using CombatTarget::DropsHeld;
    using EngineRules::Refusal;

    int const count = static_cast<int>(Refusal::Count);
    for (bool const enemy : {false, true})
    {
        std::string const who = enemy ? " (enemy player)" : " (other)";
        Check(!DropsHeld(Cause{}, enemy), ("held: no cause keeps it" + who).c_str());
        for (Clause const clause : {Clause::Unavailable, Clause::NoFight, Clause::LeftAlone, Clause::Range})
            for (int r = 0; r < count; ++r)
                Check(DropsHeld(Cause{clause, static_cast<Refusal>(r)}, enemy),
                      ("held: a clause before the predicate drops it, refusal " + std::to_string(r) + who).c_str());
        Check(!DropsHeld(Cause{Clause::Predicate, Refusal::LineOfSight}, enemy),
              ("held: a loss of sight keeps it (CF.110)" + who).c_str());
        for (int r = 1; r < count; ++r)
        {
            Refusal const refusal = static_cast<Refusal>(r);
            if (refusal == Refusal::LineOfSight)
                continue;
            if (refusal == Refusal::Unseen)
            {
                Check(DropsHeld(Cause{Clause::Predicate, refusal}, enemy),
                      ("held: a unit the bot does not perceive is dropped (VP1b)" + who).c_str());
                continue;
            }
            Check(DropsHeld(Cause{Clause::Predicate, refusal}, enemy) == !enemy,
                  ("held: the predicate's refusal " + std::to_string(r) + who).c_str());
        }
    }

    // A target left behind (dungeons-4 WJ5b) is dropped under Range; a near one behind a corner stays
    using CombatTarget::LeftBehind;
    auto const drops = [](bool beyondSight, bool fightsUs, bool ordered, Refusal refusal)
    {
        Cause const cause = LeftBehind(beyondSight, fightsUs, ordered) ? Cause{Clause::Range}
                            : refusal == Refusal::None                 ? Cause{}
                                                                       : Cause{Clause::Predicate, refusal};
        return DropsHeld(cause, false);
    };
    Check(drops(true, false, false, Refusal::None), "held: beyond sight and out of combat drops");
    Check(drops(true, false, false, Refusal::LineOfSight), "held: beyond sight, out of combat, no line of sight drops");
    Check(!drops(true, true, false, Refusal::None), "held: beyond sight and in combat stays");
    Check(!drops(true, true, false, Refusal::LineOfSight), "held: beyond sight, in combat, no line of sight stays");
    Check(!drops(false, false, false, Refusal::LineOfSight), "held: behind a corner stays");
    Check(!drops(true, false, true, Refusal::None), "held: beyond sight, ordered by the master stays");

    // I-C10 one way: the value drops only for a cause, and the door refuses every cause
    Clause const clauses[] = {Clause::None,      Clause::Unavailable, Clause::NoFight,
                              Clause::LeftAlone, Clause::Range,       Clause::Predicate};
    for (Clause const clause : clauses)
        for (int r = 0; r < count; ++r)
            for (bool const enemy : {false, true})
            {
                Cause const cause{clause, static_cast<Refusal>(r)};
                Check(!DropsHeld(cause, enemy) || static_cast<bool>(cause), "held: a drop has a cause (I-C10)");
            }
}
}  // namespace

int main()
{
    Words();
    Scanner();
    Grep();
    Held();
    std::printf("attack-door selftest: %d passed, %d failed\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
