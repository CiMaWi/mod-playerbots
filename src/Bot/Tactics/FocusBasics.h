/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */
#ifndef _PLAYERBOT_FOCUSBASICS_H
#define _PLAYERBOT_FOCUSBASICS_H

#include "Define.h"

// The group's target icons that the PvP tactics read (a person sets them), and the clock test they share

constexpr uint8 FOCUS_ICON_MOON = 4;   // RtiTargetValue::GetRtiIndex("moon")
constexpr uint8 FOCUS_ICON_SKULL = 7;  // RtiTargetValue::GetRtiIndex("skull")

// ms timestamps (getMSTime) wrap: compare by difference
inline bool FocusBefore(uint32 nowMs, uint32 untilMs) { return static_cast<int32>(nowMs - untilMs) < 0; }

#endif
