/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ENCOUNTERBOOKCONFIG_H
#define _PLAYERBOT_ENCOUNTERBOOKCONFIG_H

#include <string>

// Playerbots.EncounterKnowledge (EncounterBook.cpp), read at config load

struct EncounterBookConfig
{
    // cleared or all (EncounterBookRules::KnowledgeOf); another word is cleared
    std::string Knowledge = "cleared";
};

template <typename Struct>
struct ConfigFamily;

// The config table family (EncounterBookConfig.cpp)
extern ConfigFamily<EncounterBookConfig> const EncounterBookFamily;

// The one instance (EncounterBookConfig.cpp), filled by the config walk on the world thread. EncounterBook reads it
// there and publishes the answer
EncounterBookConfig& EncounterBookConfigStorage();

#endif
