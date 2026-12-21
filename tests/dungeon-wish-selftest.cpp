/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of the dungeon wish's rules (src/Ai/World/Rpg/DungeonWishRules.h, dungeons WD5a). The invariants of
// plan section 3.4 are written first, apart from the rules they check; table cases and a search over generated bots
// and dungeons (the seed is printed; argv[1] replays it) then look for a counterexample to each:
// 1. no asker option without a quest reason, whatever gear, first visit or friend say;
// 2. never an option or a worth above 0 outside the band, with a closed tier, unoffered, locked out or without finite
//    minutes;
// 3. a joiner with a reason never answers 0, one without any never above 0;
// 4. a friend's offer is never worth less than the same offer from a stranger;
// 5. the option's figure never compares with another place: it carries only quests and minutes, and a quest's XP size
//    and copper do not change it;
// 6. a failed request is not repeated inside assembly's memory.
// Dungeons WD27 (WD.33):
// 7. a dungeon's quests are those that end inside it or whose every worked objective lies on its map, nothing else;
// 8. the take list holds only quests the member can take (the game's answer, not grey, not given up, not repeatable,
//    not impossible) whose giver its side can use stands on the meeting place's map within the bound;
// 9. the set-out waits at most the provisions wait, takes pending or not, and with none pending answers as before.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "AssemblyRules.h"
#include "DungeonCatalogRules.h"
#include "DungeonWishRules.h"

using namespace DungeonWish;
using Planner::QuestRecord;
namespace QuestFlag = Planner::QuestFlag;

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
        std::cout << "FAIL: " << what << "\n";
    }
}

bool Near(float a, float b) { return std::fabs(a - b) < 1e-4f; }

constexpr float NOT_A_NUMBER = std::numeric_limits<float>::quiet_NaN();
constexpr float ENDLESS = std::numeric_limits<float>::infinity();

// ---- The invariants, written apart from the rules they check ----

// The dungeon is open to this bot: a band holding its level, an open tier, offered, no lockout, and a way (a walk or
// the finder) with usable run and wipe figures
bool OpenTo(Dungeon const& dungeon, std::uint8_t level, bool lockedOut)
{
    bool const band = dungeon.minLevel > 0 && dungeon.minLevel <= level && level <= dungeon.maxLevel;
    bool const walk = std::isfinite(dungeon.walkMinutes) && dungeon.walkMinutes >= 0.0f;
    bool const usable = std::isfinite(dungeon.runMinutes) && dungeon.runMinutes > 0.0f &&
                        std::isfinite(dungeon.wipeRate) && dungeon.wipeRate >= 0.0f;
    return band && dungeon.tierOpen && dungeon.offered && !lockedOut && (walk || dungeon.finder) && usable;
}

// A quest reason: a dungeon quest whose colour gives a share (not grey, not red) and that counts (the game's XP or a
// class bonus)
bool HasQuestReason(Bot const& bot)
{
    for (DungeonQuest const& entry : bot.quests)
        if (entry.quest && Planner::Take::ColourShare(Planner::Take::ColourOf(*entry.quest, bot.level)) > 0.0f &&
            (entry.quest->xpBase > 0 || entry.classBonus > 0.0f))
            return true;
    return false;
}

bool GearBehind(Bot const& bot)
{
    return Strength::LevelOf(Strength::Part::Gear, bot.strength) != Strength::PartLevel::Fine;
}

bool HasJoinerReason(Dungeon const& dungeon, Bot const& bot, bool friendAsker)
{
    return OpenTo(dungeon, bot.level, bot.lockedOut) &&
           (HasQuestReason(bot) || GearBehind(bot) || bot.firstVisit || friendAsker);
}

static_assert(sizeof(Option) == 2 * sizeof(float), "the option carries only its quests and minutes");

// ---- Table cases ----

Dungeon BaseDungeon()
{
    Dungeon dungeon;
    dungeon.map = 389;
    dungeon.minLevel = 15;
    dungeon.maxLevel = 21;
    dungeon.tierOpen = true;
    dungeon.offered = true;
    dungeon.walkMinutes = 12.0f;
    dungeon.finder = false;
    dungeon.runMinutes = 40.0f;
    dungeon.wipeRate = 0.5f;
    return dungeon;
}

QuestRecord QuestAt(std::int32_t level, std::uint32_t xpBase = 100)
{
    QuestRecord quest;
    quest.id = 1000 + static_cast<std::uint32_t>(level < 0 ? 0 : level);
    quest.level = level;
    quest.flags = QuestFlag::DUNGEON_ENDER;
    quest.xpBase = xpBase;
    quest.copperReward = 500;
    return quest;
}

Bot BotAt(std::uint8_t level, std::span<DungeonQuest const> quests)
{
    Bot bot;
    bot.level = level;
    bot.strength.level = level;
    bot.quests = quests;
    return bot;
}

void MinutesTable()
{
    Tuning const tuning;
    Dungeon dungeon = BaseDungeon();
    std::optional<float> minutes = DungeonWish::Minutes(dungeon, tuning);
    Check(minutes && Near(*minutes, 12.0f + tuning.partyWaitMinutes + 40.0f + 0.5f * 6.0f),
          "walk + wait + run + wipes");

    dungeon.walkMinutes = -1.0f;
    Check(!DungeonWish::Minutes(dungeon, tuning), "no walk and no finder: no minutes");
    dungeon.walkMinutes = NOT_A_NUMBER;
    Check(!DungeonWish::Minutes(dungeon, tuning), "a walk that is not a number: no minutes");
    dungeon.walkMinutes = ENDLESS;
    Check(!DungeonWish::Minutes(dungeon, tuning), "an endless walk: no minutes");
    dungeon.finder = true;
    minutes = DungeonWish::Minutes(dungeon, tuning);
    Check(minutes && Near(*minutes, FINDER_TRAVEL_MINUTES + tuning.partyWaitMinutes + 40.0f + 3.0f),
          "no walk: the finder's minutes");
    dungeon.walkMinutes = 7.0f;
    minutes = DungeonWish::Minutes(dungeon, tuning);
    Check(minutes && Near(*minutes, 7.0f + tuning.partyWaitMinutes + 40.0f + 3.0f),
          "a walk and the finder: the walk counts");

    dungeon = BaseDungeon();
    dungeon.runMinutes = 0.0f;
    Check(!DungeonWish::Minutes(dungeon, tuning), "no run minutes: unusable");
    dungeon.runMinutes = ENDLESS;
    Check(!DungeonWish::Minutes(dungeon, tuning), "endless run minutes: unusable");
    dungeon = BaseDungeon();
    dungeon.wipeRate = -0.1f;
    Check(!DungeonWish::Minutes(dungeon, tuning), "a negative wipe rate: unusable");
    dungeon.wipeRate = NOT_A_NUMBER;
    Check(!DungeonWish::Minutes(dungeon, tuning), "a wipe rate that is not a number: unusable");
}

