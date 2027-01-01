/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Item use plan WI8a (INTERFACE 1.12): the buff picker of ItemBuffRules.h on records of the committed dump. Hand
// cases print the picks per role for the holdings of scenario wi-buff block A (the plan's readable proof: the
// scenario expects what this prints), what excludes what, the held auras' slots, the worth gate; then a seeded
// random search over the dump's buff records counts the invariants B1..B5, each of which must stay 0.

#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "BuffEnd.h"
#include "ItemBuffRules.h"
#include "ItemUseFacts.h"

using namespace ItemUse;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool condition, std::string const& what)
{
    if (condition)
    {
        ++passed;
        std::cout << "ok: " << what << "\n";
        return;
    }

    ++failed;
    std::cout << "FAIL: " << what << "\n";
}

std::map<std::uint32_t, Record> byEntry;  // the first buff record of each item
std::vector<Record> pool;                 // every buff record of the dump
std::vector<Record> coatPool;             // every coating record of the dump (WI8b)
std::map<std::uint32_t, std::string> names;

std::string byEntryName(std::uint32_t entry)
{
    auto const it = names.find(entry);
    return it == names.end() ? std::string("?") : it->second;
}

constexpr std::uint32_t FOOD = 34754;  // Mega Mammoth Meal

Record Rec(std::uint32_t entry)
{
    auto const it = byEntry.find(entry);
    if (it == byEntry.end())
    {
        Check(false, "the dump has a buff record of item " + std::to_string(entry));
        return Record{};
    }
    return it->second;
}

UsableEntry Entry(Record const& record, std::uint32_t id)
{
    UsableEntry entry;
    entry.record = id;
    entry.item.entry = record.itemEntry;
    entry.kind = Kind::LongBuff;
    entry.count = 1;
    entry.consumed = record.consumed;
    entry.replaceCopper = record.replaceCopper;
    entry.ready = true;
    return entry;
}

struct Holding
{
    std::vector<UsableEntry> list;
    std::vector<Record> records;
    std::vector<std::uint32_t> groups;  // the held auras
    std::vector<std::int32_t> amounts;
    std::vector<std::uint32_t> companion;  // groups of a companion's aura that took a buff before
};

Holding Hold(std::vector<std::uint32_t> const& entries)
{
    Holding holding;
    for (std::uint32_t const entry : entries)
    {
        holding.records.push_back(Rec(entry));
        holding.list.push_back(Entry(holding.records.back(), static_cast<std::uint32_t>(holding.list.size())));
    }
    return holding;
}

void HoldAura(Holding& holding, Record const& record, std::int32_t amount)
{
    for (std::size_t i = 0; i < record.groupCount && i < MAX_GROUPS; ++i)
    {
        holding.groups.push_back(record.groups[i]);
        holding.amounts.push_back(amount);
    }
}

BuffBot Bot(Role role, Ahead ahead, Holding const& holding, std::uint32_t earn = 1000)
{
    BuffBot bot;
    bot.role = role;
    bot.level = 80;
    bot.ahead = ahead;
    bot.auraGroups = holding.groups;
    bot.auraAmounts = holding.amounts;
    bot.companionGroups = holding.companion;
    bot.earnCopperPerMinute = earn;
    bot.deathCopper = DeathCopper(earn, 0);
    return bot;
}

std::vector<BuffPick> Pick(BuffBot const& bot, Holding const& holding)
{
    return PickBuffs(bot, holding.list, holding.records);
}

std::string Show(std::vector<BuffPick> const& picks, Holding const& holding)
{
    std::ostringstream out;
    out << std::fixed << std::setprecision(1);
    for (BuffPick const& pick : picks)
        out << "\n    " << BuffChoice(pick) << " " << holding.list[pick.usable].item.entry << " ("
            << byEntryName(holding.list[pick.usable].item.entry) << ") " << BuffReasonWord(pick.reason)
            << " score=" << pick.score << " saves=" << pick.verdict.savesCopper << " cost=" << pick.verdict.costCopper;
    return out.str();
}

// The entries a pick list uses, in slot order
std::vector<std::uint32_t> Used(std::vector<BuffPick> const& picks, Holding const& holding)
{
    std::vector<std::uint32_t> used;
    for (BuffPick const& pick : picks)
        if (pick.use)
            used.push_back(holding.list[pick.usable].item.entry);
    return used;
}

bool HasPick(std::vector<BuffPick> const& picks, Exclude slot, bool use, BuffReason reason)
{
    for (BuffPick const& pick : picks)
        if (pick.slot == slot && pick.use == use && pick.reason == reason)
            return true;
    return false;
}
bool Load(std::string const& root)
{
    std::ifstream in(root + "/tests/fixtures/item-use-dump.txt", std::ios::binary);
    if (!in)
        return false;
    std::string line;
    while (std::getline(in, line))
        if (std::optional<DumpRow> const row = ParseDumpLine(line))
            if (row->record.source == Source::ItemSpell &&
                (IsBuffSlot(row->record.exclude) || row->record.exclude == Exclude::Coating))
            {
                if (row->record.exclude == Exclude::Coating)
                    coatPool.push_back(row->record);
                else
                    pool.push_back(row->record);
                byEntry.emplace(row->record.itemEntry, row->record);
                names.emplace(row->record.itemEntry, row->name);
            }
    return !pool.empty();
}

void PrintTables()
{
    std::cout << std::fixed << std::setprecision(2);
    std::cout << "tables: Ahead (none dungeon elite group bg) danger/share/minutes:";
    for (std::size_t i = 0; i < AHEAD_COUNT; ++i)
        std::cout << " " << AHEAD_WORDS[i] << "=" << AHEAD_DANGER[i] << "/" << AHEAD_SHARE[i] << "/"
                  << AHEAD_MINUTES[i];
    std::cout << "; well-fed minutes " << WELL_FED_MINUTES << "\n";
    char const* roles[] = {"tank", "healer", "melee", "ranged", "caster"};
    for (std::size_t r = 0; r < ROLE_WEIGHTS.size(); ++r)
    {
        std::cout << "weights " << roles[r] << ":";
        for (std::size_t s = 0; s < BUFF_STAT_COUNT; ++s)
            if (ROLE_WEIGHTS[r][s] > 0.0f)
                std::cout << " " << BUFF_STAT_WORDS[s] << "=" << ROLE_WEIGHTS[r][s];
        std::cout << "\n";
    }
}

void ExcludeCases()
{
    Record const flask = Rec(46377);
    Record const battle = Rec(39666);
    Record const battle2 = Rec(40073);
    Record const guardian = Rec(40078);
    Record const strength = Rec(43466);
    Record const intellect = Rec(37092);
    Record const food = Rec(FOOD);
    Record otherFood{};
    for (Record const& record : pool)
        if (record.exclude == Exclude::WellFed && record.itemEntry != FOOD)
        {
            otherFood = record;
            break;
        }
    Check(Excludes(flask, battle) && Excludes(battle, flask), "excludes: a flask and a battle elixir");
    Check(Excludes(flask, guardian), "excludes: a flask and a guardian elixir");
    Check(Excludes(flask, Rec(46379)), "excludes: two flasks");
    Check(!Excludes(battle, guardian), "excludes: a battle and a guardian elixir stack");
    Check(Excludes(battle, battle2), "excludes: two battle elixirs");
    Check(Excludes(food, otherFood), "excludes: two buff foods");
    Check(Excludes(strength, intellect), "excludes: two scrolls of different stats (group 1087, the probe)");
    Check(!Excludes(strength, flask) && !Excludes(food, guardian) && !Excludes(food, strength),
          "excludes: a scroll, a food and a flask or elixir stack");

    BuffWeights const stats = BuffStats(food);
    Check(stats[static_cast<std::size_t>(BuffStat::AttackPower)] == 80.0f &&
              stats[static_cast<std::size_t>(BuffStat::Stamina)] == 40.0f &&
              stats[static_cast<std::size_t>(BuffStat::Health)] == 0.0f,
          "stats: Mega Mammoth Meal is 80 ap, 80 rap, 40 sta from its triggered spell; the eating adds nothing");
    Check(BuffMinutes(food) == WELL_FED_MINUTES && BuffMinutes(flask) == 60.0f && BuffMinutes(strength) == 30.0f,
          "minutes: buff food by WELL_FED_MINUTES, flask 60, scroll 30");
    Ahead ahead = Ahead::None;
    Check(AheadOfWord("bg", ahead) && ahead == Ahead::Battleground && AheadWord(Ahead::Elite) == "elite" &&
              !AheadOfWord("raid", ahead),
          "ahead words");
}

