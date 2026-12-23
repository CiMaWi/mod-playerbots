/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_TACTICS_H
#define _PLAYERBOT_TACTICS_H

#include <optional>
#include <string>

#include "Define.h"
#include "TacticIds.h"
#include "TacticScope.h"

class ChatHandler;

char const* TacticName(TacticId id);
char const* TacticContextName(TacticContext context);
// Harness name or config name, any case
std::optional<TacticId> FindTactic(std::string const& name);
// "+x,-y" applied left to right to the base mask ("+all"/"-all" too); an empty edit is the empty mask
bool ApplyTacticMaskEdit(uint32 baseMask, std::string const& edit, uint32& mask, std::string& error);
// The row `tactics`'s set (CF.335): names joined by '+' ("trinket+los"), at least one
bool ParseTacticSet(std::string const& text, uint32& mask, std::string& error);
// The tactics of a mask as "cc,trinket", "none" when empty
std::string FormatTacticMask(uint32 mask);
std::string TacticNameList();

// Activations per tactic and context for `.playerbots tactics stats`: atomic counters, any map thread
void NoteTacticActivation(TacticId id, TacticContext context);

class TacticCommands
{
public:
    static bool HandleShowCommand(ChatHandler* handler, char const* args);
    static bool HandleStatsCommand(ChatHandler* handler, char const* args);
    static bool HandleSelftestCommand(ChatHandler* handler, char const* args);
    // .playerbots tactics cover scan: scans the arena the GM or the harness bot stands in for its pillars (G2d)
    static bool HandleCoverCommand(ChatHandler* handler, char const* args);
    // .playerbots tactics jump scan [bot] and .playerbots tactics jump test <map> <id|all> [n] [bot] (G2g)
    static bool HandleJumpScanCommand(ChatHandler* handler, char const* args);
    static bool HandleJumpTestCommand(ChatHandler* handler, char const* args);
};

#endif
