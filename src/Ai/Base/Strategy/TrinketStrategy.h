/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_TRINKETSTRATEGY_H
#define PLAYERBOTS_TRINKETSTRATEGY_H

#include <string>

#include "Action.h"

class Player;
class PlayerbotAI;
struct CcBotState;
struct ItemTemplate;

// The PvP trinket: a Free row of every table (RaceRows.h) decides when, by Survival::BreaksFree

// Uses the worn PvP trinket (an item with spell 42292; a CrowdControlBreak of the skill strategy's table: the notice
// and reaction model applies, DT.11); the harness counts cc.trinket
class PvpTrinketAction : public Action
{
public:
    PvpTrinketAction(PlayerbotAI* botAI) : Action(botAI, "pvp trinket") {}

    bool Execute(Event event) override;
    bool isUseful() override;
};

// The item is a PvP trinket (one of its spells is 42292)
bool CcIsPvpTrinket(ItemTemplate const* proto);

// The worn PvP trinket can be used now
bool CcTrinketReady(Player* bot, CcBotState const& state);

// A break cast of the bot (the trinket's or a racial's spell; PlayerbotAI::CountPvpTestCast while counting): the
// harness's tactics.breakMs
void CcNoteBreakCast(PlayerbotAI* botAI);

#endif
