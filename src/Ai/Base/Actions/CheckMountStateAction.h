/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_CHECKMOUNTSTATEACTION_H
#define PLAYERBOTS_CHECKMOUNTSTATEACTION_H

#include <cstdint>
#include <unordered_map>
#include <utility>
#include <vector>

#include "GroundRules.h"
#include "UseItemAction.h"

const uint16 SPELL_TRAVEL_FORM = 783;
const uint16 SPELL_FLIGHT_FORM = 33943;
const uint16 SPELL_SWIFT_FLIGHT_FORM = 40120;

struct MountData
{
    bool swiftMount = false;
    // Outer map: index (0 for ground, 1 for flight), inner map: effect speed -> vector of spell IDs.
    std::map<uint32, std::map<int32, std::vector<uint32>>> allSpells;
    // Default mount speed.
    int32 maxSpeed = 59;
};

struct PreferredMountCache
{
    std::vector<uint32> groundMounts;
    std::vector<uint32> flightMounts;
};

class PlayerbotAI;

// MountRules.h (the mount owner's rule), included by the .cpp files that ask it
namespace MountRules
{
enum class Kind : std::uint8_t;
enum class How : std::uint8_t;
struct Verdict;
}  // namespace MountRules

class CheckMountStateAction : public UseItemAction
{
public:
    CheckMountStateAction(PlayerbotAI* botAI)
        : UseItemAction(botAI, "check mount state", true, "", ItemUse::Caller::Errand)
    {
    }

    bool Execute(Event event) override;
    bool isUseful() override;
    // Logic cost LI27k: the place or the moment allows no mount: a bot on foot that could ride asks again on its way
    void AskOnWay() const;
    bool isPossible() override { return true; }
    bool Mount();

