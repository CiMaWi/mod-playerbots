/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Questing-3 QT45b (decisions QT.33, QT.35, QT.36, QT.38): the mix harness, where bots go at a start zone's end.
//   quest-mix-selftest [<repo> <dbc> <graph> --fixture <file> [--gates <dir>] [--givers <file>] [--bots N]
//                       [--threads N] [--detail 1] [--skills <file>]]
// Without arguments: a made world of numbers, which asserts the arms (each of QT.36's numbers at half and double its
// distance from "no effect", every taste at 1), the destination rule (the far route whose move is worth the most per
// minute, FarTaste::WorthOfMove) and the table's tally. With a fixture (`playerbots planner benchfixture`'s file, as
// the route bench reads it) and the travel graph: per start zone N bots (200; split over the races that start there)
// at level 12 at the zone's main town, every quest given in the start zone that their race and class may take
// rewarded, an empty log, only the start zone seen, traits drawn as the server draws them (TraitRules::Roll, version
// 1). Each bot's route is built with 4 far places picked by its own factors (QT.38; GoalRoute::Depth::farPlaces,
// taste, zones); the near route must be the one built without the far lane. Its destination is the planner's
// comparison as PLAN 3.2 point 5 has it (QT3 builds it): the far route whose move is worth the most per minute
// (FarTaste::WorthOfMove) when that beats the near route's worth per minute by the bot's margin, else the
// near route's first stop; the zone of either (NodeZones). Questing-3 QT5a: the comparison is the planner's own,
// Goals::ReplanDecision with the near route current at the bot's own margin (Moves). Printed per arm: where the bots of
// each race go, the share that does not take the nearest zone (the zone other than the start zone whose nearest giver
// of a quest the bot may take there is the fewest travel minutes away, by the bot's own search), each zone's share of
// all bots (one level band: all are level 12), the share that moves far, and how often the far places picked lie in the
// nearest zones.
// --gates: the portal links' gates as the server's loader sets them (tests/PortalGateFiles.h); without it every portal
// is open to both sides at every level, which makes far zones a few minutes away. --detail 1: per bot, the first
// arm's near route, far routes and nearest zones, with the legs of each trip. --givers: a world export of each quest
// giver's and ender's faction template (entry, faction): the fixture's places get the hostility of the gather's
// QT45b fix (PlannerIndexes.h HostileSidesOf, from Faction.dbc's base standings), for a fixture gathered before it
// Northrend zones are printed by kind (map 571), never by name. QT45c (QT.40): the arms above run without the race
// bias; more arms add it at its first values (also with every taste at 1), its tiers' shares and its fade at half and
// double. Printed per arm: how often the bots of each start zone go to a zone tied to their race (any tier, tier 1);
// once: each tied zone's level band beside its quests' levels in the fixture. Planner-2 PT3: a world export of each
// quest's required skill (quest_template_addon: ID, RequiredSkillID, RequiredSkillPoints), tests/fixtures/
// quest-skills.tsv unless --skills names another. The take model (QuestTakeFixture.h) has no skill rule and the mix's
// bots have no profession, so the server's rule (Player::SatisfyQuestSkill: the skill's base value at least the
// points) leaves out every quest that asks for points; without it a profession's talk quest on another continent, open
// at every level, drew far moves there
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "ClassQuestJoin.h"
#include "FarTaste.h"
#include "GoalRoute.h"
#include "NodeZones.h"
#include "PlannerIndexes.h"
#include "PlannerRouteCost.h"
#include "PortalGateFiles.h"
#include "QuestBenchFixture.h"
#include "QuestExecRules.h"
#include "QuestTakeFixture.h"
#include "TraitRules.h"
#include "TravelGraphSql.h"

using namespace Planner;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::printf("FAIL: %s\n", what.c_str());
    }
}

constexpr std::uint32_t NORTHREND_MAP = 571;  // sealed: its zones are printed by kind
constexpr std::size_t FAR_PLACES = 4;         // QT.38: about 4 far places are tried
constexpr std::uint8_t LEVEL = 12;            // the start zones' end (QT45, Unclear 2)
constexpr std::uint32_t TRAIT_VERSION = 1;    // the server's first trait version (BotTraitMgr)

// --- The arms: QT.36's first numbers, every taste at 1, and each number at half and double its distance from "no
// effect" (QT45, Unclear 6). An arm that changes only the content cap ranks the first arm's far routes again. QT45c:
// these arms have no race bias (QT45b's table); the race bias' arms follow them

struct Arm
{
    std::string name;
    FarTaste::Numbers numbers;
    bool rebuild{true};
    bool full{false};  // printed per race and with every zone's share
};

std::vector<Arm> Arms()
{
    FarTaste::Numbers const first = FarTaste::NoZoneBias(FarTaste::FIRST_NUMBERS);
    FarTaste::Numbers const biased = FarTaste::FIRST_NUMBERS;
    FarTaste::Numbers flatBiased = FarTaste::Flat(biased);
    flatBiased.raceBias = biased.raceBias;
    flatBiased.raceZoneScale = biased.raceZoneScale;
    std::vector<Arm> arms{{"first numbers", first, true, true},
                          {"every taste at 1", FarTaste::Flat(first), true, true}};
    auto const add = [&arms](FarTaste::Numbers const& base, std::string const& name, auto change, bool rebuild = true)
    {
        for (float const by : {0.5f, 2.0f})
        {
            FarTaste::Numbers numbers = base;
            change(numbers, by);
            arms.push_back({name + (by < 1.0f ? " half" : " double"), numbers, rebuild});
        }
    };
    add(first, "taste spread", [](FarTaste::Numbers& n, float by) { n.spread *= by; });
    add(first, "taste limits",
        [](FarTaste::Numbers& n, float by)
        {
            n.tasteLow = 1.0f - (1.0f - n.tasteLow) * by;
            n.tasteHigh = 1.0f + (n.tasteHigh - 1.0f) * by;
        });
    add(first, "curiosity's trip saving",
        [](FarTaste::Numbers& n, float by) { n.curiousTripShare = 1.0f - (1.0f - n.curiousTripShare) * by; });
    add(first, "unseen zone bonus", [](FarTaste::Numbers& n, float by) { n.unseenBonus *= by; });
    add(first, "explorer's far bonus", [](FarTaste::Numbers& n, float by) { n.explorerBonus *= by; });
    add(first, "explorer's full distance", [](FarTaste::Numbers& n, float by) { n.explorerFullMinutes *= by; });
    add(first, "content cap", [](FarTaste::Numbers& n, float by) { n.contentCapMinutes *= by; }, false);
    arms.push_back({"race bias", biased, true, true});
    arms.push_back({"every taste at 1, race bias", flatBiased, true, true});
    add(biased, "race bias",
        [](FarTaste::Numbers& n, float by)
        {
            for (float& bias : n.raceBias)
                bias *= by;
            n.raceZoneScale *= by;
        });
    add(biased, "race fade", [](FarTaste::Numbers& n, float by) { n.raceFadeLevels *= by; });
    return arms;
}

std::string NumbersText(FarTaste::Numbers const& n)
{
    char text[256];
    std::snprintf(text, sizeof(text),
                  "spread %.2f, limits %.2f-%.2f, trip share of the most curious %.0f %%, unseen +%.0f %%, explorer "
                  "+%.0f %% from %.0f min, content cap %.0f min, race bias +%.0f / %.0f / %.0f %% fading over %.0f "
                  "levels",
                  n.spread, n.tasteLow, n.tasteHigh, n.curiousTripShare * 100.0f, n.unseenBonus * 100.0f,
                  n.explorerBonus * 100.0f, n.explorerFullMinutes, n.contentCapMinutes, n.raceBias[0] * 100.0f,
                  n.raceBias[1] * 100.0f, n.raceBias[2] * 100.0f, n.raceFadeLevels);
    return text;
}

// --- The destination rule: of a bot's far routes, the one whose move is worth the most per minute

struct FarOption
{
    std::uint32_t zone{0};
    std::uint32_t mapId{0};
    float trip{0.0f};
    float worth{0.0f};
    float minutes{0.0f};
    std::uint32_t node{0};  // the far route's first stop (graph node id)
    std::string stops{};    // --detail: the route's first stops' needs (Mix::StopsText)
};

constexpr std::size_t NO_OPTION = static_cast<std::size_t>(-1);

std::size_t BestMove(std::vector<FarOption> const& options, FarTaste::Bot const& bot, FarTaste::Numbers const& numbers,
                     std::vector<QuestFields::ZoneWorth> const& contents, std::span<std::uint32_t const> seen,
                     FarTaste::MoveWorth* bestOut = nullptr)
{
    std::size_t best = NO_OPTION;
    FarTaste::MoveWorth bestWorth;
    for (std::size_t k = 0; k < options.size(); ++k)
    {
        FarOption const& option = options[k];
        FarTaste::Move move;
        move.rate = FarTaste::RateOf(option.worth, option.minutes, option.trip);
        move.content = QuestFields::ContentOf(contents, option.zone);
        move.tripMinutes = option.trip;
        move.unseen = option.zone && !std::binary_search(seen.begin(), seen.end(), option.zone);
        move.zone = option.zone;
        FarTaste::MoveWorth const worth = FarTaste::WorthOfMove(move, bot, numbers);
        if (worth.perMinute > bestWorth.perMinute)
        {
            best = k;
            bestWorth = worth;
        }
    }
    if (bestOut)
        *bestOut = bestWorth;
    return best;
}

// --- The tally: one bot's outcome in one arm

// The zone of a far place among the zones with content by their nearest giver's trip (Mix::ZoneTrips): the start
// zone, the nearest, the 2nd, the 3rd, later or none of them, a node without a zone
enum Rank : std::uint8_t
{
    RANK_START,
    RANK_1,
    RANK_2,
    RANK_3,
    RANK_LATER,
    RANK_NONE,
    RANKS
};

struct Outcome
{
    std::uint32_t destZone{0};  // 0: no route
    std::uint32_t destMap{0};
    bool moved{false};         // the destination is a far route's
    std::uint32_t nearest{0};  // the nearest zone other than the start zone (Mix::ZoneTrips); 0: none
    std::uint32_t nearestMap{0};
    std::uint32_t nearestOpen{0};  // the nearest zone that is not a city (IsCity); 0: none
    std::uint32_t nearestOpenMap{0};
    std::array<std::uint8_t, FAR_PLACES> ranks{};
    std::uint8_t places{0};
    bool nearDiffers{false};  // the first arm only: the near route with the far lane is not the one without
};

