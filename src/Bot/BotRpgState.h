/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_BOTRPGSTATE_H
#define PLAYERBOTS_BOTRPGSTATE_H

#include "BankMailState.h"
#include "CombatTallyState.h"
#include "EngineRules.h"
#include "FishGearState.h"
#include "NewRpgInfo.h"
#include "ObjectiveMemory.h"
#include "PlannerBotState.h"
#include "PursuitTypes.h"
#include "RpgMemos.h"

// The feature state of one bot. PlayerbotAI owns it and hands out references to its parts (ai->rpgInfo, ai->bankMail
// ...), so PlayerbotAI.h, which nearly every file of the module includes, needs none of these headers. Included by
// the few files that own or read the state itself (PlayerbotAI.cpp, CombatTarget.cpp, PlayerbotAICastCheck.cpp,
// CastSource.h); a file that uses a part includes that part's own header.
// PlayerbotAI.h says what each is for.
struct BotRpgState
{
    NewRpgInfo rpgInfo;
    Planner::BotState planner;
    BankMail::BotBankMail bankMail;
    FishGear::Held fishGear;
    CombatTally::Fight fightTally;
    CombatTally::CastRefusal castRefusal = CombatTally::CastRefusal::None;
    // The source of the event whose action an engine tests or runs now, or the table row asked now (both a row's
    // SpecRowTrigger::getName), for the cast gate's row; null outside (set by CastSourceScope alone)
    std::string const* castSource = nullptr;
    CombatTally::PowerGate powerGate;
    RpgMemos rpgMemos;
    Objectives::Memory objectiveMemory;
    Pursuit::Clocks pursuitClocks;
    EngineRules::Memory engineMemory;
    EngineRules::DropMarks engineDropMarks;
};

#endif
