/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTTAKERULES_H
#define _PLAYERBOT_QUESTTAKERULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "EliteQuestRules.h"
#include "QuestExecRules.h"
#include "QuestIndex.h"
#include "StrengthRules.h"

// Whether the plan takes a quest now (questing WQ17a, decisions WQ.21 and WQ.43): one rule set for the route and the
// plan's needs. The accept at a giver the bot stands at is the log's (QuestLogRules.h Accepts) and has no level rule:
// a bot takes what it comes across, and this rule decides what it walks for (questing-2 QS.6). WQ41 (decision WQ.47):
// the game decides what it allows (level, race, class, previous quests, exclusive groups, breadcrumbs, skills,
// standings, holidays): its answer is a fact, the core's CanTakeQuest asked on the bot's map thread
// (Snapshot::takeable, PlannerFillQuests.cpp FillTakeable; a live accept asks it for its one quest). The rules here are
// the plan's own choices. Pure: the quest's record and plain facts of the bot; no game object, no config, no state.
// tests/quest-take-selftest.cpp checks it
namespace Planner
{
namespace Take
{
constexpr std::uint16_t INSTANCE_FLAGS = QuestFlag::DUNGEON | QuestFlag::RAID | QuestFlag::PVP;
// A group's quests: elite, more than one suggested player, or ended only inside a dungeon (questing-2 QS30)
constexpr std::uint16_t GROUP_FLAGS = QuestFlag::ELITE | QuestFlag::GROUP | QuestFlag::DUNGEON_ENDER;
constexpr std::uint16_t REPEAT_FLAGS =
    QuestFlag::DAILY | QuestFlag::WEEKLY | QuestFlag::REPEATABLE | QuestFlag::SEASONAL;

// Why the bot may not take the quest, in the order May checks the rules: the first rule that fails is the answer
enum class Reason : std::uint8_t
{
    Done,  // rewarded
    InLog,
    GivenUp,      // on the caller's given-up list (QuestFailBook GivenUp)
    CraftChoice,  // WPC45a (WPC.43): it teaches a specialisation, a choice for life, and the skill path did not choose
                  // it
    Impossible,   // WQ38: on the list of quests known to be impossible (QuestRecord::impossible)
    Repeatable,
    Unsupported,  // the executor refuses a work of it for the bot's side (QuestRecord::refused), Facts::supplied apart
    Red,          // red for the bot (ColourOf): the plan neither walks to take it nor works it
    Grey,
    Kind,        // dungeon, raid or PvP
    EliteGroup,  // elite or group quest while the caller allows none
    Game,        // WQ41: not in the game's answer (Facts::takeable)
    Breadcrumb,  // the game lets the bot take its target now: the plan takes the target itself
    Count
};
constexpr std::array<char const*, static_cast<std::size_t>(Reason::Count)> WORDS = {
    "done", "in_log", "given_up", "craft_choice", "impossible", "repeatable", "unsupported",
    "red",  "grey",   "kind",     "elite_group",  "game",       "breadcrumb"};

inline char const* Word(Reason reason) { return WORDS[static_cast<std::size_t>(reason)]; }

// The bot's facts. Every list is sorted ascending; an empty one holds nothing
struct Facts
{
    std::uint8_t race{0};  // its side, for the executor's refusals
    std::uint8_t level{0};
    bool eliteGroup{false};  // elite and group quests allowed (the bot is in a group)
    // Groups and guilds WS3a: the fight strength of the party the bot plans for (itself alone, or its quest group); an
    // elite or group quest it holds against is allowed without eliteGroup (EliteQuest::Allows). size 0: none
    EliteQuest::Party party{};
    std::span<std::uint32_t const> rewarded;
    std::span<std::uint32_t const> inLog;
    std::span<std::uint32_t const> givenUp;
    // The game's answer (Snapshot::takeable, WQ41): the quests the core's CanTakeQuest lets the bot take now. Empty
    // in a snapshot built without it: the bot may then take nothing
    std::span<std::uint32_t const> takeable;
    // WPC44a: of them, the quests that ask only for items and whose items the bot holds (Snapshot::supplied): the
    // executor's refusal does not keep the bot from them, nor a listing as `items` (WPC44b, ListedFor)
    std::span<std::uint32_t const> supplied{};
    // Outdoor-pvp-objectives WOP15: the objectives' quests, for a bot that visits one for them. Their work is the
    // visit's, so neither their kind, their repeating nor the executor's refusal keeps the bot from them; whether a
    // repeating one can be had again today is the game's answer alone. Empty for every other caller
    std::span<std::uint32_t const> objectiveQuests{};
    std::uint32_t craftQuest{0};  // WPC45a: the quest its skill path chose, ready to be done (Snapshot::craftQuest)
};

inline bool Holds(std::span<std::uint32_t const> sorted, std::uint32_t id)
{
    return std::binary_search(sorted.begin(), sorted.end(), id);
}

inline std::int32_t QuestLevel(QuestRecord const& quest, std::uint8_t botLevel)
{
    return quest.level > 0 ? quest.level : static_cast<std::int32_t>(botLevel);
}

// The game's grey level of a bot of this level: a copy of Acore::XP::GetGrayLevel (Formulas.h)
constexpr std::int32_t GrayLevel(std::uint8_t level)
{
    std::int32_t const own = level;
    if (own <= 5)
        return 0;
    if (own <= 39)
        return own - 5 - own / 10;
    if (own <= 59)
        return own - 1 - own / 5;
    return own - 9;
}

// WPC45a (WPC.38, WPC.44): the quest the bot's skill path chose counts as yellow at every level: the bot does it for
// what it teaches, and its bags hold all it asks for (Snapshot::craftQuest). 0: none chosen
constexpr bool IsCraftQuest(std::uint32_t quest, std::uint32_t craftQuest)
{
    return craftQuest != 0 && quest == craftQuest;
}

// Grey by the game's colour line, the one line of the log's accept and drop (WQ34, WQ.46 item 3): at or below the
// bot's grey level. A quest without a level is of the bot's own and never grey, nor is the path's quest
inline bool IsGrey(QuestRecord const& quest, std::uint8_t level, std::uint32_t craftQuest)
{
    return !IsCraftQuest(quest.id, craftQuest) && quest.level > 0 && quest.level <= GrayLevel(level);
}

// questing-2 QS.6: the game's colour of a quest for a bot of this level, as the client's quest log shows it: what the
// game says of its difficulty and of its use. Red is 5 levels or more above the bot, orange 3 or 4, yellow within 2,
// green below that down to the grey line (IsGrey). A quest without a level is of the bot's own: yellow. No bot
// level (0): no colour is asked, yellow. The path's quest is yellow (IsCraftQuest): every caller names it, 0 where the
// bot can have none, so that none forgets it
enum class Colour : std::uint8_t
{
    Grey,
    Green,
    Yellow,
    Orange,
    Red
};
constexpr std::int32_t RED_LEVELS_ABOVE = 5;
constexpr std::int32_t ORANGE_LEVELS_ABOVE = 3;
constexpr std::int32_t YELLOW_LEVELS_BELOW = 2;

inline Colour ColourOf(QuestRecord const& quest, std::uint8_t level, std::uint32_t craftQuest)
{
    if (quest.level <= 0 || !level || IsCraftQuest(quest.id, craftQuest))
        return Colour::Yellow;
    std::int32_t const above = quest.level - static_cast<std::int32_t>(level);
    if (above >= RED_LEVELS_ABOVE)
        return Colour::Red;
    if (above >= ORANGE_LEVELS_ABOVE)
        return Colour::Orange;
    if (above >= -YELLOW_LEVELS_BELOW)
        return Colour::Yellow;
    return IsGrey(quest, level, craftQuest) ? Colour::Grey : Colour::Green;
}

// The share of a quest's worth the plan counts, by its colour (the user, QS.6): yellow is what a bot works; green
// (easy, little gained) and orange (a dare) are worth the same small share, so they are done beside yellow ones or
// when nothing yellow is left; red and grey are worth nothing. A tuning value [E]
constexpr float SIDE_COLOUR_SHARE = 0.3f;

constexpr float ColourShare(Colour colour)
{
    switch (colour)
    {
        case Colour::Yellow:
            return 1.0f;
        case Colour::Green:
        case Colour::Orange:
            return SIDE_COLOUR_SHARE;
        default:
            return 0.0f;
    }
}

inline bool IsRed(QuestRecord const& quest, std::uint8_t level, std::uint32_t craftQuest)
{
    return ColourOf(quest, level, craftQuest) == Colour::Red;
}

// The XP of a quest of standard size at each level, 1 to 80: the client's table (QuestXP.dbc, the column the other
// sizes are fixed shares of: 0.1 to 2). PlannerQuests.cpp checks the copy against the server's table at load
constexpr std::array<std::uint16_t, 80> LEVEL_XP{
    80,    170,   250,   355,   450,   540,   630,   700,   780,   840,   880,   910,   910,   980,   1050,  1150,
    1250,  1350,  1450,  1550,  1650,  1750,  1850,  1950,  2000,  2100,  2200,  2300,  2350,  2450,  2540,  2710,
    2900,  3100,  3300,  3500,  3710,  3920,  4140,  4370,  4590,  4820,  5050,  5290,  5540,  5790,  6040,  6290,
    6550,  6810,  7070,  7340,  7610,  7890,  8170,  8450,  8730,  9020,  9310,  9550,  9800,  10050, 10400, 10750,
    11000, 11300, 11650, 12000, 12300, 12650, 20100, 20300, 20500, 20750, 20950, 21150, 21400, 21600, 21800, 22050};
constexpr std::size_t LEVEL_XP_COLUMN = 5;  // QuestXPEntry::Exp's index of the standard size

constexpr float LevelXp(std::int32_t level)
{
    return static_cast<float>(LEVEL_XP[static_cast<std::size_t>(
        std::clamp<std::int32_t>(level, 1, static_cast<std::int32_t>(LEVEL_XP.size())) - 1)]);
}

// questing-2 QS5 (d): a quest that opens the next quest of its chain adds this share of that quest's own count, the
// follow-up counted by its own colour (a red or grey one adds nothing). Its count is one step deep: what the
// follow-up opens adds none to its opener; a reward upgrade further down the chain counts at the same share
// (ChainUpgrade, questing-4 QU12). A tuning value [E]: a quarter keeps a breadcrumb toward the next hub below a yellow
// quest of the bot's hub
constexpr float CHAIN_SHARE = 0.25f;

// questing-4 QU.4: what a reward item's upgrade adds at most, in yellow quests: a safety bound against an outsized
// figure, not a tuning value; below it the upgrade counts by its size
constexpr float ITEM_CEILING_QUESTS = 5.0f;

// strength SG9 (SG.5, PLAN 3.5): a reward item's upgrade is the lag it closes on its slot (Strength::ClosedLag, in
// weighted levels), one weighted level one yellow quest (so the existing ceiling above is the one scale), doubled while
// the bot's gear part is behind or far behind. The lists the snapshot holds (Snapshot::upgrades) keep tenths of a level
constexpr float LAG_UNITS = 10.0f;
constexpr float BEHIND_FACTOR = 2.0f;

// The quest a quest's reward opens: the one offered right after it, else the one that needs it; nullptr: none known
inline QuestRecord const* FollowUpOf(QuestIndex const& index, QuestRecord const& quest)
{
    std::uint32_t const id = quest.nextInChain ? quest.nextInChain : quest.next;
    QuestRecord const* next = id && id != quest.id ? index.Find(id) : nullptr;
    return next;
}

// questing-2 QS30: a bot alone neither delivers nor hands in a quest whose every ender is inside a dungeon. Another
// group quest it holds complete it does hand in: only the objectives needed the group
inline bool EndsInDungeonAlone(QuestRecord const& quest, std::uint32_t groupSize)
{
    return (quest.flags & QuestFlag::DUNGEON_ENDER) && groupSize <= 1;
}

// Whether a follow-up can add to its opener's worth for a bot of this race and class (0: not asked): the template's
// race and class limits allow the bot, the executor does it for the bot's side, it is not listed as impossible, and it
// is no elite, group or instance quest (no value for group quests is built, questing-2 QS.6)
inline bool Follows(QuestRecord const& next, std::uint8_t race, std::uint8_t cls)
{
    auto const allows = [](std::uint32_t mask, std::uint8_t id)
    { return !mask || !id || (id <= 32 && (mask & (1u << (id - 1)))); };
    return allows(next.raceMask, race) && allows(next.classMask, cls) && !RefusedFor(next, SideOfRace(race)) &&
           !Listed(next) && !(next.flags & (GROUP_FLAGS | INSTANCE_FLAGS));
}

// questing-2 QS5 (d), strength SG9: the lag in tenths of a weighted level the best reward item among the quest's closes
// on its slot, from a sorted list of (quest, tenths) the bot's thread filled (Snapshot::upgrades); 0: none
inline std::uint32_t UpgradeOf(std::span<std::pair<std::uint32_t, std::uint32_t> const> upgrades, std::uint32_t quest)
{
    auto const it = std::lower_bound(upgrades.begin(), upgrades.end(), quest,
                                     [](std::pair<std::uint32_t, std::uint32_t> const& entry, std::uint32_t id)
                                     { return entry.first < id; });
    return it != upgrades.end() && it->first == quest ? it->second : 0;
}

// questing-4 QU12: how many links of a chain FillUpgrades reads past the quest for a reward upgrade
constexpr std::uint32_t CHAIN_DEPTH = 4;

// The best upgrade a quest's chain pays further on: the tenths (lagOf(quest): the lag its best reward item closes, 0:
// none) of the quests the chain opens, each times its own colour's share, down to CHAIN_DEPTH links. The walk
// ends at a quest the bot may not work (Follows), a missing one or one already walked; a quest without XP counts
// nothing, as its own item counts nothing
template <typename LagOf>
std::uint32_t ChainUpgrade(QuestIndex const& index, QuestRecord const& opener, std::uint8_t level,
                           std::uint32_t craftQuest, std::uint8_t race, std::uint8_t cls, LagOf const& lagOf)
{
    std::array<std::uint32_t, CHAIN_DEPTH + 1> walked{opener.id};
    QuestRecord const* quest = &opener;
    float best = 0.0f;
    for (std::uint32_t link = 1; link <= CHAIN_DEPTH; ++link)
    {
        quest = FollowUpOf(index, *quest);
        if (!quest || !Follows(*quest, race, cls) ||
            std::find(walked.begin(), walked.begin() + link, quest->id) != walked.begin() + link)
            break;
        walked[link] = quest->id;
        float const share = quest->Counts() ? ColourShare(ColourOf(*quest, level, craftQuest)) : 0.0f;
        if (share > 0.0f)
            best = std::max(best, share * static_cast<float>(lagOf(*quest)));
    }
    return static_cast<std::uint32_t>(best);
}

// A quest's worth to the bot, the one formula of the route's needs (QuestFields::QuestWorth), counted in quests
// (questing-4 QU38, QU.18): a quest with the game's XP (or a running holiday's that pays an item) counts one quest,
// plus the class quest's bonus (bonusOf(id), in quests), times its colour's share (ColourShare: yellow 1, green and
// orange 0.3), whatever its size, level or money; experience and money are in no questing decision. Plus CHAIN_SHARE of
// its follow-up's count when the bot (race, cls) may work it (Follows); no index: no follow-up. QS5 (d), SG9: plus its
// reward item's upgrade (upgradeTenths: the lag the item closes on its slot, tenths of a weighted level,
// Strength::ClosedLag) by the quest's colour, one weighted level one yellow quest, doubled while the gear part is
// behind (gearBehind, SG.5): the one term that may lift an orange quest above a green one or one yellow quest above
// another (the user, QS.6, QU.18). A slot at the reference closes nothing and counts nothing. QU.4: the item adds at
// most ITEM_CEILING_QUESTS quests. A quest without XP gains nothing from its item. QU12: followUp also holds
// CHAIN_SHARE of the best upgrade further down the chain (chainTenths, ChainUpgrade's, already by its quest's colour),
// doubled and bounded the same way. The worth is the sum of its parts (WorthParts): the one formula, which the route's
// print lists by term
struct WorthParts
{
    float count{0.0f};        // 1 for a quest with the game's XP, plus the class quest's bonus, as a yellow quest
    float colourShare{0.0f};  // ColourShare: the share of the count its colour gives
    float followUp{0.0f};     // CHAIN_SHARE of the follow-up's count and of the chain's best upgrade
    float item{0.0f};         // the reward item's upgrade, at most ITEM_CEILING_QUESTS yellow quests