struct Key
{
    std::uint32_t zone{0};
    std::uint32_t mapId{0};
    bool operator<(Key const& other) const { return zone != other.zone ? zone < other.zone : mapId < other.mapId; }
    bool operator==(Key const& other) const = default;
};

// --- Questing-3 QT5a: the planner's own rule between staying and moving, and the arrival chain

// The weights whose margin (Goals::ReplanMargin) is `margin`: patience alone, drive neutral
Goals::Weights MarginWeights(float margin)
{
    Goals::Weights weights;
    weights.patience = (margin / Goals::REPLAN_MARGIN - 1.0f) / Goals::PATIENCE_MARGIN_SPAN;
    return weights;
}

// Whether the bot leaves its near route (worth `nearRate` a minute over `nearMinutes`) for the best far route (its
// move's worth a minute over the content's and the counted trip's minutes, as GoalModel's AddFarRoute offers it): the
// planner's ReplanDecision with the near route current and the bot's margin (QT5a: so also after an arrival); without
// `margin`, ApplyPlan's pick of the ranking's front (the state before QT5a after an arrival)
bool Moves(float nearRate, float nearMinutes, float farRate, float farMinutes, Goals::Weights const& weights,
           bool margin)
{
    if (farRate <= 0.0f)
        return false;
    if (!margin)
        return farRate > nearRate;
    Goals::Option near;
    near.kind = Goals::GoalKind::Quest;
    near.targetType = Goals::TargetType::Route;
    near.valuePerMinute = nearRate;
    near.minutes = std::max(nearMinutes, Goals::MIN_OPTION_MINUTES);
    Goals::Option far = near;
    far.target = 1;
    far.valuePerMinute = farRate;
    far.minutes = std::max(farMinutes, Goals::MIN_OPTION_MINUTES);
    Goals::Ranked ranked;
    ranked.ok = true;
    ranked.options = farRate > nearRate ? std::vector<Goals::Option>{far, near} : std::vector<Goals::Option>{near, far};
    Goals::ReplanInput in;
    in.current = {Goals::GoalKind::Quest, 0, nearRate, false, false, Goals::TargetType::Route};
    in.fresh = &ranked;
    in.delta.situation = true;
    in.weights = weights;
    Goals::Replan const replan = Goals::ReplanDecision(in);
    return replan.verdict == Goals::ReplanVerdict::Switch && replan.chosen && replan.chosen->target != 0;
}

// Where the bot stands and what its plan there offers: its near route and each far route's move
struct FarMoveAt
{
    Key to;
    std::uint32_t node{0};  // the far stop (graph node id)
    float perMinute{0.0f};
    float minutes{0.0f};      // the content's and the counted trip's
    float explorer{1.0f};     // the explorer's factor, AddFarRoute's choice only (QT.46 b)
    bool unseenBonus{false};  // the zone is unseen and the bot's curiosity counts it more (FarTaste::UnseenFactor)
};

struct Stand
{
    Key at;
    float nearRate{0.0f};
    float nearMinutes{0.0f};
    std::vector<FarMoveAt> far;
};

constexpr std::size_t CHAIN_MOVES = 4;

struct ChainLeg
{
    Key from;
    Key to;
    float stay{0.0f};
    float move{0.0f};
    bool unseen{false};  // the zone moved to was unseen and counted more for it
};

struct Chain
{
    std::vector<ChainLeg> legs;
    bool back{false};        // a move straight back to the zone the move before left, that move not to an unseen zone
    bool backUnseen{false};  // such a move back after a move to an unseen zone (its curiosity's bonus, spent once)
    bool loop{false};        // a move (zone to zone) made twice
};

// The stand at a node (0: where the bot starts) with these zones seen (sorted)
using StandAt = std::function<Stand(std::uint32_t node, std::vector<std::uint32_t> const& seen)>;

// The arrival chain (QT5a's invariant): the bot decides where it starts; each move puts it at the far stop's node
// with the zone seen, where it decides again, up to CHAIN_MOVES moves. The first decision weighs the best move (the
// highest worth a minute times the explorer's factor, AddFarRoute's pick) against the running near route by the
// margin; `marginOnArrival` false is the state before QT5a, where after an arrival nothing was current and the higher
// worth won
Chain RunChain(StandAt const& standAt, std::uint32_t startZone, Goals::Weights const& weights, bool marginOnArrival)
{
    Chain chain;
    std::vector<std::uint32_t> seen{startZone};
    std::uint32_t node = 0;
    while (chain.legs.size() < CHAIN_MOVES)
    {
        Stand const stand = standAt(node, seen);
        FarMoveAt const* best = nullptr;
        for (FarMoveAt const& move : stand.far)
            if (move.perMinute > 0.0f && (!best || move.perMinute * move.explorer > best->perMinute * best->explorer))
                best = &move;
        bool const margin = chain.legs.empty() || marginOnArrival;
        if (!best || !Moves(stand.nearRate, stand.nearMinutes, best->perMinute, best->minutes, weights, margin))
            break;
        bool const unseen = best->to.zone && !std::binary_search(seen.begin(), seen.end(), best->to.zone);
        ChainLeg const leg{stand.at, best->to, stand.nearRate, best->perMinute, best->unseenBonus};
        bool const back = !chain.legs.empty() && leg.to == chain.legs.back().from;
        chain.back = chain.back || (back && !chain.legs.back().unseen);
        chain.backUnseen = chain.backUnseen || (back && chain.legs.back().unseen);
        for (ChainLeg const& done : chain.legs)
            chain.loop = chain.loop || (done.from == leg.from && done.to == leg.to);
        chain.legs.push_back(leg);
        if (chain.loop)
            break;
        node = best->node;
        if (unseen)
            seen.insert(std::upper_bound(seen.begin(), seen.end(), best->to.zone), best->to.zone);
    }
    return chain;
}

// QT5a: a made world of zones, each with its stay's rate. At a node (a zone's id; 0: the start zone) the near route
// earns the zone's rate and each other zone is a far move at that zone's rate, priced by FarTaste::WorthOfMove as
// PriceMoves prices it (the first numbers, three hours of content and more). `rulesBC` false prices as before QT.46:
// no standing zone (the destination's bias alone) and the explorer's factor in the worth
StandAt MadeWorldAt(std::vector<std::pair<std::uint32_t, float>> const& rates, std::uint32_t start,
                    FarTaste::Bot const& bot, float tripMinutes, bool rulesBC)
{
    return [rates, start, bot, tripMinutes, rulesBC](std::uint32_t node, std::vector<std::uint32_t> const& seen)
    {
        std::uint32_t const at = node ? node : start;
        Stand stand;
        stand.at = {at, 0};
        stand.nearMinutes = 16.0f;
        for (auto const& [zone, rate] : rates)
        {
            if (zone == at)
            {
                stand.nearRate = rate;
                continue;
            }
            bool const unseen = !std::binary_search(seen.begin(), seen.end(), zone);
            FarTaste::MoveWorth const worth = FarTaste::WorthOfMove({.rate = rate,
                                                                     .content = rate * 1000.0f,
                                                                     .tripMinutes = tripMinutes,
                                                                     .unseen = unseen,
                                                                     .zone = zone,
                                                                     .standZone = rulesBC ? at : 0},
                                                                    bot, FarTaste::FIRST_NUMBERS);
            stand.far.push_back({{zone, 0},
                                 zone,
                                 rulesBC ? worth.perMinute : worth.perMinute * worth.explorer,
                                 worth.contentMinutes + worth.countedTrip,
                                 rulesBC ? worth.explorer : 1.0f,
                                 FarTaste::UnseenFactor(unseen, bot, FarTaste::FIRST_NUMBERS) > 1.0f});
        }
        return stand;
    };
}

// The chains of one bot: at its own margin, at 10, 25 and 60 %, and without rule A at its own margin
constexpr std::size_t CHAIN_RULES = 5;
constexpr std::array<char const*, CHAIN_RULES> CHAIN_RULE_NAMES = {
    "own margin", "margin 10 %", "margin 25 %", "margin 60 %", "without rule A (own margin, none after arrival)"};

// The cities (the eight capitals, the two neutral ones): they hold quests and count as places, but the table also reads
// the nearest zone and the destinations without them, since a city is no questing zone to move to
constexpr std::array<std::uint32_t, 10> CITY_ZONES = {1497, 1519, 1537, 1637, 1638, 1657, 3487, 3557, 3703, 4395};

bool IsCity(std::uint32_t zone) { return std::find(CITY_ZONES.begin(), CITY_ZONES.end(), zone) != CITY_ZONES.end(); }

struct Tally
{
    std::size_t bots{0};
    std::size_t none{0};
    std::size_t moved{0};
    std::size_t notNearest{0};
    std::size_t notNearestOpen{0};  // among the bots whose destination is not a city: not the nearest zone not a city
    std::size_t openBots{0};        // the bots whose destination is a zone that is not a city
    std::map<Key, std::size_t> dest;
    std::map<Key, std::size_t> destOpen;  // the destinations that are not cities
    std::map<Key, std::size_t> nearest;
    std::map<Key, std::size_t> nearestOpen;
    std::array<std::size_t, RANKS> ranks{};
    std::size_t places{0};

    void Add(Outcome const& outcome)
    {
        ++bots;
        if (!outcome.destZone)
            ++none;
        else
            ++dest[{outcome.destZone, outcome.destMap}];
        moved += outcome.moved ? 1 : 0;
        if (outcome.nearest)
            ++nearest[{outcome.nearest, outcome.nearestMap}];
        if (outcome.destZone && outcome.destZone != outcome.nearest)
            ++notNearest;
        if (outcome.nearestOpen)
            ++nearestOpen[{outcome.nearestOpen, outcome.nearestOpenMap}];
        if (outcome.destZone && !IsCity(outcome.destZone))
        {
            ++openBots;
            ++destOpen[{outcome.destZone, outcome.destMap}];
            notNearestOpen += outcome.destZone != outcome.nearestOpen ? 1 : 0;
        }
        for (std::size_t k = 0; k < outcome.places; ++k)
            ++ranks[outcome.ranks[k]];
        places += outcome.places;
    }

    Key Top(std::map<Key, std::size_t> const& counts) const
    {
        Key top;
        std::size_t most = 0;
        for (auto const& [key, count] : counts)
            if (count > most)
            {
                top = key;
                most = count;
            }
        return top;
    }