void Refusals()
{
    Tuning const tuning;
    Dungeon dungeon = BaseDungeon();
    Check(DungeonWish::Check(dungeon, 15, false, tuning) == Refusal::None, "the band's low edge is eligible");
    Check(DungeonWish::Check(dungeon, 21, false, tuning) == Refusal::None, "the band's high edge is eligible");
    Check(DungeonWish::Check(dungeon, 14, false, tuning) == Refusal::Band, "below the band: band");
    Check(DungeonWish::Check(dungeon, 22, false, tuning) == Refusal::Band, "above the band: band");

    Dungeon noBand = dungeon;
    noBand.minLevel = 0;
    Check(DungeonWish::Check(noBand, 18, false, tuning) == Refusal::Band, "no band: band");
    noBand.minLevel = 22;
    Check(DungeonWish::Check(noBand, 21, false, tuning) == Refusal::Band, "a band upside down: band");

    Dungeon closed = dungeon;
    closed.tierOpen = false;
    Check(DungeonWish::Check(closed, 18, false, tuning) == Refusal::Tier, "a closed tier: tier");
    Dungeon unoffered = dungeon;
    unoffered.offered = false;
    Check(DungeonWish::Check(unoffered, 18, false, tuning) == Refusal::Unoffered, "not in the catalogue: unoffered");
    Check(DungeonWish::Check(dungeon, 18, true, tuning) == Refusal::Lockout, "a lockout: lockout");
    Dungeon noWay = dungeon;
    noWay.walkMinutes = -1.0f;
    Check(DungeonWish::Check(noWay, 18, false, tuning) == Refusal::NoWay, "no walk, no finder: no way");
    noWay.finder = true;
    Check(DungeonWish::Check(noWay, 18, false, tuning) == Refusal::None, "no walk, the finder: eligible");
    Check(REFUSAL_WORDS[static_cast<std::size_t>(Refusal::NoWay)] == "no_way", "the refusal's word");
}

// Dungeons-2 WE7 (plan 3.5, WE.2): a dungeon built the catalogue's way is asked for and joined from the target band's
// lowest level, through the real chain
void AskedFromTargetBand()
{
    using DungeonCatalog::Entry;
    using DungeonCatalog::FinderFacts;
    Tuning const tuning;
    auto const build =
        [](std::uint32_t minLevel, std::uint32_t maxLevel, std::uint32_t target, std::uint32_t tMin, std::uint32_t tMax)
    {
        FinderFacts finder;
        finder.found = true;
        finder.mapId = 36;
        finder.minLevel = minLevel;
        finder.maxLevel = maxLevel;
        finder.targetLevel = target;
        finder.targetMin = tMin;
        finder.targetMax = tMax;
        DungeonCatalog::Row row;
        row.id = 6;
        row.offered = true;
        row.runMinutes = 20.0f;
        DungeonCatalog::TriggerFacts trigger;
        trigger.found = true;
        trigger.targetMapId = 36;
        Entry const entry = DungeonCatalog::EntryOf(row, finder, trigger);
        return DungeonCatalog::ToWish(entry, DungeonCatalog::Team::Alliance, true, 10.0f);
    };
    Dungeon const deadmines = build(15, 25, 19, 17, 20);
    QuestRecord const quest = QuestAt(18);
    std::array<DungeonQuest, 1> const quests = {DungeonQuest{&quest, 0, 0.0f}};
    for (std::uint8_t const level : {15, 16, 26})
    {
        Check(DungeonWish::Check(deadmines, level, false, tuning) == Refusal::Band,
              "a Deadmines band 17-25: level " + std::to_string(level) + " is out");
        Check(!AskerOption(deadmines, BotAt(level, quests), false, tuning),
              "level " + std::to_string(level) + " asks for no Deadmines");
        Check(JoinerPartsOf(deadmines, BotAt(level, quests), false, tuning).Sum() == 0.0f,
              "level " + std::to_string(level) + " joins no Deadmines");
    }
    for (std::uint8_t const level : {17, 25})
    {
        QuestRecord const own = QuestAt(level);  // not grey for the bot
        std::array<DungeonQuest, 1> const quests = {DungeonQuest{&own, 0, 0.0f}};
        Check(AskerOption(deadmines, BotAt(level, quests), false, tuning).has_value(),
              "level " + std::to_string(level) + " asks for Deadmines");
        Check(JoinerPartsOf(deadmines, BotAt(level, quests), false, tuning).Sum() > 0.0f,
              "level " + std::to_string(level) + " joins Deadmines");
    }
    AssemblyRules::Request const request = RequestOf(0, deadmines);
    Check(!request.slots.empty() && request.slots.front().minLevel == 17 && request.slots.front().maxLevel == 25,
          "Deadmines seats are asked 17-25");
    Dungeon const ragefire = build(15, 21, 16, 15, 16);
    Check(DungeonWish::Check(ragefire, 15, false, tuning) == Refusal::None, "Ragefire Chasm: level 15 is in");
}

void GearOptions()
{
    Tuning const tuning;
    Dungeon const dungeon = BaseDungeon();
    QuestRecord const yellow = QuestAt(18);
    std::vector<DungeonQuest> none;
    Bot far = BotAt(18, none);
    far.strength.gearLag = 12.0f;
    Check(Strength::LevelOf(Strength::Part::Gear, far.strength) == Strength::PartLevel::FarBehind,
          "the far gear fixture reads far behind");
    std::optional<Option> option = GearOption(dungeon, far, false, tuning);
    Check(option && Near(option->worth, tuning.gearQuests) &&
              Near(option->minutes, 12.0f + tuning.partyWaitMinutes + 40.0f + 3.0f),
          "far gear, no quest: the gear part, 56 min");
    Check(!AskerOption(dungeon, far, false, tuning), "the same bot has no asker option");

    Bot behind = far;
    behind.strength.gearLag = 7.0f;
    Check(Strength::LevelOf(Strength::Part::Gear, behind.strength) == Strength::PartLevel::Behind &&
              !GearOption(dungeon, behind, false, tuning),
          "gear only behind: no gear option");
    Bot fine = far;
    fine.strength.gearLag = 0.0f;
    Check(!GearOption(dungeon, fine, false, tuning), "fine gear: no gear option");

    Dungeon band = dungeon;
    band.minLevel = 30;
    band.maxLevel = 40;
    Dungeon tier = dungeon;
    tier.tierOpen = false;
    Dungeon unoffered = dungeon;
    unoffered.offered = false;
    Dungeon noWay = dungeon;
    noWay.walkMinutes = NOT_A_NUMBER;
    for (Dungeon const& closed : {band, tier, unoffered, noWay})
        Check(DungeonWish::Check(closed, far.level, false, tuning) != Refusal::None &&
                  !GearOption(closed, far, false, tuning),
              "far gear, a refused dungeon: no gear option");
    Bot locked = far;
    locked.lockedOut = true;
    Check(!GearOption(dungeon, locked, false, tuning), "far gear, locked out: no gear option");
    Check(!GearOption(dungeon, far, true, tuning), "far gear, a failed request in memory: no gear option");

    std::vector<DungeonQuest> quests = {{&yellow, 10, 0.5f}};
    Bot withQuest = far;
    withQuest.quests = quests;
    withQuest.firstVisit = true;
    option = GearOption(dungeon, withQuest, false, tuning);
    Check(option && Near(option->worth, tuning.gearQuests) &&
              Near(option->minutes, 12.0f + tuning.partyWaitMinutes + 40.0f + 3.0f),
          "far gear with a quest and a first visit: the same gear option");
}

