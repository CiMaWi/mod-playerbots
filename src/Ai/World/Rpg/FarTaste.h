/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_FARTASTE_H
#define _PLAYERBOT_FARTASTE_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "ProfessionRules.h"
#include "TraitRules.h"

// Questing-3 QT45 (PLAN 3.2 points 9 to 11; decisions QT.35, QT.36): a bot's taste for a zone, curiosity's and the
// explorer's weight on a move to another zone, and the move's worth per minute. Pure: numbers in, numbers out, every
// number in Numbers. Nothing here remembers a destination, and no term counts other bots (QT.33: the mix table measures
// how evenly zones fill). QT45b (QT.38): the far places are picked with the same factors (PickValue). QT45c (QT.40): a
// race bias for the zones tied to a race, in three tiers, fading with the bot's level (RaceBias), one more zone factor.
// QT5a (QT.46): a move counts its destination's race bias over the bias of the zone the bot stands in, and the
// explorer's factor picks where to go, not whether to leave (WorthOfMove)
namespace Planner
{
namespace FarTaste
{
// The user, 2026-12-14 (zone balance; revises QT.33's "no term counts other bots"): a zone draws bots by how empty it
// is for its size. Its size is the count of its killable normal-mob spawns (PlannerIndexes' gather), its population
// every player in it, bots and humans of both sides (the crowding pass). The draw is the zone's mobs per player over
// the mean mobs per player of the sized zones that hold anyone, kept within 1 / ZONE_DRAW_CAP and ZONE_DRAW_CAP, so a
// zone the population's front has just reached draws no harder than the cap. An empty zone counts one player. A zone
// below ZONE_SIZE_MIN mobs (a city) has no draw. Sorted by zone; a zone not listed draws 1
struct ZoneDraw
{
    std::uint32_t zone{0};
    float draw{1.0f};  // within the cap: the factor the zone's choice uses
    float raw{1.0f};   // before the cap (the crowding pass logs a zone whose raw draw lies beyond it)
};

constexpr float ZONE_DRAW_CAP = 2.0f;
constexpr std::uint32_t ZONE_SIZE_MIN = 50;

struct ZoneLoad
{
    std::uint32_t zone{0};
    std::uint32_t mobs{0};
    std::uint32_t players{0};
};

inline std::vector<ZoneDraw> ZoneDraws(std::span<ZoneLoad const> loads, float cap = ZONE_DRAW_CAP)
{
    double mobs = 0.0;
    double players = 0.0;
    for (ZoneLoad const& load : loads)
        if (load.mobs >= ZONE_SIZE_MIN && load.players)
        {
            mobs += load.mobs;
            players += load.players;
        }
    std::vector<ZoneDraw> draws;
    if (mobs <= 0.0)
        return draws;
    double const mean = mobs / players;  // mobs per player
    for (ZoneLoad const& load : loads)
    {
        if (load.mobs < ZONE_SIZE_MIN)
            continue;
        float const raw = static_cast<float>(load.mobs / std::max(1.0, static_cast<double>(load.players)) / mean);
        draws.push_back({load.zone, std::clamp(raw, 1.0f / cap, cap), raw});
    }
    std::sort(draws.begin(), draws.end(), [](ZoneDraw const& a, ZoneDraw const& b) { return a.zone < b.zone; });
    return draws;
}

inline float DrawOf(std::span<ZoneDraw const> draws, std::uint32_t zone)
{
    auto const it = std::lower_bound(draws.begin(), draws.end(), zone,
                                     [](ZoneDraw const& draw, std::uint32_t id) { return draw.zone < id; });
    return it != draws.end() && it->zone == zone ? it->draw : 1.0f;
}

// QT.36's first numbers. The mix harness (QT45b) prints each at half and double its distance from "no effect"; the
// user sets them from FAR-MIX.md
struct Numbers
{
    float spread{0.2f};           // the taste's standard deviation around 1 for a bot of neutral curiosity
    float curiositySpread{0.5f};  // the most curious bot's spread is this share more, the least curious' less (0.1-0.3)
    float tasteLow{0.5f};         // the taste's limits: 0.5, a zone's quests count half; 1.5, half again
    float tasteHigh{1.5f};
    float curiousTripShare{0.5f};      // the share of the trip's minutes the most curious bot counts; the least: all
    float unseenBonus{0.3f};           // an unseen zone counts up to this share more, for the most curious bot
    float explorerBonus{0.3f};         // a zone counts up to this share more for an explorer, the farther it is ...
    float explorerFullMinutes{60.0f};  // ... in full from a trip of these minutes
    float contentCapMinutes{240.0f};   // a zone's content is credited for at most these minutes at the far route's rate
    // QT45c (QT.40): a zone tied to the bot's race counts this share more, by the tie's tier 1 / 2 / 3 (RaceBias) ...
    std::array<float, 3> raceBias{0.5f, 0.35f, 0.2f};
    float raceFadeLevels{10.0f};  // ... in full through the zone's level band, none from these levels above its top
    // QT45d (QT.41): the factor on the strength a table row carries of its own (ZoneTie::strength); the half and
    // double arms scale it with raceBias, no bias sets it 0
    float raceZoneScale{1.0f};
    // The zone draws of the last crowding pass (ZoneDraws); empty: every zone draws 1 (the harnesses, a test)
    std::span<ZoneDraw const> draws{};
};

constexpr Numbers FIRST_NUMBERS{};

// The same numbers without the race bias (QT.40): every zone's race factor 1
constexpr Numbers NoZoneBias(Numbers numbers)
{
    numbers.raceBias = {0.0f, 0.0f, 0.0f};
    numbers.raceZoneScale = 0.0f;
    return numbers;
}

// The same numbers with every taste at 1 and no race bias: the mix table's arm of distance alone
constexpr Numbers Flat(Numbers numbers)
{
    numbers.spread = 0.0f;
    return NoZoneBias(numbers);
}

// Another salt than the traits' (TraitRules::SEED_SALT), so a bot's taste is no echo of its traits
constexpr std::uint64_t TASTE_SALT = 0x2B7E151628AED2A6ULL;

// The bot as these rules see it: its guid's low word, its curiosity -1..+1, whether it has the interest Exploring, and
// its race and level (QT45c, the race bias; race 0: none)
struct Bot
{
    std::uint32_t guid{0};
    float curiosity{0.0f};
    bool explorer{false};
    std::uint8_t race{0};
    std::uint8_t level{0};
};

// A bot without traits is neutral: curiosity 0, no explorer
inline Bot BotOf(std::uint64_t guid, std::optional<TraitRules::BotTraits> const& traits, std::uint8_t race = 0,
                 std::uint8_t level = 0)
{
    Bot bot;
    bot.guid = static_cast<std::uint32_t>(guid);
    bot.race = race;
    bot.level = level;
    if (traits)
    {
        bot.curiosity = TraitRules::Unit(*traits, TraitRules::Trait::Curiosity);
        bot.explorer = ProfessionRules::HasInterest(*traits, TraitRules::Interest::Exploring);
    }
    return bot;
}

inline float Curiosity(Bot const& bot) { return std::clamp(bot.curiosity, -1.0f, 1.0f); }

// The bot's taste spread: `spread` for neutral curiosity, a share curiositySpread more or less at either end
inline float SpreadOf(Bot const& bot, Numbers const& numbers)
{
    return std::max(0.0f, numbers.spread * (1.0f + numbers.curiositySpread * Curiosity(bot)));
}

// The bot's taste for a zone: a factor on the worth of the quests given there (QuestFields::TasteOf), drawn once from
// the bot's guid and the zone (so fixed for both), normal around 1 with the bot's spread and cut at the limits. Zone 0
// (unknown) and a spread of 0: 1
inline float Taste(Bot const& bot, std::uint32_t zone, Numbers const& numbers)
{
    float const spread = SpreadOf(bot, numbers);
    if (!zone || spread <= 0.0f)
        return 1.0f;
    std::uint64_t state = ((static_cast<std::uint64_t>(bot.guid) << 32) | zone) ^ TASTE_SALT;
    float const taste = 1.0f + spread * static_cast<float>(TraitRules::NormalZ(state));
    return std::clamp(taste, numbers.tasteLow, numbers.tasteHigh);
}

// The share of a trip's minutes the bot counts against a move: all for the least curious bot, curiousTripShare for the
// most, linear between (three quarters for a neutral bot with the first numbers); none for an explorer
inline float TripShare(Bot const& bot, Numbers const& numbers)
{
    if (bot.explorer)
        return 0.0f;
    return 1.0f - (1.0f - numbers.curiousTripShare) * (Curiosity(bot) + 1.0f) / 2.0f;
}

inline float CountedTrip(float tripMinutes, Bot const& bot, Numbers const& numbers)
{
    return std::max(0.0f, tripMinutes) * TripShare(bot, numbers);
}

// An unseen zone counts up to unseenBonus more for a curious bot, by its curiosity above neutral; a seen zone and an
// incurious bot's: 1
inline float UnseenFactor(bool unseen, Bot const& bot, Numbers const& numbers)
{
    return unseen ? 1.0f + numbers.unseenBonus * std::max(0.0f, Curiosity(bot)) : 1.0f;
}

// An explorer counts a zone up to explorerBonus more, by the trip's minutes up to explorerFullMinutes; another bot: 1
inline float ExplorerFactor(float tripMinutes, Bot const& bot, Numbers const& numbers)
{
    if (!bot.explorer)
        return 1.0f;
    float const share =
        numbers.explorerFullMinutes > 0.0f ? std::clamp(tripMinutes / numbers.explorerFullMinutes, 0.0f, 1.0f) : 1.0f;
    return 1.0f + numbers.explorerBonus * share;
}

// QT45c (QT.40), QT45d (QT.41): the zone bias table. A row gives a zone a bias on its worth, for the races in `races`
// or, with no races, for every race (a plain zone bias, e.g. against crowding: a negative strength). The strength is
// the tier's (1 to 3) unless the row carries its own; the zone's level band fades it with the bot's level, a race-free
// row too. Zone ids are AreaTable.dbc's; the bands are the game's level ranges of the zones (the area data carries
// none). Eastern Kingdoms and Kalimdor only; a zone without a row has no bias
struct ZoneTie
{
    std::uint32_t zone{0};
    std::uint32_t races{0};  // bit race - 1 (RaceBit); 0: every race
    std::uint8_t tier{0};    // 1-3: the strength Numbers::raceBias gives; 0: none, the row carries its own
    std::uint8_t bandLow{0};
    std::uint8_t bandHigh{0};
    float strength{0.0f};  // QT45d (QT.41): the row's own bias (3.0: +300 %, -0.4: 40 % less); 0: the tier's
};

// A zone's factor never falls below this share, so no bias closes a zone
constexpr float ZONE_BIAS_FLOOR = 0.25f;

constexpr std::uint32_t RaceBit(std::uint8_t race) { return race >= 1 && race <= 32 ? 1u << (race - 1) : 0u; }

namespace Races
{
constexpr std::uint32_t HUMAN = RaceBit(1);
constexpr std::uint32_t ORC = RaceBit(2);
constexpr std::uint32_t DWARF = RaceBit(3);
constexpr std::uint32_t NIGHT_ELF = RaceBit(4);
constexpr std::uint32_t UNDEAD = RaceBit(5);
constexpr std::uint32_t TAUREN = RaceBit(6);
constexpr std::uint32_t GNOME = RaceBit(7);
constexpr std::uint32_t TROLL = RaceBit(8);
constexpr std::uint32_t BLOOD_ELF = RaceBit(10);
constexpr std::uint32_t DRAENEI = RaceBit(11);
constexpr std::uint32_t ALLIANCE = HUMAN | DWARF | NIGHT_ELF | GNOME | DRAENEI;
}  // namespace Races

// LT1a (the user, 2026-12-10): below this level a bot is in its first zone, its race's start zone, where its quests
// pay what it needs: it quests and does not farm (Goals::Prepare, AddNodes, AddSpots) and moves to no other zone
// (FarDestination). The second zones' quests open at 10. Level 0 is unknown: no first zone
constexpr std::uint8_t FIRST_ZONE_END_LEVEL = 10;

constexpr bool InFirstZone(std::uint32_t level) { return level && level < FIRST_ZONE_END_LEVEL; }

// The eight start zones (AreaTable.dbc), the races that start there and their capital; a death knight's start is none
// of them
struct StartZone
{
    std::uint32_t zone{0};
    std::uint32_t races{0};
    std::uint32_t capital{0};
};

inline constexpr std::array<StartZone, 8> RACE_START_ZONES{{
    {12, Races::HUMAN, 1519},                // Elwynn Forest
    {1, Races::DWARF | Races::GNOME, 1537},  // Dun Morogh
    {141, Races::NIGHT_ELF, 1657},           // Teldrassil
    {3524, Races::DRAENEI, 3557},            // Azuremyst Isle
    {14, Races::ORC | Races::TROLL, 1637},   // Durotar
    {215, Races::TAUREN, 1638},              // Mulgore
    {85, Races::UNDEAD, 1497},               // Tirisfal Glades
    {3430, Races::BLOOD_ELF, 3487},          // Eversong Woods
}};

// LT1a: whether a far route may go to the zone. A start zone only for the races that start there, at every level (no
// human moves to Teldrassil); any other zone, a capital too, only from the second zone on, so a bot in its first zone
// moves only home to its own start zone
constexpr bool FarDestination(std::uint32_t zone, std::uint8_t race, std::uint32_t level)
{
    for (StartZone const& start : RACE_START_ZONES)
        if (start.zone == zone)
            return (start.races & RaceBit(race)) != 0;
    return !InFirstZone(level);
}

// NQ21 (NQ.3, the user): whether a bot may use a service that stands in the zone: below level 10 only in its race's
// start zone and capital, from 10 on everywhere
constexpr bool HomeService(std::uint32_t zone, std::uint8_t race, std::uint32_t level)
{
    if (!InFirstZone(level))
        return true;
    for (StartZone const& start : RACE_START_ZONES)
        if (start.races & RaceBit(race))
            return zone == start.zone || zone == start.capital;
    return true;
}

// LT1a2: the race's start zone (RACE_START_ZONES); 0: none
constexpr std::uint32_t StartZoneOf(std::uint8_t race)
{
    for (StartZone const& start : RACE_START_ZONES)
        if (start.races & RaceBit(race))
            return start.zone;
    return 0;
}

// Whether the zone is a start zone, and not the race's own
constexpr bool OtherStartZone(std::uint32_t zone, std::uint8_t race)
{
    if (zone == StartZoneOf(race))
        return false;
    for (StartZone const& start : RACE_START_ZONES)
        if (start.zone == zone)
            return true;
    return false;
}

// Whether the zone is the start zone of another race of the bot's own side
constexpr bool SideStartZone(std::uint32_t zone, std::uint8_t race)
{
    for (StartZone const& start : RACE_START_ZONES)
        if (start.zone == zone)
            return OtherStartZone(zone, race) &&
                   ((start.races & Races::ALLIANCE) != 0) == ((RaceBit(race) & Races::ALLIANCE) != 0);
    return false;
}

// Whether a bot may take a quest given in the zone (a giver's or the bot's parent zone; Northshire Valley is Elwynn
// Forest, Stormwind City is not). It bounds takes only: objectives and hand-ins stay where they are.
// questing-4 QU6 (QU.5): never in another race's start zone, at any level, a class quest neither (QU5's narrowed race
// masks refuse another home's version), except `abroad`: a class quest the race has no version of elsewhere
// (ClassQuestJoin.h MarkAbroad), and `holiday` (events WHE.21, the user): a quest of a holiday that runs, from the
// second zone on, in the start zones of the bot's own side. LT1a2: in its first zone a bot takes only in its race's
// start zone, but a class quest (a class mask), whose giver may stand in a capital. A race without a start zone is not
// bound
constexpr bool TakesIn(std::uint32_t zone, std::uint8_t race, std::uint32_t level, bool classQuest, bool abroad = false,
                       bool holiday = false)
{
    std::uint32_t const home = StartZoneOf(race);
    if (!home || zone == home)
        return true;
    if (OtherStartZone(zone, race))
        return abroad || (holiday && !InFirstZone(level) && SideStartZone(zone, race));
    return classQuest || !InFirstZone(level);
}

inline constexpr std::array<ZoneTie, 33> ZONE_TIES{{
    // The user, 2026-12-14 (zone balance): the content offsets, for every race. The Alliance's second zones differ in
    // how much their quests pay a bot of 10 to 20 (QuestXP.dbc over the level's XP, summed per zone): Bloodmyst Isle
    // 4.2, Darkshore 3.9, Loch Modan 2.3, Westfall 1.8, Redridge 1.3 at 16 to 20. Unbiased, a bot goes to the richest
    // (the night of 2026-12-12: a third of the Alliance at 16 to 20 in Bloodmyst Isle). An offset brings each about
    // halfway to the mean; the race rows below bias on top of it
    {3525, 0, 0, 10, 20, -0.4f},  // Bloodmyst Isle
    {3433, 0, 0, 10, 20, -0.3f},  // Ghostlands, as rich for the Horde
    {17, 0, 0, 10, 25, -0.1f},    // The Barrens, the Horde's largest by far
    {148, 0, 0, 10, 20, -0.2f},   // Darkshore
    {38, 0, 0, 10, 20, 0.25f},    // Loch Modan
    {40, 0, 0, 10, 20, 0.15f},    // Westfall
    {44, 0, 0, 15, 25, 0.4f},     // Redridge Mountains
    // Tier 1: the race's next zone. The user, 2026-12-14: about 80 % of a race in its second zone up to level 20
    {38, Races::DWARF | Races::GNOME, 1, 10, 20, 4.0f},          // Loch Modan, +400 % (QT.41; the user, 2026-12-14)
    {40, Races::HUMAN, 1, 10, 20, 1.0f},                         // Westfall
    {148, Races::NIGHT_ELF, 1, 10, 20, 1.5f},                    // Darkshore
    {148, Races::DRAENEI, 1, 10, 20},                            // Darkshore
    {3525, Races::DRAENEI, 1, 10, 20, 1.0f},                     // Bloodmyst Isle
    {17, Races::ORC | Races::TROLL | Races::TAUREN, 1, 10, 25},  // The Barrens
    {130, Races::UNDEAD, 1, 10, 20, 1.5f},                       // Silverpine Forest
    {3433, Races::BLOOD_ELF, 1, 10, 20, 1.0f},                   // Ghostlands
    // Tier 2. The user, 2026-12-14: about 70 % of humans in Redridge, 60 % in Duskwood
    {11, Races::DWARF | Races::GNOME, 2, 20, 30},                    // Wetlands
    {44, Races::HUMAN, 2, 15, 25, 1.0f},                             // Redridge Mountains
    {10, Races::HUMAN, 2, 18, 30},                                   // Duskwood
    {331, Races::NIGHT_ELF | Races::ORC | Races::TROLL, 2, 18, 30},  // Ashenvale
    {267, Races::UNDEAD | Races::HUMAN, 2, 20, 30},                  // Hillsbrad Foothills
    {406, Races::ORC | Races::TAUREN, 2, 15, 27},                    // Stonetalon Mountains
    {400, Races::TAUREN, 2, 25, 35},                                 // Thousand Needles
    {45, Races::DWARF | Races::HUMAN, 2, 30, 40},                    // Arathi Highlands
    {3, Races::DWARF, 2, 35, 45},                                    // Badlands
    // Tier 3
    {33, Races::TROLL, 3, 30, 45},       // Stranglethorn Vale
    {47, Races::TROLL, 3, 40, 50},       // The Hinterlands
    {357, Races::TAUREN, 3, 40, 50},     // Feralas
    {405, Races::TAUREN, 3, 30, 40},     // Desolace
    {28, Races::UNDEAD, 3, 51, 58},      // Western Plaguelands
    {361, Races::NIGHT_ELF, 3, 48, 55},  // Felwood
    {618, Races::NIGHT_ELF, 3, 53, 60},  // Winterspring
    {51, Races::DWARF, 3, 43, 50},       // Searing Gorge
    {46, Races::DWARF, 3, 50, 58},       // Burning Steppes
}};

// The zone's first row tied to the race (a row without races, a zone's content offset, is none); none: null
inline ZoneTie const* TieOf(std::uint32_t zone, std::uint8_t race)
{
    std::uint32_t const bit = RaceBit(race);
    for (ZoneTie const& tie : ZONE_TIES)
        if (tie.zone == zone && bit && (tie.races & bit))
            return &tie;
    return nullptr;
}

// The bias' share by the bot's level: 1 up to the band's top (the user, 2026-12-14: a race keeps to its zone through
// the zone's levels; it faded from the band's start before), then down in a line to 0 at raceFadeLevels above it.
// Level 0 (unknown): 1
inline float ZoneFade(ZoneTie const& tie, std::uint8_t level, Numbers const& numbers)
{
    float const span = std::max(0.0f, numbers.raceFadeLevels);
    if (level <= tie.bandHigh)
        return 1.0f;
    if (span <= 0.0f)
        return 0.0f;
    return std::clamp((static_cast<float>(tie.bandHigh) + span - static_cast<float>(level)) / span, 0.0f, 1.0f);
}

// The row's strength: its own (times raceZoneScale) or its tier's; 0 for a row with neither
inline float StrengthOf(ZoneTie const& tie, Numbers const& numbers)
{
    if (tie.strength != 0.0f)
        return tie.strength * numbers.raceZoneScale;
    return tie.tier >= 1 && tie.tier <= numbers.raceBias.size() ? numbers.raceBias[tie.tier - 1] : 0.0f;
}

// QT45c (QT.40), QT45d (QT.41): the zone's bias for the bot: 1 + each row's strength times its fade, over the zone's
// rows that apply to the bot's race, never below ZONE_BIAS_FLOOR; a zone without a row, a bot without a race for a race
// row, no zone: 1
inline float ZoneBiasIn(std::span<ZoneTie const> ties, std::uint32_t zone, std::uint8_t race, std::uint8_t level,
                        Numbers const& numbers)
{
    if (!zone)
        return 1.0f;
    std::uint32_t const bit = RaceBit(race);
    float factor = 1.0f;
    for (ZoneTie const& tie : ties)
        if (tie.zone == zone && (!tie.races || (bit && (tie.races & bit))))
            factor *= 1.0f + StrengthOf(tie, numbers) * ZoneFade(tie, level, numbers);
    return factor == 1.0f ? 1.0f : std::max(ZONE_BIAS_FLOOR, factor);
}

inline float ZoneBias(std::uint32_t zone, std::uint8_t race, std::uint8_t level, Numbers const& numbers)
{
    return ZoneBiasIn(ZONE_TIES, zone, race, level, numbers);
}

// The zone's factor on a move there: the unseen zone's, the explorer's, the race's and the zone's draw together
inline float ZoneFactor(std::uint32_t zone, float tripMinutes, bool unseen, Bot const& bot, Numbers const& numbers)
{
    return UnseenFactor(unseen, bot, numbers) * ExplorerFactor(tripMinutes, bot, numbers) *
           ZoneBias(zone, bot.race, bot.level, numbers) * DrawOf(numbers.draws, zone);
}

// The rate a far route earns from arrival: its worth over its minutes after the trip; 0 without a stay
inline float RateOf(float routeWorth, float routeMinutes, float tripMinutes)
{
    float const stay = routeMinutes - tripMinutes;
    return stay > 0.0f && routeWorth > 0.0f ? routeWorth / stay : 0.0f;
}

// A move to a far place: the rate its route earns from arrival (RateOf), the zone's content in worth
// (QuestFields::ZoneContents), the trip's minutes, whether the bot has not seen the zone, the zone (QT45c) and the zone
// the bot stands in (QT5a; 0: unknown, no bias)
struct Move
{
    float rate{0.0f};
    float content{0.0f};
    float tripMinutes{0.0f};
    bool unseen{false};
    std::uint32_t zone{0};
    std::uint32_t standZone{0};
};

struct MoveWorth
{
    float contentMinutes{0.0f};  // T: the minutes the content lasts at the rate, at most contentCapMinutes
    float countedTrip{0.0f};     // the trip's minutes as the bot counts them (CountedTrip)
    float zoneFactor{1.0f};      // QT5a: MoveFactor, the unseen zone's and the race biases'
    float explorer{1.0f};        // QT5a (QT.46 b): ExplorerFactor, for the choice among far places only
    float standBias{1.0f};       // QT5a: the standing zone's ZoneBias, the divisor of the destination's
    float draw{1.0f};            // planner-4 PW5: zoneFactor's zone draws, the destination's over the standing zone's
    float plainPerMinute{0.0f};  // QT5a: the worth per minute without the zone's factors (a night check's reading)
    float perMinute{0.0f};       // the move's worth per minute: plainPerMinute x zoneFactor
};

// QT45b (QT.38): the value a far place is picked by, with the bot's own factors and no search of its own: its worth
// (the taste is in its price) per minute of the trip as the bot counts it (CountedTrip) and the priced stay, times the
// zone's factor (ZoneFactor). The least curious bot that is no explorer, in a zone it has seen and not tied to its
// race, gets Route::StopValue's worth per minute of trip and stay. No worth or no minutes: 0
inline float PickValue(float worth, float tripMinutes, float stayMinutes, std::uint32_t zone, bool unseen,
                       Bot const& bot, Numbers const& numbers)
{
    float const minutes = CountedTrip(tripMinutes, bot, numbers) + std::max(0.0f, stayMinutes);
    if (worth <= 0.0f || minutes <= 0.0f)
        return 0.0f;
    return worth / minutes * ZoneFactor(zone, tripMinutes, unseen, bot, numbers);
}

// QT5a (QT.46): a move's factor against the stay: the unseen zone's and the destination's race bias over the standing
// zone's, so a zone counts the same seen from inside and from afar; the zone draws likewise (the destination's over
// the standing zone's). The explorer's factor is not in it (MoveWorth)
inline float MoveFactor(Move const& move, Bot const& bot, Numbers const& numbers)
{
    return UnseenFactor(move.unseen, bot, numbers) * ZoneBias(move.zone, bot.race, bot.level, numbers) /
           ZoneBias(move.standZone, bot.race, bot.level, numbers) * DrawOf(numbers.draws, move.zone) /
           DrawOf(numbers.draws, move.standZone);
}

// PLAN 3.2 point 10: a move is credited with the zone's whole content. Its worth per minute is the rate times
// T / (T + trip), T the minutes the content lasts at the rate (up to contentCapMinutes) and the trip as the bot counts
// it, times the move's factor (MoveFactor). Three hours of content and the whole trip counted: a trip of 10 / 30 / 60
// minutes gives 0.95 / 0.86 / 0.75 of the rate. No rate or no content: no worth. QT5a (QT.46 b): the explorer's factor
// is given beside the worth, for the choice among the far places (AddFarRoute), not in the worth against the stay
inline MoveWorth WorthOfMove(Move const& move, Bot const& bot, Numbers const& numbers)
{
    MoveWorth worth;
    worth.countedTrip = CountedTrip(move.tripMinutes, bot, numbers);
    worth.zoneFactor = MoveFactor(move, bot, numbers);
    worth.explorer = ExplorerFactor(move.tripMinutes, bot, numbers);
    worth.standBias = ZoneBias(move.standZone, bot.race, bot.level, numbers);
    worth.draw = DrawOf(numbers.draws, move.zone) / DrawOf(numbers.draws, move.standZone);
    if (move.rate <= 0.0f || move.content <= 0.0f)
        return worth;
    worth.contentMinutes = std::min(move.content / move.rate, numbers.contentCapMinutes);
    if (worth.contentMinutes <= 0.0f)
        return worth;
    worth.plainPerMinute = move.rate * worth.contentMinutes / (worth.contentMinutes + worth.countedTrip);
    worth.perMinute = worth.plainPerMinute * worth.zoneFactor;
    return worth;
}
}  // namespace FarTaste
}  // namespace Planner

#endif