struct RoleCase
{
    char const* name;
    Role role;
    std::uint32_t flask;
    std::uint32_t battle;
    std::uint32_t guardian;
    std::uint32_t scroll;
};

// wi-buff block A's holdings per role (scratchpad/item-use/gen-wi-buff.py R)
constexpr RoleCase ROLE_CASES[] = {
    {"tank", Role::Tank, 46379, 40073, 40078, 37094},       {"healer", Role::Healer, 46376, 40070, 40109, 37092},
    {"melee-agi", Role::Melee, 46377, 39666, 40078, 43464}, {"melee-str", Role::Melee, 46377, 40073, 40078, 43466},
    {"ranged", Role::Ranged, 46377, 39666, 40078, 43464},   {"caster", Role::Caster, 46376, 40070, 44332, 37092},
};

Holding RoleHolding(RoleCase const& c) { return Hold({c.flask, c.battle, c.guardian, c.scroll, FOOD}); }

void RoleCases()
{
    for (RoleCase const& c : ROLE_CASES)
    {
        Holding const holding = RoleHolding(c);
        std::vector<BuffPick> const picks = Pick(Bot(c.role, Ahead::Dungeon, holding), holding);
        std::cout << "pick ahead-" << c.name << " (dungeon, earn 1000):" << Show(picks, holding) << "\n";
        std::vector<std::uint32_t> const want = {c.flask, FOOD, c.scroll};
        Check(Used(picks, holding) == want, std::string("ahead-") + c.name + ": the flask, the food and the scroll");
        Check(HasPick(picks, Exclude::Flask, true, BuffReason::AheadDungeon) && picks.size() == 3,
              std::string("ahead-") + c.name + ": use:flask ahead_dungeon, no elixir row");
    }

    // Flask of Pure Mojo against Spellpower Elixir and Mighty Mageblood: the elixirs score more, so the earning
    // rate decides (at 1000 the 2 g elixirs are not worth it): why block A's healer holds Frost Wyrm instead
    Holding const mojo = Hold({46378, 40070, 40109, 37092, FOOD});
    std::vector<BuffPick> const low = Pick(Bot(Role::Healer, Ahead::Dungeon, mojo), mojo);
    std::vector<BuffPick> const high = Pick(Bot(Role::Healer, Ahead::Dungeon, mojo, 2000), mojo);
    std::cout << "pick healer Pure Mojo, earn 1000:" << Show(low, mojo) << "\n";
    std::cout << "pick healer Pure Mojo, earn 2000:" << Show(high, mojo) << "\n";
    Check(HasPick(low, Exclude::Flask, true, BuffReason::AheadDungeon),
          "mojo: at earn 1000 the flask (elixirs not worth)");
    Check(HasPick(high, Exclude::BattleElixir, true, BuffReason::AheadDungeon) &&
              HasPick(high, Exclude::GuardianElixir, true, BuffReason::AheadDungeon) && high.size() == 4,
          "mojo: at earn 2000 the two elixirs (118 > 90), no flask row");

    for (auto const& [ahead, word] :
         {std::pair{Ahead::Elite, "elite"}, std::pair{Ahead::Group, "group"}, std::pair{Ahead::Battleground, "bg"}})
    {
        Holding const holding = RoleHolding(ROLE_CASES[2]);
        std::vector<BuffPick> const picks = Pick(Bot(Role::Melee, ahead, holding), holding);
        std::cout << "pick ahead-" << word << " (melee-agi):" << Show(picks, holding) << "\n";
        Check(!Used(picks, holding).empty() && HasPick(picks, Exclude::Scroll, true, AheadReason(ahead)),
              std::string("ahead-") + word + ": uses something, the scroll with ahead_" + word);
    }
    {
        Holding const holding = RoleHolding(ROLE_CASES[2]);
        std::vector<BuffPick> const picks = Pick(Bot(Role::Melee, Ahead::Elite, holding), holding);
        Check(HasPick(picks, Exclude::Flask, false, BuffReason::NotWorth),
              "ahead-elite: a flask is not worth 5 minutes");
    }

    {
        // VX4: an arena takes the long buffs away at the gate, so its queue asks for none
        Holding const holding = RoleHolding(ROLE_CASES[2]);
        auto const picked = [&holding](AheadSignals const& signals)
        {
            std::vector<BuffPick> const picks = Pick(Bot(Role::Melee, LiveAhead(signals), holding), holding);
            return std::any_of(picks.begin(), picks.end(), [](BuffPick const& pick) { return pick.use; });
        };
        Check(!picked({.queued = true}), "queued for an arena: no buff item");
        Check(!picked({.queued = true, .inGroup = true}), "queued for an arena as a team: no buff item");
        Check(picked({.queued = true, .queuedForBattleground = true}), "queued for a battleground: buff items");
        Check(LiveAhead({.inBattleground = true, .queued = true}) == Ahead::Battleground,
              "inside a match: the match is ahead");
        Check(LiveAhead({.inDungeon = true, .inGroup = true}) == Ahead::Dungeon &&
                  LiveAhead({.inGroup = true}) == Ahead::Group && LiveAhead({}) == Ahead::None,
              "no queue: dungeon, group or nothing");
    }

    for (RoleCase const& c : ROLE_CASES)
    {
        Holding const holding = RoleHolding(c);
        std::vector<BuffPick> const none = Pick(Bot(c.role, Ahead::None, holding), holding);
        BuffBot control = Bot(c.role, Ahead::Dungeon, holding);
        control.control = true;
        std::vector<BuffPick> const kept = Pick(control, holding);
        bool noneOk = !none.empty();
        for (BuffPick const& pick : none)
            noneOk = noneOk && !pick.use && pick.reason == BuffReason::NothingAhead;
        bool controlOk = !kept.empty();
        for (BuffPick const& pick : kept)
            controlOk = controlOk && !pick.use && pick.reason == BuffReason::Control;
        Check(noneOk, std::string("none-") + c.name + ": every row skip nothing_ahead");
        Check(controlOk, std::string("control-") + c.name + ": every row skip control");
    }
}

