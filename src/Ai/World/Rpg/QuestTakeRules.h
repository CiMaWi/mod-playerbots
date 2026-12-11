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

#include "QuestIndex.h"

// Whether the plan takes a quest now (questing WQ17a, decisions WQ.21 and WQ.43): one rule set for the route and the
// plan's needs. The accept at a giver the bot stands at is the log's (QuestLogRules.h Accepts) and has no level rule:
// a bot takes what it comes across, and this rule decides what it walks for (questing-2 QS.6). WQ41 (decision WQ.47):
// the game decides what it allows (level, race, class, previous quests, exclusive groups, breadcrumbs, skills,
// standings, holidays): its answer is a fact, the core's CanTakeQuest asked on the bot's map thread
// (Snapshot::takeable, PlannerService.cpp FillTakeable; a live accept asks it for its one quest). The rules here are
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
    GivenUp,     // on the caller's given-up list (QuestFailBook GivenUp)
    Impossible,  // WQ38: on the list of quests known to be impossible (QuestRecord::impossible)
    Repeatable,
    Unsupported,  // the executor refuses a work of it for the bot's side (QuestRecord::refused)
    Red,          // red for the bot (ColourOf): the plan neither walks to take it nor works it
    Grey,
    Kind,        // dungeon, raid or PvP
    EliteGroup,  // elite or group quest while the caller allows none
    Game,        // WQ41: not in the game's answer (Facts::takeable)
    Breadcrumb,  // the game lets the bot take its target now: the plan takes the target itself
    Count
};
constexpr std::array<char const*, static_cast<std::size_t>(Reason::Count)> WORDS = {
    "done", "in_log", "given_up", "impossible",  "repeatable", "unsupported",
    "red",  "grey",   "kind",     "elite_group", "game",       "breadcrumb"};

inline char const* Word(Reason reason) { return WORDS[static_cast<std::size_t>(reason)]; }

