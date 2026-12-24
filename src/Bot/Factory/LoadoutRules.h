/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_LOADOUTRULES_H
#define _PLAYERBOT_LOADOUTRULES_H

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <map>
#include <string>
#include <utility>
#include <vector>

// Loadout rules (R4, game-free): which "pvp" premade a bot's PvE premade pairs with. The server
// (PlayerbotFactory::PairedPvpSpecNo) and tests/loadout-pairing-selftest.cpp run the same code.
namespace LoadoutRules
{
enum class Role : uint8_t
{
    Healer,
    Tank,
    Melee,
    Ranged
};

enum class PairKind : uint8_t
{
    None,  // the class has no "pvp" premade: no PvP build, the PvE build is used
    Self,  // the PvE premade is itself a "pvp" one
    Tree,  // a "pvp" premade of the same main talent tree
    Role,  // none of that tree: a "pvp" premade of the same role
    Draw   // neither: drawn from the bot's seed
};

// One premade of a class: its name, the talent tree its link spends in first (-1 when unknown), its role
struct Premade
{
    std::string name;
    int32_t tree = -1;
    Role role = Role::Melee;
};

struct Pairing
{
    int32_t index = -1;  // the paired premade's 0-based index in the table, -1 for none
    PairKind kind = PairKind::None;
};

inline bool IsPvpName(std::string const& name) { return name.find("pvp") != std::string::npos; }

// The role of a class's talent tree (cls: the class id, tree: 0-2); a druid's feral tree splits by the premade's name
inline Role RoleOf(uint8_t cls, int32_t tree, std::string const& name)
{
    switch (cls)
    {
        case 1:  // warrior
            return tree == 2 ? Role::Tank : Role::Melee;
        case 2:  // paladin
            return tree == 0 ? Role::Healer : (tree == 1 ? Role::Tank : Role::Melee);
        case 3:  // hunter
        case 8:  // mage
        case 9:  // warlock
            return Role::Ranged;
        case 4:  // rogue
            return Role::Melee;
        case 5:  // priest
            return tree == 2 ? Role::Ranged : Role::Healer;
        case 6:  // death knight
            return tree == 0 ? Role::Tank : Role::Melee;
        case 7:  // shaman
            return tree == 0 ? Role::Ranged : (tree == 1 ? Role::Melee : Role::Healer);
        case 11:  // druid
            if (tree == 0)
                return Role::Ranged;
            if (tree == 2)
                return Role::Healer;
            return name.find("bear") != std::string::npos ? Role::Tank : Role::Melee;
        default:
            return Role::Melee;
    }
}

// The "pvp" premade paired with premade pveIndex: the one of the same main tree (the same role first among those);
// else the one of the same role; else one drawn from the seed (the same seed, the same pick). No "pvp" premade
// at all: none. Pure: the same inputs give the same answer.
inline Pairing PairPvpSpec(std::vector<Premade> const& premades, uint32_t pveIndex, uint32_t seed)
{
    Pairing result;
    if (pveIndex >= premades.size())
        return result;

    Premade const& pve = premades[pveIndex];
    if (IsPvpName(pve.name))
    {
        result.index = int32_t(pveIndex);
        result.kind = PairKind::Self;
        return result;
    }

    std::vector<uint32_t> pvp;
    for (uint32_t i = 0; i < premades.size(); ++i)
        if (!premades[i].name.empty() && IsPvpName(premades[i].name))
            pvp.push_back(i);
    if (pvp.empty())
        return result;

    int32_t byTree = -1;
    int32_t byRole = -1;
    for (uint32_t i : pvp)
    {
        bool const sameRole = premades[i].role == pve.role;
        if (pve.tree >= 0 && premades[i].tree == pve.tree && (byTree < 0 || sameRole))
        {
            if (byTree < 0 || premades[byTree].role != pve.role)
                byTree = int32_t(i);
        }
        if (sameRole && byRole < 0)
            byRole = int32_t(i);
    }
    if (byTree >= 0)
    {
        result.index = byTree;
        result.kind = PairKind::Tree;
    }
    else if (byRole >= 0)
    {
        result.index = byRole;
        result.kind = PairKind::Role;
    }
    else
    {
        uint32_t const mixed = (seed + pveIndex) * 2654435761u;
        result.index = int32_t(pvp[(mixed >> 16) % pvp.size()]);
        result.kind = PairKind::Draw;
    }
    return result;
}

// The lasting per-bot event a random bot's two-group setup leaves (WLO1b), set once at its creation or first login
constexpr char const* SecondGroupEvent = "dual_spec";

// Whether a bot's login sets up its second talent group: a random bot not stamped yet, or with fewer than two groups
inline bool SecondGroupSetupDue(bool randomBot, uint32_t stamp, uint8_t groups)
{
    return randomBot && (stamp == 0 || groups < 2);
}

// The 0-based premade a talent group learns: index 0 the PvE spec (specNo, 0-based), index 1 the paired "pvp" premade
// (pvpSpecNo, 1-based as stored; 0 when the class has none, then the PvE spec)
inline uint32_t GroupSpecNo(uint8_t group, uint32_t specNo, uint32_t pvpSpecNo)
{
    return group == 1 && pvpSpecNo ? pvpSpecNo - 1 : specNo;
}

// WLO2: the build a talent group was learned for, one lasting event per group (talent_g1, talent_g2): the premade
// (1-based; 0 is no stamp), the server's cap and a 16-bit hash of the premade's cap link
constexpr char const* StampEvent[2] = {"talent_g1", "talent_g2"};

struct Stamp
{
    uint32_t spec = 0;
    uint32_t cap = 0;
    uint32_t link = 0;
};

// spec 6 bits, cap 8 bits, link 16 bits; never 0 with a premade
constexpr uint32_t PackStamp(Stamp const& stamp)
{
    return (stamp.spec & 0x3Fu) | ((stamp.cap > 0xFFu ? 0xFFu : stamp.cap) << 6) | ((stamp.link & 0xFFFFu) << 14);
}

constexpr Stamp UnpackStamp(uint32_t value)
{
    return Stamp{value & 0x3Fu, (value >> 6) & 0xFFu, (value >> 14) & 0xFFFFu};
}

// What a link's steps ({tab, row, col, rank}) end in: each talent once with its last rank, the tab with the most
// talents first, a tab's talents by row and column
inline std::vector<std::vector<uint32_t>> LinkBuild(std::vector<std::vector<uint32_t>> const& link)
{
    std::map<uint32_t, std::map<std::pair<uint32_t, uint32_t>, uint32_t>> tabs;
    for (std::vector<uint32_t> const& step : link)
        if (step.size() >= 4)
        {
            uint32_t& rank = tabs[step[0]][{step[1], step[2]}];
            rank = std::max(rank, step[3]);
        }
    std::vector<uint32_t> order;
    for (auto const& [tab, talents] : tabs)
        order.push_back(tab);
    std::stable_sort(order.begin(), order.end(),
                     [&tabs](uint32_t one, uint32_t other) { return tabs[one].size() > tabs[other].size(); });
    std::vector<std::vector<uint32_t>> build;
    for (uint32_t tab : order)
        for (auto const& [place, rank] : tabs[tab])
            build.push_back({tab, place.first, place.second, rank});
    return build;
}

// FNV-1a over the link's build, folded to 16 bits: an edited link is another build, another learning order is not
// (VM29: it must reset no bot)
inline uint32_t LinkHash(std::vector<std::vector<uint32_t>> const& link)
{
    uint32_t hash = 2166136261u;
    for (std::vector<uint32_t> const& step : LinkBuild(link))
    {
        for (uint32_t value : step)
            hash = (hash ^ value) * 16777619u;
        hash = (hash ^ 0xFFu) * 16777619u;
    }
    return (hash ^ (hash >> 16)) & 0xFFFFu;
}

enum class ResetReason : uint8_t
{
    None,
    Era,      // the cap rose above the stamp's: both groups' stamps are older
    Build,    // the premade or its link differs (group 1: the PvE spec; group 2: an edited PvP link)
    Pairing,  // group 2's premade is not pvpSpecNo's any more
};

enum class GroupStep : uint8_t
{
    Keep,   // nothing to do
    Stamp,  // write the wanted stamp, keep the talents (no stamp yet, or nothing spent to reset)
    Reset,  // a free reset of this group alone, its premade relearned, then the wanted stamp
};

struct GroupReset
{
    GroupStep step = GroupStep::Keep;
    ResetReason reason = ResetReason::None;
};

// One talent group (index 0 or 1) at a login: its stamp against the build it should have now. Reasons in order: era
// (the cap above the stamp's), then a different premade (group 2: pairing, group 1: build), then a different link
// (build). A cap below the stamp's changes nothing (a tier is never lowered); a group with nothing spent is only
// stamped
constexpr GroupReset ResetOf(uint8_t group, Stamp const& stamp, Stamp const& wanted, bool spent)
{
    if (!stamp.spec)
        return {GroupStep::Stamp, ResetReason::None};
    if (wanted.cap < stamp.cap)
        return {};
    ResetReason reason = ResetReason::None;
    if (wanted.cap > stamp.cap)
        reason = ResetReason::Era;
    else if (wanted.spec != stamp.spec)
        reason = group == 1 ? ResetReason::Pairing : ResetReason::Build;
    else if (wanted.link != stamp.link)
        reason = ResetReason::Build;
    if (reason == ResetReason::None)
        return {};
    return {spent ? GroupStep::Reset : GroupStep::Stamp, reason};
}

// A group without its own stamp under global progression's older talent_cap mark (GP45): the mark reads as the cap of
// the wanted build for one migration login, so a raise since that mark still resets once
constexpr Stamp Migrated(Stamp const& stamp, uint32_t legacyCap, Stamp const& wanted)
{
    if (stamp.spec || !legacyCap)
        return stamp;
    return Stamp{wanted.spec, legacyCap, wanted.link};
}

// The stamp a group carries after a learn: a learn that starts from a cleared group (nothing spent: a reset, the
// setup cycle, a character without talents) names the build it learned; a learn that only adds points (a level-up)
// keeps the group's stamp, so a premade that differs from it (a changed pairing, a moved spec) reaches the login's
// check instead of being stamped over
constexpr Stamp StampAfterLearn(Stamp const& stored, Stamp const& learned, uint32_t spentBefore)
{
    return spentBefore == 0 ? learned : stored;
}

// The stamp a login leaves after the rule's step: a kept group keeps its own stamp (a migrated talent_cap mark above
// today's cap keeps that cap, a tier is never lowered), a stamped or reset group the wanted build's
constexpr Stamp StampAfterCheck(GroupStep step, Stamp const& stamp, Stamp const& wanted)
{
    return step == GroupStep::Keep ? stamp : wanted;
}

constexpr char const* ReasonName(ResetReason reason)
{
    switch (reason)
    {
        case ResetReason::Era:
            return "era";
        case ResetReason::Build:
            return "build";
        case ResetReason::Pairing:
            return "pairing";
        default:
            return "keep";
    }
}

// WLO3, the context swap: the talent group a random bot plays with is index 1 (its PvP build) while it is on a
// battleground or arena map, index 0 everywhere else (outdoor PvP and Wintergrasp included)
constexpr uint8_t WantedGroup(bool onPvpMap) { return onPvpMap ? 1 : 0; }

enum class SwapStep : uint8_t
{
    Nothing,  // the active group is the wanted one, or the bot is not one whose build the server chooses
    Swap,     // activate the wanted group now
    Defer,    // dead, in combat or in a near teleport: the next moment (arrival, leave, login, map change) decides
    Wait,     // between maps (a far teleport, not in the world): the map arrival that follows decides, no row; or
              // stunned or disarmed (the core refuses its equipment changes): the aura's end decides, no row
    Refuse,   // fewer than two groups: a fault row
};

struct SwapInput
{
    uint8_t want = 0;
    uint8_t active = 0;
    uint8_t groups = 0;
    bool owned = false;  // a random bot no real player leads (a led bot and an alt keep the group they have)
    bool alive = true;
    bool inCombat = false;
    bool inWorld = true;
    bool farTeleport = false;
    bool nearTeleport = false;
    bool gearLocked = false;  // stunned or a weapon slot disarmed: the core lets no item off or on (a disarm cast in
                              // a match's last seconds outlasts the leave's teleport)
};

// The swap's one decision; a convergence: whatever left the wrong group active (a chat command, a deferral, a logout
// on a battleground map), the next moment that finds the bot able activates the wanted one
constexpr SwapStep SwapStepOf(SwapInput const& in)
{
    if (!in.owned || in.want == in.active)
        return SwapStep::Nothing;
    if (in.groups < 2)
        return SwapStep::Refuse;
    if (!in.inWorld || in.farTeleport)
        return SwapStep::Wait;
    if (!in.alive || in.inCombat || in.nearTeleport)
        return SwapStep::Defer;
    if (in.gearLocked)
        return SwapStep::Wait;
    return SwapStep::Swap;
}

// The Loadout row's source: the context and the outcome; nullptr for the steps that write none
constexpr char const* SwapRowSource(SwapStep step, uint8_t want)
{
    switch (step)
    {
        case SwapStep::Swap:
            return want ? "pvp swapped" : "pve swapped";
        case SwapStep::Defer:
            return want ? "pvp deferred" : "pve deferred";
        case SwapStep::Refuse:
            return want ? "pvp refused" : "pve refused";
        default:
            return nullptr;
    }
}

// Loadouts WLO9, the display interface (a bot wears its PvP set in the PvE group): what ends or starts one. Its rows
// are Loadout events: `display on|off|ended` (amount: the slots swapped), `display refused <word>`, `display deferred
// <word>` (an end that could not swap yet), `display mismatch`
enum class DisplayCause : uint8_t
{
    Context,  // not a display: the context swap (or a gear check)
    On,
    Off,
    Ended,  // the bot's next RpgStatus::Start
};

constexpr char const* DisplayRowSource(DisplayCause cause)
{
    switch (cause)
    {
        case DisplayCause::On:
            return "display on";
        case DisplayCause::Off:
            return "display off";
        case DisplayCause::Ended:
            return "display ended";
        default:
            return nullptr;
    }
}

enum class DisplayRefusal : uint8_t
{
    None,
    NotOwned,  // a led bot or an alt
    PvpMap,    // a battleground or arena: the context wears the set there anyway
    Dead,
    Combat,
    NoSet,  // no PvP item kept and none worn
    Busy,   // the swap did not run at once (a teleport; a bot not in the world)
};

struct DisplayInput
{
    bool owned = true;
    bool pvpMap = false;
    bool alive = true;
    bool inCombat = false;
    bool wearsPvp = false;
    bool holdsPvp = true;
    bool settled = true;  // in the world, in no teleport, neither stunned nor disarmed
};

// Whether a show may start now: refused with the reason, else None. A set already worn is shown (the call is
// idempotent)
constexpr DisplayRefusal DisplayRefusalOf(DisplayInput const& in)
{
    if (!in.owned)
        return DisplayRefusal::NotOwned;
    if (in.pvpMap)
        return DisplayRefusal::PvpMap;
    if (!in.alive)
        return DisplayRefusal::Dead;
    if (in.inCombat)
        return DisplayRefusal::Combat;
    if (!in.wearsPvp && !in.holdsPvp)
        return DisplayRefusal::NoSet;
    if (!in.settled)
        return DisplayRefusal::Busy;
    return DisplayRefusal::None;
}

constexpr char const* DISPLAY_MISMATCH_SOURCE =
    "display mismatch";  // a store primitive the core refused (amount: slots)

constexpr char const* DisplayRefusalWord(DisplayRefusal why)
{
    switch (why)
    {
        case DisplayRefusal::NotOwned:
            return "not_owned";
        case DisplayRefusal::PvpMap:
            return "pvp_map";
        case DisplayRefusal::Dead:
            return "dead";
        case DisplayRefusal::Combat:
            return "combat";
        case DisplayRefusal::NoSet:
            return "no_set";
        case DisplayRefusal::Busy:
            return "busy";
        default:
            return "";
    }
}

constexpr char const* DisplayRefusedSource(DisplayRefusal why)
{
    switch (why)
    {
        case DisplayRefusal::NotOwned:
            return "display refused not_owned";
        case DisplayRefusal::PvpMap:
            return "display refused pvp_map";
        case DisplayRefusal::Dead:
            return "display refused dead";
        case DisplayRefusal::Combat:
            return "display refused combat";
        case DisplayRefusal::NoSet:
            return "display refused no_set";
        case DisplayRefusal::Busy:
            return "display refused busy";
        default:
            return nullptr;
    }
}

// A show's end (off, the next RpgStatus::Start) keeps the show, marked ending, until its swap back has run: a bot that
// cannot swap now (SwapStepOf's Wait or Defer) is retried at the next moment (a status start, a map arrival, the next
// off) and writes `display deferred <word>`; a swap whose primitive the core refused stays ending too (its mismatch
// row), so the next moment tries the rest. Forgotten once the PvE gear is back or nothing was to do
enum class ShowEnd : uint8_t
{
    Ended,     // forgotten; the end row (display off|ended)
    Deferred,  // kept ending; display deferred <word>
    Retry,     // kept ending; the end row and display mismatch
};

constexpr ShowEnd ShowEndOf(SwapStep step, bool wrong)
{
    switch (step)
    {
        case SwapStep::Wait:
        case SwapStep::Defer:
            return ShowEnd::Deferred;
        case SwapStep::Swap:
            return wrong ? ShowEnd::Retry : ShowEnd::Ended;
        default:
            return ShowEnd::Ended;  // Nothing: the gear is the PvE one; Refuse: no swap can run
    }
}

// Why a show's end did not swap now, in the refusal words (SwapStepOf's order): busy (not in the world, a teleport,
// stunned or disarmed), dead, combat
constexpr DisplayRefusal DisplayDeferralOf(SwapInput const& in)
{
    if (!in.inWorld || in.farTeleport)
        return DisplayRefusal::Busy;
    if (!in.alive)
        return DisplayRefusal::Dead;
    if (in.inCombat)
        return DisplayRefusal::Combat;
    return DisplayRefusal::Busy;
}

constexpr char const* DisplayDeferredSource(DisplayRefusal why)
{
    switch (why)
    {
        case DisplayRefusal::Dead:
            return "display deferred dead";
        case DisplayRefusal::Combat:
            return "display deferred combat";
        default:
            return "display deferred busy";
    }
}

constexpr char const* SwapStepName(SwapStep step)
{
    switch (step)
    {
        case SwapStep::Swap:
            return "swapped";
        case SwapStep::Defer:
            return "deferred";
        case SwapStep::Wait:
            return "wait";
        case SwapStep::Refuse:
            return "refused";
        default:
            return "nothing";
    }
}
// WLO13: the lowest level the factory fills a slot from (the core's EquipmentSlots numbers, Player.h: 0 head, 1 neck,
// 2 shoulders, 3 body, 4 chest, 5 waist, 6 legs, 7 feet, 8 wrists, 9 hands, 10-11 rings, 12-13 trinkets, 14 back,
// 15 main hand, 16 off hand, 17 ranged, 18 tabard). Below it the factory leaves the slot empty: neck and head 30,
// rings and shoulders 20 (no shoulder is searched below 20, as no ring), trinkets 50. Waist, wrists, hands and back
// wait for 5; chest, legs, feet, the weapons and the ranged slot are filled from 1, as they were before. The body
// and the tabard are never filled (0; the callers skip them). The factory's two gear loops and the fixture's
// soft-slot rule (Fixture.cpp SlotsOf) all read this table.
inline uint32_t FilledFromLevel(uint8_t slot)
{
    constexpr uint32_t FilledFrom[] = {30, 30, 20, 0, 1, 5, 1, 1, 5, 5, 20, 20, 50, 50, 5, 1, 1, 1, 0};
    return slot < std::size(FilledFrom) ? FilledFrom[slot] : 1;
}
}  // namespace LoadoutRules

#endif
