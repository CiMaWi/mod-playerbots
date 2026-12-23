/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTITEMRULES_H
#define _PLAYERBOT_QUESTITEMRULES_H

// Whether a bot owns an item as a quest item (questing QU14, QU.3). Game-free, for tests/item-worth-selftest.cpp;
// QuestItemUse.h reads the ties from the game
namespace WorldTravel
{
struct QuestItemTie
{
    bool wantedByLog = false;    // a quest of the log, open or ready, wants it: an objective, its source item, an item
                                 // it drops, or a tool whose spell makes an objective's item
    bool startsQuest = false;    // it starts a quest
    bool starterDone = false;    // that quest is rewarded and never comes again
    bool starterBarred = false;  // the bot's class or race can never take that quest
};

// The item starts a quest the bot could still take some day. Where the bot stands, its level, its reputation, an
// earlier step, the grey line and its own give-ups never make a starter unowned: destroying one cannot be undone
inline bool StarterOwned(QuestItemTie const& tie) { return tie.startsQuest && !tie.starterDone && !tie.starterBarred; }

// Owned: the bot keeps the item as a quest item, never sells or destroys it; an unowned one is an ordinary item
inline bool OwnedQuestItem(QuestItemTie const& tie) { return tie.wantedByLog || StarterOwned(tie); }
}  // namespace WorldTravel

#endif
