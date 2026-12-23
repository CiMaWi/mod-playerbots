/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_USEITEMFIXTURES_H
#define _PLAYERBOT_USEITEMFIXTURES_H

#include <cstdint>

#include "ItemUseFacts.h"
#include "ItemUseKinds.h"
#include "ItemUseTypes.h"

// Entries of the item-use dump (tests/fixtures/item-use-dump.txt) as item use's rules read them, for the selftests
namespace UseItemFixtures
{
using ItemUse::Classified;
using ItemUse::Classify;
using ItemUse::Record;
using ItemUse::UsableEntry;

inline UsableEntry EntryOf(Record const& record, std::uint32_t id, std::uint32_t count)
{
    Classified const classified = Classify(record);
    UsableEntry entry;
    entry.record = id;
    entry.item.entry = record.itemEntry;
    entry.kind = classified.kind;
    entry.sub = classified.sub;
    entry.rank = classified.rank;
    entry.count = count;
    entry.consumed = record.consumed;
    entry.potion = record.potion;
    entry.replaceCopper = record.replaceCopper;
    entry.ready = true;
    entry.shape = record.shape;
    entry.radiusYards = record.radiusYards;
    entry.rangeYards = record.rangeYards;
    entry.minRangeYards = record.minRangeYards;
    entry.rangeFriendYards = record.rangeFriendYards;
    return entry;
}
}  // namespace UseItemFixtures

#endif
