/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PARTYMEMBERTOHEAL_H
#define PLAYERBOTS_PARTYMEMBERTOHEAL_H

#include <string_view>

#include "HealRules.h"
#include "LiveRules.h"
#include "NamedObjectContext.h"
#include "PartyMemberValue.h"

class Pet;
class PlayerbotAI;
class Spell;
class SpellInfo;
class Unit;

// The patient (combat-foundation CF18a, CF.266 to CF.270): the least member under HealRules' order, of predicted
// health (the heals under way the bot sees), time to live and distance, within the bounds of Check
class PartyMemberToHeal : public PartyMemberValue
{
public:
    PartyMemberToHeal(PlayerbotAI* botAI, std::string const name = "party member to heal")
        : PartyMemberValue(botAI, name)
    {
    }

    // The last pick's facts (CF.270): read after the value's Get
    HealRules::Patient const& Facts() const { return _facts; }
    // The last pick's draw (CF.324): the unseen member the heal reach walks to see; empty when none, and out of a fight
    ObjectGuid Draw() const { return _draw; }
    // CF.326: the bot's heal reach reads the draw; a pick never marked names none
    void MarkReach() { _reach = true; }

    // The healer's patient is critical (KC.264, KC.266); false for a bot that is no healer. Each call walks the group:
    // ask it last
    static bool PatientCritical(PlayerbotAI* botAI);

    // CF.269: the bot's own single-target heal in preparation at the target is not needed (HealRules::StopHeal)
    static bool HealNotNeeded(PlayerbotAI* botAI, Spell const* cast, Unit* target);

    // A heal: a spell with an effect SPELL_EFFECT_HEAL, HEAL_MAX_HEALTH or HEAL_MECHANICAL (the CF.269 stop's test and
    // the engine switch's, CF.286)
    static bool Heals(SpellInfo const* info);

    // The class's probe heal (CF.268), its first one: a member the core calls immune to it is skipped, and what holds
    // it back holds all direct heals of the class. Null for a class without one
    static SpellInfo const* ProbeHeal(uint8 playerClass);

    // The direct heals the bot sees under way at the unit (CF.266's, with its notice draw), without `except`'s own
    // (VR2)
    static LiveRules::Landings LandingAt(PlayerbotAI* botAI, Unit* target, ObjectGuid except = ObjectGuid::Empty);

    // CF.294: the one unit a heal in preparation is cast at, when every effect reaches only it (Healing Wave's ranks
    // below 11 aim at the chain-heal kind with no chain); else nullptr. The CF.269 stop and the CF.295 watch read it
    static Unit* WatchedPatient(Spell const* cast);

protected:
    Unit* Calculate() override;
    bool Check(Unit* player) override;

private:
    // Check's bounds but sight: the same map, not charmed, within the heal distance
    bool InBounds(Unit* unit) const;
    // CF.325: a new draw; the former one's end row (every bot) when it changes
    void NoteDraw(ObjectGuid draw, std::string_view formerEnd, uint32 nowMs);

    HealRules::Patient _facts;
    ObjectGuid _draw;
    bool _reach = false;
    uint32 _drawStartMs = 0;
    uint32 _drawLastMs = 0;  // the last pick (KC32: where a draw ends that the fight's end cut)
    // casttrace only (CF.322): the next time a pick may write its skipped members' rows, at most one pick a second
    uint32 _skipTraceMs = 0;
};

// CF.324: the heal reach's anchor, the pick's draw when it names one, else its patient
class PartyMemberToHealReach : public UnitCalculatedValue
{
public:
    PartyMemberToHealReach(PlayerbotAI* botAI) : UnitCalculatedValue(botAI, "party member to heal reach") {}

protected:
    Unit* Calculate() override;

private:
    PartyMemberToHeal* _heal = nullptr;
};

// Qualified by the tool (VR6): fights with players ask whom it helps
class PartyMemberToProtect : public PartyMemberValue, public Qualified
{
public:
    PartyMemberToProtect(PlayerbotAI* botAI, std::string const name = "party member to protect")
        : PartyMemberValue(botAI, name)
    {
    }

protected:
    Unit* Calculate() override;

private:
    Value<uint32>* spellId = nullptr;
};

class HealerLowMana : public PartyMemberValue
{
public:
    HealerLowMana(PlayerbotAI* botAI) : PartyMemberValue(botAI, "healer low mana") {}

protected:
    Unit* Calculate() override;
};

#endif
