// Standalone check of a situation's game-free rules (src/Bot/Debug/PvpTestSituation.h, PvP test bench VT14): start
// states, who opens and what ends the fight. Run from the repository root.
#include <iostream>
#include <string>
#include <vector>

#include "PvpTestSituation.h"

namespace
{
using namespace PvpTestSituation;

int passed = 0;
int failed = 0;

void Check(bool condition, std::string const& name)
{
    if (condition)
    {
        ++passed;
        return;
    }

    ++failed;
    std::cout << "FAIL: " << name << "\n";
}

bool Refused(std::string const& text)
{
    StartState state;
    state.Health = 77;
    std::string error;
    return !ParseStartState(text, state, error) && !error.empty() && state.Health == 77u;
}

void States()
{
    StartState state;
    std::string error;
    Check(ParseStartState("hp:40+mana:0+cd:Ice Block+cd:1953+cd:trinket+mob:29562/50", state, error), "a full state");
    Check(state.Health == 40u && state.Mana == 0u && state.Creature == 29562 && state.CreatureHealth == 50, "shares");
    Check(state.Cooldowns == std::vector<std::string>{"ice block", "1953", "trinket"}, "its cooldowns, lower case");
    Check(ParseStartState("mob:299", state, error) && state.CreatureHealth == 100 && !state.Health, "a full creature");
    Check(Refused("") && Refused("hp:0") && Refused("hp:101") && Refused("hp:-5") && Refused("hp:4x") && Refused("hp"),
          "bad health is refused and changes nothing");
    Check(Refused("mana:101") && Refused("cd:") && Refused("mob:x/5") && Refused("mob:299/0") && Refused("mob:0") &&
              Refused("mob:1/5+mob:2/5") && Refused("rage:5") && Refused("hp:99999999999"),
          "other bad parts are refused");

    StartState side;
    StartState own;
    ParseStartState("hp:60+mana:50+cd:1953+mob:299/70", side, error);
    ParseStartState("hp:30+cd:2139", own, error);
    StartState const merged = Merge(side, own);
    Check(merged.Health == 30u && merged.Mana == 50u && merged.Cooldowns == std::vector<std::string>{"2139"} &&
              merged.Creature == 299 && merged.CreatureHealth == 70,
          "the bot's own state goes before its side's");
    Check(Merge(StartState(), StartState()).Empty(), "nothing said: full state");

    StateKey key;
    Check(ParseStateKey("stateA", 5, key) && key.Side == 0 && key.Member == 0, "stateA: the whole side");
    Check(ParseStateKey("stateb3", 5, key) && key.Side == 1 && key.Member == 3, "stateB3: its third bot");
    Check(!ParseStateKey("stateB6", 5, key) && !ParseStateKey("stateB0", 5, key) && !ParseStateKey("stateC", 5, key) &&
              !ParseStateKey("state", 5, key) && !ParseStateKey("level", 5, key),
          "other keys are none");
    Check(IsName("two-on-one.v2") && !IsName("") && !IsName("a b") && !IsName("a\"b") &&
              !IsName(std::string(MaxNameLength + 1, 'a')),
          "names of a situation");
}

void Openers()
{
    Opener opener = Opener::Both;
    Check(Opens(opener, 0) && Opens(opener, 1), "both open by default");
    Check(ParseOpener("A", opener) && Opens(opener, 0) && !Opens(opener, 1), "open=a");
    Check(ParseOpener("b", opener) && !Opens(opener, 0) && Opens(opener, 1) && OpenerText(opener) == std::string("B"),
          "open=b");
    Check(!ParseOpener("c", opener) && opener == Opener::SideB, "a bad opener is refused");
}

void Ends()
{
    EndRule rule;
    Check(ParseEndRule("dead", rule) && EndRuleText(rule) == "dead" && !TimeOver(rule, 4000000), "one side dead only");
    Check(ParseEndRule("gone:10:B+time:60", rule) && rule.GoneMs == 10000 && rule.GoneSide == 1 &&
              rule.TimeMs == 60000 && EndRuleText(rule) == "dead+gone:10:b+time:60",
          "two rules");
    Check(!TimeOver(rule, 59999) && TimeOver(rule, 60000), "the time is over");
    EndRule kept = rule;
    Check(!ParseEndRule("", kept) && !ParseEndRule("gone", kept) && !ParseEndRule("gone:0", kept) &&
              !ParseEndRule("time:5:a", kept) && !ParseEndRule("gone:5:c", kept) && !ParseEndRule("time:3601", kept) &&
              !ParseEndRule("dead:5", kept) && kept.GoneMs == 10000,
          "bad rules are refused");

    // One on side A against two on side B; only B's bots may be gone
    std::vector<Sight> sights = {{0, true, true}, {1, true, true}, {1, true, true}};
    SightWatch watch;
    Check(watch.Look(rule, sights, 500) == SightWatch::Nobody, "all in sight");
    sights[0].Seen = false;
    sights[2].Seen = false;
    Check(watch.Look(rule, sights, 10499) == SightWatch::Nobody, "9.999 s out of sight is not gone");
    Check(watch.Look(rule, sights, 10500) == 2, "10 s out of sight is, for the side asked for");

    sights[2].Seen = true;
    watch.Look(rule, sights, 11000);
    sights[2].Seen = false;
    Check(watch.Look(rule, sights, 20999) == SightWatch::Nobody && watch.Look(rule, sights, 21000) == 2,
          "seen once, the time starts again");
    sights[2].Alive = false;
    Check(watch.Look(rule, sights, 60000) == SightWatch::Nobody, "a dead bot is not gone");

    ParseEndRule("gone:10", rule);
    Check(watch.Look(rule, sights, 60000) == 0, "without a side either one counts");
    SightWatch late;
    Check(late.Look(rule, sights, 60000) == SightWatch::Nobody, "the first look counts everybody as seen");
    Check(late.Look(EndRule(), sights, 90000) == SightWatch::Nobody, "no rule, nobody is gone");
}
}  // namespace

int main()
{
    States();
    Openers();
    Ends();
    std::cout << "pvp-situation: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