    // The effective number of zones, 1 / sum of the squared shares: 1 when all go to one zone, n when n zones get
    // the same share
    float Effective() const
    {
        std::size_t moved = bots - none;
        if (!moved)
            return 0.0f;
        double sum = 0.0;
        for (auto const& [key, count] : dest)
            sum += std::pow(static_cast<double>(count) / moved, 2.0);
        return sum > 0.0 ? static_cast<float>(1.0 / sum) : 0.0f;
    }
};

float Percent(std::size_t part, std::size_t whole)
{
    return whole ? 100.0f * static_cast<float>(part) / static_cast<float>(whole) : 0.0f;
}

// --- Names: the old world's and Outland's zones by name, Northrend's by kind

std::map<std::uint32_t, char const*> const ZONE_NAMES = {{1, "Dun Morogh"},
                                                         {3, "Badlands"},
                                                         {4, "Blasted Lands"},
                                                         {8, "Swamp of Sorrows"},
                                                         {10, "Duskwood"},
                                                         {11, "Wetlands"},
                                                         {12, "Elwynn Forest"},
                                                         {14, "Durotar"},
                                                         {15, "Dustwallow Marsh"},
                                                         {16, "Azshara"},
                                                         {17, "The Barrens"},
                                                         {28, "Western Plaguelands"},
                                                         {33, "Stranglethorn Vale"},
                                                         {36, "Alterac Mountains"},
                                                         {38, "Loch Modan"},
                                                         {40, "Westfall"},
                                                         {41, "Deadwind Pass"},
                                                         {44, "Redridge Mountains"},
                                                         {45, "Arathi Highlands"},
                                                         {46, "Burning Steppes"},
                                                         {47, "The Hinterlands"},
                                                         {51, "Searing Gorge"},
                                                         {85, "Tirisfal Glades"},
                                                         {130, "Silverpine Forest"},
                                                         {139, "Eastern Plaguelands"},
                                                         {141, "Teldrassil"},
                                                         {148, "Darkshore"},
                                                         {215, "Mulgore"},
                                                         {267, "Hillsbrad Foothills"},
                                                         {331, "Ashenvale"},
                                                         {357, "Feralas"},
                                                         {361, "Felwood"},
                                                         {400, "Thousand Needles"},
                                                         {405, "Desolace"},
                                                         {406, "Stonetalon Mountains"},
                                                         {440, "Tanaris"},
                                                         {490, "Un'Goro Crater"},
                                                         {493, "Moonglade"},
                                                         {618, "Winterspring"},
                                                         {1377, "Silithus"},
                                                         {1497, "Undercity"},
                                                         {1519, "Stormwind City"},
                                                         {1537, "Ironforge"},
                                                         {1637, "Orgrimmar"},
                                                         {1638, "Thunder Bluff"},
                                                         {1657, "Darnassus"},
                                                         {3430, "Eversong Woods"},
                                                         {3433, "Ghostlands"},
                                                         {3483, "Hellfire Peninsula"},
                                                         {3487, "Silvermoon City"},
                                                         {3518, "Nagrand"},
                                                         {3519, "Terokkar Forest"},
                                                         {3520, "Shadowmoon Valley"},
                                                         {3521, "Zangarmarsh"},
                                                         {3522, "Blade's Edge Mountains"},
                                                         {3523, "Netherstorm"},
                                                         {3524, "Azuremyst Isle"},
                                                         {3525, "Bloodmyst Isle"},
                                                         {3557, "The Exodar"},
                                                         {3703, "Shattrath City"},
                                                         {4080, "Isle of Quel'Danas"}};

class Names
{
public:
    std::string Of(Key const& key)
    {
        if (!key.zone)
            return "none";
        if (key.mapId == NORTHREND_MAP)
        {
            auto const [it, added] = _northrend.emplace(key.zone, _northrend.size() + 1);
            return "Northrend zone " + std::to_string(it->second);
        }
        auto const name = ZONE_NAMES.find(key.zone);
        return name != ZONE_NAMES.end() ? std::string(name->second) : "zone " + std::to_string(key.zone);
    }

private:
    std::map<std::uint32_t, std::size_t> _northrend;
};

// --- The made world: numbers only

