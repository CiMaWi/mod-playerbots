/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_CREATUREHEALERS_H
#define _PLAYERBOT_CREATUREHEALERS_H

#include <cstdint>

// Which creature kinds heal others, and how much health a second, from their spells and SmartAI casts. C++ script
// casts, per-spawn scripts and creature auras are not read. Written once by LoadCreatureHealers before any map runs,
// read only afterwards
void LoadCreatureHealers();

// Health a second this creature kind gives others, 0 for no healer; CreatureHealRules::HEAL_UNREAD for one whose
// amount cannot be read
float CreatureHealPerSecond(std::uint32_t entry);

#endif
