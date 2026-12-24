/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the bot-kind facts (src/Bot/BotKindRules.h): the truth table of IsPersistentBot over the
// instance's role and whether the bot is a random bot (a persistent bot keeps its possessions: no master leads a random
// bot since groups-2 GR12b); and
// FollowsTargets for every kind of instance we run; ArenaRole over the three ladder roles and every key setting, and
// for the instances we run (config.md section 4: the values each had before CS25e); IsPerson for every kind of session.
#include <iostream>
#include <string>

#include "BotKindRules.h"

namespace
{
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

struct Role
{
    char const* name;
    bool arenaRole;
    bool arenaOnly;
    bool living;  // the expected LivingWorld
};

// Every role the facts see: a living world, the arena role and an ArenaOnly lab
Role const ROLES[] = {
    {"living world", false, false, true},
    {"arena role", true, false, false},
    {"ArenaOnly lab", false, true, false},
    {"arena role and ArenaOnly", true, true, false},
};

// The instances and what their role values give. followKey is Playerbots.Population.FollowTargets as the instance's
// files leave it (conf.dist: 1)
struct Instance
{
    char const* name;
    bool arenaRole;
    bool arenaOnly;
    bool followKey;
    bool living;   // the expected LivingWorld
    bool follows;  // the expected FollowsTargets
};

Instance const INSTANCES[] = {
    {"main (no line: the dist default 1)", false, false, true, true, true},
    {"lab5 (lab5.conf sets 1 over world.conf's 0)", false, false, true, true, true},
    {"a world lab (world.conf sets 0)", false, false, false, true, false},
    {"the arena server (the arena role, no line: forced off)", true, false, true, false, false},
    {"an arena lab (ArenaOnly, lab.conf sets 0)", false, true, false, false, false},
    {"an arena lab running a world scenario (ArenaOnly 0, lab.conf's 0)", false, false, false, true, false},
    {"an arena lab running a world scenario that sets 1 (h23-func)", false, false, true, true, true},
    {"an ArenaOnly lab with the key 1 (forced off)", false, true, true, false, false},
    {"the arena role and ArenaOnly with the key 1 (forced off)", true, true, true, false, false},
    {"the arena role with the key 0", true, false, false, false, false},
};

// Playerbots.Ladder.Role: 0 = world and labs, 1 = main, 2 = the arena server
struct ArenaInstance
{
    char const* name;
    int role;
    bool formationKey, recruitKey, buyKey;  // as the hub's overlays set them
    bool formation, recruit, matchmaker, buy;
};

ArenaInstance const ARENA_INSTANCES[] = {
    {"main", 1, true, true, false, true, true, true, false},
    {"lab5", 0, true, true, false, true, true, false, false},
    {"lab", 0, true, true, false, true, true, false, false},
    {"arena1", 2, false, false, true, false, false, false, true},
    {"arena1, keys inherited from main", 2, true, true, false, false, false, false, true},
};

void CheckArenaRole()
{
    for (int const role : {0, 1, 2})
        for (bool const formationKey : {false, true})
            for (bool const recruitKey : {false, true})
                for (bool const buyKey : {false, true})
                {
                    BotKindRules::ArenaRoleValues const v =
                        BotKindRules::ArenaRole(role == 1, role == 2, formationKey, recruitKey, buyKey);
                    std::string const cell = "role " + std::to_string(role) + ", keys F" +
                                             std::to_string(formationKey) + " R" + std::to_string(recruitKey) + " B" +
                                             std::to_string(buyKey);
                    Check(v.Formation == (role == 2 ? false : formationKey), cell + ": Formation");
                    Check(v.Recruit == (role == 2 ? false : recruitKey), cell + ": Recruit");
                    Check(v.Matchmaker == (role == 1), cell + ": Matchmaker");
                    Check(v.Buy == (role == 2 ? true : buyKey), cell + ": Buy");
                }

    for (ArenaInstance const& instance : ARENA_INSTANCES)
    {
        BotKindRules::ArenaRoleValues const v = BotKindRules::ArenaRole(
            instance.role == 1, instance.role == 2, instance.formationKey, instance.recruitKey, instance.buyKey);
        std::string const name = instance.name;
        Check(v.Formation == instance.formation, name + ": Formation");
        Check(v.Recruit == instance.recruit, name + ": Recruit");
        Check(v.Matchmaker == instance.matchmaker, name + ": Matchmaker");
        Check(v.Buy == instance.buy, name + ": Buy");
    }
}
// Every kind of session against the one answer to "is this a person" (IsPersonPlayer, which the chat bridge asks too)
void CheckPerson()
{
    struct Session
    {
        char const* name;
        bool headless;
        bool testPlayer;
        bool botAI;
        bool person;
    };
    // An AI that is its own player's (a selfbot) is no bot's AI, so botAI is false there
    Session const sessions[] = {
        {"a client's player", false, false, false, true},
        {"a selfbot, a client's player with its own AI", false, false, false, true},
        {"the headless test player", true, true, false, true},
        {"a bot in the world", true, false, true, false},
        {"a bot that is logging in, without its AI yet", true, false, false, false},
        {"a bot's AI on a session with a client", false, false, true, false},
        {"a bot's AI on the test player", true, true, true, false},
    };
    for (Session const& session : sessions)
        Check(BotKindRules::IsPerson(session.headless, session.testPlayer, session.botAI) == session.person,
              std::string(session.name) + (session.person ? " is a person" : " is no person"));
}
}  // namespace

int main()
{
    for (Role const& role : ROLES)
    {
        bool const living = BotKindRules::LivingWorld(role.arenaRole, role.arenaOnly);
        Check(living == role.living, std::string(role.name) + ": LivingWorld");

        for (bool const randomBot : {true, false})
        {
            bool const persistent = BotKindRules::IsPersistentBot(living, randomBot);
            std::string const cell = std::string(role.name) + (randomBot ? ", random bot" : ", not a random bot");
            // A and B: no master term
            Check(persistent == (role.living && randomBot), cell + ": IsPersistentBot");
        }
    }

    for (Instance const& instance : INSTANCES)
    {
        bool const living = BotKindRules::LivingWorld(instance.arenaRole, instance.arenaOnly);
        Check(living == instance.living, std::string(instance.name) + ": LivingWorld");
        Check(BotKindRules::FollowsTargets(living, instance.followKey) == instance.follows,
              std::string(instance.name) + ": FollowsTargets");
    }

    // The quest log without a limit (questing WQ40): only a random-bot account's character without a client in a
    // living world
    Check(BotKindRules::NoClientPlays(true, true, true), "a random bot of a living world has no quest log limit");
    Check(!BotKindRules::NoClientPlays(true, true, false), "a client on a random-bot account keeps 25 slots");
    Check(!BotKindRules::NoClientPlays(true, false, true), "an alt or addclass bot keeps 25 slots");
    Check(!BotKindRules::NoClientPlays(false, true, true), "an arena instance's bot keeps 25 slots");
    Check(!BotKindRules::NoClientPlays(true, false, false), "a player's character keeps 25 slots");

    CheckArenaRole();
    CheckPerson();

    std::cout << "bot-kind selftest: " << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}