void MadeWorld()
{
    std::vector<Arm> const arms = Arms();
    Check(arms.size() == 22 && arms[0].name == "first numbers" && arms[1].numbers.spread == 0.0f,
          "arms: the first numbers, every taste at 1, 7 numbers at half and double, the race bias (also with every "
          "taste at 1) and its 2 numbers at half and double");
    FarTaste::Bot const anyBot{.guid = 4711, .curiosity = 0.7f, .explorer = false};
    bool flat = true;
    for (std::uint32_t zone = 1; zone < 500; ++zone)
        flat = flat && FarTaste::Taste(anyBot, zone, arms[1].numbers) == 1.0f;
    Check(flat, "arms: with every taste at 1 no zone's taste differs from 1");

    // PY20: the take model refuses what FillTakeable refuses before it asks the game (level 20: grey up to 13)
    QuestIndex takes;
    takes.quests.resize(3);
    for (std::uint32_t i = 0; i < 3; ++i)
        takes.quests[i].id = i + 1;
    takes.quests[0].level = 13;
    takes.quests[1].level = 20;
    takes.quests[1].worldState = true;
    takes.quests[2].level = 14;
    Check(TakeFixture::Answer(takes, 1, 1, 20, {}, {}) == std::vector<std::uint32_t>{3},
          "takes: no grey quest and no event quest, the one above the grey line");
    auto const named = [&arms](std::string const& name) -> FarTaste::Numbers const&
    {
        for (Arm const& arm : arms)
            if (arm.name == name)
                return arm.numbers;
        return arms[0].numbers;
    };
    Check(named("taste limits half").tasteLow == 0.75f && named("taste limits double").tasteHigh == 2.0f &&
              named("curiosity's trip saving half").curiousTripShare == 0.75f &&
              named("curiosity's trip saving double").curiousTripShare == 0.0f &&
              named("unseen zone bonus double").unseenBonus == 0.6f &&
              named("explorer's full distance half").explorerFullMinutes == 30.0f &&
              named("content cap double").contentCapMinutes == 480.0f && named("content cap double").spread == 0.2f,
          "arms: half and double move each number's distance from no effect");
    bool unbiased = true;
    for (std::size_t a = 0; a < 16; ++a)
        unbiased = unbiased && arms[a].numbers.raceBias[0] == 0.0f && arms[a].numbers.raceBias[2] == 0.0f;
    Check(unbiased && named("race bias").raceBias[0] == 0.5f && named("race bias").spread == 0.2f &&
              named("every taste at 1, race bias").spread == 0.0f &&
              named("every taste at 1, race bias").raceBias[1] == 0.35f &&
              named("race bias half").raceBias[0] == 0.25f && named("race bias double").raceBias[2] == 0.4f &&
              named("race bias half").raceZoneScale == 0.5f && named("race bias double").raceZoneScale == 2.0f &&
              named("race bias").raceZoneScale == 1.0f && arms[0].numbers.raceZoneScale == 0.0f &&
              named("race fade half").raceFadeLevels == 5.0f && named("race fade double").raceBias[0] == 0.5f,
          "arms: QT45b's arms without the race bias; the race bias' arms at its first values, half and double");
    bool reuse = true;
    for (Arm const& arm : arms)
        reuse = reuse && arm.rebuild == (arm.name.rfind("content cap", 0) != 0);
    Check(reuse, "arms: only the content cap's arms rank the first arm's far routes again");

    // A near zone with little content against a far one with much: the far one wins with the content cap of 4 h,
    // the near one with 2 h (rate 10 a minute; a neutral bot counts 75 % of the trip)
    std::vector<FarOption> const options{{1, 0, 10.0f, 300.0f, 40.0f}, {2, 0, 60.0f, 300.0f, 90.0f}};
    std::vector<QuestFields::ZoneWorth> const contents{{1, 300.0f}, {2, 3000.0f}};
    std::vector<std::uint32_t> const seen{1, 2};
    FarTaste::Bot const neutral{.guid = 1, .curiosity = 0.0f, .explorer = false};
    Check(BestMove(options, neutral, arms[0].numbers, contents, seen) == 1 &&
              BestMove(options, neutral, named("content cap half"), contents, seen) == 0,
          "destination: the zone's content counts up to the cap (far zone at 4 h, near zone at 2 h)");
    // A dwarf at level 12 between Loch Modan (rate 10 a minute) and Westfall (11): Westfall without the race bias,
    // Loch Modan with it (1 + 0.5 x 0.9)
    std::vector<FarOption> const tied{{38, 0, 10.0f, 300.0f, 40.0f}, {40, 0, 10.0f, 330.0f, 40.0f}};
    std::vector<QuestFields::ZoneWorth> const tiedContents{{38, 3000.0f}, {40, 3000.0f}};
    std::vector<std::uint32_t> const tiedSeen{38, 40};
    FarTaste::Bot const dwarf{.guid = 1, .curiosity = 0.0f, .explorer = false, .race = 3, .level = LEVEL};
    Check(BestMove(tied, dwarf, arms[0].numbers, tiedContents, tiedSeen) == 1 &&
              BestMove(tied, dwarf, named("race bias"), tiedContents, tiedSeen) == 0,
          "destination: the race bias draws a dwarf to Loch Modan, which pays a little less");

    // The user, 2026-12-14 (zone balance): a zone draws by its mobs per player over the mean of the sized zones that
    // hold anyone (here 2,400 mobs, 60 players: 40), within the cap; an empty zone counts one player; a zone under
    // ZONE_SIZE_MIN (a city) has no draw. The draw multiplies the far pick's zone factor and the move's factor
    std::vector<FarTaste::ZoneLoad> const loads{{1, 1000, 10}, {2, 1000, 30}, {3, 1000, 0}, {4, 20, 5}, {5, 400, 20}};
    std::vector<FarTaste::ZoneDraw> const draws = FarTaste::ZoneDraws(loads);
    auto near = [](float a, float b) { return std::fabs(a - b) < 1e-3f; };
    Check(draws.size() == 4 && near(FarTaste::DrawOf(draws, 1), 2.0f) && near(draws[0].raw, 2.5f) &&
              near(FarTaste::DrawOf(draws, 2), 1000.0f / 30.0f / 40.0f) && near(FarTaste::DrawOf(draws, 3), 2.0f) &&
              near(FarTaste::DrawOf(draws, 4), 1.0f) && near(FarTaste::DrawOf(draws, 5), 0.5f) &&
              FarTaste::ZoneDraws(std::vector<FarTaste::ZoneLoad>{{1, 1000, 0}}).empty(),
          "zone draw: mobs per player over the mean, capped; an empty zone at the cap, a city none, no players none");
    FarTaste::Numbers drawn = arms[0].numbers;
    drawn.draws = draws;
    FarTaste::Move const toEmpty{.rate = 10.0f, .content = 3000.0f, .tripMinutes = 10.0f, .zone = 1, .standZone = 2};
    Check(near(FarTaste::ZoneFactor(1, 10.0f, false, neutral, drawn),
               2.0f * FarTaste::ZoneFactor(1, 10.0f, false, neutral, arms[0].numbers)) &&
              near(FarTaste::MoveFactor(toEmpty, neutral, drawn) /
                       FarTaste::MoveFactor(toEmpty, neutral, arms[0].numbers),
                   2.0f / (1000.0f / 30.0f / 40.0f)),
          "zone draw: it multiplies the far pick's zone factor, and a move's by the destination's over the stand's");
    Check(BestMove({}, neutral, arms[0].numbers, contents, seen) == NO_OPTION &&
              BestMove({{3, 0, 5.0f, 100.0f, 30.0f}}, neutral, arms[0].numbers, contents, seen) == NO_OPTION,
          "destination: no far route, or one in a zone without content, is no move");

    Tally tally;
    Outcome a;
    a.destZone = 40;
    a.nearest = 40;
    a.places = 2;
    a.ranks = {RANK_1, RANK_2, RANK_START, RANK_START};
    Outcome b = a;
    b.destZone = 44;
    Outcome c;
    c.nearest = 40;
    tally.Add(a);
    tally.Add(a);
    tally.Add(b);
    tally.Add(c);
    Check(tally.bots == 4 && tally.none == 1 && tally.notNearest == 1 && tally.dest.at({40, 0}) == 2 &&
              tally.Top(tally.dest) == Key{40, 0} && tally.ranks[RANK_1] == 3 && tally.places == 6 &&
              std::fabs(tally.Effective() - 1.8f) < 0.01f,
          "tally: destinations, the nearest zone's share and the effective number of zones");

    // QT5a: the arrival chain in a made world (MadeWorldAt), a level-12 human. From Elwynn (rate 50) the bot moves to
    // Westfall (100), the zone tied to its race (x2.3 at its level: content offset and race); Dustwallow Marsh (120, no
    // bias; Darkshore before the content offsets of 2026-12-14) earns more than Westfall's stay but less than Westfall
    // seen from afar. Without rule A (no margin after an arrival) it loops Westfall-Dustwallow-Westfall. With A alone
    // the bias counts only from afar, so at 10 % it still loops; with B (QT.46 a) the bot stays in Westfall at every
    // margin. An explorer between two zones 60 minutes apart, both earning 100: before C its factor (x1.3) is in the
    // worth and it loops at 10 and 25 %; with C (QT.46 b) it stays
    constexpr std::uint32_t S = 12;  // Elwynn Forest
    constexpr std::uint32_t X = 40;  // Westfall
    constexpr std::uint32_t Y = 15;  // Dustwallow Marsh
    FarTaste::Bot const human{.guid = 1, .curiosity = 0.0f, .explorer = false, .race = 1, .level = 12};
    std::vector<std::pair<std::uint32_t, float>> const westfall{{S, 50.0f}, {X, 100.0f}, {Y, 120.0f}};
    StandAt const before = MadeWorldAt(westfall, S, human, 4.0f, false);
    StandAt const made = MadeWorldAt(westfall, S, human, 4.0f, true);
    Chain const withoutA = RunChain(before, S, MarginWeights(0.25f), false);
    std::array<float, 3> constexpr MARGINS = {0.10f, 0.25f, 0.60f};
    std::array<Chain, 3> aAlone;
    std::array<Chain, 3> withBC;
    for (std::size_t i = 0; i < MARGINS.size(); ++i)
    {
        aAlone[i] = RunChain(before, S, MarginWeights(MARGINS[i]), true);
        withBC[i] = RunChain(made, S, MarginWeights(MARGINS[i]), true);
    }
    Check(std::fabs(Goals::ReplanMargin(MarginWeights(0.10f)) - 0.10f) < 1e-4f &&
              std::fabs(Goals::ReplanMargin(MarginWeights(0.25f)) - 0.25f) < 1e-4f &&
              std::fabs(Goals::ReplanMargin(MarginWeights(0.60f)) - 0.60f) < 1e-4f,
          "chain (QT5a): the margin weights give 10, 25 and 60 %");
    Check(
        withoutA.loop && withoutA.back && aAlone[0].back && aAlone[0].loop && !aAlone[1].back &&
            aAlone[1].legs.size() == 1 && aAlone[2].legs.size() == 1 && aAlone[1].legs[0].to == Key{X, 0},
        "chain (QT5a): without rule A the race's zone and a richer one loop; with A alone the bot stays in its race's "
        "zone at 25 and 60 %, at 10 % the one-sided bias still loops (QT.46's case, seen failing first)");
    bool ends = true;
    for (Chain const& chain : withBC)
        ends = ends && chain.legs.size() == 1 && chain.legs[0].to == Key{X, 0} && !chain.back && !chain.loop &&
               !chain.backUnseen;
    Check(ends,
          "chain (QT5a, QT.46 a): with the race bias counted over the standing zone's the bot moves to its "
          "race's zone and stays there at 10, 25 and 60 % (mutant: no divisor)");
    constexpr std::uint32_t P = 9001;
    constexpr std::uint32_t Q = 9002;
    FarTaste::Bot const explorer{.guid = 2, .curiosity = 0.0f, .explorer = true, .race = 1, .level = 12};
    std::vector<std::pair<std::uint32_t, float>> const pair{{P, 100.0f}, {Q, 100.0f}};
    StandAt const explorerBefore = MadeWorldAt(pair, P, explorer, 60.0f, false);
    StandAt const explorerMade = MadeWorldAt(pair, P, explorer, 60.0f, true);
    bool explorerEnds = true;
    for (float const margin : MARGINS)
        explorerEnds = explorerEnds && RunChain(explorerMade, P, MarginWeights(margin), true).legs.empty();
    Check(RunChain(explorerBefore, P, MarginWeights(0.10f), true).loop &&
              RunChain(explorerBefore, P, MarginWeights(0.25f), true).loop &&
              RunChain(explorerBefore, P, MarginWeights(0.60f), true).legs.empty() && explorerEnds,
          "chain (QT5a, QT.46 b): an explorer between two equal zones an hour apart loops at 10 and 25 % with its "
          "factor in the worth; with the factor in the choice only it stays at every margin (mutant: the factor in "
          "the worth)");
    std::printf("mix: made %zu arms\n", arms.size());
}

// --- The fixture run

struct World
{
    QuestIndex index;
    NodeTargets nodes;
};

World Built(BenchFixture::Fixture fixture)
{
    World world{QuestIndex::Build(std::move(fixture.gather)),
                NodeTargets::Build(std::move(fixture.nodeBuild), fixture.nodeRows, fixture.fieldSpawns)};
    QuestExec::MarkRefusals(world.index.quests);
    ClassQuests::JoinInto(world.index);
    return world;
}

// PT3: the quests a bot without a profession may not take, ascending: those whose required skill asks for points
// (Player::SatisfyQuestSkill: the skill's base value, 0 without the skill, at least the points). `skills` holds a line
// "quest skill points" per quest with a required skill; a header line is skipped. False when it cannot be read
bool SkillQuests(std::filesystem::path const& skills, std::vector<std::uint32_t>& quests)
{
    std::ifstream file(skills);
    if (!file)
        return false;
    std::string line;
    while (std::getline(file, line))
    {
        std::istringstream fields(line);
        std::uint32_t quest = 0;
        std::uint32_t skill = 0;
        std::uint32_t points = 0;
        if (fields >> quest >> skill >> points && skill && points)
            quests.push_back(quest);
    }
    std::sort(quests.begin(), quests.end());
    return true;
}

// --givers: the sides a giver of a faction with reputation does not serve, as the gather sets them since QT45b
// (GiverHostility), added to a fixture gathered before; a human and an orc warrior judge the sides as the server's.
// The places it marked; -1 when a file is missing
int MarkGiverSides(std::filesystem::path const& givers, std::filesystem::path const& dbcDir,
                   std::vector<QuestPlace>& places)
{
    std::ifstream file(givers);
    if (!file)
        return -1;
    std::map<std::uint32_t, std::uint32_t> templateOf;
    std::string line;
    while (std::getline(file, line))
    {
        std::istringstream fields(line);
        std::uint32_t entry = 0;
        std::uint32_t faction = 0;
        if (fields >> entry >> faction)
            templateOf[entry] = faction;
    }
    std::map<std::uint32_t, std::uint32_t> factionOf;
    for (auto const& record : TravelGraphSql::ReadDbc(dbcDir / "FactionTemplate.dbc"))
        if (record.size() > 1)
            factionOf[record[0]] = record[1];
    std::map<std::uint32_t, std::uint8_t> sidesOf;
    for (auto const& record : TravelGraphSql::ReadDbc(dbcDir / "Faction.dbc"))
    {
        if (record.size() <= 13 || static_cast<std::int32_t>(record[1]) < 0)  // no reputation
            continue;
        BaseReputation rows;
        for (std::size_t i = 0; i < BASE_REPUTATION_ROWS; ++i)
        {
            rows.raceMask[i] = record[2 + i];
            rows.classMask[i] = record[6 + i];
            rows.value[i] = static_cast<std::int32_t>(record[10 + i]);
        }
        sidesOf[record[0]] = HostileSidesOf(BaseStanding(rows, 1u, 1u), BaseStanding(rows, 2u, 1u));
    }
    if (templateOf.empty() || factionOf.empty() || sidesOf.empty())
        return -1;
    int marked = 0;
    for (QuestPlace& place : places)
    {
        auto const tmpl = place.isObject ? templateOf.end() : templateOf.find(place.entry);
        auto const faction = tmpl != templateOf.end() ? factionOf.find(tmpl->second) : factionOf.end();
        auto const sides = faction != factionOf.end() ? sidesOf.find(faction->second) : sidesOf.end();
        if (sides == sidesOf.end() || (place.hostileTo | sides->second) == place.hostileTo)
            continue;
        place.hostileTo |= sides->second;
        ++marked;
    }
    return marked;
}

