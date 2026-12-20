/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_NAMEIDS_H
#define PLAYERBOTS_NAMEIDS_H

#include <cstdint>
#include <string>

// Logic cost LG12a: one process-wide id per action, trigger, strategy or value name. An id is small, starts at 1 (0
// means "not looked up yet" to its holders), is never reused and never changes while the process runs. A name seen
// for the first time takes the next id under one mutex; a thread's later lookups of that name read its thread-local
// copy without a lock. Ids are internal: never saved, never compared across processes (LG.10).
namespace NameIds
{
std::uint32_t Of(std::string const& name);
}

#endif
