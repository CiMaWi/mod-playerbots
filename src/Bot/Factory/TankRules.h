/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Who is a tank by his build (dungeons-4 WJ23a): the one answer of PlayerbotAI::IsTank(player, true). A bot's build is
// what AiFactory gives it strategies by, so the form or presence it stands in says nothing; a player has no strategies,
// so his bear form or Frost Presence counts too. Game-free; tests/tank-rules-selftest.cpp.

#ifndef PLAYERBOT_TANKRULES_H
#define PLAYERBOT_TANKRULES_H

namespace TankRules
{
// The class ids and talent tabs the rule reads, checked against the game's enums where it is called
constexpr int Warrior = 1;
constexpr int Paladin = 2;
constexpr int DeathKnight = 6;
constexpr int Druid = 11;
constexpr int WarriorProtection = 2;
constexpr int PaladinProtection = 1;
constexpr int DeathKnightBlood = 0;
constexpr int DruidFeral = 1;

struct Build
{
    int cls = 0;
    int tab = 0;
    bool bearForm = false;       // stands in Bear or Dire Bear Form
    bool frostPresence = false;  // stands in Frost Presence
    bool playsCat = false;       // druid::PlaysCat
    bool bot = false;            // has a bot's AI
};

inline bool TankByBuild(Build const& build)
{
    switch (build.cls)
    {
        case DeathKnight:
            return build.tab == DeathKnightBlood || (!build.bot && build.frostPresence);
        case Paladin:
            return build.tab == PaladinProtection;
        case Warrior:
            return build.tab == WarriorProtection;
        case Druid:
            return build.tab == DruidFeral && (!build.playsCat || (!build.bot && build.bearForm));
        default:
            return false;
    }
}
}  // namespace TankRules

#endif