bool ReadFile(std::filesystem::path const& path, std::string& bytes)
{
    std::ifstream file(path, std::ios::binary);
    if (!file)
        return false;
    bytes.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    return true;
}

// The eight start zones (PLAN QT45 point 4), each at its main town, with the races that start there
struct StartZone
{
    char const* name;
    std::uint32_t zone;
    std::uint32_t mapId;
    float x;
    float y;
    std::vector<std::uint8_t> races;
};

std::vector<StartZone> const START_ZONES = {
    {"Elwynn Forest", 12, 0, -9464.0f, 63.0f, {1}},            // Goldshire; human
    {"Dun Morogh", 1, 0, -5601.0f, -531.0f, {3, 7}},           // Kharanos; dwarf, gnome
    {"Teldrassil", 141, 1, 9856.0f, 966.0f, {4}},              // Dolanaar; night elf
    {"Azuremyst Isle", 3524, 530, -4128.0f, -12480.0f, {11}},  // Azure Watch; draenei
    {"Durotar", 14, 1, 330.0f, -4700.0f, {2, 8}},              // Razor Hill; orc, troll
    {"Mulgore", 215, 1, -2350.0f, -360.0f, {6}},               // Bloodhoof Village; tauren
    {"Tirisfal Glades", 85, 0, 2269.0f, 245.0f, {5}},          // Brill; undead
    {"Eversong Woods", 3430, 530, 9486.0f, -6830.0f, {10}},    // Falconwing Square; blood elf
};

char const* RaceName(std::uint8_t race)
{
    switch (race)
    {
        case 1:
            return "Human";
        case 2:
            return "Orc";
        case 3:
            return "Dwarf";
        case 4:
            return "Night Elf";
        case 5:
            return "Undead";
        case 6:
            return "Tauren";
        case 7:
            return "Gnome";
        case 8:
            return "Troll";
        case 10:
            return "Blood Elf";
        case 11:
            return "Draenei";
        default:
            return "?";
    }
}

// The classes a race may be in 3.3.5, the death knight left out (it starts elsewhere)
std::vector<std::uint8_t> ClassesOf(std::uint8_t race)
{
    switch (race)
    {
        case 1:
            return {1, 2, 4, 5, 8, 9};
        case 2:
            return {1, 3, 4, 7, 9};
        case 3:
            return {1, 2, 3, 4, 5};
        case 4:
            return {1, 3, 4, 5, 11};
        case 5:
            return {1, 4, 5, 8, 9};
        case 6:
            return {1, 3, 7, 11};
        case 7:
            return {1, 4, 8, 9};
        case 8:
            return {1, 3, 4, 5, 7, 8};
        case 10:
            return {2, 3, 4, 5, 8, 9};
        case 11:
            return {1, 2, 3, 5, 7, 8};
        default:
            return {1};
    }
}

std::uint8_t TeamOf(std::uint8_t race)
{
    return (race >= 1 && race <= 32 && (SIDE_RACE_MASKS[0] & (1u << (race - 1)))) ? 0 : 1;
}

Snapshot BotAt(std::uint64_t guid, std::uint8_t race, std::uint8_t cls, Place const& at)
{
    Snapshot bot;
    bot.bot = guid;
    bot.level = LEVEL;
    bot.race = race;
    bot.cls = cls;
    bot.team = TeamOf(race);
    bot.position = at;
    bot.noLogLimit = true;
    bot.route.position = {at.map, at.x, at.y, at.z};
    bot.route.team = bot.team;
    bot.route.level = LEVEL;
    bot.route.allowTransport = true;
    return bot;
}

std::string Canon(Goals::RoutePlan const& plan)
{
    std::ostringstream out;
    out << std::hexfloat;
    for (QuestOrder const& order : plan.orders)
    {
        out << static_cast<int>(order.word) << ' ' << order.mapId << ' ' << order.node << ' ' << order.walkMinutes
            << ' ' << order.minutes << ' ' << order.pricedMinutes << ' ' << order.worthPerMinute;
        for (QuestOrderNeed const& need : order.expected)
            out << " (" << need.quest << ' ' << need.objective << ' ' << need.credits << ')';
        out << '\n';
    }
    out << plan.worth << ' ' << plan.minutes << ' ' << plan.walkCalls << ' ' << plan.noWay;
    return out.str();
}

struct Mix
{
    TravelGraph const& graph;
    World const& world;
    NodeZones const& zones;
    std::vector<Arm> const& arms;
    bool detail{false};  // --detail: per bot, the first arm's near route, far options and nearest zones

    Key KeyOf(std::uint32_t nodeId) const
    {
        std::uint32_t const at = graph.IndexOfId(nodeId);
        if (at == TravelGraph::NO_NODE)
            return {};
        return {zones.ZoneOf(at), graph.GetNode(at).mapId};
    }

    Goals::RoutePlan Run(Snapshot const& bot, GoalRoute::Depth const& depth, NodeRoute::Meter* meter,
                         QuestFields::Pricing* pricing) const
    {
        NodeRoute::Search search = NodeSearch(graph, bot.route, RouteCostInputs{});
        Goals::Situation situation;
        Goals::Model const model = Goals::Prepare(bot, situation);
        RouteContext context;
        context.quests = &world.index;
        context.weights = Goals::RouteWeightsFor(model);
        context.deadly = [](Place const&, std::uint8_t, std::uint8_t) { return false; };
        if (pricing)
            *pricing = GoalRoute::PricingOf(bot, context, depth);
        return GoalRoute::Build(graph, world.nodes, search, bot, context, situation, {}, meter, depth);
    }

    // The zones other than the start zone with content for the bot (`contents`), by the travel minutes from the bot to
    // the nearest node of a giver there that its side can use (EnderUsable) of a quest it may take (Take::May with the
    // game's answer, as QuestFields::ZoneContents), nearest first: "the nearest zone"
    std::vector<std::pair<float, Key>> ZoneTrips(Snapshot const& bot, std::uint32_t startZone,
                                                 std::vector<QuestFields::ZoneWorth> const& contents,
                                                 Take::Facts const& facts,
                                                 std::map<Key, std::uint32_t>* nodes = nullptr) const
    {
        NodeRoute::Search const search = NodeSearch(graph, bot.route, RouteCostInputs{});
        TravelRoute::NodeCosts const costs = search(bot.position, TravelRoute::UNREACHED, {});
        std::vector<std::uint32_t> ids(facts.takeable.begin(), facts.takeable.end());
        std::sort(ids.begin(), ids.end());
        ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
        Take::Facts may = facts;
        may.eliteGroup = false;
        may.takeable = ids;
        std::uint8_t const team = SideOfRace(bot.race);
        std::map<Key, float> trips;
        for (std::uint32_t const id : ids)
        {
            QuestRecord const* quest = world.index.Find(id);
            if (!quest || Take::May(*quest, may))
                continue;
            for (std::uint32_t const at : quest->givers)
            {
                if (at >= world.index.places.size())
                    continue;
                QuestPlace const& place = world.index.places[at];
                if (!place.zoneId || !place.spawn || place.zoneId == startZone || !EnderUsable(place, team) ||
                    QuestFields::ContentOf(contents, place.zoneId) <= 0.0f)
                    continue;
                NodeTargetKind const kind = place.isObject ? NodeTargetKind::Object : NodeTargetKind::Creature;
                for (NodeMember const& member : world.nodes.NodesOf(kind, place.spawn))
                {
                    std::uint32_t const node = graph.IndexOfId(member.node);
                    if (node >= costs.seconds.size() || costs.seconds[node] >= TravelRoute::UNREACHED)
                        continue;
                    Key const key{place.zoneId, graph.GetNode(node).mapId};
                    float const minutes = costs.seconds[node] / QuestFields::SECONDS_PER_MINUTE;
                    auto const known = trips.find(key);
                    if (known == trips.end() || minutes < known->second)
                    {
                        trips[key] = minutes;
                        if (nodes)
                            (*nodes)[key] = node;
                    }
                }
            }
        }
        std::vector<std::pair<float, Key>> order;
        for (auto const& [key, trip] : trips)
            order.push_back({trip, key});
        std::sort(order.begin(), order.end(), [](auto const& x, auto const& y)
                  { return x.first != y.first ? x.first < y.first : x.second < y.second; });
        return order;
    }

    // --detail: the far route's first 3 stops' needs: each quest with its kind and its first givers' zone and
    // hostility (1: to the Alliance, 2: to the Horde), so a giver the bot's side cannot use shows
    std::string StopsText(Goals::RoutePlan const& route) const
    {
        std::ostringstream text;
        for (std::size_t k = 0; k < route.orders.size() && k < 3; ++k)
            for (QuestOrderNeed const& need : route.orders[k].expected)
            {
                text << (text.tellp() > 0 ? ", " : "") << need.quest
                     << (need.objective == ORDER_TAKE      ? " take"
                         : need.objective == ORDER_HAND_IN ? " hand-in"
                                                           : " field");
                if (QuestRecord const* quest = world.index.Find(need.quest))
                    for (std::size_t g = 0; g < quest->givers.size() && g < 2; ++g)
                        if (quest->givers[g] < world.index.places.size())
                        {
                            QuestPlace const& place = world.index.places[quest->givers[g]];
                            text << " [giver zone " << place.zoneId << " hostile " << int(place.hostileTo) << ']';
                        }
            }
        return text.str();
    }

    // --detail: each stop's zone and walk minutes, e.g. "12 (1.5 min), 40 (2.4 min)": where a route spends its time
    std::string ZonesText(Goals::RoutePlan const& route) const
    {
        std::ostringstream text;
        for (QuestOrder const& order : route.orders)
            text << (text.tellp() > 0 ? ", " : "") << KeyOf(order.node).zone << " (" << order.walkMinutes << " min)";
        return text.str();
    }

    // --detail: the legs of the bot's own route to a node (graph index), by kind and seconds, e.g. "walk 80 s,
    // transport 412 s"; what makes a trip short or long
    std::string LegsText(Snapshot const& bot, std::uint32_t node) const
    {
        TravelGraphNode const& to = graph.GetNode(node);
        TravelRoute::Request const request(bot.route, TravelRoute::Point{to.mapId, to.x, to.y, to.z});
        TravelRoute::Result const route =
            TravelRoute::Search(graph, request, TravelRoute::StuckEdges{}, TravelRoute::Params{});
        if (!route.ok)
            return "no route";
        std::ostringstream text;
        for (TravelRoute::Leg const& leg : route.legs)
        {
            text << (text.tellp() > 0 ? ", " : "") << TravelRoute::LegTypeWord(leg.type) << ' '
                 << static_cast<int>(leg.seconds) << " s";
            if (leg.type != TravelRoute::LegType::Walk && leg.nodes.size() >= 2)
                text << " (" << graph.GetNode(leg.nodes.front()).id << " -> " << graph.GetNode(leg.nodes.back()).id
                     << ')';
        }
        return text.str();
    }