// Economy 3 EF4: what the last buff of an item ended by. Spells: 8091 the armour scroll, 8118 the strength scroll,
// 8072 the armour of a companion's totem (it excludes 8091 only)
void EndCases()
{
    auto const totem = [](std::uint32_t lost) { return lost == 8091; };
    auto const word = [](BuffEnds const& ends, std::uint32_t entry)
    { return ends.Find(entry) ? std::string(BuffEndWord(ends.Find(entry)->end)) : std::string("none"); };

    auto const shaman = [] { return std::uint64_t{77}; };
    BuffEnds ends;
    Check(!ends.Find(3013) && !ends.Find(0), "buff end: nothing remembered before the first use");
    ends.Used(3013, 8091, 1000, true);
    ends.Used(954, 8118, 2000, true);
    ends.Came(8072, true, 3000, totem, shaman);
    Check(word(ends, 3013) == "last_on", "buff end: an aura beside a running buff changes nothing");
    ends.Gone(8091, 1, 5000);
    Check(word(ends, 3013) == "last_removed" && word(ends, 954) == "last_on", "buff end: only the lost buff ended");
    ends.Came(6673, true, 5001, [](std::uint32_t) { return false; }, shaman);
    ends.Came(8072, true, 5002, totem, shaman);
    ends.Came(9999, false, 5003, totem, shaman);
    LastBuff const* last = ends.Find(3013);
    Check(last && last->end == BuffEnd::Replaced && last->bySpell == 8072 && last->byOther && last->endMs == 5000,
          "buff end: replaced by the companion's aura, not by the one before or after it");
    ends.Gone(8118, 1, 6000);
    ends.Came(8072, true, 6000 + BuffEnds::REPLACE_MS + 1, [](std::uint32_t) { return true; }, shaman);
    Check(word(ends, 954) == "last_removed", "buff end: an aura that comes later took nothing");
    ends.Used(3013, 8091, 9000, true);
    Check(word(ends, 3013) == "last_on" && ends.Find(3013)->bySpell == 0, "buff end: a new use starts anew");
    ends.Used(3013, 8091, 9500, false);
    Check(word(ends, 3013) == "last_never_on", "buff end: a use that left no aura");

    std::vector<std::string> const words = {"last_removed", "last_cancelled", "last_enemy", "last_expired",
                                            "last_death"};
    for (std::uint32_t mode = 1; mode <= words.size(); ++mode)
    {
        BuffEnds one;
        one.Used(3013, 8091, 0, true);
        one.Gone(8091, mode, 10);
        one.Came(8072, true, 10, totem, shaman);
        Check(word(one, 3013) == (mode == 1 ? "last_replaced" : words[mode - 1]),
              "buff end: remove mode " + std::to_string(mode));
    }
    for (std::uint32_t entry = 1; entry <= 6; ++entry)
        ends.Used(entry, entry, 0, true);
    Check(!ends.Find(954) && !ends.Find(3013) && ends.Find(1) && ends.Find(6), "buff end: the last six items are kept");
}

// Economy 3 EF4 (EF.5): a companion's aura took the armour scroll. No buff of its spell groups is used while its caster
// is in the bot's group
void CompanionCases()
{
    constexpr std::uint32_t ARMOUR_GROUP = 1086;    // the armour scrolls and Stoneskin Totem's aura
    constexpr std::uint32_t STRENGTH_GROUP = 1088;  // the strength and agility scrolls and Strength of Earth
    auto const all = [](std::uint32_t) { return true; };
    auto const shaman = [] { return std::uint64_t{77}; };
    auto const here = [](std::uint64_t owner) { return owner == 77; };
    auto const gone = [](std::uint64_t) { return false; };

    BuffEnds ends;
    ends.Used(3013, 8091, 0, true);
    Check(ends.CompanionSpells(here).empty(), "companion: a running buff names none");
    ends.Gone(8091, 1, 10);
    ends.Came(8156, true, 10, all, shaman);
    Check(ends.CompanionSpells(here) == std::vector<std::uint32_t>{8156},
          "companion: the aura while its caster is here");
    Check(ends.CompanionSpells(gone).empty(), "companion: none once the caster left");
    Check(ends.CompanionSpells(here).empty() && ends.Find(3013)->end == BuffEnd::Replaced,
          "companion: a caster who left is forgotten, the row's word stays");
    ends.Used(954, 8118, 20, true);
    ends.Gone(8118, 1, 30);
    ends.Came(8091, false, 30, all, shaman);
    Check(ends.CompanionSpells([](std::uint64_t) { return true; }).empty(), "companion: the bot's own scroll is none");

    Holding armour = Hold({3013, FOOD});
    std::vector<BuffPick> picks = Pick(Bot(Role::Tank, Ahead::Dungeon, armour), armour);
    Check(HasPick(picks, Exclude::Scroll, true, BuffReason::AheadDungeon), "companion: the scroll is read without one");
    armour.companion = {ARMOUR_GROUP};
    picks = Pick(Bot(Role::Tank, Ahead::Dungeon, armour), armour);
    std::cout << "pick companion-took-it (tank):" << Show(picks, armour) << "\n";
    Check(HasPick(picks, Exclude::Scroll, false, BuffReason::Companion) &&
              Used(picks, armour) == std::vector<std::uint32_t>{FOOD},
          "companion: skip:scroll companion, the food still eaten");
    armour.companion = {STRENGTH_GROUP};
    picks = Pick(Bot(Role::Tank, Ahead::Dungeon, armour), armour);
    Check(HasPick(picks, Exclude::Scroll, true, BuffReason::AheadDungeon),
          "companion: an aura of another group stops nothing");
}

void AuraCases()
{
    RoleCase const& str = ROLE_CASES[3];
    // scroll-weaker: Scroll of Strength VII (25) under the aura of VIII (spell 58449, 30)
    Holding weaker = Hold({str.flask, str.battle, str.guardian, 43465, FOOD});
    HoldAura(weaker, Rec(43466), 30);
    std::vector<BuffPick> picks = Pick(Bot(Role::Melee, Ahead::Dungeon, weaker), weaker);
    std::cout << "pick scroll-weaker (melee-str):" << Show(picks, weaker) << "\n";
    Check(HasPick(picks, Exclude::Scroll, false, BuffReason::Excluded) &&
              Used(picks, weaker) == std::vector<std::uint32_t>{str.flask, FOOD},
          "scroll-weaker: skip:scroll excluded, the flask and the food still used");

    Holding stronger = Hold({str.flask, 43466, FOOD});
    HoldAura(stronger, Rec(43465), 25);
    picks = Pick(Bot(Role::Melee, Ahead::Dungeon, stronger), stronger);
    Check(HasPick(picks, Exclude::Scroll, true, BuffReason::AheadDungeon), "scroll-stronger: VIII replaces a held VII");

    Holding intellect = Hold({37092});
    HoldAura(intellect, Rec(37092), 48);  // the same scroll is on
    picks = Pick(Bot(Role::Caster, Ahead::Dungeon, intellect), intellect);
    Check(HasPick(picks, Exclude::Scroll, false, BuffReason::Excluded), "scroll-equal: the same scroll is not renewed");

    Holding flaskOn = RoleHolding(str);
    HoldAura(flaskOn, Rec(str.flask), 180);
    picks = Pick(Bot(Role::Melee, Ahead::Dungeon, flaskOn), flaskOn);
    std::cout << "pick flask on (melee-str):" << Show(picks, flaskOn) << "\n";
    Check(HasPick(picks, Exclude::Flask, false, BuffReason::Excluded) &&
              Used(picks, flaskOn) == std::vector<std::uint32_t>{FOOD, str.scroll},
          "flask-on: no flask and no elixir over a held flask; the food and the scroll");

    Holding battleOn = Hold({46379, 40073, 40078, FOOD});
    HoldAura(battleOn, Rec(40073), 50);
    picks = Pick(Bot(Role::Tank, Ahead::Dungeon, battleOn, 3000), battleOn);
    std::cout << "pick battle elixir on (tank, earn 3000):" << Show(picks, battleOn) << "\n";
    Check(HasPick(picks, Exclude::BattleElixir, false, BuffReason::Excluded) &&
              HasPick(picks, Exclude::GuardianElixir, true, BuffReason::AheadDungeon) && picks.size() == 3,
          "battle-on: the flask would remove it, the guardian elixir is added");

    Holding foodOn = Hold({FOOD});
    HoldAura(foodOn, Rec(FOOD), 80);
    picks = Pick(Bot(Role::Melee, Ahead::Dungeon, foodOn), foodOn);
    Check(HasPick(picks, Exclude::WellFed, false, BuffReason::Excluded), "food-on: no second well-fed");

    Holding otherFoodOn = Hold({FOOD});
    for (Record const& record : pool)
        if (record.exclude == Exclude::WellFed && record.itemEntry != FOOD)
        {
            HoldAura(otherFoodOn, record, 80);
            break;
        }
    picks = Pick(Bot(Role::Melee, Ahead::Dungeon, otherFoodOn), otherFoodOn);
    Check(HasPick(picks, Exclude::WellFed, false, BuffReason::Excluded), "food-on: also when the buff is another one");
}

