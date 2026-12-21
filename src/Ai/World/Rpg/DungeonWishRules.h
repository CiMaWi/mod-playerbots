/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_DUNGEONWISHRULES_H
#define _PLAYERBOT_DUNGEONWISHRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "AssemblyRules.h"
#include "PlannerSnapshot.h"
#include "QuestIndex.h"
#include "QuestPlanTypes.h"
#include "QuestTakeRules.h"
#include "StrengthRules.h"

// A bot's wish to run a dungeon and its answer to another's offer (dungeons WD5a, plan section 3.4, WD.2, WD.25).
// Pure and std only: the facts come in as plain data, so the planner's workers may call it (C2); no game object, no
// config, no state. tests/dungeon-wish-selftest.cpp checks it.
//
// - Eligible: the bot's level is in the dungeon's band, its tier has the map open, the catalogue offers it (WD.14),
//   the bot holds no lockout, and the party's minutes are finite (a walk to the entrance, or the finder: WD.15).
// - The asker's option has a reason of its own only in its dungeon quests, counted by questing's worth (QU38's colour
//   share with the item term, Take::PartsOf); the first visit adds to it and never makes one. The gear reason comes
//   only through strength's remedy, built by GearOption. No experience, no copper, no figure that compares with
//   another place (WD.25).
// - The joiner's worth counts its reasons: its own dungeon quests, gear at least behind (Strength::LevelOf), a first
//   visit, a friend or guild member as asker (WD.2's helping friends). It only orders offers among themselves.
// - The request's needs: a tank, a healer and three damage dealers in the dungeon's band, less the asker's own role;
//   a questing group's (dungeons WD26), less every member's.
namespace DungeonWish
{
// Plain defaults, all above 0, until a later step wires them to the config
struct Tuning
{
    float firstVisitQuests = 1.0f;   // the first visit, counted in quests (the asker's worth and the joiner's part)
    float gearQuests = 1.0f;         // the joiner's gear part
    float friendQuests = 1.0f;       // the joiner's part for a friend or guild member as asker
    float partyWaitMinutes = 10.0f;  // the expected wait for a party, until nights read it from Assembly's fill times
    float wipeMinutes = 6.0f;        // a wipe's cost: the walk back and the pull again
};

// A faction that reaches a dungeon only by the finder walks nowhere (no figure in the plan, Unclear 4)
constexpr float FINDER_TRAVEL_MINUTES = 0.0f;

// WD.3: the party
constexpr std::uint8_t PARTY_TANKS = 1;
constexpr std::uint8_t PARTY_HEALERS = 1;
constexpr std::uint8_t PARTY_DAMAGE = 3;
constexpr std::uint8_t PARTY_SIZE = PARTY_TANKS + PARTY_HEALERS + PARTY_DAMAGE;

// The facts of one dungeon for one bot's faction
struct Dungeon
{
    std::uint32_t map = 0;
    // The level asked from (the target band's lowest, dungeons-2 WE7, WE.2) up to maxLevel, the finder's highest; 0 or
    // above maxLevel: no band, never eligible
    std::uint8_t minLevel = 0;
    std::uint8_t maxLevel = 0;
    bool tierOpen = false;      // the tier has the map open (global progression's disables)
    bool offered = false;       // the catalogue offers it (WD.14)
    float walkMinutes = -1.0f;  // to the entrance; negative or not finite: no walk
    bool finder = false;        // this faction may use the finder (WD.15)
    float runMinutes = 0.0f;    // the run's own; 0 or less or not finite: unusable
    float wipeRate = 0.0f;      // wipes per run; negative or not finite: unusable
};

// A dungeon quest the bot holds or can take there
struct DungeonQuest
{
    Planner::QuestRecord const* quest = nullptr;
    std::uint32_t upgradeTenths = 0;  // its reward item's upgrade (Strength::ClosedLag), as questing gives it
    float classBonus = 0.0f;          // the class quest's bonus in quests, as questing gives it
};

// The facts of the bot
struct Bot
{
    std::uint8_t level = 0;
    bool lockedOut = false;
    bool firstVisit = false;  // no run of this dungeon finished yet
    Strength::Parts strength;
    std::span<DungeonQuest const> quests;
};

// A dungeon quest (flagged DUNGEON_ENDER) with an ender on the dungeon's map
inline bool EndsOn(Planner::QuestIndex const& index, Planner::QuestRecord const& quest, std::uint32_t mapId)
{
    return quest.Has(Planner::QuestFlag::DUNGEON_ENDER) &&
           std::any_of(quest.enders.begin(), quest.enders.end(), [&index, mapId](std::uint32_t place)
                       { return place < index.places.size() && index.places[place].mapId == mapId; });
}

// Dungeons WD27 (WD.33): a quest of the dungeon: it ends inside (EndsOn), or every worked objective lies on its map
// (flagged DUNGEON_OBJECTIVES, Planner::ObjectivesMap) and it is handed in outside
inline bool InsideQuest(Planner::QuestIndex const& index, Planner::QuestRecord const& quest, std::uint32_t mapId)
{
    return EndsOn(index, quest, mapId) ||
           (quest.Has(Planner::QuestFlag::DUNGEON_OBJECTIVES) && Planner::ObjectivesMap(quest) == mapId);
}

// A quest of some dungeon (InsideQuest of its map)
inline bool AnyDungeonQuest(Planner::QuestRecord const& quest)
{
    return quest.Has(Planner::QuestFlag::DUNGEON_ENDER) || quest.Has(Planner::QuestFlag::DUNGEON_OBJECTIVES);
}

// The dungeon quests the bot holds or can take (the snapshot's slots, then its takeable ones: the core's CanTakeQuest),
// each once, at its reward's upgrade, that `keep` takes. No class bonus: the job's is not in the snapshot
template <typename Keep>
inline std::vector<DungeonQuest> QuestsOf(Planner::QuestIndex const& index, Planner::Snapshot const& bot,
                                          Keep const& keep)
{
    std::vector<DungeonQuest> quests;
    auto const consider = [&](std::uint32_t id)
    {
        Planner::QuestRecord const* const record = index.Find(id);
        if (!record || !keep(*record))
            return;
        if (std::any_of(quests.begin(), quests.end(),
                        [record](DungeonQuest const& held) { return held.quest == record; }))
            return;
        quests.push_back({record, Planner::Take::UpgradeOf(bot.upgrades, id), 0.0f});
    };
    for (Planner::QuestSlot const& slot : bot.quests)
    {
        // A complete quest is a reason for the dungeon only where it is handed in (its ender lies inside): one done
        // inside and held to be handed in outside is no reason to go again
        if (slot.state & Planner::QuestPlan::SLOT_COMPLETE)
        {
            Planner::QuestRecord const* const record = index.Find(slot.quest);
            if (!record || !record->Has(Planner::QuestFlag::DUNGEON_ENDER))
                continue;
        }
        consider(slot.quest);
    }
    for (std::uint32_t const id : bot.takeable)
        consider(id);
    return quests;
}

// The bot's quests of one dungeon (InsideQuest, WD27). The joiner's worth and the asker's option count these alike
// (dungeons WD5e); not Take::May, which refuses dungeon quests to every lone bot (WD5a Unclear 6)
inline std::vector<DungeonQuest> QuestsOn(Planner::QuestIndex const& index, Planner::Snapshot const& bot,
                                          std::uint32_t mapId)
{
    return QuestsOf(index, bot,
                    [&index, mapId](Planner::QuestRecord const& quest) { return InsideQuest(index, quest, mapId); });
}

// Dungeons WD26 (WD.32): a questing group's dungeon quests, of every dungeon: what its members hold or can take, each
// quest once at the first holder's upgrade. Ids, not records: the group's plan carries them to its asker's job, which
// reads its own index
struct PartyQuest
{
    std::uint32_t quest = 0;
    std::uint32_t upgradeTenths = 0;
};

inline void AddPartyQuests(Planner::QuestIndex const& index, Planner::Snapshot const& member,
                           std::vector<PartyQuest>& quests)
{
    for (DungeonQuest const& held : QuestsOf(index, member, AnyDungeonQuest))
        if (std::none_of(quests.begin(), quests.end(),
                         [&held](PartyQuest const& listed) { return listed.quest == held.quest->id; }))
            quests.push_back({held.quest->id, held.upgradeTenths});
}

// The group's quests of one dungeon (InsideQuest), as QuestsOn gives a bot's
inline std::vector<DungeonQuest> QuestsOn(Planner::QuestIndex const& index, std::span<PartyQuest const> party,
                                          std::uint32_t mapId)
{
    std::vector<DungeonQuest> quests;
    for (PartyQuest const& listed : party)
        if (Planner::QuestRecord const* const record = index.Find(listed.quest);
            record && InsideQuest(index, *record, mapId))
            quests.push_back({record, listed.upgradeTenths, 0.0f});
    return quests;
}

// Why a bot may not run a dungeon, in the order Check tests the rules
enum class Refusal : std::uint8_t
{
    None,
    Band,
    Tier,
    Unoffered,
    Lockout,
    NoWay
};
constexpr std::array<std::string_view, 6> REFUSAL_WORDS = {"", "band", "tier", "unoffered", "lockout", "no_way"};

// The party's expected minutes: travel (the walk, else the finder's), the wait for the party, the run and its wipes.
// No value for no way or unusable data
inline std::optional<float> Minutes(Dungeon const& dungeon, Tuning const& tuning)
{
    if (!std::isfinite(dungeon.runMinutes) || dungeon.runMinutes <= 0.0f || !std::isfinite(dungeon.wipeRate) ||
        dungeon.wipeRate < 0.0f)
        return std::nullopt;

    float travel = FINDER_TRAVEL_MINUTES;
    if (std::isfinite(dungeon.walkMinutes) && dungeon.walkMinutes >= 0.0f)
        travel = dungeon.walkMinutes;
    else if (!dungeon.finder)
        return std::nullopt;

    float const minutes = travel + tuning.partyWaitMinutes + dungeon.runMinutes + dungeon.wipeRate * tuning.wipeMinutes;
    if (!std::isfinite(minutes))
        return std::nullopt;
    return minutes;
}

// The level lies in the band the dungeon is asked for: asked-from level (WE.2) up to the finder's highest
inline bool InBand(Dungeon const& dungeon, std::uint8_t level)
{
    return dungeon.minLevel && dungeon.minLevel <= dungeon.maxLevel && level >= dungeon.minLevel &&
           level <= dungeon.maxLevel;
}

inline Refusal Check(Dungeon const& dungeon, std::uint8_t level, bool lockedOut, Tuning const& tuning)
{
    if (!InBand(dungeon, level))
        return Refusal::Band;
    if (!dungeon.tierOpen)
        return Refusal::Tier;
    if (!dungeon.offered)
        return Refusal::Unoffered;
    if (lockedOut)
        return Refusal::Lockout;
    if (!Minutes(dungeon, tuning))
        return Refusal::NoWay;
    return Refusal::None;
}

inline bool Eligible(Dungeon const& dungeon, std::uint8_t level, bool lockedOut, Tuning const& tuning)
{
    return Check(dungeon, level, lockedOut, tuning) == Refusal::None;
}

// The bot's dungeon quests by questing's worth: the colour share of each quest's count and its reward item's upgrade
// (no index: no follow-up term, Unclear 5), the item doubled while strength says the gear is behind
inline float QuestCount(Bot const& bot)
{
    bool const gearBehind = Strength::LevelOf(Strength::Part::Gear, bot.strength) != Strength::PartLevel::Fine;
    float count = 0.0f;
    for (DungeonQuest const& entry : bot.quests)
    {
        if (!entry.quest)
            continue;
        auto const bonusOf = [&entry](std::uint32_t) { return entry.classBonus; };
        count += Planner::Take::PartsOf(nullptr, *entry.quest, bot.level, 0, 0, entry.upgradeTenths, bonusOf,
                                        Planner::Take::ITEM_CEILING_QUESTS, 0, gearBehind)
                     .Sum();
    }
    return count;
}

// The asker's quest reason: its worth in quests and the party's minutes, nothing else
struct Option
{
    float worth = 0.0f;
    float minutes = 0.0f;
};

// failedRecently: assembly's memory blocks a request for this dungeon (AssemblyRules::FailedMemory::Blocks)
inline std::optional<Option> AskerOption(Dungeon const& dungeon, Bot const& bot, bool failedRecently,
                                         Tuning const& tuning)
{
    if (failedRecently || !Eligible(dungeon, bot.level, bot.lockedOut, tuning))
        return std::nullopt;

    float const quests = QuestCount(bot);
    if (!(quests > 0.0f))
        return std::nullopt;

    Option option;
    option.worth = quests + (bot.firstVisit ? tuning.firstVisitQuests : 0.0f);
    option.minutes = *Minutes(dungeon, tuning);
    return option;
}

// WE.6 (plan 3.6): the asker's gear reason, strength's remedy `dungeon`. No quest is needed: gear far behind
// (Strength::PartLevel::FarBehind, not merely behind) and an eligible dungeon are the reason; worth is the joiner's
// gear part (no loot worth, WD.25), minutes the party's. failedRecently as for AskerOption
inline std::optional<Option> GearOption(Dungeon const& dungeon, Bot const& bot, bool failedRecently,
                                        Tuning const& tuning)
{
    if (failedRecently || !Eligible(dungeon, bot.level, bot.lockedOut, tuning) ||
        Strength::LevelOf(Strength::Part::Gear, bot.strength) != Strength::PartLevel::FarBehind)
        return std::nullopt;

    Option option;
    option.worth = tuning.gearQuests;
    option.minutes = *Minutes(dungeon, tuning);
    return option;
}

// The joiner's reasons, each a part; a part of 0 is no reason (a grey or red quest counts nothing, Unclear 2)
struct JoinerParts
{
    float quests = 0.0f;
    float gear = 0.0f;
    float firstVisit = 0.0f;
    float friendAsker = 0.0f;

