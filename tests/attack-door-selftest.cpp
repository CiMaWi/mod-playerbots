/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the attack door's one answer (combat-foundation CF11c, CF.89):
//  1. CombatTarget::Cause::Word: the drop row's reason per clause (unavailable, nofight, left_alone, the predicate's
//     own word, none without a cause) and the cause's truth.
//  2. I-C10 (the grep): the bodies of AttackAction::Attack and InvalidTargetValue::Calculate call
//     CombatTarget::InvalidCause, and neither calls CombatTarget::Refusal or IsUnavailableCombatTarget beside it
//     (comments and string literals blanked first; the scanner has its own cases).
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
}
}  // namespace

int main()
{
    Words();
    Scanner();
    Grep();
    std::printf("attack-door selftest: %d passed, %d failed\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