void AskerOptions()
{
    Tuning const tuning;
    Dungeon const dungeon = BaseDungeon();
    QuestRecord const yellow = QuestAt(18);
    QuestRecord const ownLevel = QuestAt(-1);
    QuestRecord const green = QuestAt(14);
    QuestRecord const grey = QuestAt(12);
    QuestRecord const orange = QuestAt(21);
    QuestRecord const red = QuestAt(23);
    QuestRecord const noXp = QuestAt(18, 0);

    std::vector<DungeonQuest> quests = {{&yellow, 0, 0.0f}};
    Bot bot = BotAt(18, quests);
    std::optional<Option> option = AskerOption(dungeon, bot, false, tuning);
    Check(option && Near(option->worth, 1.0f) && Near(option->minutes, 12.0f + tuning.partyWaitMinutes + 40.0f + 3.0f),
          "a yellow quest: one quest, 56 min");

    bot.firstVisit = true;
    option = AskerOption(dungeon, bot, false, tuning);
    Check(option && Near(option->worth, 1.0f + tuning.firstVisitQuests), "the first visit adds its count");

    std::vector<DungeonQuest> none;
    Bot visitOnly = BotAt(18, none);
    visitOnly.firstVisit = true;
    visitOnly.strength.gearLag = 12.0f;
    Check(!AskerOption(dungeon, visitOnly, false, tuning), "a first visit and gear far behind: no asker option");

    std::vector<DungeonQuest> greyOnly = {{&grey, 30, 0.0f}};
    Check(!AskerOption(dungeon, BotAt(18, greyOnly), false, tuning), "a grey quest with an item: no reason");
    std::vector<DungeonQuest> redOnly = {{&red, 0, 0.0f}};
    Check(!AskerOption(dungeon, BotAt(18, redOnly), false, tuning), "a red quest: no reason");
    std::vector<DungeonQuest> noXpOnly = {{&noXp, 30, 0.0f}};
    Check(!AskerOption(dungeon, BotAt(18, noXpOnly), false, tuning), "a quest without XP or bonus: no reason");
    std::vector<DungeonQuest> noXpBonus = {{&noXp, 0, 0.5f}};
    option = AskerOption(dungeon, BotAt(18, noXpBonus), false, tuning);
    Check(option && Near(option->worth, 0.5f), "a class quest's bonus counts");

    std::vector<DungeonQuest> greenOnly = {{&green, 0, 0.0f}};
    option = AskerOption(dungeon, BotAt(18, greenOnly), false, tuning);
    Check(option && Near(option->worth, Planner::Take::SIDE_COLOUR_SHARE), "a green quest: its colour's share");
    std::vector<DungeonQuest> orangeOnly = {{&orange, 0, 0.0f}};
    option = AskerOption(dungeon, BotAt(18, orangeOnly), false, tuning);
    Check(option && Near(option->worth, Planner::Take::SIDE_COLOUR_SHARE), "an orange quest: its colour's share");
    std::vector<DungeonQuest> own = {{&ownLevel, 0, 0.0f}};
    option = AskerOption(dungeon, BotAt(18, own), false, tuning);
    Check(option && Near(option->worth, 1.0f), "a quest at the bot's own level: yellow");

    std::vector<DungeonQuest> mixed = {{&yellow, 0, 0.0f}, {&green, 0, 0.0f}, {&grey, 0, 0.0f}, {nullptr, 50, 1.0f}};
    option = AskerOption(dungeon, BotAt(18, mixed), false, tuning);
    Check(option && Near(option->worth, 1.0f + Planner::Take::SIDE_COLOUR_SHARE), "quests add; grey and none add 0");

    // The item term: 10 tenths are one weighted level, one yellow quest; doubled while the gear is behind; capped
    std::vector<DungeonQuest> item = {{&yellow, 10, 0.0f}};
    Bot fine = BotAt(18, item);
    option = AskerOption(dungeon, fine, false, tuning);
    Check(option && Near(option->worth, 2.0f), "the item term adds its upgrade");
    Bot behind = fine;
    behind.strength.gearLag = 7.0f;
    option = AskerOption(dungeon, behind, false, tuning);
    Check(GearBehind(behind) && option && Near(option->worth, 3.0f), "gear behind doubles the item term");
    std::vector<DungeonQuest> bigItem = {{&yellow, 200, 0.0f}};
    option = AskerOption(dungeon, BotAt(18, bigItem), false, tuning);
    Check(option && Near(option->worth, 1.0f + Planner::Take::ITEM_CEILING_QUESTS), "the item term is capped");
    std::vector<DungeonQuest> greenItem = {{&green, 10, 0.0f}};
    option = AskerOption(dungeon, BotAt(18, greenItem), false, tuning);
    Check(option && Near(option->worth, 2.0f * Planner::Take::SIDE_COLOUR_SHARE), "a green quest's item by its share");

    // Neither the quest's XP size nor its copper moves the figure
    QuestRecord big = yellow;
    big.xpBase = 40000;
    big.copperReward = 1000000;
    std::vector<DungeonQuest> bigQuest = {{&big, 0, 0.0f}};
    option = AskerOption(dungeon, BotAt(18, bigQuest), false, tuning);
    Check(option && Near(option->worth, 1.0f), "XP size and copper change nothing");

    // Every refusal leaves no option
    Bot locked = BotAt(18, quests);
    locked.lockedOut = true;
    Check(!AskerOption(dungeon, locked, false, tuning), "locked out: no option");
    Check(!AskerOption(dungeon, BotAt(22, quests), false, tuning), "above the band: no option");
    Dungeon closed = dungeon;
    closed.tierOpen = false;
    Check(!AskerOption(closed, BotAt(18, quests), false, tuning), "a closed tier: no option");
    Check(!AskerOption(dungeon, BotAt(18, quests), true, tuning), "a failed request in memory: no option");
}

void Joiners()
{
    Tuning tuning;
    tuning.gearQuests = 2.0f;
    tuning.firstVisitQuests = 3.0f;
    tuning.friendQuests = 4.0f;
    Dungeon const dungeon = BaseDungeon();
    QuestRecord const yellow = QuestAt(18);
    QuestRecord const grey = QuestAt(12);
    std::vector<DungeonQuest> quests = {{&yellow, 0, 0.0f}};
    std::vector<DungeonQuest> greyOnly = {{&grey, 0, 0.0f}};
    std::vector<DungeonQuest> none;

    Check(Near(JoinerWorth(dungeon, BotAt(18, quests), false, tuning), 1.0f), "a joiner's quest: its count");
    Bot gear = BotAt(18, none);
    gear.strength.gearLag = 7.0f;
    Check(Near(JoinerWorth(dungeon, gear, false, tuning), 2.0f), "gear behind: the gear count");
    gear.strength.gearLag = 12.0f;
    Check(Near(JoinerWorth(dungeon, gear, false, tuning), 2.0f), "gear far behind: the gear count");
    gear.strength.gearLag = 6.0f;
    Check(Near(JoinerWorth(dungeon, gear, false, tuning), 0.0f), "gear at its band's line: fine, no reason");
    Bot visit = BotAt(18, none);
    visit.firstVisit = true;
    Check(Near(JoinerWorth(dungeon, visit, false, tuning), 3.0f), "a first visit: its count");
    Check(Near(JoinerWorth(dungeon, BotAt(18, none), true, tuning), 4.0f), "a friend asks: the friend count");
    Check(Near(JoinerWorth(dungeon, BotAt(18, none), false, tuning), 0.0f), "no reason: 0");
    Check(Near(JoinerWorth(dungeon, BotAt(18, greyOnly), false, tuning), 0.0f), "only a grey quest: 0");

    Bot all = BotAt(18, quests);
    all.firstVisit = true;
    all.strength.gearLag = 9.0f;
    JoinerParts const parts = JoinerPartsOf(dungeon, all, true, tuning);
    Check(Near(parts.quests, 1.0f) && Near(parts.gear, 2.0f) && Near(parts.firstVisit, 3.0f) &&
              Near(parts.friendAsker, 4.0f) && Near(parts.Sum(), 10.0f),
          "every reason: the sum of their counts");
    Bot allLocked = all;
    allLocked.lockedOut = true;
    Check(Near(JoinerWorth(dungeon, allLocked, true, tuning), 0.0f), "every reason but locked out: 0");
    Dungeon unoffered = dungeon;
    unoffered.offered = false;
    Check(Near(JoinerWorth(unoffered, all, true, tuning), 0.0f), "every reason but unoffered: 0");
}