void MealCases()
{
    // eats, full health, drinks, full mana, buff meal
    Check(!MealStandsUp(true, true, false, true, true), "meal: a buff meal at full health stays sitting");
    Check(MealStandsUp(true, true, false, true, false), "meal: an ordinary meal at full health stands");
    Check(!MealStandsUp(true, false, false, true, false), "meal: an ordinary meal below full health stays");
    Check(!MealStandsUp(true, true, true, false, false), "meal: food and drink wait for the mana too");
    Check(MealStandsUp(true, true, true, true, false), "meal: the buff is there (the meal's time is over): it stands");
    Check(!MealStandsUp(false, true, false, true, false), "meal: a bot that sits without a meal is left alone");
    // PT8: RestToFullAction::NoteCut judges each removed meal aura by the same rule (eats/drinks = what that aura
    // restores): a food's end at full health is no cut while the mana is short, a drink's at full mana while the
    // health is; a mana food (both) cut with the mana short is one
    Check(MealStandsUp(true, true, false, false, false), "cut: a food aura ended at full health, mana short: done");
    Check(MealStandsUp(false, false, true, true, false), "cut: a drink aura ended at full mana, health short: done");
    Check(!MealStandsUp(false, true, true, false, false), "cut: a drink aura ended with the mana short: a cut");
    Check(!MealStandsUp(true, false, false, true, false), "cut: a food aura ended with the health short: a cut");
    Check(!MealStandsUp(true, true, true, false, false), "cut: a mana food's aura ended with the mana short: a cut");

    // PT8: what `drink` takes (item, use spell category, restores mana; the world DB's item_template, 2026-12-16)
    struct DrinkRow
    {
        std::uint32_t item;
        std::uint32_t category;
        bool restoresMana;
        bool drink;
    };
    constexpr DrinkRow DRINK_ROWS[] = {
        {422, SPELL_CATEGORY_FOOD, false, false},  // Dwarven Mild: plain food is no drink
        {1205, SPELL_CATEGORY_DRINK, true, true},  // Melon Juice
        {8079, SPELL_CATEGORY_DRINK, true, true},  // Conjured Crystal Water
        {34062, SPELL_CATEGORY_FOOD, true, true},  // Conjured Mana Biscuit
        {43518, SPELL_CATEGORY_FOOD, true, true},  // Conjured Mana Pie
        {43523, SPELL_CATEGORY_FOOD, true, true},  // Conjured Mana Strudel
        {0, 0, true, false},                       // another category (a potion's) is no drink
    };
    bool rowsHold = true;
    for (DrinkRow const& row : DRINK_ROWS)
    {
        bool const takes = DrinkTakes(row.category, row.restoresMana, false);
        if (takes != row.drink)
            std::cout << "  drink row " << row.item << ": takes " << takes << ", expected " << row.drink << "\n";
        rowsHold = rowsHold && takes == row.drink;
    }
    Check(rowsHold, "drink: a drink or a food that restores mana; plain food never");
    Check(DrinkTakes(SPELL_CATEGORY_DRINK, true, true) && !DrinkTakes(SPELL_CATEGORY_FOOD, true, true),
          "drink: a held drink comes first, the mana food only without one");

    // PW22: the spells as Spell.dbc holds them (2026-12-21): the Strudel's item spell 58648 has two trigger-spell
    // effects (45548, 57073) and gives nothing itself; 57073 is the seated aura (mod power regen, mana)
    auto const dbc = [](std::uint32_t spell)
    {
        std::array<ManaEffectShape, MANA_EFFECT_COUNT> shapes;
        if (spell == 58648)
        {
            shapes[0].triggers = 45548;
            shapes[1].triggers = 57073;
        }
        else if (spell == 57073)
            shapes[0].givesMana = true;
        else if (spell == 45548)
            shapes[0].triggers = 0;  // no mana in it
        else if (spell == 433)       // a plain food: a health aura only
            shapes[0].givesMana = false;
        return shapes;
    };
    Check(SpellRestoresMana(58648, dbc), "drink: the Strudel's item spell counts through its triggered mana aura");
    Check(SpellRestoresMana(57073, dbc) && !SpellRestoresMana(433, dbc) && !SpellRestoresMana(0, dbc),
          "drink: the mana aura itself counts, a plain food and no spell do not");
    // the mutant: a rule that does not follow a trigger (one level) misses the Strudel
    Check(!SpellRestoresMana(58648, dbc, 1), "drink mutant: without the trigger follow the Strudel is no drink");
}

void GateCases()
{
    RoleCase const& agi = ROLE_CASES[2];
    Holding const holding = RoleHolding(agi);
    BuffBot young = Bot(Role::Melee, Ahead::Dungeon, holding, 3000);
    young.level = 72;  // the flask needs 75, the elixirs 70
    std::vector<BuffPick> picks = Pick(young, holding);
    std::cout << "pick level 72 (melee-agi, earn 3000):" << Show(picks, holding) << "\n";
    Check(HasPick(picks, Exclude::BattleElixir, true, BuffReason::AheadDungeon) &&
              HasPick(picks, Exclude::GuardianElixir, true, BuffReason::AheadDungeon) && picks.size() == 3,
          "level: below the flask's level (75) the two elixirs; the level 80 scroll is no candidate");

    BuffBot thrifty = Bot(Role::Melee, Ahead::Dungeon, holding);
    thrifty.thrift = 1.0f;
    picks = Pick(thrifty, holding);
    Check(HasPick(picks, Exclude::Flask, false, BuffReason::NotWorth),
          "thrift: a thrifty bot keeps the flask at 1000/min");

    BuffBot poor = Bot(Role::Melee, Ahead::Dungeon, holding, 0);
    picks = Pick(poor, holding);
    Check(Used(picks, holding).empty(), "earn 0: nothing is worth it");

    Holding unready = holding;
    unready.list[0].ready = false;
    picks = Pick(Bot(Role::Melee, Ahead::Dungeon, unready, 3000), unready);
    Check(HasPick(picks, Exclude::BattleElixir, true, BuffReason::AheadDungeon),
          "ready: a flask not ready leaves the elixirs");

    BuffWeights agiOnly{};
    agiOnly[static_cast<std::size_t>(BuffStat::Agility)] = 1.0f;
    BuffBot custom = Bot(Role::Melee, Ahead::Dungeon, holding, 3000);
    custom.statWeights = agiOnly;
    picks = Pick(custom, holding);
    Check(Used(picks, holding) == std::vector<std::uint32_t>{agi.battle, agi.scroll},
          "weights: a span of only agility uses the agility elixir and scroll, nothing else");

    std::vector<BuffPick> const a = Pick(Bot(Role::Melee, Ahead::Dungeon, holding), holding);
    std::vector<BuffPick> const b = Pick(Bot(Role::Melee, Ahead::Dungeon, holding), holding);
    bool same = a.size() == b.size();
    for (std::size_t i = 0; same && i < a.size(); ++i)
        same = a[i].usable == b[i].usable && a[i].use == b[i].use && a[i].reason == b[i].reason;
    Check(same, "deterministic: the same input gives the same picks");
}

