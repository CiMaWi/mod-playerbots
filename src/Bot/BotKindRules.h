/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_BOTKINDRULES_H
#define _PLAYERBOT_BOTKINDRULES_H

// What kind of bot this is (R2), as pure rules: the server (BotKind.cpp) and tests/bot-kind-selftest.cpp run the
// same code. Two inputs: the instance's role and whether the bot is a random bot. Who leads it is no input: a random
// bot takes no master (groups-2 GR.6), so a persistent bot keeps what it owns (PlayerbotAI::KeepsPossessions).
namespace BotKindRules
{
// A, the instance's role: a living world is neither the arena role nor an ArenaOnly lab
inline bool LivingWorld(bool arenaRole, bool arenaOnly) { return !arenaRole && !arenaOnly; }

// Whether the instance's population follows the targets (roster rotation and retirement): the role value
// Playerbots.Population.FollowTargets, and only in a living world (forced off on the arena role and on an ArenaOnly
// lab, whatever the key says)
inline bool FollowsTargets(bool livingWorld, bool followTargetsKey) { return livingWorld && followTargetsKey; }

// A and B: a random bot of a living world, whoever leads it
inline bool IsPersistentBot(bool livingWorld, bool randomBot) { return livingWorld && randomBot; }

// A bot no game client ever plays (questing WQ40, WQ.46 item 1): a character of a random-bot account in a living world
// whose session has no client. Read when the character loads, before it has an AI; no master and no test's hold
// changes it, so a bot that once held more quests than a client's log gets the same answer at every later login
inline bool NoClientPlays(bool livingWorld, bool randomBotAccount, bool headlessSession)
{
    return livingWorld && randomBotAccount && headlessSession;
}

// Whether a person plays the character: a session with a client (a selfbot's AI is its own player's, not a bot's), or
// the headless test player, which stands in for a client. A bot's session is headless from its construction, so the
// answer also holds while a bot logs in, before its AI is attached
inline bool IsPerson(bool headlessSession, bool testPlayer, bool botAI)
{
    return !botAI && (!headlessSession || testPlayer);
}

// What the ladder role (Playerbots.Ladder.Role) decides about bot arena teams and PvP gear
struct ArenaRoleValues
{
    bool Formation;   // Playerbots.ArenaTeam.Formation.Enable: on unless role 2 (a test sets 0 for fixed teams)
    bool Recruit;     // Playerbots.ArenaRecruit.Enable: the same
    bool Matchmaker;  // the ladder's matchmaker: on exactly at role 1 (it answers real players' 2v2 queues)
    bool Buy;         // Playerbots.PvpGear.Buy.Enable: on at role 2; elsewhere a test toggle
};

inline ArenaRoleValues ArenaRole(bool mainRole, bool arenaRole, bool formationKey, bool recruitKey, bool buyKey)
{
    return {formationKey && !arenaRole, recruitKey && !arenaRole, mainRole, buyKey || arenaRole};
}
}  // namespace BotKindRules

#endif