void Memory()
{
    Tuning const tuning;
    AssemblyRules::Tuning const assembly;
    Dungeon const dungeon = BaseDungeon();
    QuestRecord const yellow = QuestAt(18);
    std::vector<DungeonQuest> quests = {{&yellow, 0, 0.0f}};
    Bot const bot = BotAt(18, quests);
    constexpr std::uint32_t ASKER = 7;
    constexpr std::uint32_t ENDED = 1000;

    AssemblyRules::FailedMemory memory;
    AssemblyRules::Request ended;
    ended.asker = ASKER;
    ended.kind = AssemblyRules::Kind::Meet;
    ended.target = dungeon.map;
    ended.state = AssemblyRules::State::Ended;
    ended.reason = AssemblyRules::EndReason::Done;
    memory.Remember(ended, ENDED, assembly);
    auto const blocked = [&](std::uint32_t now)
    { return memory.Blocks(ASKER, AssemblyRules::Kind::Meet, dungeon.map, now); };
    Check(AskerOption(dungeon, bot, blocked(ENDED + 1), tuning).has_value(), "a done request blocks nothing");

    ended.reason = AssemblyRules::EndReason::Failed;
    memory.Remember(ended, ENDED, assembly);
    Check(!AskerOption(dungeon, bot, blocked(ENDED + assembly.memorySeconds - 1), tuning),
          "a failed request is not asked again inside the memory");
    Check(AskerOption(dungeon, bot, blocked(ENDED + assembly.memorySeconds), tuning).has_value(),
          "after the memory the option is back");
    Check(AskerOption(dungeon, bot, memory.Blocks(ASKER, AssemblyRules::Kind::Meet, dungeon.map + 1, ENDED + 1), tuning)
              .has_value(),
          "another dungeon is not blocked");
}

void NeedsText()
{
    using AssemblyRules::Role;
    using AssemblyRules::RoleBit;
    Dungeon const dungeon = BaseDungeon();
    struct Case
    {
        std::uint8_t roles;
        char const* needs;
        char const* name;
    };
    std::array<Case, 6> const cases = {{
        {RoleBit(Role::Tank), "12345 h15-21,d15-21,d15-21,d15-21", "a tank asker"},
        {RoleBit(Role::Healer), "12345 t15-21,d15-21,d15-21,d15-21", "a healer asker"},
        {RoleBit(Role::Damage), "12345 t15-21,h15-21,d15-21,d15-21", "a damage asker"},
        {static_cast<std::uint8_t>(RoleBit(Role::Tank) | RoleBit(Role::Healer) | RoleBit(Role::Damage)),
         "12345 h15-21,d15-21,d15-21,d15-21", "a tank, healer and damage spec fills the tank"},
        {static_cast<std::uint8_t>(RoleBit(Role::Healer) | RoleBit(Role::Damage)), "12345 t15-21,d15-21,d15-21,d15-21",
         "a healer and damage spec fills the healer"},
        {0, "12345 t15-21,h15-21,d15-21,d15-21", "no role given: damage"},
    }};
    for (Case const& entry : cases)
    {
        std::string const needs = Needs(entry.roles, dungeon);
        Check(needs == entry.needs, std::string(entry.name) + ": " + needs);
        AssemblyRules::Request parsed;
        AssemblyRules::Request const built = RequestOf(entry.roles, dungeon);
        bool same = AssemblyRules::ParseNeeds(needs, parsed) && parsed.steps == AssemblyRules::STEP_MASK &&
                    parsed.slots.size() == built.slots.size();
        for (std::size_t i = 0; same && i < parsed.slots.size(); ++i)
            same = parsed.slots[i].role == built.slots[i].role && parsed.slots[i].minLevel == dungeon.minLevel &&
                   parsed.slots[i].maxLevel == dungeon.maxLevel && !parsed.slots[i].member;
        Check(same, std::string(entry.name) + ": assembly reads it back");
        AssemblyRules::Request asked = built;
        asked.asker = 1;
        asked.deadline = 2;
        Check(AssemblyRules::Validate(asked, 1).empty(), std::string(entry.name) + ": assembly takes the request");
    }
}

// Dungeons WD26 (WD.32, WD.3): a questing group's request seeks exactly the roles its members leave open, PARTY_SIZE
// less the members, each in the band; a lone asker's is the party of one; a group whose roles leave no seat asks none
void PartyNeeds()
{
    using AssemblyRules::Role;
    using AssemblyRules::RoleBit;
    std::uint8_t const tank = RoleBit(Role::Tank);
    std::uint8_t const healer = RoleBit(Role::Healer);
    std::uint8_t const damage = RoleBit(Role::Damage);
    auto const words = [](std::optional<AssemblyRules::Request> const& request)
    {
        if (!request)
            return std::string("none");
        return AssemblyRules::FormatNeeds(*request);
    };
    struct Case
    {
        std::vector<std::uint8_t> members;
        char const* needs;
        char const* name;
    };
    std::vector<Case> const cases = {
        {{tank, damage, damage}, "12345 h15-21,d15-21", "a tank and two damage dealers: a healer and a damage dealer"},
        {{damage, healer}, "12345 t15-21,d15-21,d15-21", "a damage dealer and a healer: a tank and two damage dealers"},
        {{tank, tank, healer}, "12345 d15-21,d15-21", "a second tank deals damage: two damage dealers"},
        {{healer, healer, healer, damage}, "12345 t15-21", "surplus healers deal damage: the tank"},
        {{static_cast<std::uint8_t>(tank | healer), healer},
         "12345 d15-21,d15-21,d15-21",
         "a tank and healer spec tanks"},
        {{damage, damage, damage, damage}, "none", "four damage dealers leave no seat"},
        {{tank, healer, damage, damage, damage}, "none", "a full party asks for nothing"},
        {{}, "12345 t15-21,h15-21,d15-21,d15-21,d15-21", "no member: the whole party"},
    };
    for (Case const& entry : cases)
    {
        std::string const needs = words(PartyRequestOf(entry.members, 15, 21));
        Check(needs == entry.needs, std::string(entry.name) + ": " + needs);
    }

    // The lone asker's request is the party of one
    Dungeon const dungeon = BaseDungeon();
    for (std::uint8_t const roles : {tank, healer, damage, std::uint8_t{0}})
    {
        std::array<std::uint8_t, 1> const one = {roles};
        AssemblyRules::Request const lone = RequestOf(roles, dungeon);
        Check(words(PartyRequestOf(one, dungeon.minLevel, dungeon.maxLevel)) == AssemblyRules::FormatNeeds(lone),
              "a lone asker's request is its party of one");
    }

    // Every party of one to five members: no request, or exactly PARTY_SIZE less the members in the band
    std::uint32_t parties = 0;
    std::uint32_t wrong = 0;
    std::array<std::uint8_t, 4> const kinds = {tank, healer, damage, static_cast<std::uint8_t>(tank | healer)};
    for (std::size_t count = 1; count <= PARTY_SIZE; ++count)
    {
        std::size_t combos = 1;
        for (std::size_t i = 0; i < count; ++i)
            combos *= kinds.size();
        for (std::size_t code = 0; code < combos; ++code)
        {
            std::vector<std::uint8_t> members;
            for (std::size_t i = 0, rest = code; i < count; ++i, rest /= kinds.size())
                members.push_back(kinds[rest % kinds.size()]);
            std::optional<AssemblyRules::Request> const request = PartyRequestOf(members, 15, 21);
            ++parties;
            if (!request)
                continue;
            std::array<std::uint32_t, 4> filled = {};
            for (std::uint8_t const roles : members)
                ++filled[static_cast<std::size_t>(AskerRole(roles))];
            bool ok = request->slots.size() == PARTY_SIZE - count;
            for (AssemblyRules::Slot const& slot : request->slots)
            {
                ok = ok && slot.minLevel == 15 && slot.maxLevel == 21 && !slot.member;
                ++filled[static_cast<std::size_t>(slot.role)];
            }
            // A slot is never a role a member fills already beyond its seats: a tank and a healer at most once each
            std::uint32_t const tanks = filled[static_cast<std::size_t>(Role::Tank)];
            std::uint32_t const healers = filled[static_cast<std::size_t>(Role::Healer)];
            bool const seated = std::none_of(request->slots.begin(), request->slots.end(),
                                             [&](AssemblyRules::Slot const& slot)
                                             {
                                                 return (slot.role == Role::Tank && tanks > PARTY_TANKS) ||
                                                        (slot.role == Role::Healer && healers > PARTY_HEALERS);
                                             });
            if (!ok || !seated)
                ++wrong;
        }
    }
    Check(parties > 0 && wrong == 0,
          "every party's slots are PARTY_SIZE less its members, in the band, no second tank or healer sought (" +
              std::to_string(wrong) + " of " + std::to_string(parties) + " wrong)");

    // The band: every member inside, as the job and assembly check it
    Dungeon band = BaseDungeon();
    Check(InBand(band, band.minLevel) && InBand(band, band.maxLevel) &&
              !InBand(band, static_cast<std::uint8_t>(band.minLevel - 1)) &&
              !InBand(band, static_cast<std::uint8_t>(band.maxLevel + 1)),
          "the band holds its ends and nothing outside");
    band.minLevel = 0;
    Check(!InBand(band, 18), "no band: nobody is in it");
}