// xorshift64: portable, the same sequence on every compiler
std::uint64_t rngState = 0x8A2B0FF5EEDULL;
std::uint32_t Next(std::uint32_t bound)
{
    rngState ^= rngState << 13;
    rngState ^= rngState >> 7;
    rngState ^= rngState << 17;
    return bound == 0 ? 0 : static_cast<std::uint32_t>(rngState % bound);
}
float Unit() { return static_cast<float>(Next(2001)) / 1000.0f - 1.0f; }

void Search()
{
    constexpr int TRIALS = 20000;
    std::array<int, 5> violations{};  // B1..B5
    int uses = 0;
    int skips = 0;
    std::array<int, BUFF_SLOTS.size()> slotUses{};
    std::array<int, BUFF_REASON_COUNT> reasons{};
    int flaskVsElixir = 0;  // trials holding both a usable flask and a usable elixir
    for (int trial = 0; trial < TRIALS; ++trial)
    {
        Holding holding;
        std::uint32_t const entries = 1 + Next(10);
        for (std::uint32_t i = 0; i < entries; ++i)
        {
            holding.records.push_back(pool[Next(static_cast<std::uint32_t>(pool.size()))]);
            UsableEntry entry = Entry(holding.records.back(), i);
            entry.ready = Next(100) < 85;
            entry.count = Next(100) < 10 ? 0 : 1 + Next(3);
            holding.list.push_back(entry);
        }
        std::uint32_t const auras = Next(4);
        for (std::uint32_t i = 0; i < auras; ++i)
        {
            Record const& aura = pool[Next(static_cast<std::uint32_t>(pool.size()))];
            HoldAura(holding, aura, BuffAmount(aura) + static_cast<std::int32_t>(Next(21)) - 10);
        }
        BuffBot bot;
        bot.role = static_cast<Role>(Next(5));
        bot.level = static_cast<std::uint8_t>(50 + Next(31));
        bot.ahead = Next(100) < 20 ? Ahead::None : static_cast<Ahead>(1 + Next(4));
        bot.aheadMinutes = static_cast<float>(Next(91));
        bot.auraGroups = holding.groups;
        bot.auraAmounts = holding.amounts;
        BuffWeights random{};
        if (Next(100) < 30)
        {
            for (float& weight : random)
                weight = Next(2) ? 0.0f : Unit() + 1.0f;
            bot.statWeights = random;
        }
        bot.thrift = Unit();
        bot.daring = Unit();
        bot.earnCopperPerMinute = Next(4001);
        bot.deathCopper = DeathCopper(bot.earnCopperPerMinute, Next(20000));
        bot.control = Next(100) < 10;

        std::span<float const> const weights =
            bot.statWeights.size() >= BUFF_STAT_COUNT ? bot.statWeights : RoleWeights(bot.role);
        auto const usable = [&](std::size_t i)
        {
            Record const& record = holding.records[i];
            return holding.list[i].count > 0 && holding.list[i].ready && record.needs.level <= bot.level &&
                   BuffScore(record, weights) > 0.0f;
        };
        bool heldFlask = false;
        bool heldElixir = false;
        for (std::size_t i = 0; i < holding.records.size(); ++i)
            if (usable(i))
            {
                heldFlask = heldFlask || holding.records[i].exclude == Exclude::Flask;
                heldElixir = heldElixir || holding.records[i].exclude == Exclude::BattleElixir ||
                             holding.records[i].exclude == Exclude::GuardianElixir;
            }
        flaskVsElixir += heldFlask && heldElixir;

        std::vector<BuffPick> const picks = PickBuffs(bot, holding.list, holding.records);
        std::vector<std::size_t> used;
        for (BuffPick const& pick : picks)
        {
            ++reasons[static_cast<std::size_t>(pick.reason)];
            if (!pick.use)
            {
                ++skips;
                continue;
            }
            ++uses;
            ++slotUses[static_cast<std::size_t>(BuffSlotIndex(pick.slot))];
            Record const& record = holding.records[pick.usable];
            float const score = BuffScore(record, weights);
            if (SlotTaken(bot, record))
                ++violations[0];  // B1 against a held aura
            for (std::size_t const other : used)
                if (Excludes(record, holding.records[other]))
                    ++violations[0];  // B1 between two picks
            if (!(score > 0.0f))
                ++violations[1];
            for (std::size_t i = 0; i < holding.records.size(); ++i)
                if (i != pick.usable && holding.records[i].exclude == record.exclude && usable(i) &&
                    BuffScore(holding.records[i], weights) > score)
                    ++violations[2];
            if (bot.ahead == Ahead::None)
                ++violations[3];
            if (bot.control)
                ++violations[4];
            used.push_back(pick.usable);
        }
    }
    std::cout << "search: " << TRIALS << " trials over " << pool.size() << " buff records, " << uses << " uses, "
              << skips << " skips, " << flaskVsElixir << " with a flask and an elixir; uses per slot:";
    for (std::size_t i = 0; i < BUFF_SLOTS.size(); ++i)
        std::cout << " " << ExcludeWord(BUFF_SLOTS[i]) << "=" << slotUses[i];
    std::cout << "; rows per reason:";
    for (std::size_t i = 0; i < BUFF_REASON_COUNT; ++i)
        std::cout << " " << BUFF_REASON_WORDS[i] << "=" << reasons[i];
    std::cout << "\n";
    char const* words[] = {"B1 exclusive_pair", "B2 useless_pick", "B3 weaker_pick", "B4 nothing_ahead",
                           "B5 control_pick"};
    for (std::size_t i = 0; i < violations.size(); ++i)
        Check(violations[i] == 0, std::string("search: ") + words[i] + " = " + std::to_string(violations[i]));
    bool everySlot = true;
    for (int const count : slotUses)
        everySlot = everySlot && count > 0;
    Check(uses > 1000 && skips > 1000 && everySlot && flaskVsElixir > 500,
          "search: not empty (uses, skips, every slot used, flask against elixirs)");
}

// WI8b: coatings. The weapons and the coatings of scenario wi-buff block B, the enchantments' stats by hand (the
// strategy reads them from the game's enchantment store): a stone is damage and crit, an oil spell power or mana
// regeneration with healing, a poison none (a class's own coating ranks by its item level).
TargetView Weapon(std::uint32_t subClass, std::uint32_t invType, std::uint16_t itemLevel = 105,
                  std::uint16_t requiredLevel = 65)
{
    TargetView view;
    view.kind = TargetKind::OwnItem;
    view.found = true;
    view.itemClass = 2;
    view.itemSubClass = subClass;
    view.itemInvType = invType;
    view.itemLevel = itemLevel;
    view.requiredLevel = requiredLevel;
    return view;
}

constexpr std::uint32_t SUB_MACE = 4;
constexpr std::uint32_t SUB_SWORD = 7;
constexpr std::uint32_t SUB_STAFF = 10;
constexpr std::uint32_t SUB_BOW = 2;
constexpr std::uint32_t CLASS_BIT_ROGUE = 1u << 3;

BuffWeights StatsOf(std::uint32_t entry)
{
    BuffWeights stats{};
    auto const set = [&](BuffStat stat, float amount) { stats[static_cast<std::size_t>(stat)] = amount; };
    switch (entry)
    {
        case 23529:
        case 28421:
            set(BuffStat::AttackPower, 12.0f);
            set(BuffStat::Crit, 14.0f);
            break;
        case 36900:
            set(BuffStat::SpellPower, 36.0f);
            break;
        case 36899:
            set(BuffStat::ManaRegen, 12.0f);
            set(BuffStat::HealPower, 25.0f);
            break;
        default:
            break;
    }
    return stats;
}