    // QT5a: the bot's stand at a node (0: where it starts) with these zones seen: its plan built there with the
    // server's numbers (FarTaste::FIRST_NUMBERS), its log and level as they were; the near route's worth a minute and
    // each far route's move as the planner prices it (RoutePlan::move, PriceMoves)
    Stand StandOf(Snapshot const& start, std::uint32_t node, std::vector<std::uint32_t> const& seen) const
    {
        Snapshot bot = start;
        if (node)
        {
            std::uint32_t const at = graph.IndexOfId(node);
            TravelGraphNode const& where = graph.GetNode(at);
            bot.position = {where.mapId, where.x, where.y, where.z};
            bot.route.position = {where.mapId, where.x, where.y, where.z};
            bot.zone = zones.ZoneOf(at);
        }
        GoalRoute::Depth depth;
        depth.farPlaces = FAR_PLACES;
        depth.taste = &FarTaste::FIRST_NUMBERS;
        depth.zones = &zones;
        depth.seenZones = seen;
        Goals::RoutePlan const plan = Run(bot, depth, nullptr, nullptr);
        FarTaste::Bot const tasteBot = FarTaste::BotOf(bot.bot, bot.traits, bot.race, bot.level);
        Stand stand;
        stand.at = node ? KeyOf(node) : Key{start.zone, start.position.map};
        stand.nearRate = plan.minutes > 0.0f ? plan.worth / plan.minutes : 0.0f;
        stand.nearMinutes = plan.minutes;
        for (Goals::RoutePlan const& route : plan.farRoutes)
            if (!route.orders.empty() && route.orders.front().node && route.move.perMinute > 0.0f)
                stand.far.push_back(
                    {KeyOf(route.orders.front().node), route.orders.front().node, route.move.perMinute,
                     route.move.contentMinutes + route.move.countedTrip, route.move.explorer,
                     FarTaste::UnseenFactor(route.move.unseen, tasteBot, FarTaste::FIRST_NUMBERS) > 1.0f});
        return stand;
    }

    // QT5a: one bot's arrival chains (CHAIN_RULE_NAMES); a stand is built once per node and zones seen
    std::array<Chain, CHAIN_RULES> ChainsOf(Snapshot const& bot, std::uint32_t startZone) const
    {
        std::map<std::pair<std::uint32_t, std::vector<std::uint32_t>>, Stand> cache;
        StandAt const standAt = [&](std::uint32_t node, std::vector<std::uint32_t> const& seen)
        {
            auto const key = std::make_pair(node, seen);
            auto const known = cache.find(key);
            if (known != cache.end())
                return known->second;
            Stand stand = StandOf(bot, node, seen);
            cache.emplace(key, stand);
            return stand;
        };
        Goals::Weights const own = Goals::FromTraits(bot);
        return {RunChain(standAt, startZone, own, true), RunChain(standAt, startZone, MarginWeights(0.10f), true),
                RunChain(standAt, startZone, MarginWeights(0.25f), true),
                RunChain(standAt, startZone, MarginWeights(0.60f), true), RunChain(standAt, startZone, own, false)};
    }

    // One bot through every arm: outcomes[arm]
    std::vector<Outcome> Bot(Snapshot const& bot, std::uint32_t startZone) const
    {
        std::vector<Outcome> outcomes(arms.size());
        std::vector<std::uint32_t> const seen{startZone};
        FarTaste::Bot const tasteBot = FarTaste::BotOf(bot.bot, bot.traits, bot.race, bot.level);
        std::vector<std::uint32_t> rewarded = bot.rewardedQuests;
        std::sort(rewarded.begin(), rewarded.end());
        Take::Facts const facts{.race = bot.race,
                                .level = bot.level,
                                .eliteGroup = false,
                                .rewarded = rewarded,
                                .inLog = {},
                                .givenUp = {},
                                .takeable = bot.takeable};
        std::vector<FarOption> firstOptions;
        std::vector<QuestFields::ZoneWorth> firstContents;
        float firstNearRate = 0.0f;
        float firstNearMinutes = 0.0f;
        Key firstNear;
        std::vector<std::pair<float, Key>> order;  // the zones with content by their nearest giver's trip
        std::map<Key, std::uint32_t> orderNodes;   // --detail: each zone's nearest giver node (graph index)
        std::string nearStops;                     // --detail: the near route's stops' zones (ZonesText)
        for (std::size_t a = 0; a < arms.size(); ++a)
        {
            Arm const& arm = arms[a];
            Outcome& outcome = outcomes[a];
            GoalRoute::Depth depth;
            depth.farPlaces = FAR_PLACES;
            depth.taste = &arm.numbers;
            depth.zones = &zones;
            depth.seenZones = seen;
            std::vector<FarOption> options;
            std::vector<QuestFields::ZoneWorth> contents;
            float nearRate = 0.0f;
            float nearMinutes = 0.0f;
            Key nearKey;
            if (arm.rebuild)
            {
                QuestFields::Pricing pricing;
                Goals::RoutePlan const plan = Run(bot, depth, nullptr, &pricing);
                contents = QuestFields::ZoneContents(world.index, facts, pricing);
                nearRate = plan.minutes > 0.0f ? plan.worth / plan.minutes : 0.0f;
                nearMinutes = plan.minutes;
                if (!plan.orders.empty())
                    nearKey = KeyOf(plan.orders.front().node);
                if (detail && a == 0)
                    nearStops = ZonesText(plan);
                if (a == 0)
                {
                    GoalRoute::Depth nearDepth = depth;
                    nearDepth.farPlaces = 0;
                    outcome.nearDiffers = Canon(Run(bot, nearDepth, nullptr, nullptr)) != Canon(plan);
                    order = ZoneTrips(bot, startZone, contents, facts, detail ? &orderNodes : nullptr);
                }
                if (!order.empty())
                {
                    outcome.nearest = order[0].second.zone;
                    outcome.nearestMap = order[0].second.mapId;
                }
                auto const open = std::find_if(order.begin(), order.end(),
                                               [](auto const& entry) { return !IsCity(entry.second.zone); });
                if (open != order.end())
                {
                    outcome.nearestOpen = open->second.zone;
                    outcome.nearestOpenMap = open->second.mapId;
                }
                for (Goals::RoutePlan const& route : plan.farRoutes)
                {
                    if (route.orders.empty())
                        continue;
                    QuestOrder const& stop = route.orders.front();
                    Key const key = KeyOf(stop.node);
                    options.push_back({key.zone, key.mapId, stop.walkMinutes, route.worth, route.minutes, stop.node,
                                       detail && a == 0 ? StopsText(route) : std::string{}});
                    if (outcome.places < FAR_PLACES)
                    {
                        std::uint8_t rank = RANK_NONE;
                        if (key.zone == startZone)
                            rank = RANK_START;
                        else if (key.zone)
                        {
                            auto const at = std::find_if(order.begin(), order.end(),
                                                         [&key](auto const& entry) { return entry.second == key; });
                            std::size_t const r = static_cast<std::size_t>(at - order.begin());
                            rank = r == 0 ? RANK_1 : r == 1 ? RANK_2 : r == 2 ? RANK_3 : RANK_LATER;
                        }
                        outcome.ranks[outcome.places++] = rank;
                    }
                }
                if (a == 0)
                {
                    firstOptions = options;
                    firstContents = contents;
                    firstNearRate = nearRate;
                    firstNearMinutes = nearMinutes;
                    firstNear = nearKey;
                }
            }
            else
            {
                options = firstOptions;
                contents = firstContents;
                nearRate = firstNearRate;
                nearMinutes = firstNearMinutes;
                nearKey = firstNear;
                outcome.nearest = outcomes[0].nearest;
                outcome.nearestMap = outcomes[0].nearestMap;
                outcome.nearestOpen = outcomes[0].nearestOpen;
                outcome.nearestOpenMap = outcomes[0].nearestOpenMap;
                outcome.ranks = outcomes[0].ranks;
                outcome.places = outcomes[0].places;
            }
            FarTaste::MoveWorth moveWorth;
            std::size_t const best = BestMove(options, tasteBot, arm.numbers, contents, seen, &moveWorth);
            if (detail && a == 0)
            {
                std::ostringstream text;
                text << "detail bot " << bot.bot << " race " << int(bot.race) << " curiosity " << tasteBot.curiosity
                     << " explorer " << tasteBot.explorer << " near " << nearKey.zone << ':' << nearKey.mapId
                     << " rate " << nearRate << " best move " << moveWorth.perMinute << '\n'
                     << "  near stops " << nearStops << '\n';
                for (FarOption const& option : options)
                    text << "  far " << option.zone << ':' << option.mapId << " trip " << option.trip << " worth "
                         << option.worth << " minutes " << option.minutes << " rate "
                         << FarTaste::RateOf(option.worth, option.minutes, option.trip) << " content "
                         << QuestFields::ContentOf(contents, option.zone) << '\n'
                         << "    legs " << LegsText(bot, graph.IndexOfId(option.node)) << '\n'
                         << "    stops " << option.stops << '\n';
                for (std::size_t k = 0; k < order.size() && k < 6; ++k)
                    text << "  zone " << order[k].second.zone << ':' << order[k].second.mapId << " trip "
                         << order[k].first << " content " << QuestFields::ContentOf(contents, order[k].second.zone)
                         << '\n'
                         << "    legs " << LegsText(bot, orderNodes[order[k].second]) << '\n';
                std::printf("%s", text.str().c_str());
            }
            if (best != NO_OPTION &&
                Moves(nearRate, nearMinutes, moveWorth.perMinute, moveWorth.contentMinutes + moveWorth.countedTrip,
                      Goals::FromTraits(bot), true))
            {
                outcome.destZone = options[best].zone;
                outcome.destMap = options[best].mapId;
                outcome.moved = true;
            }
            else if (nearKey.zone)
            {
                outcome.destZone = nearKey.zone;
                outcome.destMap = nearKey.mapId;
            }
        }
        return outcomes;
    }
};