// ---- The search ----

std::string Hex(std::uint64_t value)
{
    std::ostringstream text;
    text << "0x" << std::hex << value;
    return text.str();
}

constexpr std::uint64_t SEED = 0xD0C3A5EED5A1ull;
constexpr int CASES = 4000;

struct Rng
{
    std::uint64_t state;

    std::uint32_t Next()
    {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return static_cast<std::uint32_t>(state >> 32);
    }

    std::uint32_t Below(std::uint32_t bound) { return bound ? Next() % bound : 0; }
    std::uint32_t Range(std::uint32_t low, std::uint32_t high) { return low + Below(high - low + 1); }
    bool Chance(std::uint32_t perMille) { return Below(1000) < perMille; }
    float Tenths(std::uint32_t low, std::uint32_t high) { return static_cast<float>(Range(low, high)) / 10.0f; }
};

struct Invariant
{
    char const* name = "";
    int held = 0;
    int broken = 0;
    std::string first = "";
};

std::array<Invariant, 8> invariants = {
    {{"no asker option without a quest reason"},
     {"no option or worth outside band, tier, catalogue, lockout or minutes"},
     {"a joiner with a reason never 0, one without never above 0"},
     {"a friend's offer is worth at least a stranger's"},
     {"the option carries only quests and minutes; XP size and copper move nothing"},
     {"a failed request is not repeated inside assembly's memory"},
     {"a gear option never exists outside Eligible, outside far gear or inside assembly's memory"},
     {"a gear option does not move with the bot's quests, first visit or XP size"}}};

std::string Describe(Dungeon const& dungeon, Bot const& bot)
{
    std::ostringstream text;
    text << "band " << static_cast<int>(dungeon.minLevel) << "-" << static_cast<int>(dungeon.maxLevel) << " tier "
         << dungeon.tierOpen << " offered " << dungeon.offered << " walk " << dungeon.walkMinutes << " finder "
         << dungeon.finder << " run " << dungeon.runMinutes << " wipes " << dungeon.wipeRate << "; bot "
         << static_cast<int>(bot.level) << " lockout " << bot.lockedOut << " first " << bot.firstVisit << " gearLag "
         << bot.strength.gearLag << " quests";
    for (DungeonQuest const& entry : bot.quests)
        text << " " << entry.quest->level << "/" << entry.quest->xpBase << "/" << entry.upgradeTenths << "/"
             << entry.classBonus;
    return text.str();
}

class CaseRun
{
public:
    CaseRun(int index, std::uint64_t seed) : _index(index), _seed(seed), _rng{seed} {}

    void Run()
    {
        Tuning const tuning = MakeTuning();
        Dungeon const dungeon = MakeDungeon();
        std::uint8_t const level =
            static_cast<std::uint8_t>(_rng.Chance(750) && dungeon.minLevel && dungeon.minLevel <= dungeon.maxLevel
                                          ? _rng.Range(dungeon.minLevel, dungeon.maxLevel)
                                          : _rng.Range(1, Strength::CAP_LEVEL));
        MakeQuests(level);
        Bot bot = BotAt(level, _quests);
        bot.lockedOut = _rng.Chance(100);
        bot.firstVisit = _rng.Chance(500);
        bot.strength.gearLag = _rng.Tenths(0, 120);
        bool const friendAsker = _rng.Chance(400);
        _what = Describe(dungeon, bot);

        std::optional<Option> const option = AskerOption(dungeon, bot, false, tuning);
        float const worth = JoinerWorth(dungeon, bot, friendAsker, tuning);
        float const asFriend = JoinerWorth(dungeon, bot, true, tuning);
        float const asStranger = JoinerWorth(dungeon, bot, false, tuning);
        bool const open = OpenTo(dungeon, bot.level, bot.lockedOut);

        if (!HasQuestReason(bot))
            Judge(0, !option, "an asker option without a quest reason");

        if (!open)
            Judge(1, !option && asFriend == 0.0f && asStranger == 0.0f, "an option or a worth while not open");

        bool const reason = HasJoinerReason(dungeon, bot, friendAsker);
        Judge(2, reason ? worth > 0.0f : worth == 0.0f, reason ? "a reason answered 0" : "no reason answered above 0");

        Judge(3, asFriend >= asStranger, "a friend's offer worth less than a stranger's");

        if (option)
            Judge(4, SameUnderOtherSizes(dungeon, bot, *option, tuning), "the option moved with XP size or copper");

        if (option)
            JudgeMemory(dungeon, bot, tuning);

        JudgeGear(dungeon, bot, open, tuning);

        for (std::size_t i = 0; i < invariants.size(); ++i)
            if (_exercised[i] && !_brokenHere[i])
                ++invariants[i].held;
    }

private:
    void JudgeGear(Dungeon const& dungeon, Bot const& bot, bool open, Tuning const& tuning)
    {
        bool const far = Strength::LevelOf(Strength::Part::Gear, bot.strength) == Strength::PartLevel::FarBehind;
        std::optional<Option> const gear = GearOption(dungeon, bot, false, tuning);
        Judge(6, !gear || (open && far), "a gear option outside Eligible or outside far gear");
        Judge(6, !GearOption(dungeon, bot, true, tuning), "a gear option inside assembly's memory");
        if (!gear)
            return;
        Bot other = bot;
        other.quests = {};
        other.firstVisit = !bot.firstVisit;
        std::optional<Option> const moved = GearOption(dungeon, other, false, tuning);
        Judge(7, moved && Near(moved->worth, gear->worth) && Near(moved->minutes, gear->minutes),
              "the gear option moved with quests or the first visit");
    }

    void Judge(std::size_t invariant, bool ok, char const* what)
    {
        _exercised[invariant] = true;
        if (ok)
            return;
        _brokenHere[invariant] = true;
        Invariant& entry = invariants[invariant];
        if (entry.broken++)
            return;
        std::ostringstream text;
        text << "case " << _index << " (seed " << Hex(_seed) << "): " << what << "; " << _what;
        entry.first = text.str();
    }

    Tuning MakeTuning()
    {
        Tuning tuning;
        tuning.firstVisitQuests = _rng.Tenths(1, 30);
        tuning.gearQuests = _rng.Tenths(1, 30);
        tuning.friendQuests = _rng.Tenths(1, 30);
        tuning.partyWaitMinutes = static_cast<float>(_rng.Range(0, 30));
        tuning.wipeMinutes = static_cast<float>(_rng.Range(1, 15));
        return tuning;
    }

