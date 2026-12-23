/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */
#ifndef _PLAYERBOT_OBJECTIVECATALOG_H
#define _PLAYERBOT_OBJECTIVECATALOG_H

#include <cstddef>
#include <string>
#include <vector>

#include "ObjectiveRunRules.h"
#include "ObjectiveTable.h"

// The objectives' table against the loaded world (outdoor-pvp-objectives WOP10; rules in ObjectiveCatalogRules.h). A
// row that does not hold is logged once and offers nothing.
namespace ObjectiveCatalog
{
// World thread, once at startup, before any bot logs in
void Load();
// World thread, every world update: once the travel graph is ready, one route search per call from a zone's nearest
// flight master to each of its points and depots, and a log line per area; afterwards one comparison
void TryResolve();

// Any thread after Load: the row holds on this server
bool Usable(Objectives::Area area);
// Any thread after Load: a point's radius in yards by its game object template; 0 when it is no capture point
float RadiusOf(Objectives::Area area, std::size_t point);
// Any thread after Load: where a Carry area's loads come up (the source object's spawns), at most
// Objectives::MAX_SOURCES; empty for the other areas
std::vector<Objectives::Source> const& SourcesOf(Objectives::Area area);
// World thread: the area's row in words (usable or its flaw, the ways found)
std::string Text(Objectives::Area area);
}  // namespace ObjectiveCatalog

#endif
