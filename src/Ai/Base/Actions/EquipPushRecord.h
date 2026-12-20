/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_EQUIPPUSHRECORD_H
#define PLAYERBOTS_EQUIPPUSHRECORD_H

// Planner 4, PW18: "an item that can be worn was pushed into the bags since the last upgrade check". The bot's own
// item push packets (every loot, reward and purchase) note it; the upgrade check that follows reads and clears it.
// The trigger keeps only the last packet of a tick, so a bag pushed before a stack of reagents or a piece of cloth
// in the same tick was lost; the record keeps every push. Pure rule (no game headers): the caller decides whether
// the pushed template is wearable (any inventory type but NON_EQUIP; bags count).
struct EquipPushRecord
{
    bool pending = false;

    // One push; a push that is not wearable leaves what earlier ones noted alone
    void Note(bool wearable)
    {
        if (wearable)
            pending = true;
    }

    // The check's read: whether a wearable push was noted since the last read; the record is clear afterwards
    bool Take()
    {
        bool const was = pending;
        pending = false;
        return was;
    }
};

#endif