    float Odd(float usual, std::array<float, 3> const& odd)
    {
        std::uint32_t const roll = _rng.Below(1000);
        return roll < 850 ? usual : odd[roll % odd.size()];
    }

    Dungeon MakeDungeon()
    {
        Dungeon dungeon;
        dungeon.map = _rng.Range(30, 700);
        dungeon.minLevel = static_cast<std::uint8_t>(_rng.Chance(30) ? 0 : _rng.Range(10, 75));
        dungeon.maxLevel =
            static_cast<std::uint8_t>(_rng.Chance(30) ? _rng.Range(1, 9) : dungeon.minLevel + _rng.Range(0, 10));
        dungeon.tierOpen = _rng.Chance(850);
        dungeon.offered = _rng.Chance(850);
        dungeon.walkMinutes = Odd(_rng.Tenths(0, 600), {-1.0f, NOT_A_NUMBER, ENDLESS});
        dungeon.finder = _rng.Chance(500);
        dungeon.runMinutes = Odd(static_cast<float>(_rng.Range(15, 90)), {0.0f, ENDLESS, -5.0f});
        dungeon.wipeRate = Odd(_rng.Tenths(0, 20), {-0.5f, NOT_A_NUMBER, ENDLESS});
        return dungeon;
    }

    void MakeQuests(std::uint8_t level)
    {
        std::uint32_t const count = _rng.Range(0, 4);
        _records.clear();
        _records.reserve(count);
        _quests.clear();
        for (std::uint32_t i = 0; i < count; ++i)
        {
            QuestRecord quest;
            quest.id = 20000 + i;
            std::int32_t const offset = static_cast<std::int32_t>(_rng.Range(0, 22)) - 15;
            quest.level = _rng.Chance(100) ? -1 : std::max<std::int32_t>(1, level + offset);
            quest.flags = QuestFlag::DUNGEON_ENDER;
            quest.xpBase = _rng.Chance(800) ? _rng.Range(1, 20000) : 0;
            quest.copperReward = static_cast<std::int32_t>(_rng.Range(0, 100000));
            _records.push_back(quest);
        }
        for (QuestRecord const& quest : _records)
            _quests.push_back({&quest, _rng.Chance(400) ? _rng.Range(1, 80) : 0, _rng.Chance(150) ? 0.5f : 0.0f});
    }

    // The same bot with every quest's XP (still above 0) and copper redrawn
    bool SameUnderOtherSizes(Dungeon const& dungeon, Bot const& bot, Option const& option, Tuning const& tuning)
    {
        std::vector<QuestRecord> records = _records;
        for (QuestRecord& quest : records)
        {
            if (quest.xpBase)
                quest.xpBase = _rng.Range(1, 60000);
            quest.copperReward = static_cast<std::int32_t>(_rng.Range(0, 5000000));
        }
        std::vector<DungeonQuest> quests = _quests;
        for (std::size_t i = 0; i < quests.size(); ++i)
            quests[i].quest = &records[i];
        Bot other = bot;
        other.quests = quests;
        std::optional<Option> const again = AskerOption(dungeon, other, false, tuning);
        return again && again->worth == option.worth && again->minutes == option.minutes;
    }

    // A failed end remembered at a random time, then the option asked at a time inside or after the memory
    void JudgeMemory(Dungeon const& dungeon, Bot const& bot, Tuning const& tuning)
    {
        AssemblyRules::Tuning assembly;
        assembly.memorySeconds = _rng.Range(60, 3600);
        std::uint32_t const asker = _rng.Range(1, 5000);
        std::uint32_t const ended = _rng.Range(1, 100000);
        AssemblyRules::Request request;
        request.asker = asker;
        request.kind = AssemblyRules::Kind::Meet;
        request.target = dungeon.map;
        request.state = AssemblyRules::State::Ended;
        request.reason = _rng.Chance(500) ? AssemblyRules::EndReason::Failed : AssemblyRules::EndReason::Deadline;
        AssemblyRules::FailedMemory memory;
        memory.Remember(request, ended, assembly);

        std::uint32_t const later = _rng.Range(0, 2 * assembly.memorySeconds);
        bool const blocked = memory.Blocks(asker, AssemblyRules::Kind::Meet, dungeon.map, ended + later);
        std::optional<Option> const option = AskerOption(dungeon, bot, blocked, tuning);
        if (later < assembly.memorySeconds)
            Judge(5, !option, "a failed request asked again inside the memory");
    }

    int _index;
    std::uint64_t _seed;
    Rng _rng;
    std::vector<QuestRecord> _records;
    std::vector<DungeonQuest> _quests;
    std::string _what;
    std::array<bool, 8> _exercised{};
    std::array<bool, 8> _brokenHere{};
};

// Dungeons WD5f: the set-out at the provisions place (WD.26), the exit's four cases and the edges
void SetOutCases()
{
    std::uint32_t const wait = 120;
    Check(SetsOut(true, 5, 5, 0, wait), "all provisioned at once: the party sets out at once");
    Check(!SetsOut(true, 5, 4, 10, wait), "one short: the party waits");
    Check(SetsOut(true, 5, 5, 40, wait), "the short one filled up: the party sets out before the wait's end");
    Check(!SetsOut(true, 5, 4, wait - 1, wait), "one who cannot pay: the party waits up to the wait");
    Check(SetsOut(true, 5, 4, wait, wait), "the wait is over: the party sets out short");
    Check(SetsOut(false, 5, 0, 0, wait), "no provisions place: the party sets out at once");
    Check(SetsOut(true, 4, 4, 0, wait), "an offline member is not counted, so not waited for");
    Check(!SetsOut(true, 0, 0, 10, wait) && SetsOut(true, 0, 0, wait, wait), "no member counted: only the wait's end");
}

// Dungeons WD27: a small generator for the property checks (the seed is the search's)
class Draw
{
public:
    explicit Draw(std::uint64_t seed) : _state(seed ? seed : 1) {}
    std::uint32_t Range(std::uint32_t low, std::uint32_t high)
    {
        _state ^= _state << 13;
        _state ^= _state >> 7;
        _state ^= _state << 17;
        return low + static_cast<std::uint32_t>(_state % (static_cast<std::uint64_t>(high - low) + 1));
    }
    bool Chance(std::uint32_t inThousand) { return Range(0, 999) < inThousand; }

private:
    std::uint64_t _state;
};

Planner::QuestObjective ObjectiveOn(std::vector<std::uint32_t> const& maps,
                                    Planner::ObjectiveKind kind = Planner::ObjectiveKind::Kill)
{
    Planner::QuestObjective objective;
    objective.kind = kind;
    for (std::uint32_t const map : maps)
    {
        Planner::AreaPoint area;
        area.mapId = map;
        objective.areas.push_back(area);
    }
    return objective;
}

