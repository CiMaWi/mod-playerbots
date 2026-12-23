/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_FIGHTLISTVALUE_H
#define PLAYERBOTS_FIGHTLISTVALUE_H

#include <string_view>

#include "FightListRules.h"
#include "Value.h"

class ChatHandler;
class PlayerbotAI;

// "fight list": everyone in the bot's fight, players, pets and creatures, nearest first, each with why it is in
// (FightListRules.h). In the open world from the PvP references of the bot and of the members in reach, the bot's
// target, its duel opponent, "attackers" and the picture's enemy players; elsewhere "attackers". Empty while the bot
// is not active
class FightListValue : public CalculatedValue<FightListRules::List>
{
public:
    static constexpr uint32 CheckIntervalMs = 500;

    FightListValue(PlayerbotAI* botAI) : CalculatedValue(botAI, "fight list", CheckIntervalMs) {}

    // "attackers", then the players and their pets that fight the bot or its group in the open world, nearest first:
    // "attackers" names those only in battlegrounds, arenas and duels. For the rules that pick another enemy than the
    // target (control, relief, interrupts). `joined` holds the answer where it is not "attackers" itself
    static GuidVector const& Fighters(PlayerbotAI* botAI, GuidVector& joined);
    // The enemy players and pets on the bot that have it not as their victim: a caster who never swings is no attacker
    // to the core
    static uint32 OnBotWithoutSwing(PlayerbotAI* botAI);

    // `playerbots fight list <bot> [expect=none|<name>:<why>,..]`: the entries now; with expect= a test's verdict line
    // (FIXTURE check): exactly these units, each with at least the named reasons (`_` for a space in a name)
    static bool HandleCommand(ChatHandler* handler, PlayerbotAI* botAI, std::string_view rest);

protected:
    FightListRules::List Calculate() override;
};

#endif