    float Sum() const { return quests + gear + firstVisit + friendAsker; }
};

inline JoinerParts JoinerPartsOf(Dungeon const& dungeon, Bot const& bot, bool friendAsker, Tuning const& tuning)
{
    JoinerParts parts;
    if (!Eligible(dungeon, bot.level, bot.lockedOut, tuning))
        return parts;

    parts.quests = QuestCount(bot);
    if (Strength::LevelOf(Strength::Part::Gear, bot.strength) != Strength::PartLevel::Fine)
        parts.gear = tuning.gearQuests;
    if (bot.firstVisit)
        parts.firstVisit = tuning.firstVisitQuests;
    if (friendAsker)
        parts.friendAsker = tuning.friendQuests;
    return parts;
}

// Orders offers among themselves only; 0: no reason, the offer is declined
inline float JoinerWorth(Dungeon const& dungeon, Bot const& bot, bool friendAsker, Tuning const& tuning)
{
    return JoinerPartsOf(dungeon, bot, friendAsker, tuning).Sum();
}

// The role the asker fills itself: the scarcer slot first (Unclear 3); every class deals damage
inline AssemblyRules::Role AskerRole(std::uint8_t roles)
{
    using AssemblyRules::Role;
    using AssemblyRules::RoleBit;
    if (roles & RoleBit(Role::Tank))
        return Role::Tank;
    if (roles & RoleBit(Role::Healer))
        return Role::Healer;
    return Role::Damage;
}

// Dungeons WD26 (WD.3): the open slots of a party whose members are there, in the band, every step from friends to
// city. Each member sits in its role's seat (AskerRole of its roles); one whose seat is taken (a second tank or healer)
// deals damage. The free seats are the slots, tank, healer, damage: PARTY_SIZE less the members. None when a member
// finds no seat (more than PARTY_SIZE members, or too many for the damage seats) or no slot is left
inline std::optional<AssemblyRules::Request> PartyRequestOf(std::span<std::uint8_t const> memberRoles,
                                                            std::uint8_t minLevel, std::uint8_t maxLevel)
{
    using AssemblyRules::Role;
    std::array<std::uint8_t, 3> seats = {PARTY_TANKS, PARTY_HEALERS, PARTY_DAMAGE};
    auto const seatOf = [](Role role) -> std::size_t { return role == Role::Tank ? 0 : role == Role::Healer ? 1 : 2; };
    for (std::uint8_t const roles : memberRoles)
    {
        std::uint8_t& own = seats[seatOf(AskerRole(roles))];
        std::uint8_t& seat = own ? own : seats[seatOf(Role::Damage)];
        if (!seat)
            return std::nullopt;
        --seat;
    }

    AssemblyRules::Request request;
    request.steps = AssemblyRules::STEP_MASK;
    for (Role const role : {Role::Tank, Role::Healer, Role::Damage})
        for (std::uint8_t i = 0; i < seats[seatOf(role)]; ++i)
        {
            AssemblyRules::Slot slot;
            slot.role = role;
            slot.minLevel = minLevel;
            slot.maxLevel = maxLevel;
            request.slots.push_back(slot);
        }
    if (request.slots.empty())
        return std::nullopt;
    return request;
}

// The request's open slots: the party in the dungeon's band, less the asker's role; every step from friends to city
inline AssemblyRules::Request RequestOf(std::uint8_t askerRoles, Dungeon const& dungeon)
{
    std::array<std::uint8_t, 1> const asker = {askerRoles};
    return *PartyRequestOf(asker, dungeon.minLevel, dungeon.maxLevel);
}

inline std::string Needs(std::uint8_t askerRoles, Dungeon const& dungeon)
{
    return AssemblyRules::FormatNeeds(RequestOf(askerRoles, dungeon));
}

// The party's set-out from its meeting place (dungeons WD5f, WD.26). At Ready it waits at its provisions place until
// every online bot member it counts is provisioned (Provisions::Provisioned), at most the provisions wait (seconds,
// Playerbots.Assembly.DungeonProvisionsWaitSeconds); without a provisions place it sets out at once. With no member
// counted only the wait's end sets it out. Nobody is given food: members fill up by the `provision vendor` trigger.
// Dungeons WD27 (WD.33): members with dungeon quests still to take (pendingTakes) hold it as well, with or without a
// provisions place, within the same wait
inline bool SetsOut(bool provisionsPlace, std::uint32_t members, std::uint32_t provisioned, std::uint32_t waited,
                    std::uint32_t wait, std::uint32_t pendingTakes = 0)
{
    if (waited >= wait)
        return true;
    if (pendingTakes)
        return false;
    if (!provisionsPlace)
        return true;
    return members && provisioned >= members;
}

// Dungeons WD27 (WD.33): one of the dungeon's quests as the member's take check sees it. canTake is the game's answer
// on the bot's thread (Player::CanTakeQuest and CanAddQuest: level, class, race, chain, status, a free log slot)
struct TakeCandidate
{
    std::uint32_t quest = 0;
    bool canTake = false;
    bool givenUp = false;  // on the bot's given-up list (Planner::QuestLog's record)
};

// Where the member stands for its takes: its side (0 Alliance, 1 Horde), the grey level of its level (a quest at or
// below it is worth nothing), the party's meeting place and the bound around it in yards
struct TakeFacts
{
    std::uint8_t team = 0;
    std::int32_t greyLevel = 0;
    std::uint32_t mapId = 0;
    float x = 0.0f;
    float y = 0.0f;
    float bound = 0.0f;
};

// A quest to take: its nearest usable giver's place (an index into QuestIndex::places) and the giver's yards from the
// meeting place (2D)
struct Take
{
    std::uint32_t quest = 0;
    std::uint32_t giver = 0;
    float yards = 0.0f;
};

// The member's take list (WD.33): of the candidates, the quests the game lets it take, not grey, not given up, not
// repeatable (daily, weekly, repeatable or seasonal) and not listed impossible, whose nearest giver on the meeting
// place's map that its side can use stands within the bound; nearest giver first, then by quest id. Not Take::May,
// which refuses group and instance quests to a lone bot; the planner's take never reads this list
inline std::vector<Take> TakeList(Planner::QuestIndex const& index, std::span<TakeCandidate const> candidates,
                                  TakeFacts const& facts)
{
    constexpr std::uint16_t REPEATS = Planner::QuestFlag::DAILY | Planner::QuestFlag::WEEKLY |
                                      Planner::QuestFlag::REPEATABLE | Planner::QuestFlag::SEASONAL;
    std::vector<Take> takes;
    if (!(facts.bound >= 0.0f))
        return takes;
    for (TakeCandidate const& candidate : candidates)
    {
        Planner::QuestRecord const* const record = index.Find(candidate.quest);
        if (!record || !candidate.canTake || candidate.givenUp || (record->flags & REPEATS) ||
            !record->impossible.empty() || (record->level > 0 && record->level <= facts.greyLevel))
            continue;
        std::optional<Take> nearest;
        for (std::uint32_t const giver : record->givers)
        {
            if (giver >= index.places.size())
                continue;
            Planner::QuestPlace const& place = index.places[giver];
            if (place.mapId != facts.mapId || !Planner::EnderUsable(place, facts.team))
                continue;
            float const yards = std::hypot(place.x - facts.x, place.y - facts.y);
            if (yards <= facts.bound && (!nearest || yards < nearest->yards))
                nearest = Take{record->id, giver, yards};
        }
        if (nearest)
            takes.push_back(*nearest);
    }
    std::stable_sort(takes.begin(), takes.end(), [](Take const& a, Take const& b)
                     { return a.yards < b.yards || (a.yards == b.yards && a.quest < b.quest); });
    return takes;
}

// Dungeons WE4: the most dungeon parties running at once: the larger of the configured count and a share of the online
// bots (`perHundred` parties per hundred bots, integer, 64-bit product). A safety bound on instances, not a throttle
constexpr std::uint32_t PartyLimit(std::uint32_t configured, std::uint32_t onlineBots, std::uint32_t perHundred)
{
    std::uint64_t const share = static_cast<std::uint64_t>(onlineBots) * perHundred / 100;
    std::uint64_t const limit = share > configured ? share : configured;
    return limit > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<std::uint32_t>(limit);
}

// The ask is refused when the running parties have reached the limit (only the ask tests it, never the hand-over)
constexpr bool AtLimit(std::uint32_t live, std::uint32_t limit) { return live >= limit; }
}  // namespace DungeonWish

#endif