struct BotRow
{
    Snapshot bot;
    std::size_t start{0};  // into START_ZONES
};

std::string Shares(std::map<Key, std::size_t> const& counts, std::size_t whole, Names& names, std::size_t most)
{
    std::vector<std::pair<std::size_t, Key>> order;
    for (auto const& [key, count] : counts)
        order.push_back({count, key});
    std::sort(order.begin(), order.end(), [](auto const& x, auto const& y)
              { return x.first != y.first ? x.first > y.first : x.second < y.second; });
    std::string text;
    for (std::size_t k = 0; k < order.size() && k < most; ++k)
    {
        char part[96];
        std::snprintf(part, sizeof(part), "%s%s %.1f %%", k ? ", " : "", names.Of(order[k].second).c_str(),
                      Percent(order[k].first, whole));
        text += part;
    }
    if (order.size() > most)
        text += ", ...";
    return text.empty() ? "-" : text;
}

int FixtureRun(int argc, char** argv)
{
    std::filesystem::path const root = argv[1];
    std::filesystem::path const dbcDir = argv[2];
    std::filesystem::path const graphDir = argv[3];
    std::filesystem::path fixturePath;
    std::filesystem::path gatesDir;
    std::filesystem::path giversPath;
    std::filesystem::path skillsPath;
    std::size_t perZone = 200;
    unsigned threads = 1;
    bool detail = false;
    bool armsRun = true;
    for (int i = 4; i + 1 < argc; i += 2)
    {
        std::string const option = argv[i];
        if (option == "--fixture")
            fixturePath = argv[i + 1];
        else if (option == "--bots")
            perZone = static_cast<std::size_t>(std::max(1, std::atoi(argv[i + 1])));
        else if (option == "--detail")
            detail = std::atoi(argv[i + 1]) != 0;
        else if (option == "--threads")
            threads = static_cast<unsigned>(std::max(1, std::atoi(argv[i + 1])));
        else if (option == "--gates")
            gatesDir = argv[i + 1];
        else if (option == "--givers")
            giversPath = argv[i + 1];
        else if (option == "--arms")
            armsRun = std::atoi(argv[i + 1]) != 0;
        else if (option == "--skills")
            skillsPath = argv[i + 1];
    }
    if (fixturePath.empty())
    {
        std::printf("quest-mix-selftest: --fixture is needed with a graph\n");
        return 2;
    }
    TravelGraph graph;
    TravelGraphSql::LoadInfo info;
    std::string error;
    TravelGraphSql::PortalGateOf gates;
    if (!gatesDir.empty() && !(gates = PortalGateFiles::Load(gatesDir, dbcDir, error)))
    {
        std::printf("quest-mix-selftest: %s\n", error.c_str());
        return 2;
    }
    if (!TravelGraphSql::Load(root, dbcDir, graph, info, error, graphDir, {}, {}, gates) ||
        !NodeSearch(graph, TravelRoute::Snapshot{}, RouteCostInputs{}))
    {
        std::printf("quest-mix-selftest: graph load failed: %s\n", error.c_str());
        return 2;
    }
    std::string bytes;
    BenchFixture::Fixture fixture;
    if (!ReadFile(fixturePath, bytes) || !BenchFixture::Read(bytes, fixture, error))
    {
        std::printf("quest-mix-selftest: fixture %s: %s\n", fixturePath.string().c_str(),
                    error.empty() ? "cannot read" : error.c_str());
        return 2;
    }
    if (!giversPath.empty())
    {
        int const marked = MarkGiverSides(giversPath, dbcDir, fixture.gather.places);
        if (marked < 0)
        {
            std::printf("quest-mix-selftest: --givers %s or Faction / FactionTemplate DBC missing\n",
                        giversPath.string().c_str());
            return 2;
        }
        std::printf("mix: giver sides from %s: %d quest places of a faction with reputation newly hostile to a side\n",
                    giversPath.string().c_str(), marked);
    }
    else
        std::printf(
            "mix: giver sides as the fixture holds them (--givers): a faction with reputation is hostile to "
            "nobody\n");
    if (skillsPath.empty())
        skillsPath = root / "tests/fixtures/quest-skills.tsv";
    std::vector<std::uint32_t> skillQuests;
    if (!SkillQuests(skillsPath, skillQuests))
    {
        std::printf("quest-mix-selftest: the required skills %s cannot be read\n", skillsPath.string().c_str());
        return 2;
    }
    std::printf(
        "mix: required skills from %s: %zu quests that ask for skill points are no bot's to take (the bots have no "
        "profession)\n",
        skillsPath.string().c_str(), skillQuests.size());
    World const world = Built(std::move(fixture));
    std::string const refusal = world.nodes.Refusal(graph.NodeCount(), graph.RoundName(), [&graph](std::uint32_t id)
                                                    { return graph.IndexOfId(id) != TravelGraph::NO_NODE; });
    if (!refusal.empty())
    {
        std::printf("quest-mix-selftest: the node targets (graph %s) are refused: %s\n", graph.RoundName().c_str(),
                    refusal.c_str());
        return 2;
    }
    NodeZones const zones = NodeZones::Build(graph, world.nodes, world.index);
    NodeZoneStats const& zoneStats = zones.Stats();
    std::printf("mix: graph %s, %zu nodes; node zones: %u from their quest places, %u from the nearest, %u without\n",
                graph.RoundName().c_str(), graph.NodeCount(), zoneStats.fromPlaces, zoneStats.fromNearest,
                zoneStats.without);
    if (gates)
        std::printf("mix: portal gates from %s: %zu portal links left out, %zu kept for one side or from a level\n",
                    gatesDir.string().c_str(), info.portalsLeftOut, info.portalsGated);
    else
        std::printf("mix: no portal gates (--gates): every portal is open to both sides at every level\n");

    // The bots: per start zone at the town's nearest node, races in turn, classes and traits from the guid
    std::vector<BotRow> rows;
    Names names;
    for (std::size_t s = 0; s < START_ZONES.size(); ++s)
    {
        StartZone const& start = START_ZONES[s];
        std::uint32_t nearestNode = TravelGraph::NO_NODE;
        float bestSquare = 0.0f;
        for (std::uint32_t at = 0; at < graph.NodeCount(); ++at)
        {
            TravelGraphNode const& node = graph.GetNode(at);
            if (node.mapId != start.mapId)
                continue;
            float const square = (node.x - start.x) * (node.x - start.x) + (node.y - start.y) * (node.y - start.y);
            if (nearestNode == TravelGraph::NO_NODE || square < bestSquare)
            {
                nearestNode = at;
                bestSquare = square;
            }
        }
        if (nearestNode == TravelGraph::NO_NODE)
        {
            std::printf("mix: %s has no node on map %u\n", start.name, start.mapId);
            return 2;
        }
        TravelGraphNode const& node = graph.GetNode(nearestNode);
        std::printf("mix: %s starts at node %u (%.0f yd from the town, its zone %s)\n", start.name, node.id,
                    std::sqrt(bestSquare), names.Of({zones.ZoneOf(nearestNode), node.mapId}).c_str());
        Place const at{node.mapId, node.x, node.y, node.z};
        for (std::size_t i = 0; i < perZone; ++i)
        {
            std::uint8_t const race = start.races[i % start.races.size()];
            std::vector<std::uint8_t> const classes = ClassesOf(race);
            std::uint32_t const guid = static_cast<std::uint32_t>(0x10000 + s * 1000 + i);
            std::uint8_t const cls = classes[(guid * 2654435761u >> 16) % classes.size()];
            Snapshot bot = BotAt(guid, race, cls, at);
            bot.zone = start.zone;  // QT.39: the zone that gives no far place
            bot.traits = TraitRules::Roll(guid, TRAIT_VERSION, race, cls);
            auto const allows = [](std::uint32_t mask, std::uint8_t id)
            { return !mask || (id >= 1 && id <= 32 && (mask & (1u << (id - 1)))); };
            for (QuestRecord const& quest : world.index.quests)
                if (QuestFields::GiverZone(quest, world.index) == start.zone && allows(quest.raceMask, race) &&
                    allows(quest.classMask, cls))
                    bot.rewardedQuests.push_back(quest.id);
            TakeFixture::Answer(bot, world.index);
            std::erase_if(bot.takeable, [&skillQuests](std::uint32_t id)
                          { return std::binary_search(skillQuests.begin(), skillQuests.end(), id); });
            rows.push_back({std::move(bot), s});
        }
    }
    Check(std::all_of(rows.begin(), rows.end(),
                      [&world](BotRow const& row)
                      {
                          return std::none_of(row.bot.takeable.begin(), row.bot.takeable.end(),
                                              [&](std::uint32_t id)
                                              {
                                                  QuestRecord const& quest = *world.index.Find(id);
                                                  return quest.worldState || Take::IsGrey(quest, row.bot.level, 0);
                                              });
                      }),
          "takes: no bot has a grey or an event quest to take");

    // QT45c: each race-tied zone's level band (FarTaste::ZONE_TIES) beside the levels of the quests given there
    for (FarTaste::ZoneTie const& tie : FarTaste::ZONE_TIES)
    {
        std::vector<std::int32_t> levels;
        for (QuestRecord const& quest : world.index.quests)
            if (quest.level > 0 && QuestFields::GiverZone(quest, world.index) == tie.zone)
                levels.push_back(quest.level);
        std::sort(levels.begin(), levels.end());
        auto const at = [&levels](float share)
        {
            return levels.empty() ? 0 : levels[static_cast<std::size_t>(share * static_cast<float>(levels.size() - 1))];
        };
        std::printf("mix: race tie %s, tier %u, band %u-%u; its %zu quests' levels: 10th %d, median %d, 90th %d\n",
                    names.Of({tie.zone, 0}).c_str(), tie.tier, tie.bandLow, tie.bandHigh, levels.size(), at(0.1f),
                    at(0.5f), at(0.9f));
    }

    std::vector<Arm> const arms = Arms();
    Mix const mix{graph, world, zones, arms, detail};
    // QT5a: the arrival chains. With rules B and C (QT.46) no chain moves a zone to zone twice or straight back, at any
    // margin, but once after a move to an unseen zone (its curiosity's bonus, spent on arrival): asserted for the four
    // rules with A
    std::vector<std::array<Chain, CHAIN_RULES>> chains(rows.size());
    {
        std::vector<std::thread> chainWorkers;
        for (unsigned t = 0; t < threads; ++t)
            chainWorkers.emplace_back(
                [&, t]()
                {
                    for (std::size_t i = t; i < rows.size(); i += threads)
                        chains[i] = mix.ChainsOf(rows[i].bot, START_ZONES[rows[i].start].zone);
                });
        for (std::thread& worker : chainWorkers)
            worker.join();
    }
    for (std::size_t r = 0; r < CHAIN_RULES; ++r)
    {
        std::size_t moved = 0;
        std::size_t again = 0;
        std::size_t back = 0;
        std::size_t backUnseen = 0;
        std::size_t loops = 0;
        std::size_t shown = 0;
        std::string perStart;
        std::string failing;
        for (std::size_t s = 0; s < START_ZONES.size(); ++s)
        {
            std::size_t zoneBots = 0;
            std::size_t zoneBack = 0;
            std::size_t zoneLoops = 0;
            for (std::size_t i = 0; i < rows.size(); ++i)
            {
                if (rows[i].start != s)
                    continue;
                Chain const& chain = chains[i][r];
                ++zoneBots;
                moved += chain.legs.empty() ? 0 : 1;
                again += chain.legs.size() >= 2 ? 1 : 0;
                back += chain.back ? 1 : 0;
                backUnseen += chain.backUnseen ? 1 : 0;
                loops += chain.loop ? 1 : 0;
                zoneBack += chain.back ? 1 : 0;
                zoneLoops += chain.loop ? 1 : 0;
                if ((chain.back || chain.loop) && shown < 6)
                {
                    ++shown;
                    std::ostringstream text;
                    text << "    bot " << rows[i].bot.bot << " race " << int(rows[i].bot.race) << " margin "
                         << Goals::ReplanMargin(Goals::FromTraits(rows[i].bot)) << ':';
                    for (ChainLeg const& leg : chain.legs)
                        text << ' ' << names.Of(leg.from) << " (" << leg.stay << ") -> " << names.Of(leg.to) << " ("
                             << leg.move << ");";
                    failing += text.str() + '\n';
                }
            }
            perStart += std::string(perStart.empty() ? "" : "; ") + START_ZONES[s].name + " back " +
                        std::to_string(zoneBack) + " loop " + std::to_string(zoneLoops) + " of " +
                        std::to_string(zoneBots);
        }
        std::printf(
            "mix: chain %s: %zu bots; moved %zu, moved again on arrival %zu, moved straight back %zu (after an unseen "
            "zone %zu), a move made twice %zu\n  by start zone: %s\n%s",
            CHAIN_RULE_NAMES[r], rows.size(), moved, again, back, backUnseen, loops, perStart.c_str(), failing.c_str());
        if (r + 1 < CHAIN_RULES)
            Check(back == 0 && loops == 0,
                  std::string("chain (QT5a, QT.46): no bot moves straight back or twice, ") + CHAIN_RULE_NAMES[r]);
    }
    if (!armsRun)
        return failed ? 1 : 0;

    std::vector<std::vector<Outcome>> outcomes(rows.size());
    std::vector<std::thread> workers;
    for (unsigned t = 0; t < threads; ++t)
        workers.emplace_back(
            [&, t]()
            {
                for (std::size_t i = t; i < rows.size(); i += threads)
                    outcomes[i] = mix.Bot(rows[i].bot, START_ZONES[rows[i].start].zone);
            });
    for (std::thread& worker : workers)
        worker.join();

    std::size_t nearDiffers = 0;
    for (std::vector<Outcome> const& bot : outcomes)
        nearDiffers += bot[0].nearDiffers ? 1 : 0;
    std::printf(
        "mix: %zu bots, %zu far places each; near routes with the far lane and the personal pick that differ "
        "from those without the far lane: %zu\n",
        rows.size(), FAR_PLACES, nearDiffers);
    Check(nearDiffers == 0, "mix: the near route is the one built without the far lane");

    for (std::size_t a = 0; a < arms.size(); ++a)
    {
        bool const full = arms[a].full;
        std::string perStartTied;  // QT45c: the share going to a zone tied to the bot's race (any tier; tier 1)
        std::size_t tiedAll = 0;
        std::size_t tiedFirst = 0;
        Tally all;
        std::size_t changed = 0;
        std::size_t nearestTakesMost = 0;
        std::size_t nearestOpenTakesMost = 0;
        std::string perStart;
        std::string perStartOpen;
        std::string raceRows;  // printed after the arm's header
        for (std::size_t s = 0; s < START_ZONES.size(); ++s)
        {
            Tally zoneTally;
            std::map<std::uint8_t, Tally> byRace;
            std::size_t tied = 0;
            std::size_t tiedTier1 = 0;
            for (std::size_t i = 0; i < rows.size(); ++i)
                if (rows[i].start == s)
                {
                    zoneTally.Add(outcomes[i][a]);
                    byRace[rows[i].bot.race].Add(outcomes[i][a]);
                    FarTaste::ZoneTie const* const tie = FarTaste::TieOf(outcomes[i][a].destZone, rows[i].bot.race);
                    tied += tie ? 1 : 0;
                    tiedTier1 += tie && tie->tier == 1 ? 1 : 0;
                }
            tiedAll += tied;
            tiedFirst += tiedTier1;
            char tiedPart[160];
            std::snprintf(tiedPart, sizeof(tiedPart), "%s%s %.0f %% (tier 1 %.0f %%)", s ? "; " : "",
                          START_ZONES[s].name, Percent(tied, zoneTally.bots), Percent(tiedTier1, zoneTally.bots));
            perStartTied += tiedPart;
            Key const top = zoneTally.Top(zoneTally.dest);
            Key const nearest = zoneTally.Top(zoneTally.nearest);
            nearestTakesMost += top.zone && top == nearest ? 1 : 0;
            Key const topOpen = zoneTally.Top(zoneTally.destOpen);
            Key const nearestOpen = zoneTally.Top(zoneTally.nearestOpen);
            nearestOpenTakesMost += topOpen.zone && topOpen == nearestOpen ? 1 : 0;
            if (full)
                for (auto const& [race, tally] : byRace)
                {
                    char row[1024];
                    std::snprintf(row, sizeof(row),
                                  "  %s / %s (%zu): nearest %s (not a city: %s); %s; not the nearest %.1f %%, a far "
                                  "move %.1f %%\n",
                                  START_ZONES[s].name, RaceName(race), tally.bots,
                                  names.Of(tally.Top(tally.nearest)).c_str(),
                                  names.Of(tally.Top(tally.nearestOpen)).c_str(),
                                  Shares(tally.dest, tally.bots, names, 6).c_str(),
                                  Percent(tally.notNearest, tally.bots), Percent(tally.moved, tally.bots));
                    raceRows += row;
                }
            char part[160];
            std::snprintf(part, sizeof(part), "%s%s %.0f %% (top %s %.0f %%)", s ? "; " : "", START_ZONES[s].name,
                          Percent(zoneTally.notNearest, zoneTally.bots), names.Of(top).c_str(),
                          Percent(top.zone ? zoneTally.dest[top] : 0, zoneTally.bots));
            perStart += part;
            std::snprintf(part, sizeof(part), "%s%s %.0f %% (nearest %s; top %s %.0f %%)", s ? "; " : "",
                          START_ZONES[s].name, Percent(zoneTally.notNearestOpen, zoneTally.openBots),
                          names.Of(nearestOpen).c_str(), names.Of(topOpen).c_str(),
                          Percent(topOpen.zone ? zoneTally.destOpen[topOpen] : 0, zoneTally.openBots));
            perStartOpen += part;
        }
        for (std::size_t i = 0; i < rows.size(); ++i)
        {
            all.Add(outcomes[i][a]);
            changed +=
                outcomes[i][a].destZone != outcomes[i][0].destZone || outcomes[i][a].destMap != outcomes[i][0].destMap
                    ? 1
                    : 0;
        }
        std::size_t largest = 0;
        for (auto const& [key, count] : all.dest)
            largest = std::max(largest, count);
        std::printf("arm %s (%s)\n", arms[a].name.c_str(), NumbersText(arms[a].numbers).c_str());
        std::printf("%s", raceRows.c_str());
        if (full)
            std::printf("  zones of all %zu bots (level %u): %s\n", all.bots, LEVEL,
                        Shares(all.dest, all.bots, names, 40).c_str());
        std::printf("  not the nearest zone, by start zone: %s\n", perStart.c_str());
        std::printf("  a zone tied to the bot's race, by start zone: %s; all bots %.1f %% (tier 1 %.1f %%)\n",
                    perStartTied.c_str(), Percent(tiedAll, rows.size()), Percent(tiedFirst, rows.size()));
        std::printf(
            "  all bots: not the nearest %.1f %%, no route %.1f %%, a far move %.1f %%, zones used %zu, largest zone "
            "%.1f %%, "
            "effective zones %.1f, destination other than the first numbers' %.1f %%; the nearest zone "
            "takes the most in %zu of %zu start zones\n",
            Percent(all.notNearest, all.bots), Percent(all.none, all.bots), Percent(all.moved, all.bots),
            all.dest.size(), Percent(largest, all.bots), all.Effective(), Percent(changed, all.bots), nearestTakesMost,
            START_ZONES.size());
        std::printf(
            "  without the cities (destinations and the nearest zone that are not cities): not the nearest, by "
            "start zone: %s\n",
            perStartOpen.c_str());
        std::printf(
            "  without the cities: %zu bots go to a zone that is not a city, %.1f %% of them not to the "
            "nearest; the nearest zone takes the most in %zu of %zu start zones\n",
            all.openBots, Percent(all.notNearestOpen, all.openBots), nearestOpenTakesMost, START_ZONES.size());
        std::printf(
            "  far places picked (%zu): in the start zone %.1f %%, the nearest zone %.1f %%, the 2nd %.1f %%, "
            "the 3rd %.1f %%, later %.1f %%, no zone %.1f %%\n",
            all.places, Percent(all.ranks[RANK_START], all.places), Percent(all.ranks[RANK_1], all.places),
            Percent(all.ranks[RANK_2], all.places), Percent(all.ranks[RANK_3], all.places),
            Percent(all.ranks[RANK_LATER], all.places), Percent(all.ranks[RANK_NONE], all.places));
    }
    return 0;
}
}  // namespace

int main(int argc, char** argv)
{
    MadeWorld();
    int code = 0;
    if (argc >= 4)
        code = FixtureRun(argc, argv);
    std::printf("%d passed, %d failed\n", passed, failed);
    return code ? code : (failed ? 1 : 0);
}