    float Sum() const { return colourShare * count + followUp + item; }
};

// questing-3 QT33: itemCeiling is the bench's test input (QuestFields::RoughFigures)
template <typename BonusOf>
WorthParts PartsOf(QuestIndex const* index, QuestRecord const& quest, std::uint8_t level, std::uint32_t craftQuest,
                   std::uint8_t race, std::uint8_t cls, std::uint32_t upgradeTenths, BonusOf const& bonusOf,
                   float itemCeiling = ITEM_CEILING_QUESTS, std::uint32_t chainTenths = 0, bool gearBehind = false)
{
    auto const countOf = [&](QuestRecord const& record)
    { return (record.Counts() ? 1.0f : 0.0f) + bonusOf(record.id); };
    float const questsPerTenth = (gearBehind ? BEHIND_FACTOR : 1.0f) / LAG_UNITS;
    WorthParts parts;
    parts.count = countOf(quest);
    parts.colourShare = ColourShare(ColourOf(quest, level, craftQuest));
    QuestRecord const* next = index ? FollowUpOf(*index, quest) : nullptr;
    if (next && Follows(*next, race, cls))
        parts.followUp = CHAIN_SHARE * ColourShare(ColourOf(*next, level, craftQuest)) * countOf(*next);
    if (chainTenths)
        parts.followUp += CHAIN_SHARE * std::min(static_cast<float>(chainTenths) * questsPerTenth, itemCeiling);
    if (upgradeTenths && quest.Counts())
        parts.item = std::min(static_cast<float>(upgradeTenths) * parts.colourShare * questsPerTenth, itemCeiling);
    return parts;
}

template <typename BonusOf>
float Worth(QuestIndex const* index, QuestRecord const& quest, std::uint8_t level, std::uint32_t craftQuest,
            std::uint8_t race, std::uint8_t cls, std::uint32_t upgradeTenths, BonusOf const& bonusOf,
            bool gearBehind = false)
{
    return PartsOf(index, quest, level, craftQuest, race, cls, upgradeTenths, bonusOf, ITEM_CEILING_QUESTS, 0,
                   gearBehind)
        .Sum();
}

// Planner-7 PX8a (PX.10, PX.15): whether a repeatable quest whose reward starts a class quest (QuestRecord::starts) is
// wanted: the game lets the bot take that class quest now, and the bot holds no such item, in its bags or its bank. So
// the hand-in ends it: first the item is held, then the class quest is in the log, then it is rewarded
constexpr bool StarterWanted(bool startedTakeable, bool itemHeld) { return startedTakeable && !itemHeld; }

// Whether the bot can meet the quest's goal of standing: it has the standing, or the quest's own kills raise it.
// `raises(creature)` says whether a kill of the creature gives the bot standing with the goal's faction
template <typename Raises>
bool StandingInReach(QuestRecord const& quest, std::int32_t standing, std::int32_t asked, Raises raises)
{
    return standing >= asked ||
           std::any_of(quest.objectives.begin(), quest.objectives.end(),
                       [&raises](QuestObjective const& objective)
                       {
                           return !objective.given &&
                                  ((objective.kind == ObjectiveKind::Kill && raises(objective.target)) ||
                                   std::any_of(objective.seek.begin(), objective.seek.end(), raises));
                       });
}

// Given up: the quest itself, or the class quest its reward starts
inline bool GivenUp(std::uint32_t quest, std::uint32_t starts, std::span<std::uint32_t const> givenUp)
{
    return Holds(givenUp, quest) || (starts && Holds(givenUp, starts));
}

// The plan's own rules, without the game's answer: a plan asks these alone of a quest its own turn-ins unlock, which
// the answer, taken before them, cannot hold
inline std::optional<Reason> Own(QuestRecord const& quest, Facts const& bot)
{
    bool const objective = Holds(bot.objectiveQuests, quest.id);
    // The core keeps a holiday's quest among the rewarded ones when the holiday comes again; its answer then allows it
    bool const again = quest.holidayRuns && Holds(bot.takeable, quest.id);
    if (!quest.partnerOf && !again && Holds(bot.rewarded, quest.id) && !(objective && (quest.flags & REPEAT_FLAGS)))
        return Reason::Done;
    if (Holds(bot.inLog, quest.id))
        return Reason::InLog;
    if (GivenUp(quest.id, quest.starts, bot.givenUp))
        return Reason::GivenUp;
    if (quest.Has(QuestFlag::SPECIALISATION) && !IsCraftQuest(quest.id, bot.craftQuest))
        return Reason::CraftChoice;
    if (ListedFor(quest, bot.supplied))
        return Reason::Impossible;
    // The answer holds a starter only while it is wanted (StarterWanted)
    bool const asked =
        (quest.partnerOf && Holds(bot.inLog, quest.partnerOf)) || (quest.starts && Holds(bot.takeable, quest.id));
    if (!objective && (quest.flags & REPEAT_FLAGS) && !asked)
        return Reason::Repeatable;
    if (!objective && RefusedFor(quest, SideOfRace(bot.race)) && !Holds(bot.supplied, quest.id))
        return Reason::Unsupported;
    if (IsRed(quest, bot.level, bot.craftQuest))
        return Reason::Red;
    if (IsGrey(quest, bot.level, bot.craftQuest))
        return Reason::Grey;
    if (!objective && (quest.flags & INSTANCE_FLAGS))
        return Reason::Kind;
    if ((quest.flags & GROUP_FLAGS) && !bot.eliteGroup && !EliteQuest::Allows(quest, bot.party))
        return Reason::EliteGroup;
    return std::nullopt;
}

// Whether the bot may take the quest now: nothing, or the first rule it fails. A breadcrumb whose target the game
// lets the bot take is left: taken, it would keep the game from offering the target until it is handed in
inline std::optional<Reason> May(QuestRecord const& quest, Facts const& bot)
{
    if (std::optional<Reason> const why = Own(quest, bot))
        return why;
    if (!Holds(bot.takeable, quest.id))
        return Reason::Game;
    if (quest.breadcrumbFor && Holds(bot.takeable, quest.breadcrumbFor))
        return Reason::Breadcrumb;
    return std::nullopt;
}

// WPC44a: whether the bot must bring this objective's items: a required item of the quest that its taking does not give
inline bool IsBrought(QuestObjective const& objective)
{
    return objective.kind == ObjectiveKind::Item && !objective.given && objective.poiIndex >= POI_FIRST_ITEM &&
           objective.poiIndex < POI_FIRST_ITEM + POI_ITEM_SLOTS;
}

// WPC44a: the items the takeable items-only quests ask for, ascending: what the caller counts in the bags
inline std::vector<std::uint32_t> BroughtItems(QuestIndex const& index, std::span<std::uint32_t const> takeable)
{
    std::vector<std::uint32_t> items;
    for (std::uint32_t const id : takeable)
        if (QuestRecord const* quest = index.Find(id); quest && QuestExec::AsksItemsOnly(*quest))
            for (QuestObjective const& objective : quest->objectives)
                if (IsBrought(objective))
                    items.push_back(objective.target);
    std::sort(items.begin(), items.end());
    items.erase(std::unique(items.begin(), items.end()), items.end());
    return items;
}

// WPC44a (WPC.37, WPC.40): the takeable items-only quests whose items the bot holds in full, ascending as `takeable`.
// `loose(item)`: its units in the bags, none worn and none in the bank (the hand-in would take a worn piece);
// `used(quest, item)`: the units its skill path uses for something else than the quest (SkillPath::UsedBeside). Each
// quest is judged alone: a stack that is enough for one of two serves both until the first hand-in takes it
template <typename LooseUnits, typename UsedUnits>
std::vector<std::uint32_t> Supplied(QuestIndex const& index, std::span<std::uint32_t const> takeable,
                                    LooseUnits const& loose, UsedUnits const& used)
{
    std::vector<std::uint32_t> supplied;
    for (std::uint32_t const id : takeable)
        if (QuestRecord const* quest = index.Find(id);
            quest && QuestExec::AsksItemsOnly(*quest) &&
            std::all_of(quest->objectives.begin(), quest->objectives.end(),
                        [&](QuestObjective const& objective)
                        {
                            return !IsBrought(objective) ||
                                   loose(objective.target) >=
                                       used(id, objective.target) + std::max<std::uint32_t>(objective.count, 1);
                        }))
            supplied.push_back(id);
    return supplied;
}
}  // namespace Take
}  // namespace Planner

#endif