// Invariant 7: the quests of a dungeon (InsideQuest), the index's mark (MarkDungeonObjectives) and the counts that read
// them (QuestsOn for a bot and a group, AddPartyQuests)
void InsideQuests()
{
    constexpr std::uint32_t DUNGEON = 34;
    constexpr std::uint32_t WORLD = 0;
    Planner::QuestIndex index;
    Planner::QuestPlace inside;
    inside.mapId = DUNGEON;
    Planner::QuestPlace outside;
    outside.mapId = WORLD;
    index.places = {inside, outside};
    auto const quest = [](std::uint32_t id, std::vector<Planner::QuestObjective> objectives, std::uint32_t ender)
    {
        QuestRecord record;
        record.id = id;
        record.level = 20;
        record.xpBase = 100;
        record.objectives = std::move(objectives);
        record.enders = {ender};
        return record;
    };
    QuestRecord endsInside = quest(1, {ObjectiveOn({DUNGEON})}, 0);
    endsInside.flags = QuestFlag::DUNGEON_ENDER;
    Planner::QuestObjective given = ObjectiveOn({}, Planner::ObjectiveKind::Item);
    given.given = true;
    index.quests = {
        endsInside,
        quest(2, {ObjectiveOn({DUNGEON, DUNGEON}), ObjectiveOn({WORLD}, Planner::ObjectiveKind::Turnin)}, 1),
        quest(3, {ObjectiveOn({DUNGEON}), ObjectiveOn({WORLD}, Planner::ObjectiveKind::Item)}, 1),
        quest(4, {ObjectiveOn({DUNGEON}), ObjectiveOn({}, Planner::ObjectiveKind::Item)}, 1),
        quest(5, {ObjectiveOn({WORLD}, Planner::ObjectiveKind::Turnin)}, 1),
        quest(6, {ObjectiveOn({DUNGEON}, Planner::ObjectiveKind::Object), given}, 1),
        quest(7, {ObjectiveOn({WORLD})}, 1),
        quest(8, {ObjectiveOn({DUNGEON, WORLD})}, 1),
    };
    Planner::MarkDungeonObjectives(index.quests, [](std::uint32_t map) { return map == DUNGEON; });

    std::vector<std::uint32_t> flagged;
    for (QuestRecord const& record : index.quests)
        if (record.Has(QuestFlag::DUNGEON_OBJECTIVES))
            flagged.push_back(record.id);
    Check(flagged == std::vector<std::uint32_t>{1, 2, 6},
          "the mark: every worked objective on the dungeon's map (turn-in and a given item apart), none mixed or "
          "unplaced");
    Check(Planner::ObjectivesMap(*index.Find(7)) == WORLD && !index.Find(7)->Has(QuestFlag::DUNGEON_OBJECTIVES),
          "objectives on a map that is no dungeon's: not marked");
    Check(!Planner::ObjectivesMap(*index.Find(5)), "a quest with only its turn-in has no objectives' map");

    Planner::Snapshot bot;
    bot.takeable = {1, 2, 3, 4, 5, 6, 7, 8};
    std::vector<std::uint32_t> on;
    for (DungeonQuest const& held : QuestsOn(index, bot, DUNGEON))
        on.push_back(held.quest->id);
    std::sort(on.begin(), on.end());
    Check(on == std::vector<std::uint32_t>{1, 2, 6}, "a bot's dungeon quests: ends inside or done inside");
    Check(QuestsOn(index, bot, DUNGEON + 1).empty(), "another dungeon's map counts none of them");
    Check(InsideQuest(index, *index.Find(1), DUNGEON) && InsideQuest(index, *index.Find(2), DUNGEON) &&
              !InsideQuest(index, *index.Find(3), DUNGEON) && !InsideQuest(index, *index.Find(8), DUNGEON),
          "InsideQuest: the ender's map or the objectives' map, never a mixed one");

    std::vector<PartyQuest> party;
    AddPartyQuests(index, bot, party);
    std::vector<std::uint32_t> listed;
    for (PartyQuest const& held : party)
        listed.push_back(held.quest);
    std::sort(listed.begin(), listed.end());
    Check(listed == std::vector<std::uint32_t>{1, 2, 6}, "a questing group's dungeon quests include those done inside");
    Check(QuestsOn(index, std::span<PartyQuest const>(party), DUNGEON).size() == 3,
          "the group's quests of the dungeon count the same three");

    // Held quests: an incomplete one counts as before; a complete one only where it ends inside
    Planner::Snapshot holder;
    for (std::uint32_t const id : {1u, 2u, 6u})
        holder.quests.push_back({id, 0, {}, {}});
    auto const countOn = [&](Planner::Snapshot const& member)
    {
        std::vector<std::uint32_t> ids;
        for (DungeonQuest const& held : QuestsOn(index, member, DUNGEON))
            ids.push_back(held.quest->id);
        std::sort(ids.begin(), ids.end());
        return ids;
    };
    Check(countOn(holder) == std::vector<std::uint32_t>{1, 2, 6}, "incomplete held quests count, as before");
    for (Planner::QuestSlot& slot : holder.quests)
        slot.state = Planner::QuestPlan::SLOT_COMPLETE;
    Check(countOn(holder) == std::vector<std::uint32_t>{1},
          "complete held quests count only where they end inside (done inside, handed in outside: no reason)");
    party.clear();
    AddPartyQuests(index, holder, party);
    Check(party.size() == 1 && party[0].quest == 1, "a group's list keeps a complete quest only by its inside ender");
}

// Invariant 8: the take list (TakeList), table cases and a property search
void TakeLists(std::uint64_t seed)
{
    constexpr std::uint32_t MEET_MAP = 0;
    constexpr float BOUND = 250.0f;
    Planner::QuestIndex index;
    auto const place = [](std::uint32_t map, float x, std::uint8_t hostileTo = 0, bool otherPhase = false)
    {
        Planner::QuestPlace giver;
        giver.mapId = map;
        giver.x = x;
        giver.hostileTo = hostileTo;
        giver.otherPhase = otherPhase;
        return giver;
    };
    // 0 at the meeting place, 1 at 100 yd, 2 at 300 yd, 3 hostile to the Alliance at 10 yd, 4 on another map, 5 in
    // another phase, 6 on the bound
    index.places = {place(MEET_MAP, 0.0f),     place(MEET_MAP, 100.0f), place(MEET_MAP, 300.0f),
                    place(MEET_MAP, 10.0f, 1), place(1, 0.0f),          place(MEET_MAP, 5.0f, 0, true),
                    place(MEET_MAP, BOUND)};
    auto const quest =
        [](std::uint32_t id, std::vector<std::uint32_t> givers, std::int32_t level = 20, std::uint16_t flags = 0)
    {
        QuestRecord record;
        record.id = id;
        record.level = level;
        record.flags = flags;
        record.givers = std::move(givers);
        return record;
    };
    QuestRecord impossible = quest(20, {0});
    impossible.impossible = "no_spawn";
    index.quests = {quest(10, {1}),
                    quest(11, {2}),
                    quest(12, {1, 0}),
                    quest(13, {3}),
                    quest(14, {4}),
                    quest(15, {5}),
                    quest(16, {0}, 20, QuestFlag::REPEATABLE),
                    quest(17, {0}, 20, QuestFlag::DAILY),
                    quest(18, {0}, 5),
                    quest(19, {0}, -1),
                    impossible,
                    quest(21, {0}),
                    quest(22, {0}),
                    quest(23, {}),
                    quest(24, {6})};
    std::vector<TakeCandidate> candidates;
    for (QuestRecord const& record : index.quests)
        candidates.push_back({record.id, record.id != 21, record.id == 22});
    candidates.push_back({99, true, false});  // not in the index

    TakeFacts facts;
    facts.greyLevel = 10;
    facts.mapId = MEET_MAP;
    facts.bound = BOUND;
    auto const ids = [&index, &candidates](TakeFacts const& asked)
    {
        std::vector<std::uint32_t> result;
        for (Take const& take : TakeList(index, candidates, asked))
            result.push_back(take.quest);
        return result;
    };
    Check(ids(facts) == std::vector<std::uint32_t>{12, 19, 10, 24},
          "the Alliance member's list: takeable, usable givers within the bound, nearest first, then by id");
    std::vector<Take> const alliance = TakeList(index, candidates, facts);
    Check(alliance.front().giver == 0 && Near(alliance.front().yards, 0.0f) && alliance[2].giver == 1 &&
              Near(alliance[2].yards, 100.0f),
          "a quest with two givers is walked to its nearest, its yards from the meeting place");
    TakeFacts horde = facts;
    horde.team = 1;
    Check(ids(horde) == std::vector<std::uint32_t>{12, 19, 13, 10, 24}, "a giver hostile to one side serves the other");
    TakeFacts tight = facts;
    tight.bound = 0.0f;
    Check(ids(tight) == std::vector<std::uint32_t>{12, 19}, "a bound of 0: only givers at the meeting place");
    TakeFacts broken = facts;
    broken.bound = NOT_A_NUMBER;
    Check(ids(broken).empty(), "no bound: no take");
    TakeFacts elsewhere = facts;
    elsewhere.mapId = 1;
    Check(ids(elsewhere) == std::vector<std::uint32_t>{14}, "only givers on the meeting place's map");
    Check(TakeList(index, std::span<TakeCandidate const>(), facts).empty(), "no candidate: an empty list");

    Draw draw(seed);
    std::uint32_t broke = 0;
    for (std::uint32_t round = 0; round < 2000; ++round)
    {
        std::vector<TakeCandidate> drawn;
        for (QuestRecord const& record : index.quests)
            if (draw.Chance(700))
                drawn.push_back({record.id, draw.Chance(600), draw.Chance(150)});
        TakeFacts asked = facts;
        asked.team = static_cast<std::uint8_t>(draw.Range(0, 1));
        asked.greyLevel = static_cast<std::int32_t>(draw.Range(0, 30));
        asked.bound = static_cast<float>(draw.Range(0, 400));
        std::vector<Take> const takes = TakeList(index, drawn, asked);
        float last = -1.0f;
        for (Take const& take : takes)
        {
            auto const it = std::find_if(drawn.begin(), drawn.end(), [&take](TakeCandidate const& candidate)
                                         { return candidate.quest == take.quest; });
            QuestRecord const* const record = index.Find(take.quest);
            Planner::QuestPlace const& giver = index.places[take.giver];
            bool const ok = it != drawn.end() && it->canTake && !it->givenUp && record &&
                            !(record->flags & (QuestFlag::REPEATABLE | QuestFlag::DAILY)) &&
                            record->impossible.empty() && !(record->level > 0 && record->level <= asked.greyLevel) &&
                            giver.mapId == asked.mapId && Planner::EnderUsable(giver, asked.team) &&
                            take.yards <= asked.bound && take.yards >= last;
            last = take.yards;
            if (!ok)
                ++broke;
        }
    }
    Check(!broke, "search: every listed quest is takeable, its giver usable and within the bound, nearest first");
}