std::vector<BuffWeights> StatsFor(Holding const& holding)
{
    std::vector<BuffWeights> stats;
    for (UsableEntry const& entry : holding.list)
        stats.push_back(StatsOf(entry.item.entry));
    return stats;
}

// The dump names its poisons; the live strategy reads the kind from the enchantment's proc spell instead
PoisonKind PoisonKindOfEntry(std::uint32_t entry)
{
    std::string const name = byEntryName(entry);
    if (name.find("Instant Poison") != std::string::npos)
        return PoisonKind::Instant;
    if (name.find("Deadly Poison") != std::string::npos)
        return PoisonKind::Deadly;
    if (name.find("Crippling Poison") != std::string::npos)
        return PoisonKind::Slowing;
    if (name.find("Wound Poison") != std::string::npos)
        return PoisonKind::Wounding;
    return PoisonKind::None;
}

CoatPick Coat(BuffBot const& bot, Holding const& holding, TargetView const& weapon, bool offHand = false)
{
    std::vector<BuffWeights> const stats = StatsFor(holding);
    std::vector<PoisonKind> kinds;
    for (UsableEntry const& entry : holding.list)
        kinds.push_back(PoisonKindOfEntry(entry.item.entry));
    return PickCoating(bot, holding.list, holding.records, stats, weapon, offHand, kinds);
}

std::string CoatShow(CoatPick const& pick, Holding const& holding)
{
    std::ostringstream out;
    if (pick.index < 0)
        return "none";
    out << CoatChoice(pick) << " " << holding.list[static_cast<std::size_t>(pick.index)].item.entry << " ("
        << byEntryName(holding.list[static_cast<std::size_t>(pick.index)].item.entry) << ") "
        << BuffReasonWord(pick.reason) << " score=" << pick.score << " saves=" << pick.verdict.savesCopper
        << " cost=" << pick.verdict.costCopper;
    return out.str();
}

std::uint32_t CoatEntry(CoatPick const& pick, Holding const& holding)
{
    return pick.index < 0 ? 0 : holding.list[static_cast<std::size_t>(pick.index)].item.entry;
}

void QueueCases()
{
    Check(StaysQueued(true, false), "a passing refusal stays queued");
    Check(!StaysQueued(false, false), "a lasting refusal leaves the queue");
    Check(!StaysQueued(true, true), "refused after the dismount leaves the queue");
}