// The bot's facts. Every list is sorted ascending; an empty one holds nothing
struct Facts
{
    std::uint8_t race{0};  // its side, for the executor's refusals
    std::uint8_t level{0};
    bool eliteGroup{false};  // elite and group quests allowed (the bot is in a group)
    std::span<std::uint32_t const> rewarded;
    std::span<std::uint32_t const> inLog;
    std::span<std::uint32_t const> givenUp;
    // The game's answer (Snapshot::takeable, WQ41): the quests the core's CanTakeQuest lets the bot take now. Empty
    // in a snapshot built without it: the bot may then take nothing
    std::span<std::uint32_t const> takeable;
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

// Grey by the game's colour line, the one line of the log's accept and drop (WQ34, WQ.46 item 3): at or below the
// bot's grey level. A quest without a level is of the bot's own and never grey
inline bool IsGrey(QuestRecord const& quest, std::uint8_t level)
{
    return quest.level > 0 && quest.level <= GrayLevel(level);
}

// questing-2 QS.6: the game's colour of a quest for a bot of this level, as the client's quest log shows it: what the
// game says of its difficulty and of its use. Red is 5 levels or more above the bot, orange 3 or 4, yellow within 2,
// green below that down to the grey line (IsGrey). A quest without a level is of the bot's own: yellow. No bot
// level (0): no colour is asked, yellow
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

inline Colour ColourOf(QuestRecord const& quest, std::uint8_t level)
{
    if (quest.level <= 0 || !level)
        return Colour::Yellow;
    std::int32_t const above = quest.level - static_cast<std::int32_t>(level);
    if (above >= RED_LEVELS_ABOVE)
        return Colour::Red;
    if (above >= ORANGE_LEVELS_ABOVE)
        return Colour::Orange;
    if (above >= -YELLOW_LEVELS_BELOW)
        return Colour::Yellow;
    return IsGrey(quest, level) ? Colour::Grey : Colour::Green;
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

inline bool IsRed(QuestRecord const& quest, std::uint8_t level) { return ColourOf(quest, level) == Colour::Red; }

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

// questing-2 QS.6: a quest's reward without its level. The game's XP and money grow with the quest's level, so a
// quest above the bot would outweigh an equal one below it by its level alone, and the colour already says what the
// level means. The plan counts a quest's size instead: its XP and money as a quest of the bot's own level would
// give them (the quest's reward times this factor). A quest without a level is valued at its minimum level
// (PlannerQuests.cpp), so that level is its own here. No bot level (0): no factor
inline float LevelFactor(QuestRecord const& quest, std::uint8_t level)
{
    if (!level)
        return 1.0f;
    std::int32_t const own = quest.level > 0 ? quest.level : static_cast<std::int32_t>(quest.minLevel);
    return own > 0 ? LevelXp(level) / LevelXp(own) : 1.0f;
}

// What the plan counts of a quest's XP and money for a bot of this level: its size at the bot's level (LevelFactor)
// by its colour (ColourShare). Every price of a quest's reward goes through it: the route's needs
// (QuestFields::QuestWorth) and the goal model's class trips
inline float RewardShare(QuestRecord const& quest, std::uint8_t level)
{
    return ColourShare(ColourOf(quest, level)) * LevelFactor(quest, level);
}

// questing-2 QS5 (d): a quest that opens the next quest of its chain adds this share of that quest's own worth, the
// follow-up counted by its own colour (a red or grey one adds nothing). Its XP and money are one step deep: what the
// follow-up opens adds none to its opener; a reward upgrade further down the chain counts at the same share
// (ChainUpgrade, questing-4 QU12). A tuning value [E]: a quarter keeps a breadcrumb toward the next hub below a yellow
// quest of the bot's hub
constexpr float CHAIN_SHARE = 0.25f;

// questing-3 QT.13: what a quest's money adds at most, as a share of the quest's base (its XP at the bot's level,
// without the class quest's bonus): a quarter
constexpr float MONEY_CAP_SHARE = 0.25f;
// questing-4 QU.4: what a reward item's upgrade adds at most, in yellow quests of standard size at the bot's level
// (LevelXp): a safety bound against an outsized copper figure, not a tuning value; below it the upgrade counts by its
// size
constexpr float ITEM_CEILING_QUESTS = 5.0f;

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

// questing-2 QS5 (d): the copper an upgrade among the quest's reward items is worth to the bot, from a sorted list of
// (quest, copper) the bot's thread filled (Snapshot::upgrades); 0: none
inline std::uint32_t UpgradeOf(std::span<std::pair<std::uint32_t, std::uint32_t> const> upgrades, std::uint32_t quest)
{
    auto const it = std::lower_bound(upgrades.begin(), upgrades.end(), quest,
                                     [](std::pair<std::uint32_t, std::uint32_t> const& entry, std::uint32_t id)
                                     { return entry.first < id; });
    return it != upgrades.end() && it->first == quest ? it->second : 0;
}

// questing-4 QU12: how many links of a chain FillUpgrades reads past the quest for a reward upgrade
constexpr std::uint32_t CHAIN_DEPTH = 4;

// The best upgrade a quest's chain pays further on: the copper (copperOf(quest): GearWorth::Worth of its best reward
// item, 0: none) of the quests the chain opens, each times its own colour's share, down to CHAIN_DEPTH links. The walk
// ends at a quest the bot may not work (Follows), a missing one or one already walked; a quest without XP counts
// nothing, as its own item counts nothing
template <typename CopperOf>
std::uint32_t ChainUpgrade(QuestIndex const& index, QuestRecord const& opener, std::uint8_t level, std::uint8_t race,
                           std::uint8_t cls, CopperOf const& copperOf)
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
        float const share = quest->xpBase ? ColourShare(ColourOf(*quest, level)) : 0.0f;
        if (share > 0.0f)
            best = std::max(best, share * static_cast<float>(copperOf(*quest)));
    }
    return static_cast<std::uint32_t>(best);
}

// A quest's worth to the bot, the one formula of the route's needs (QuestFields::QuestWorth): its XP and money as
// RewardShare counts them, the class quest's bonus (bonusOf(id): its XP) by its colour, weighted; plus CHAIN_SHARE of
// its follow-up's when the bot (race, cls) may work it (Follows). No index: no follow-up. questing-3 QT.9: the copper
// weight is the level band's fixed exchange (Goals::RouteWeightsFor), never the bot's need, so the worth does not
// depend on what the bot owns. A quest's money (its follow-up's too, against the follow-up's own base) adds at most
// MONEY_CAP_SHARE of its base. QS5 (d): plus its reward item's upgrade (upgradeCopper, GearWorth::Worth's copper: what
// the bot earns more while it wears the item) at the copper weight and by the quest's colour, without the level factor:
// a higher quest's item is better and lasts longer, so it is the one term that may lift an orange quest above a green
// one (the user, QS.6). Questing-4 QU.4: the item adds at most ITEM_CEILING_QUESTS yellow quests of the bot's level,
// whatever the quest's own size or colour. The base is the game's XP only: a quest without XP gains nothing from its
// money or item. questing-4 QU12: followUp also holds CHAIN_SHARE of the best upgrade further down the chain
// (chainCopper, ChainUpgrade's copper, already by its quest's colour), under the item's ceiling. The worth is the sum
// of its parts (WorthParts): the one formula, which the route's print lists by term
struct WorthParts
{
    float xp{0.0f};           // its XP and the class quest's bonus as a yellow quest, weighted
    float money{0.0f};        // its money as a yellow quest, weighted and bounded
    float colourShare{0.0f};  // ColourShare: the share of xp and money its colour gives
    float followUp{0.0f};     // CHAIN_SHARE of the follow-up's own worth and of the chain's best upgrade
    float item{0.0f};         // the reward item's upgrade, at most ITEM_CEILING_QUESTS yellow quests