// Invariant 9: the set-out with takes pending (SetsOut's pendingTakes)
void SetOutTakes(std::uint64_t seed)
{
    std::uint32_t const wait = 30;
    Check(!SetsOut(true, 5, 5, 0, wait, 1), "a member with a take pending holds a provisioned party");
    Check(SetsOut(true, 5, 5, 12, wait, 0), "the take done: the party sets out before the wait's end");
    Check(SetsOut(true, 5, 5, wait, wait, 2), "the wait is over: the party sets out with takes pending");
    Check(!SetsOut(false, 5, 0, 10, wait, 1) && SetsOut(false, 5, 0, wait, wait, 1),
          "no provisions place: pending takes hold it up to the wait");
    Check(SetsOut(false, 5, 0, 0, wait, 0), "no provisions place and nothing pending: at once, as before");

    Draw draw(seed ^ 0x5e70u);
    std::uint32_t broke = 0;
    for (std::uint32_t round = 0; round < 5000; ++round)
    {
        bool const place = draw.Chance(500);
        std::uint32_t const members = draw.Range(0, 5);
        std::uint32_t const provisioned = draw.Range(0, members);
        std::uint32_t const pending = draw.Chance(500) ? 0 : draw.Range(1, 5);
        std::uint32_t const asked = draw.Range(1, 200);
        std::uint32_t const waited = draw.Range(0, 2 * asked);
        bool const out = SetsOut(place, members, provisioned, waited, asked, pending);
        bool const before = !place || waited >= asked || (members && provisioned >= members);
        if ((waited >= asked && !out) || (!pending && out != before) || (pending && waited < asked && out))
            ++broke;
    }
    Check(!broke, "search: never past the wait, held while takes are pending, the old answers with none");
}

// Dungeons WE4: the party limit follows the online count; asking purposes never count
void CapRules(std::uint64_t seed)
{
    using DungeonWish::AtLimit;
    using DungeonWish::PartyLimit;
    Check(PartyLimit(10, 2170, 1) == 21, "limit: 2170 online at 1 per hundred is 21");
    Check(PartyLimit(10, 500, 1) == 10 && PartyLimit(10, 0, 1) == 10 && PartyLimit(10, 5000, 0) == 10,
          "limit: a small share, no bots or no share keep the configured floor");
    Check(PartyLimit(1, 100000, 0) == 1, "limit: the overlay's 1 with no share is exactly 1");
    Check(PartyLimit(0xFFFFFFFFu, 0xFFFFFFFFu, 1000) == 0xFFFFFFFFu && PartyLimit(1, 0xFFFFFFFFu, 1000) == 0xFFFFFFFFu,
          "limit: no overflow at the extreme inputs");
    Check(!AtLimit(0, 1) && !AtLimit(9, 10) && AtLimit(10, 10) && AtLimit(11, 10), "at limit: false below, true at it");

    Draw draw(seed ^ 0xca9u);
    std::uint32_t broke = 0;
    for (std::uint32_t round = 0; round < 5000; ++round)
    {
        std::uint32_t const configured = draw.Range(1, 1000);
        std::uint32_t const online = draw.Range(0, 20000);
        std::uint32_t const share = draw.Range(0, 1000);
        std::uint32_t const limit = PartyLimit(configured, online, share);
        bool const ok = limit >= configured && PartyLimit(configured, online + draw.Range(0, 5000), share) >= limit &&
                        PartyLimit(configured, online, share + draw.Range(0, 100)) >= limit &&
                        (!online || !share ? limit == configured : true) &&
                        limit == std::max<std::uint64_t>(configured, std::uint64_t{online} * share / 100) &&
                        !AtLimit(limit - 1, limit) && AtLimit(limit, limit);
        broke += !ok;
    }
    Check(!broke, "search: the limit is never below the configured count, follows online count and share");
}

void Search(std::uint64_t seed)
{
    std::cout << "seed=" << Hex(seed) << " cases=" << CASES << "\n";
    for (int index = 0; index < CASES; ++index)
    {
        std::uint64_t const caseSeed = seed ^ (static_cast<std::uint64_t>(index + 1) * 0x9E3779B97F4A7C15ull);
        CaseRun(index, caseSeed ? caseSeed : 1).Run();
    }

    for (std::size_t i = 0; i < invariants.size(); ++i)
    {
        Invariant const& entry = invariants[i];
        std::cout << "invariant " << i + 1 << " (" << entry.name << "): held over " << entry.held << " generated cases";
        if (entry.broken)
            std::cout << ", broken in " << entry.broken << "; first: " << entry.first;
        std::cout << "\n";
        Check(!entry.broken, std::string("invariant ") + entry.name + " (search seed " + Hex(seed) + ")");
        Check(entry.held > 0, std::string("invariant ") + entry.name + " exercised by the search");
    }
}
}  // namespace

int main(int argc, char** argv)
{
    std::uint64_t seed = SEED;
    if (argc > 1)
        seed = std::strtoull(argv[1], nullptr, 0);

    MinutesTable();
    Refusals();
    AskedFromTargetBand();
    AskerOptions();
    GearOptions();
    Joiners();
    Memory();
    NeedsText();
    PartyNeeds();
    SetOutCases();
    InsideQuests();
    TakeLists(seed);
    SetOutTakes(seed);
    CapRules(seed);
    Search(seed);

    std::cout << "dungeon-wish: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
