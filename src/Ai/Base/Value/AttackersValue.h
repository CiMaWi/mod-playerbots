/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ATTACKERSVALUE_H
#define PLAYERBOTS_ATTACKERSVALUE_H

#include "PlayerbotAIConfig.h"
#include "Value.h"

class Group;
class Player;
class PlayerbotAI;
class Unit;

class AttackersValue : public ObjectGuidListCalculatedValue
{
public:
    AttackersValue(PlayerbotAI* botAI) : ObjectGuidListCalculatedValue(botAI, "attackers", 1 * IN_MILLISECONDS) {}

    GuidVector Calculate();
    // The bit of CF.88: the last scan held a unit free of every control the predicate reads (EngineRules::
    // FreeOfControl). Asks the value as every reader does (the scan at most once a second) and reads the bit
    static bool FreeEnemy(PlayerbotAI* botAI);
    // CF.169 (1): the last scan held a free enemy and one under a control damage breaks (the cast gate's two bits);
    // asks the value as FreeEnemy does
    static bool HeldAndFree(PlayerbotAI* botAI);
    // The free bit as the last scan stored it, without a scan (the damage hook's reading, CF.173 (2)): the ms since the
    // scan that turned it on, -1 while it is off
    static int64 StoredFreeAge(PlayerbotAI* botAI, uint32 nowMs);
    // The cast gate's two bits as the last scan stored them, without a scan (the record's `area` row, CF.239)
    static void StoredBits(PlayerbotAI* botAI, bool& heldBit, bool& freeBit);
    // The bot starts a control damage breaks (castMs its cast time): the held bit at once and in every scan until the
    // control has landed (EngineRules::HeldNoteLive), when the scan reads the unit itself
    static void NoteHeld(PlayerbotAI* botAI, uint32 castMs);
    static bool IsPossibleTarget(Unit* attacker, Player* bot, float range = sPlayerbotAIConfig.SightDistance);
    static bool IsValidTarget(Unit* attacker, Player* bot);

private:
    void AddAttackersOf(Group* group, std::unordered_set<Unit*>& targets);
    void AddAttackersOf(Player* player, std::unordered_set<Unit*>& targets);
    void RemoveNonThreating(std::unordered_set<Unit*>& targets);
    bool hasRealThreat(Unit* attacker);

    bool freeEnemy = false;
    uint32 freeOnMs = 0;     // the scan that turned freeEnemy on
    bool heldEnemy = false;  // CF.169 (1): a unit of this scan under a control damage breaks
    uint32 heldNoteMs = 0;   // NoteHeld's clock and span: the held bit stays on for the cast's flight
    uint32 heldNoteSpan = 0;
};

class PossibleAddsValue : public BoolCalculatedValue
{
public:
    PossibleAddsValue(PlayerbotAI* botAI, std::string const name = "possible adds") : BoolCalculatedValue(botAI, name)
    {
    }

    bool Calculate() override;
};

class PrioritizedTargetsValue : public ManualSetValue<GuidVector>
{
public:
    PrioritizedTargetsValue(PlayerbotAI* botAI, std::string const name = "prioritized targets")
        : ManualSetValue(botAI, GuidVector(), name)
    {
    }
};

// The unit of the master's explicit attack order (CF.88), exempt from the control clause and the drop's mark until
// the bot attacks another unit by its own pick or the engine rule drops it (EngineRules::OrderAfterAttack, ...Drop)
class OrderedTargetValue : public ManualSetValue<ObjectGuid>
{
public:
    OrderedTargetValue(PlayerbotAI* botAI, std::string const name = "ordered target")
        : ManualSetValue(botAI, ObjectGuid::Empty, name)
    {
    }
};

#endif