void CoatCases()
{
    std::cout << std::fixed << std::setprecision(1);
    Holding stones = Hold({23529, 28421});
    for (UsableEntry& entry : stones.list)
    {
        entry.kind = Kind::Coating;
        entry.rank = Rec(entry.item.entry).itemLevel;
    }
    for (std::uint32_t const entry : {23529u, 28421u, 36900u, 36899u, 43231u, 43233u})
    {
        Record const record = Rec(entry);
        std::cout << "coat record " << entry << " (" << byEntryName(entry) << "): class " << record.targetItemClass
                  << " subclasses " << record.targetItemSubClassMask << " inv " << record.targetItemInvTypeMask
                  << " level " << record.targetItemMinLevel << ".." << record.targetItemMaxLevel << " needs "
                  << static_cast<int>(record.needs.level) << " classes " << record.needs.classMask << " minutes "
                  << COATING_MINUTES << " ilvl " << record.itemLevel << " copper " << record.replaceCopper << "\n";
    }
    BuffBot warrior = Bot(Role::Tank, Ahead::Dungeon, stones, 1000);
    warrior.classMask = 1;

    CoatPick const sword = Coat(warrior, stones, Weapon(SUB_SWORD, 13));
    CoatPick const mace = Coat(warrior, stones, Weapon(SUB_MACE, 13));
    CoatPick const staff = Coat(warrior, stones, Weapon(SUB_STAFF, 17));
    CoatPick const bow = Coat(warrior, stones, Weapon(SUB_BOW, 15));
    std::cout << "coat warrior sword: " << CoatShow(sword, stones) << "\ncoat warrior mace: " << CoatShow(mace, stones)
              << "\ncoat warrior staff: " << CoatShow(staff, stones) << "\ncoat bow: " << CoatShow(bow, stones) << "\n";
    Check(sword.use && CoatEntry(sword, stones) == 23529 && sword.reason == BuffReason::MainHand,
          "coat: the sharpening stone for a sword (main hand)");
    Check(mace.use && CoatEntry(mace, stones) == 28421, "coat: the weightstone for a mace");
    Check(staff.use && CoatEntry(staff, stones) == 28421, "coat: the weightstone for a staff (blunt)");
    Check(bow.index < 0, "coat: no stone fits a bow");

    CoatPick const off = Coat(warrior, stones, Weapon(SUB_SWORD, 13), true);
    Check(off.use && off.reason == BuffReason::OffHand, "coat: the off hand's reason word");

    TargetView const low = Weapon(SUB_SWORD, 13, 60, 30);
    CoatPick const lowPick = Coat(warrior, stones, low);
    Check(lowPick.index < 0 || CoatEntry(lowPick, stones) != 23529,
          "coat: a weapon of RequiredLevel 30 gets no Adamantite stone (the engine's floor is 45)");
    TargetView const zero = Weapon(SUB_SWORD, 13, 60, 0);
    Check(Coat(warrior, stones, zero).use, "coat: RequiredLevel 0 falls back to the item level (60 >= 45)");

    TargetView coated = Weapon(SUB_SWORD, 13);
    coated.itemHasCoating = true;
    CoatPick const again = Coat(warrior, stones, coated);
    Check(!again.use && again.reason == BuffReason::Coated, "coat: a coated weapon is skipped (coated)");

    BuffBot none = warrior;
    none.ahead = Ahead::None;
    Check(!Coat(none, stones, Weapon(SUB_SWORD, 13)).use &&
              Coat(none, stones, Weapon(SUB_SWORD, 13)).reason == BuffReason::NothingAhead,
          "coat: nothing ahead -> nothing_ahead");
    BuffBot control = warrior;
    control.control = true;
    Check(!Coat(control, stones, Weapon(SUB_SWORD, 13)).use &&
              Coat(control, stones, Weapon(SUB_SWORD, 13)).reason == BuffReason::Control,
          "coat: the control cohort -> control");

    Holding oils = Hold({36900, 36899});
    for (UsableEntry& entry : oils.list)
    {
        entry.kind = Kind::Coating;
        entry.rank = Rec(entry.item.entry).itemLevel;
    }
    BuffBot caster = Bot(Role::Caster, Ahead::Dungeon, oils, 1000);
    BuffBot healer = Bot(Role::Healer, Ahead::Dungeon, oils, 1000);
    CoatPick const wizard = Coat(caster, oils, Weapon(SUB_STAFF, 17));
    CoatPick const mana = Coat(healer, oils, Weapon(SUB_STAFF, 17));
    std::cout << "coat caster staff: " << CoatShow(wizard, oils) << "\ncoat healer staff: " << CoatShow(mana, oils)
              << "\n";
    Check(wizard.use && CoatEntry(wizard, oils) == 36900, "coat: the wizard oil for a caster");
    Check(mana.use && CoatEntry(mana, oils) == 36899, "coat: the mana oil for a healer");

    Holding poisons = Hold({43231, 43233});
    for (UsableEntry& entry : poisons.list)
    {
        entry.kind = Kind::Coating;
        entry.count = 2;
        entry.rank = Rec(entry.item.entry).itemLevel;
    }
    BuffBot rogue = Bot(Role::Melee, Ahead::Dungeon, poisons, 1000);
    rogue.classMask = CLASS_BIT_ROGUE;
    CoatPick const mainHand = Coat(rogue, poisons, Weapon(SUB_SWORD, 13, 200, 80));
    CoatPick const offHand = Coat(rogue, poisons, Weapon(SUB_SWORD, 13, 200, 80), true);
    std::cout << "coat rogue main: " << CoatShow(mainHand, poisons)
              << "\ncoat rogue off: " << CoatShow(offHand, poisons) << "\n";
    Check(mainHand.use && CoatEntry(mainHand, poisons) == 43231 && offHand.use && CoatEntry(offHand, poisons) == 43233,
          "coat: the rogue's instant poison on the main hand, the deadly poison on the off hand");
    Check(Coat(warrior, poisons, Weapon(SUB_SWORD, 13, 200, 80)).index < 0,
          "coat: a poison is no coating for a warrior");
    TargetView const rogueSword = Weapon(SUB_SWORD, 13, 200, 80);
    Holding onlyDeadly = Hold({43232, 43233});
    Holding onlyInstant = Hold({43230, 43231});
    Holding lowerMix = Hold({21927, 22054, 43232});  // Instant VII; Deadly VII and VIII
    Holding lowerDeadly = Hold({21927, 43233});      // Instant VII, Deadly IX
    for (Holding* held : {&onlyDeadly, &onlyInstant, &lowerMix, &lowerDeadly})
        for (UsableEntry& entry : held->list)
        {
            entry.kind = Kind::Coating;
            entry.count = 2;
            entry.rank = Rec(entry.item.entry).itemLevel;
        }
    Check(CoatEntry(Coat(rogue, onlyDeadly, rogueSword), onlyDeadly) == 43233 &&
              CoatEntry(Coat(rogue, onlyDeadly, rogueSword, true), onlyDeadly) == 43233,
          "coat: only deadly poisons -> the best deadly in both hands");
    Check(CoatEntry(Coat(rogue, onlyInstant, rogueSword), onlyInstant) == 43231 &&
              CoatEntry(Coat(rogue, onlyInstant, rogueSword, true), onlyInstant) == 43231,
          "coat: only instant poisons -> the best instant in both hands");
    Check(CoatEntry(Coat(rogue, lowerMix, rogueSword), lowerMix) == 21927 &&
              CoatEntry(Coat(rogue, lowerMix, rogueSword, true), lowerMix) == 43232,
          "coat: lower ranks of each type -> the wanted type per hand, its best rank (instant VII, deadly VIII)");
    Check(CoatEntry(Coat(rogue, lowerDeadly, rogueSword), lowerDeadly) == 21927 &&
              CoatEntry(Coat(rogue, lowerDeadly, rogueSword, true), lowerDeadly) == 43233,
          "coat: a lower instant before a higher deadly on the main hand (the type beats the rank)");
    // Class matchups VM10: against players the off hand slows
    Holding threeKinds = Hold({3775, 43231, 43233});
    for (UsableEntry& entry : threeKinds.list)
    {
        entry.kind = Kind::Coating;
        entry.count = 2;
        entry.rank = Rec(entry.item.entry).itemLevel;
    }
    BuffBot duelist = Bot(Role::Melee, Ahead::Battleground, threeKinds, 1000);
    duelist.classMask = CLASS_BIT_ROGUE;
    Check(CoatEntry(Coat(duelist, threeKinds, rogueSword, true), threeKinds) == 43233,
          "coat: no slowing poison where none is asked for");
    duelist.slows = true;
    Check(CoatEntry(Coat(duelist, threeKinds, rogueSword), threeKinds) == 43231 &&
              CoatEntry(Coat(duelist, threeKinds, rogueSword, true), threeKinds) == 3775,
          "coat: against players instant on the main hand, slowing on the off hand");
    Check(CoatEntry(Coat(duelist, poisons, rogueSword, true), poisons) == 43233,
          "coat: against players without a slowing poison the deadly one");
    duelist.stacks = true;
    Check(CoatEntry(Coat(duelist, threeKinds, rogueSword), threeKinds) == 43233 &&
              CoatEntry(Coat(duelist, threeKinds, rogueSword, true), threeKinds) == 3775,
          "coat: against players a rogue who spends the stacks keeps the deadly one on the main hand");
    Check(CoatEntry(Coat(duelist, poisons, rogueSword), poisons) == 43231 &&
              CoatEntry(Coat(duelist, poisons, rogueSword, true), poisons) == 43233,
          "coat: without a slowing poison to take the stacks stay on the off hand");
    TargetView worn = rogueSword;
    worn.itemHasCoating = true;
    auto const over = [&](BuffBot const& bot, PoisonKind kind)
    {
        std::vector<PoisonKind> kinds;
        for (UsableEntry const& entry : threeKinds.list)
            kinds.push_back(PoisonKindOfEntry(entry.item.entry));
        return PickCoating(bot, threeKinds.list, threeKinds.records, {}, worn, true, kinds, kind).reason;
    };
    BuffBot hunter = duelist;
    hunter.slows = false;
    Check(over(duelist, PoisonKind::Deadly) != BuffReason::Coated &&
              over(duelist, PoisonKind::Slowing) == BuffReason::Coated &&
              over(hunter, PoisonKind::Slowing) != BuffReason::Coated &&
              over(hunter, PoisonKind::Deadly) == BuffReason::Coated &&
              over(duelist, PoisonKind::None) == BuffReason::Coated,
          "coat: a coated weapon is coated anew only when the slowing poison comes or goes");
    Holding onlySlowing = Hold({3775});
    onlySlowing.list[0].kind = Kind::Coating;
    onlySlowing.list[0].count = 2;
    Check(CoatEntry(Coat(hunter, onlySlowing, rogueSword), onlySlowing) == 0 &&
              CoatEntry(Coat(hunter, onlySlowing, rogueSword, true), onlySlowing) == 0 &&
              CoatEntry(Coat(duelist, onlySlowing, rogueSword), onlySlowing) == 0 &&
              CoatEntry(Coat(duelist, onlySlowing, rogueSword, true), onlySlowing) == 3775,
          "coat: the slowing poison is no stand-in for the others");
    BuffBot miser = duelist;
    miser.thrift = 1.0f;
    miser.deathCopper = 0;
    miser.earnCopperPerMinute = 0;
    BuffBot miserHunts = miser;
    miserHunts.slows = false;
    Check(Coat(miser, threeKinds, rogueSword).use && Coat(miser, threeKinds, rogueSword, true).use &&
              !Coat(miserHunts, threeKinds, rogueSword).use,
          "coat: against players no rogue saves its poison, against creatures a thrifty one may");
    auto const mainOver = [&](BuffBot const& bot, PoisonKind kind)
    {
        std::vector<PoisonKind> kinds;
        for (UsableEntry const& entry : threeKinds.list)
            kinds.push_back(PoisonKindOfEntry(entry.item.entry));
        return PickCoating(bot, threeKinds.list, threeKinds.records, {}, worn, false, kinds, kind).reason;
    };
    BuffBot swords = duelist;
    swords.stacks = false;
    Check(mainOver(duelist, PoisonKind::Instant) != BuffReason::Coated &&
              mainOver(duelist, PoisonKind::Deadly) == BuffReason::Coated &&
              mainOver(hunter, PoisonKind::Deadly) != BuffReason::Coated &&
              mainOver(hunter, PoisonKind::Instant) == BuffReason::Coated &&
              mainOver(swords, PoisonKind::Instant) == BuffReason::Coated,
          "coat: a rogue who lives by the stacks changes the main hand over with the off hand, another does not");
    threeKinds.list[0].count = 0;
    Check(over(duelist, PoisonKind::Slowing) == BuffReason::Coated &&
              mainOver(duelist, PoisonKind::Deadly) == BuffReason::Coated,
          "coat: the last slowing poison stays on");
    threeKinds.list[0].count = 2;

    // The wounding poison: the main hand's against players, the off hand's of a rogue who lives by the stacks
    Holding fourKinds = Hold({3775, 43231, 43233, 43235});
    for (UsableEntry& entry : fourKinds.list)
    {
        entry.kind = Kind::Coating;
        entry.count = 2;
        entry.rank = Rec(entry.item.entry).itemLevel;
    }
    BuffBot swordsHunt = swords;
    swordsHunt.slows = false;
    Check(CoatEntry(Coat(swords, fourKinds, rogueSword), fourKinds) == 43235 &&
              CoatEntry(Coat(swords, fourKinds, rogueSword, true), fourKinds) == 3775 &&
              CoatEntry(Coat(duelist, fourKinds, rogueSword), fourKinds) == 43233 &&
              CoatEntry(Coat(duelist, fourKinds, rogueSword, true), fourKinds) == 43235,
          "coat: against players the wounding poison on the main hand, beside the stacks on the off hand");
    Check(CoatEntry(Coat(swordsHunt, fourKinds, rogueSword), fourKinds) == 43231 &&
              CoatEntry(Coat(swordsHunt, fourKinds, rogueSword, true), fourKinds) == 43233 &&
              CoatEntry(Coat(hunter, fourKinds, rogueSword), fourKinds) == 43231,
          "coat: no wounding poison against creatures");
    auto const wounds = [&](BuffBot const& bot, bool offHand, PoisonKind kind)
    {
        std::vector<PoisonKind> kinds;
        for (UsableEntry const& entry : fourKinds.list)
            kinds.push_back(PoisonKindOfEntry(entry.item.entry));
        return PickCoating(bot, fourKinds.list, fourKinds.records, {}, worn, offHand, kinds, kind).reason !=
               BuffReason::Coated;
    };
    Check(wounds(swords, false, PoisonKind::Instant) && !wounds(swords, false, PoisonKind::Wounding) &&
              !wounds(swords, true, PoisonKind::Slowing) && wounds(duelist, true, PoisonKind::Slowing) &&
              !wounds(duelist, true, PoisonKind::Wounding) && !wounds(duelist, false, PoisonKind::Deadly) &&
              wounds(swordsHunt, false, PoisonKind::Wounding),
          "coat: the wounding poison takes its hand over and leaves it with the players");
    fourKinds.list[3].count = 0;
    Check(!wounds(swords, false, PoisonKind::Wounding) && !wounds(duelist, true, PoisonKind::Wounding),
          "coat: the last wounding poison stays on");
    poisons.list[0].count = 0;
    Check(CoatEntry(Coat(rogue, poisons, rogueSword), poisons) == 43233,
          "coat: the deadly poison fills the main hand when the instant is used up");

    Holding mixed = Hold({23529, 36900, 43233});
    for (UsableEntry& entry : mixed.list)
    {
        entry.kind = Kind::Coating;
        entry.rank = Rec(entry.item.entry).itemLevel;
    }
    Check(CoatEntry(Coat(rogue, mixed, Weapon(SUB_SWORD, 13, 200, 80)), mixed) == 43233,
          "coat: a rogue's poison before a stone or an oil");
}