    static void CompleteDismount(Player* bot);
    // Takes the flying flags from a bot without a flight aura. A bot that lost its mount in the air keeps them, and no
    // cast passes while they stand (PlayerbotAI::CanCastSpell)
    static void ClearStaleFlightFlags(Player* bot);
    // A bot above the engine's ground falls onto it as a player does: the engine's fall and its damage, the mount kept
    // (CompleteDismount's fall; pathing PA31: a bot off its floor without a flying mount, Ground::Act::Fall); a bot
    // standing on the navmesh makes no fall (Ground::FallFloor, G338). caller: the trace's word
    static void FallToFloor(Player* bot, char const* caller);
    // The navmesh at the bot's feet (NavMeshSnap::Nearest in the walk's start box): Unknown without a tile, None
    // without a walkable polygon, Found with the nearest point's height (Ground::StandsOn judges it)
    static Ground::MeshRead MeshUnder(Player* bot);
    // The one mount owner's answer for this bot now (MountRules::Policy over its loot, test constraint and trip):
    // the mount action asks for Kind::Ground, a travel fly leg's MountToFly for Kind::Flying
    static MountRules::Verdict AskMountPolicy(Player* bot, PlayerbotAI* botAI, MountRules::Kind wanted);
    // On a flying mount (or in a flight form) and in the air by the real height, flag or not
    static bool FlyerInTheAir(Player* bot);
    // In a form it rides as a mount: a flight form, or a low druid's Travel Form (pathing PB19b)
    static bool RidesForm(Player const* bot);
    // Whether the bot copies this master's mount (MountRules::RidesWith). Asked before anything of the master's mount
    // or form is read: false for a master on another map or behind a follow trip
    static bool RidesWith(Player const* bot, PlayerbotAI* botAI, Player const* master);
    // Every travel and mount-action request to come off a mount (the mount action, a transport leg's boarding, a loot
    // motion, the flight master, a fly leg's takeoff, a hearth leg's cast): stop, then the client's cancel request.
    // Not the air landing (LandAndDismount, CompleteDismount). Named exceptions (WT44): upkeep's tame and stable
    // (NewRpgStable.cpp), the old RPG flight master (RpgTaxiAction) and the spell actions' in-combat mount check
    // (CastSpellAction)
    static void Dismount(Player* bot, MountRules::How how);
    // A travel form is left wherever a player's client would leave it: a dismount's requests, a talk, an attack
    static void LeaveTravelForm(Player* bot);
    // Own flying (upkeep WU10): riding 225, and Cold Weather Flying on Northrend's virtual map
    static bool RidingAllowsFlying(Player const* bot, uint32 virtualMapId);
    // The fastest flying mount spell the bot knows and may ride: its speed bonus in percent (149, 279), 0 for none
    static int32 FlyingMountSpeed(Player const* bot);
    // Why the bot cannot mount a flyer and lift off where it stands (a travel fly leg's takeoff), nullptr when it can:
    // no_fly_area (its real area, WMO areas such as Dalaran's included, has no flying; riding; a battleground),
    // battle (a battlefield's zone in battle), indoors, water
    static char const* NoTakeoffHere(Player const* bot);
    // A travel fly leg's mount: the fastest flying mount the bot knows and may cast now, a preferred one first. ""
    // when a cast started, else why not: no_mount (none known for its riding), refused (the cast check refused all).
    // Not through Execute: its current-target, master and below-the-floor rules are for mounting on the move, and they
    // refused a bot that stood still on open ground (WU11b: Tarae in Dragonblight)
    static char const* CastFlyingMount(Player* bot, PlayerbotAI* botAI);
    // A travel fly leg's end: off the mount, down on the ground (the fall), then the stale flying flags cleared
    static void LandAndDismount(Player* bot);
    // The floor below the bot as {ground, water surface}: the ground with MAX_FALL_DISTANCE search (vmap too), the
    // water over it (TravelLegs::FLY_NO_GROUND: none). The one sampler of a fly leg's descent, a dismount's log and
    // the body a killed flyer lies on (TravelLegs::BodyZ takes the higher of the two)
    static std::pair<float, float> FloorBelow(Player* bot);
    // Orders a bot on its flying mount in a straight line to a point in the air or below it, past the mesh
    static void OrderAirLine(Player* bot, float x, float y, float z);
    // Whether the bot is in a form that RunForm gave it
    static bool InRunForm(Player const* bot);
    static void LoadPreferredMounts();
    // A deleted bot's entry (BotStores::Delete); world thread
    static void ForgetBot(uint32 guid);

private:
    Player* master = nullptr;
    // FORM_NONE without a master it rides with (RidesWith), the bot's own field too: a bot alone keeps the form it
    // chose
    ShapeshiftForm masterInShapeshiftForm = FORM_NONE;
    ShapeshiftForm botInShapeshiftForm = FORM_NONE;
    uint32 failedAt = 0;  // the last mount try that failed (MountRules::RetryDue)
    static std::unordered_map<uint32, PreferredMountCache> mountCache;
    // The spell a bot that cannot ride now runs a long way in a battleground with (Travel Form, Ghost Wolf), 0 for
    // none: below the riding level, or with the flag. Its next cast ends the form (PlayerbotAI::CastSpell)
    uint32 RunForm() const;
    // It is there, or has to drink
    bool RunFormEnds() const;
    float CalculateDismountDistance() const;
    float CalculateMountDistance() const;
    bool ShouldFollowMasterMountState(Player* master, bool noAttackers, bool shouldMount) const;
    bool ShouldDismountForMaster(Player* master) const;
    int32 CalculateMasterMountSpeed(Player* master) const;
    bool CheckForSwiftMount() const;
    std::map<uint32, std::map<int32, std::vector<uint32>>> GetAllMountSpells() const;
    // Each try answers whether its cast began
    bool TryForms(Player* master, int32 masterMountType, int32 masterSpeed) const;
    bool TryPreferredMount(Player* master) const;
    bool CastMount(uint32 spellId) const;
    // Before a mount's cast: off the follow and still, unless something else steers the bot
    void StopForCast() const;
    // The bot's own moves wait for the cast (MountRules::HoldMs); a move of a higher priority goes on
    void HoldForCast(uint32 spellId) const;
    uint32 GetMountType(Player* master) const;
    bool TryRandomMountFiltered(std::map<int32, std::vector<uint32>> const& spells, int32 masterSpeed) const;
};

#endif