    float Sum() const { return colourShare * (xp + money) + followUp + item; }
};

// questing-3 QT33: moneyCap, itemCeiling and colourAlone are the bench's test inputs (QuestFields::RoughFigures); with
// colourAlone every quest with XP has the base of a standard-size quest at the bot's level (LevelXp), whatever its
// own XP and level
template <typename BonusOf>
WorthParts PartsOf(QuestIndex const* index, QuestRecord const& quest, std::uint8_t level, std::uint8_t race,
                   std::uint8_t cls, float xpWeight, float copperWeight, std::uint32_t upgradeCopper,
                   BonusOf const& bonusOf, float moneyCap = MONEY_CAP_SHARE, float itemCeiling = ITEM_CEILING_QUESTS,
                   bool colourAlone = false, std::uint32_t chainCopper = 0)
{
    // its base (the game's XP), class bonus and money at the bot's level, as a yellow quest; ColourShare takes the
    // colour's share. The money is bounded by the quest's own base
    auto const baseOf = [&](QuestRecord const& record)
    {
        if (colourAlone)
            return record.xpBase ? LevelXp(level) * xpWeight : 0.0f;
        return static_cast<float>(record.xpBase) * LevelFactor(record, level) * xpWeight;
    };
    auto const xpOf = [&](QuestRecord const& record) { return baseOf(record) + bonusOf(record.id) * xpWeight; };
    auto const moneyOf = [&](QuestRecord const& record)
    {
        float const money =
            static_cast<float>(std::max(record.copperReward, 0)) * LevelFactor(record, level) * copperWeight;
        return std::min(money, moneyCap * baseOf(record));
    };
    WorthParts parts;
    parts.xp = xpOf(quest);
    parts.money = moneyOf(quest);
    parts.colourShare = ColourShare(ColourOf(quest, level));
    QuestRecord const* next = index ? FollowUpOf(*index, quest) : nullptr;
    if (next && Follows(*next, race, cls))
        parts.followUp = CHAIN_SHARE * (ColourShare(ColourOf(*next, level)) * (xpOf(*next) + moneyOf(*next)));
    float const ceiling = itemCeiling * LevelXp(level) * xpWeight;
    if (chainCopper)
        parts.followUp += CHAIN_SHARE * std::min(static_cast<float>(chainCopper) * copperWeight, ceiling);
    if (upgradeCopper && baseOf(quest) > 0.0f)
        parts.item = std::min(static_cast<float>(upgradeCopper) * parts.colourShare * copperWeight, ceiling);
    return parts;
}

template <typename BonusOf>
float Worth(QuestIndex const* index, QuestRecord const& quest, std::uint8_t level, std::uint8_t race, std::uint8_t cls,
            float xpWeight, float copperWeight, std::uint32_t upgradeCopper, BonusOf const& bonusOf)
{
    return PartsOf(index, quest, level, race, cls, xpWeight, copperWeight, upgradeCopper, bonusOf).Sum();
}

// The plan's own rules, without the game's answer: a plan asks these alone of a quest its own turn-ins unlock, which
// the answer, taken before them, cannot hold
inline std::optional<Reason> Own(QuestRecord const& quest, Facts const& bot)
{
    if (Holds(bot.rewarded, quest.id))
        return Reason::Done;
    if (Holds(bot.inLog, quest.id))
        return Reason::InLog;
    if (Holds(bot.givenUp, quest.id))
        return Reason::GivenUp;
    if (Listed(quest))
        return Reason::Impossible;
    if (quest.flags & REPEAT_FLAGS)
        return Reason::Repeatable;
    if (RefusedFor(quest, SideOfRace(bot.race)))
        return Reason::Unsupported;
    if (IsRed(quest, bot.level))
        return Reason::Red;
    if (IsGrey(quest, bot.level))
        return Reason::Grey;
    if (quest.flags & INSTANCE_FLAGS)
        return Reason::Kind;
    if ((quest.flags & GROUP_FLAGS) && !bot.eliteGroup)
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
}  // namespace Take
}  // namespace Planner

#endif
