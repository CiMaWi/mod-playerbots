/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_WARD_H
#define PLAYERBOTS_WARD_H

#include "GenericSpellActions.h"
#include "GenericTriggers.h"
#include "Value.h"

// PvP survival (VR15): the member who gets the bot's lasting protections (WardRules.h). Against players the one they go
// for, elsewhere the main tank. The qualifier "mate" leaves out the shamans, the bot
// itself among them
class WardValue : public UnitCalculatedValue, public Qualified
{
public:
    WardValue(PlayerbotAI* botAI) : UnitCalculatedValue(botAI, "ward", IN_MILLISECONDS) {}

    Unit* Calculate() override;

private:
    ObjectGuid ward;
    uint32 aimedAtMs{0};  // when an enemy last aimed at it
};

// Who may be the ward of a protection. Mate, for Earth Shield: a shaman's own shield and it take each other away
enum class WardOf : uint8
{
    Side = 0,
    Mate
};

constexpr char const* WardQualifier(WardOf of) { return of == WardOf::Mate ? "mate" : ""; }

// A lasting protection on the ward. It keeps the name of the main tank's action, whose rows it plays
class BuffOnWardAction : public BuffOnMainTankAction
{
public:
    BuffOnWardAction(PlayerbotAI* botAI, std::string const& spell, bool own, WardOf of = WardOf::Side)
        : BuffOnMainTankAction(botAI, spell, own), of(of)
    {
    }

    Value<Unit*>* GetTargetValue() override { return context->GetValue<Unit*>("ward", WardQualifier(of)); }

private:
    WardOf const of;
};

// The ward stands without the protection in an arena or before the gates of a battleground open: the non-combat engine
// casts it before the fight (the preparation takes no mana)
class WardBareTrigger : public BuffTrigger
{
public:
    WardBareTrigger(PlayerbotAI* botAI, std::string const& spell, bool own, WardOf of = WardOf::Side)
        : BuffTrigger(botAI, spell, IN_MILLISECONDS, own), of(of)
    {
    }

    Value<Unit*>* GetTargetValue() override { return context->GetValue<Unit*>("ward", WardQualifier(of)); }
    bool IsActive() override;

private:
    WardOf const of;
};

// PvP survival (VR16): the last seconds before the gates of an arena open: a short protection put up now covers the
// first exchange, and its cooldown runs while the sides walk (in a battleground the walk outlasts it). A buff needs
// more than 30 s left when the gates open: the arena removes the others. A rogue goes into stealth now.
class GatesOpenSoonTrigger : public Trigger
{
public:
    static constexpr int32 LAST_MS = 12 * IN_MILLISECONDS;

    GatesOpenSoonTrigger(PlayerbotAI* botAI) : Trigger(botAI, "gates open soon") {}

    bool IsActive() override;
};

#endif