// A seeded search over the dump's coatings with random weapons, bots and ahead; counts what must stay 0: C1 a pick
// that does not fit or that the bot may not use, C2 a use with nothing ahead or in control, C3 a use on a coated
// weapon (B6), C4 a generic coating picked over an own one that fits
void CoatSearch()
{
    constexpr int TRIALS = 20000;
    std::uint64_t state = 0x9e3779b97f4a7c15ULL;
    auto const Next = [&](std::uint32_t bound)
    {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return static_cast<std::uint32_t>(state % bound);
    };
    std::array<int, 4> violations{};
    int uses = 0;
    int skips = 0;
    int coatedSkips = 0;
    for (int trial = 0; trial < TRIALS; ++trial)
    {
        Holding holding;
        std::size_t const size = 1 + Next(5);
        for (std::size_t i = 0; i < size; ++i)
        {
            Record const& record = coatPool[Next(static_cast<std::uint32_t>(coatPool.size()))];
            holding.records.push_back(record);
            UsableEntry entry = Entry(record, static_cast<std::uint32_t>(i));
            entry.kind = Kind::Coating;
            entry.count = Next(4);
            entry.ready = Next(10) != 0;
            entry.rank = record.itemLevel;
            holding.list.push_back(entry);
        }
        BuffBot bot = Bot(static_cast<Role>(Next(5)), static_cast<Ahead>(Next(AHEAD_COUNT)), holding, Next(4001));
        bot.level = static_cast<std::uint8_t>(1 + Next(80));
        bot.classMask = 1u << Next(11);
        bot.control = Next(100) < 10;
        TargetView weapon =
            Weapon(Next(21), 13 + Next(5), static_cast<std::uint16_t>(Next(300)), static_cast<std::uint16_t>(Next(81)));
        weapon.itemHasCoating = Next(3) == 0;
        std::vector<BuffWeights> stats;
        for (std::size_t i = 0; i < size; ++i)
            stats.push_back(StatsOf(Next(2) ? 36900 : 23529));
        CoatPick const pick = PickCoating(bot, holding.list, holding.records, stats, weapon, Next(2) != 0);
        if (pick.index < 0)
            continue;
        Record const& record = holding.records[static_cast<std::size_t>(pick.index)];
        TargetView plain = weapon;
        plain.itemHasCoating = false;
        if (!Detail::ItemFits(record, plain) || (record.needs.classMask && !(record.needs.classMask & bot.classMask)) ||
            record.needs.level > bot.level || holding.list[static_cast<std::size_t>(pick.index)].count == 0)
            ++violations[0];
        if (!pick.use)
        {
            ++skips;
            coatedSkips += pick.reason == BuffReason::Coated;
            continue;
        }
        ++uses;
        if (bot.ahead == Ahead::None || bot.control)
            ++violations[1];
        if (weapon.itemHasCoating)
            ++violations[2];
        for (std::size_t i = 0; i < holding.records.size(); ++i)
        {
            Record const& other = holding.records[i];
            if (static_cast<int>(i) != pick.index && holding.list[i].count > 0 && holding.list[i].ready &&
                other.needs.level <= bot.level && Detail::ItemFits(other, plain) &&
                (other.needs.classMask & bot.classMask) && !record.needs.classMask)
                ++violations[3];
        }
    }
    std::cout << "coat search: " << TRIALS << " trials over " << coatPool.size() << " coating records, " << uses
              << " uses, " << skips << " skips (" << coatedSkips << " coated)\n";
    char const* words[] = {"C1 misfit_pick", "C2 ahead_or_control", "C3 use_on_coated", "C4 own_lost"};
    for (std::size_t i = 0; i < violations.size(); ++i)
        Check(violations[i] == 0, std::string("coat search: ") + words[i] + " = " + std::to_string(violations[i]));
    Check(uses > 100 && skips > 100 && coatedSkips > 10, "coat search: not empty (uses, skips, coated skips)");
}
}  // namespace

int main(int argc, char** argv)
{
    std::string const root = argc > 1 ? argv[1] : ".";
    bool const loaded = Load(root);
    Check(loaded, "the dump opens and has buff records (" + root + ")");
    if (loaded)
    {
        PrintTables();
        ExcludeCases();
        RoleCases();
        AuraCases();
        EndCases();
        CompanionCases();
        GateCases();
        MealCases();
        Search();
        QueueCases();
        CoatCases();
        CoatSearch();
    }
    std::cout << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}
