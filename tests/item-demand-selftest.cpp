/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Item use plan WI9a (INTERFACE 1.13): demand, ItemDemandRules.h, on records of the committed dump. It prints the
// tuning tables, then hand cases per slot with their lines and verdicts (heal below, at and above the stock, mana,
// flasks per role, elixirs, scrolls, food and drink, well-fed, coatings per class, an explosive with and without the
// skill, level and class masks, measured use, upkeep's stock targets, worth, thrift, not persistent, control), then
// a seeded random search over the dump's consumed records that counts the invariants D1..D4 (and the worth bounds),
// each of which must stay 0, with a check that the search was not empty. WI9b adds the buy pick: hand cases over
// vendor offers, and D5..D8 in the search (offered entries mixed in). EC59a adds the market's wants (MarketCases,
// MarketSearch); `<exe> <repo> --wants` prints those of every class, role and level band as markdown instead
// (research/economy/reports/EC59-wants.md).

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <vector>

#include "AuctionBuyList.h"
#include "AuctionRules.h"
#include "CraftedUses.h"
#include "ItemDemandRules.h"
#include "ItemMarketRules.h"
#include "ItemUseFacts.h"
#include "SkillPathBridge.h"
#include "UseItemFixtures.h"

using namespace ItemUse;
using UseItemFixtures::EntryOf;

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

std::map<std::uint32_t, Record> byEntry;  // the first consumed record of each item
std::vector<Record> pool;                 // every consumed item record of the dump
std::map<std::uint32_t, std::string> names;
std::vector<std::uint16_t> skillsSeen;  // the skills the pool's records need

std::string NameOf(std::uint32_t entry)
{
    auto const it = names.find(entry);
    return it == names.end() ? std::string("?") : it->second;
}

bool Load(std::string const& root)
{
    std::ifstream in(root + "/tests/fixtures/item-use-dump.txt", std::ios::binary);
    if (!in)
        return false;
    std::set<std::uint16_t> skills;
    std::string line;
    while (std::getline(in, line))
        if (std::optional<DumpRow> const row = ParseDumpLine(line))
            if (row->record.source == Source::ItemSpell && row->record.consumed && row->record.itemEntry)
            {
                pool.push_back(row->record);
                byEntry.emplace(row->record.itemEntry, row->record);
                names.emplace(row->record.itemEntry, row->name);
                if (row->record.needs.skill)
                    skills.insert(row->record.needs.skill);
            }
    skillsSeen.assign(skills.begin(), skills.end());
    return !pool.empty();
}

// The item ids of the hand cases (the dump names them)
constexpr std::uint32_t RUNIC_HEALING = 33447;
constexpr std::uint32_t MINOR_HEALING = 118;
constexpr std::uint32_t RUNIC_MANA = 33448;
constexpr std::uint32_t SUPERIOR_HEALING = 3928;   // level 35, vendors sell it (WI9b)
constexpr std::uint32_t SUPER_HEALING = 22829;     // level 55
constexpr std::uint32_t SUPERIOR_MANA = 6149;      // level 31
constexpr std::uint32_t FLASK_RAGE = 46377;        // attack power
constexpr std::uint32_t FLASK_WYRM = 46376;        // spell power
constexpr std::uint32_t FLASK_STONEBLOOD = 46379;  // health
constexpr std::uint32_t ELIXIR_STRENGTH = 40073;   // battle
constexpr std::uint32_t ELIXIR_THOUGHTS = 44332;   // guardian, intellect
constexpr std::uint32_t SCROLL_STRENGTH = 43466;
constexpr std::uint32_t FLATBREAD = 33449;
constexpr std::uint32_t TEA = 33445;
constexpr std::uint32_t SPRING_WATER = 159;  // Refreshing Spring Water, level 1 (NE7)
constexpr std::uint32_t MAMMOTH_MEAL = 34754;
constexpr std::uint32_t INSTANT_POISON = 43231;
constexpr std::uint32_t DEADLY_POISON = 43233;
constexpr std::uint32_t SLOWING_POISON = 3775;
constexpr std::uint32_t WOUNDING_POISON = 43235;
constexpr std::uint32_t SHARPENING_STONE = 23529;
constexpr std::uint32_t WIZARD_OIL = 36900;
constexpr std::uint32_t SARONITE_BOMB = 41119;  // engineering 350
constexpr std::uint16_t ENGINEERING = 202;

constexpr std::uint32_t SUB_DAGGER = 15;
constexpr std::uint32_t SUB_SWORD = 7;
constexpr std::uint32_t SUB_STAFF = 10;

Record Rec(std::uint32_t entry)
{
    auto const it = byEntry.find(entry);
    if (it == byEntry.end())
    {
        Check(false, "the dump has a consumed record of item " + std::to_string(entry));
        Record none;
        none.itemEntry = entry;
        return none;
    }
    return it->second;
}

// A coating enchantment's stats, by hand (the live builder reads them from the game's enchantment store)
BuffWeights StatsOf(std::uint32_t entry)
{
    BuffWeights stats{};
    auto const set = [&](BuffStat stat, float amount) { stats[static_cast<std::size_t>(stat)] = amount; };
    if (entry == SHARPENING_STONE || entry == 28421)
    {
        set(BuffStat::AttackPower, 12.0f);
        set(BuffStat::Crit, 14.0f);
    }
    else if (entry == WIZARD_OIL)
        set(BuffStat::SpellPower, 36.0f);
    else if (entry == 36899)
    {
        set(BuffStat::ManaRegen, 12.0f);
        set(BuffStat::HealPower, 25.0f);
    }
    return stats;
}

PoisonKind PoisonOf(std::uint32_t entry)
{
    std::string const name = NameOf(entry);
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

struct Holding
{
    std::vector<UsableEntry> list;
    std::vector<Record> records;
    std::vector<std::uint8_t> canUse;
    std::vector<BuffWeights> stats;
    std::vector<PoisonKind> kinds;
    std::vector<DemandSkill> skills;
    std::vector<std::uint8_t> offered;
    std::vector<std::uint8_t> made;

    void Add(Record const& record, std::uint32_t count, bool usable = true)
    {
        offered.push_back(0);
        made.push_back(0);
        records.push_back(record);
        list.push_back(EntryOf(record, static_cast<std::uint32_t>(list.size()), count));
        canUse.push_back(usable ? 1 : 0);
        stats.push_back(StatsOf(record.itemEntry));
        kinds.push_back(record.exclude == Exclude::Coating && record.needs.classMask ? PoisonOf(record.itemEntry)
                                                                                     : PoisonKind::None);
    }
    void Add(std::uint32_t entry, std::uint32_t count, bool usable = true) { Add(Rec(entry), count, usable); }
    // A vendor sells it (WI9b): held, the last entry flagged; else a count of 0
    void Offer(std::uint32_t entry, std::uint32_t count = 0)
    {
        Add(entry, count);
        offered.back() = 1;
    }
    // The bot makes it (professions WR15): held, the last entry flagged; else a count of 0
    void Make(std::uint32_t entry, std::uint32_t count = 0)
    {
        Add(entry, count);
        made.back() = 1;
    }
};

TargetView Weapon(std::uint32_t subClass, std::uint32_t invType)
{
    TargetView view;
    view.kind = TargetKind::OwnItem;
    view.found = true;
    view.itemClass = 2;
    view.itemSubClass = subClass;
    view.itemInvType = invType;
    view.itemLevel = 150;
    view.requiredLevel = 80;
    return view;
}

bool UsesMana(std::uint8_t cls) { return cls != 1 && cls != 4 && cls != 6; }

DemandInput Bot(std::uint8_t cls, std::uint8_t level, Role role, Holding const& holding, float thrift = 0.0f)
{
    DemandInput input;
    input.cls = cls;
    input.race = 1;
    input.level = level;
    input.role = role;
    input.classBit = 1u << (cls - 1);
    input.raceBit = 1u;
    input.usesMana = UsesMana(cls);
    input.skills = holding.skills;
    input.thrift = thrift;
    input.earnCopperPerMinute = 1000;
    input.deathCopper = DeathCopper(1000, 20000);
    input.persistent = true;
    input.list = holding.list;
    input.records = holding.records;
    input.canUse = holding.canUse;
    input.offered = holding.offered;
    input.made = holding.made;
    input.coatStats = holding.stats;
    input.poisonKinds = holding.kinds;
    return input;
}

DemandKeep KeepOf(DemandAnswer const& answer, std::uint32_t entry)
{
    for (DemandKeep const& keep : answer.keeps)
        if (keep.entry == entry)
            return keep;
    DemandKeep none;
    none.verdict = DemandVerdict::None;
    return none;
}

DemandLine const& LineOf(DemandAnswer const& answer, DemandSlot slot)
{
    return answer.lines[static_cast<std::size_t>(slot)];
}

void Show(std::string const& title, DemandAnswer const& answer)
{
    std::cout << "case " << title << (answer.control ? " (control)" : "") << "\n";
    for (DemandLine const& line : answer.lines)
        if (line.held || line.wantedStock || line.bestEntry)
            std::cout << "  line " << DemandSlotWord(line.slot) << " kind=" << KindWord(line.kind)
                      << " sub=" << SubWord(line.sub) << " wanted=" << line.wantedStock << " held=" << line.held
                      << " use/h=" << line.usePerHour << (line.measured ? " measured" : "")
                      << " worth=" << line.worthCopperEach << " best=" << line.bestEntry
                      << (line.buyUnits ? " buy=" + std::to_string(line.buyEntry) + " x" + std::to_string(line.buyUnits)
                                        : std::string())
                      << "\n";
    for (DemandBuy const& buy : answer.buys)
        std::cout << "  buys " << DemandSlotWord(buy.slot) << " " << buy.entry << " (" << NameOf(buy.entry) << ")\n";
    for (DemandKeep const& keep : answer.keeps)
        std::cout << "  keep " << keep.entry << " (" << NameOf(keep.entry) << ") " << DemandSlotWord(keep.slot) << " "
                  << DemandVerdictWord(keep.verdict) << " keep=" << keep.keepUnits << "/" << keep.held
                  << " worth=" << keep.worthCopperEach << "\n";
}

void PrintTables()
{
    std::cout << std::fixed << std::setprecision(2);
    std::cout << "tables: DEMAND_USE_PER_HOUR:";
    for (std::size_t s = 0; s < DEMAND_SLOT_COUNT; ++s)
        std::cout << " " << DEMAND_SLOT_WORDS[s] << "=" << DEMAND_USE_PER_HOUR[s];
    std::cout << "\ntables: food, drink: upkeep's (food " << UpkeepNeeds::FOOD_PER_HOUR << "/h but mages, water "
              << UpkeepNeeds::WATER_PER_HOUR << "/h for the mana classes but mages); rogue poisons "
              << UpkeepNeeds::POISON_PER_HOUR << "/h split over the hands; stock hours "
              << UpkeepNeeds::STOCK_TARGET_HOURS << ", thrift scale " << UpkeepNeeds::THRIFT_STOCK_SCALE
              << "; DEMAND_DANGER " << DEMAND_DANGER << ", DEMAND_REST_MINUTES " << DEMAND_REST_MINUTES
              << ", buffs and coatings read with Ahead dungeon\n";
}

void HealCases()
{
    for (std::uint32_t const count : {2u, 6u, 12u})
    {
        Holding holding;
        holding.Add(RUNIC_HEALING, count);
        DemandAnswer const answer = Demand(Bot(1, 80, Role::Melee, holding));
        Show("warrior 80, " + std::to_string(count) + " runic healing", answer);
        DemandKeep const keep = KeepOf(answer, RUNIC_HEALING);
        DemandVerdict const expected = count < 6 ? DemandVerdict::Use : DemandVerdict::Keep;
        Check(LineOf(answer, DemandSlot::Heal).wantedStock == 6 && keep.verdict == expected &&
                  keep.keepUnits == std::min(count, 6u),
              "heal: " + std::to_string(count) + " held of 6 wanted is " + std::string(DemandVerdictWord(expected)));
    }
    Holding holding;
    holding.Add(RUNIC_HEALING, 6);
    holding.Add(MINOR_HEALING, 5);
    DemandAnswer const answer = Demand(Bot(1, 80, Role::Melee, holding));
    Show("warrior 80, 6 runic and 5 minor healing", answer);
    Check(KeepOf(answer, RUNIC_HEALING).verdict == DemandVerdict::Keep &&
              KeepOf(answer, MINOR_HEALING).verdict == DemandVerdict::Surplus &&
              LineOf(answer, DemandSlot::Heal).bestEntry == RUNIC_HEALING,
          "heal: above the stock the weaker potion is surplus, the stronger kept");

    DemandAnswer const low = Demand(Bot(1, 60, Role::Melee, holding));
    Show("warrior 60, 6 runic and 5 minor healing", low);
    Check(KeepOf(low, RUNIC_HEALING).verdict == DemandVerdict::Unusable &&
              KeepOf(low, MINOR_HEALING).verdict == DemandVerdict::Use,
          "heal: a potion above the bot's level is unusable, the one it can drink is kept");
}

void ManaCases()
{
    Holding holding;
    holding.Add(RUNIC_MANA, 4);
    DemandAnswer const mage = Demand(Bot(8, 80, Role::Caster, holding));
    DemandAnswer const warrior = Demand(Bot(1, 80, Role::Melee, holding));
    Show("mage 80, 4 runic mana", mage);
    Show("warrior 80, 4 runic mana", warrior);
    Check(KeepOf(mage, RUNIC_MANA).verdict == DemandVerdict::Use && LineOf(mage, DemandSlot::Mana).wantedStock == 6,
          "mana: a mage keeps mana potions (4 of 6: use)");
    Check(KeepOf(warrior, RUNIC_MANA).verdict == DemandVerdict::Unusable &&
              LineOf(warrior, DemandSlot::Mana).wantedStock == 0,
          "mana: a warrior's mana potion is unusable");
}

void BuffCases()
{
    Holding holding;
    holding.Add(FLASK_RAGE, 2);
    holding.Add(FLASK_WYRM, 2);
    holding.Add(FLASK_STONEBLOOD, 2);
    holding.Add(ELIXIR_STRENGTH, 2);
    holding.Add(ELIXIR_THOUGHTS, 2);
    holding.Add(SCROLL_STRENGTH, 2);
    holding.Add(MAMMOTH_MEAL, 3);
    struct RoleCase
    {
        std::uint8_t cls;
        Role role;
        std::uint32_t flask;
        char const* name;
    };
    for (RoleCase const& c :
         {RoleCase{1, Role::Melee, FLASK_RAGE, "warrior melee"}, RoleCase{8, Role::Caster, FLASK_WYRM, "mage caster"},
          RoleCase{1, Role::Tank, FLASK_STONEBLOOD, "warrior tank"}})
    {
        DemandAnswer const answer = Demand(Bot(c.cls, 80, c.role, holding));
        Show(std::string(c.name) + " 80, flasks, elixirs, a scroll, a meal", answer);
        DemandLine const& flask = LineOf(answer, DemandSlot::Flask);
        bool othersSold = true;
        for (std::uint32_t const other : {FLASK_RAGE, FLASK_WYRM, FLASK_STONEBLOOD})
            if (other != c.flask)
                othersSold = othersSold && (KeepOf(answer, other).verdict == DemandVerdict::Surplus ||
                                            KeepOf(answer, other).verdict == DemandVerdict::Unusable);
        Check(flask.bestEntry == c.flask && KeepOf(answer, c.flask).verdict == DemandVerdict::Keep && othersSold,
              std::string("flask: ") + c.name + " keeps " + NameOf(c.flask) + ", the other flasks are sold");
    }
    DemandAnswer const warrior = Demand(Bot(1, 80, Role::Melee, holding));
    Check(KeepOf(warrior, ELIXIR_THOUGHTS).verdict == DemandVerdict::Unusable &&
              KeepOf(warrior, ELIXIR_STRENGTH).verdict == DemandVerdict::Keep,
          "elixir: intellect scores 0 for a melee warrior (unusable), strength is kept");
    Check(KeepOf(warrior, SCROLL_STRENGTH).verdict == DemandVerdict::Keep &&
              LineOf(warrior, DemandSlot::Scroll).wantedStock == 2,
          "scroll: a warrior keeps its strength scroll");
    Check(KeepOf(warrior, MAMMOTH_MEAL).slot == DemandSlot::WellFed &&
              KeepOf(warrior, MAMMOTH_MEAL).verdict == DemandVerdict::Keep &&
              KeepOf(warrior, MAMMOTH_MEAL).keepUnits == 2,
          "well-fed: the meal fills the well_fed slot (2 kept of 3)");
}

// A set raid raises the use items' amounts by role (PvE development WPE33): more potions, buffs a vendor sells bought
// with none held; food and water unchanged
void RaidCases()
{
    Holding offers;
    offers.Offer(SUPERIOR_HEALING);
    offers.Offer(SUPERIOR_MANA);
    offers.Offer(MAMMOTH_MEAL);
    auto const ask = [&offers](std::uint8_t cls, Role role, bool raid, float thrift = 0.0f)
    {
        DemandInput input = Bot(cls, 80, role, offers, thrift);
        input.raidSet = raid;
        return Demand(input);
    };
    DemandAnswer const plain = ask(1, Role::Tank, false);
    DemandAnswer const tank = ask(1, Role::Tank, true);
    DemandAnswer const melee = ask(1, Role::Melee, true);
    DemandAnswer const healer = ask(5, Role::Healer, true);
    DemandAnswer const caster = ask(8, Role::Caster, true);
    Show("warrior tank 80, a set raid", tank);
    Show("priest healer 80, a set raid", healer);
    Check(LineOf(tank, DemandSlot::Heal).wantedStock > LineOf(melee, DemandSlot::Heal).wantedStock &&
              LineOf(melee, DemandSlot::Heal).wantedStock > LineOf(plain, DemandSlot::Heal).wantedStock,
          "raid: more healing potions than without one, a tank the most");
    Check(LineOf(healer, DemandSlot::Mana).wantedStock > LineOf(caster, DemandSlot::Mana).wantedStock &&
              LineOf(tank, DemandSlot::Mana).wantedStock == 0,
          "raid: a healer wants the most mana potions, a warrior none");
    Check(LineOf(plain, DemandSlot::WellFed).buyUnits == 0 && LineOf(tank, DemandSlot::WellFed).buyUnits > 0,
          "raid: buff food none of which is held is a vendor buy only with a raid set");
    Check(LineOf(tank, DemandSlot::Food).wantedStock == LineOf(plain, DemandSlot::Food).wantedStock &&
              LineOf(healer, DemandSlot::Drink).wantedStock ==
                  LineOf(ask(5, Role::Healer, false), DemandSlot::Drink).wantedStock,
          "raid: food and water are wanted as before");
    Check(LineOf(ask(1, Role::Tank, true, -1.0f), DemandSlot::Heal).wantedStock <
              LineOf(tank, DemandSlot::Heal).wantedStock,
          "raid: a spendthrift still keeps less than the average bot");
}

void FoodCases()
{
    Holding holding;
    holding.Add(FLATBREAD, 5);
    holding.Add(TEA, 20);
    DemandAnswer const mage = Demand(Bot(8, 80, Role::Caster, holding));
    DemandAnswer const priest = Demand(Bot(5, 80, Role::Healer, holding));
    Show("mage 80, 5 flatbread, 20 tea", mage);
    Show("priest 80, 5 flatbread, 20 tea", priest);
    Check(KeepOf(mage, FLATBREAD).verdict == DemandVerdict::Surplus &&
              KeepOf(mage, TEA).verdict == DemandVerdict::Surplus,
          "food and drink: a mage conjures its own (upkeep's default 0): bought ones are surplus");
    Check(KeepOf(priest, FLATBREAD).verdict == DemandVerdict::Use &&
              LineOf(priest, DemandSlot::Food).wantedStock == 12 &&
              KeepOf(priest, TEA).verdict == DemandVerdict::Keep && KeepOf(priest, TEA).keepUnits == 20,
          "food and drink: a priest wants 12 of each (5 food: use; 20 tea: all kept, up to 40)");

    DemandInput measured = Bot(5, 80, Role::Healer, holding);
    measured.upkeepUsePerHour[static_cast<std::size_t>(Planner::UpkeepStock::Food)] = 8.0f;
    DemandAnswer const more = Demand(measured);
    Check(LineOf(more, DemandSlot::Food).wantedStock == 24 && LineOf(more, DemandSlot::Food).measured,
          "measured use above the default raises the stock (8/h: 24)");

    DemandAnswer const frugal = Demand(Bot(5, 80, Role::Healer, holding, 1.0f));
    DemandAnswer const spendthrift = Demand(Bot(5, 80, Role::Healer, holding, -1.0f));
    Check(LineOf(frugal, DemandSlot::Food).wantedStock == 18 && LineOf(spendthrift, DemandSlot::Food).wantedStock == 6,
          "thrift scales the stock (frugal 18, spendthrift 6)");

    // NQ27: food and water are kept up to two stacks whatever the thrift, so what a group bought stays; the wanted
    // stock (the buy) is unchanged; a mage and a warrior's water as before
    DemandAnswer const warrior = Demand(Bot(1, 80, Role::Melee, holding));
    Check(LineOf(spendthrift, DemandSlot::Drink).wantedStock < 20 && KeepOf(spendthrift, TEA).keepUnits == 20 &&
              KeepOf(spendthrift, TEA).verdict == DemandVerdict::Keep,
          "a priest keeps all 20 tea above its wanted stock (NQ27)");
    Check(KeepOf(mage, FLATBREAD).verdict == DemandVerdict::Surplus &&
              KeepOf(mage, TEA).verdict == DemandVerdict::Surplus,
          "a mage still keeps no bought food or drink (it conjures)");
    Check(KeepOf(warrior, TEA).verdict == DemandVerdict::Surplus, "a warrior keeps no water");
}

void UpkeepCases()
{
    for (float const thrift : {-1.0f, -0.37f, 0.0f, 0.5f, 1.0f})
        for (float const use : {0.0f, 3.3f, 7.0f, 250.0f})
        {
            Planner::Snapshot snapshot;
            snapshot.level = 80;
            TraitRules::BotTraits traits;
            traits.Values[TraitRules::Index(TraitRules::Trait::Thrift)] =
                static_cast<std::int8_t>(std::lround(thrift * TraitRules::MAX_VALUE));
            snapshot.traits = traits;
            UpkeepNeeds::NeedRates rates;
            for (float& rate : rates.usePerHour)
                rate = use;

            Holding holding;
            holding.Add(FLATBREAD, 1);
            holding.Add(TEA, 1);
            holding.Add(INSTANT_POISON, 1);
            holding.Add(DEADLY_POISON, 1);
            bool same = true;
            for (std::uint8_t const cls : {std::uint8_t(4), std::uint8_t(5), std::uint8_t(8)})
            {
                snapshot.cls = cls;
                DemandInput input = Bot(cls, 80, cls == 4 ? Role::Melee : Role::Caster, holding,
                                        UpkeepNeeds::TraitUnit(snapshot, TraitRules::Trait::Thrift));
                input.upkeepUsePerHour = rates.usePerHour;
                input.mainHand = Weapon(SUB_DAGGER, 13);
                input.offHand = Weapon(SUB_DAGGER, 13);
                DemandAnswer const answer = Demand(input);
                std::uint32_t const food = UpkeepNeeds::StockTarget(snapshot, rates, Planner::UpkeepStock::Food);
                std::uint32_t const water = UpkeepNeeds::StockTarget(snapshot, rates, Planner::UpkeepStock::Water);
                std::uint32_t const poison = UpkeepNeeds::StockTarget(snapshot, rates, Planner::UpkeepStock::Poison);
                std::uint32_t const hands =
                    LineOf(answer, DemandSlot::CoatMain).wantedStock + LineOf(answer, DemandSlot::CoatOff).wantedStock;
                bool const foodSame = LineOf(answer, DemandSlot::Food).wantedStock == food;
                bool const waterSame = LineOf(answer, DemandSlot::Drink).wantedStock == water;
                bool const poisonSame = cls != 4 || hands == poison;
                // NE8a: a rate above the cap (bot 442's 250/h) wants the cap on both sides
                bool const capped = use < 250.0f || (food == UpkeepNeeds::StockCap(Planner::UpkeepStock::Food) &&
                                                     water == UpkeepNeeds::StockCap(Planner::UpkeepStock::Water) &&
                                                     poison == UpkeepNeeds::StockCap(Planner::UpkeepStock::Poison));
                if (!capped)
                    std::cout << "  above the cap: class " << int(cls) << " food " << food << " water " << water
                              << " poison " << poison << "\n";
                same = same && capped;
                if (!foodSame || !waterSame || !poisonSame)
                    std::cout << "  differs: class " << int(cls) << " thrift " << thrift << " use " << use << " food "
                              << LineOf(answer, DemandSlot::Food).wantedStock << "/" << food << " water "
                              << LineOf(answer, DemandSlot::Drink).wantedStock << "/" << water << " poison " << hands
                              << "/" << poison << "\n";
                same = same && foodSame && waterSame && poisonSame;
            }
            std::ostringstream what;
            what << "food, drink and poison stocks equal upkeep's StockTarget (thrift " << thrift << ", use " << use
                 << ")";
            Check(same, what.str());
        }
}

// NE7 (needs-and-errands), the night lab5-20261122-030123: bot 442, a water user in the handout share, bought 15,
// 75, 255 and 580 water against the targets 12, 71, 252 and 750 at its vendor visits (upkeep buy rows). The use
// measure counted every unit that left the bags between two visits as use: here the share's level-up cleanup
// (PlayerbotFactory::CleanupConsumables, no world-log row) wiped the bought water at the levels 7 to 10. NE8a: the
// target is capped by bag room (STOCK_MAX_STACKS stacks) and units destroyed or deposited are noted as no use at
// their sites (NoteNonUse); NE9 removed the wipe for persistent bots
std::pair<std::uint32_t, std::uint32_t> WaterTargets(WorldTravel::SlotMeasure const& measure, std::uint8_t level)
{
    constexpr std::uint8_t PRIEST = 5;
    Planner::Snapshot snapshot;
    snapshot.cls = PRIEST;
    snapshot.level = level;
    UpkeepNeeds::NeedRates rates;
    UpkeepNeeds::FillUse(rates, measure);
    Holding holding;
    holding.Add(SPRING_WATER, 1);  // a drink the levels 6 to 12 use
    DemandInput input = Bot(PRIEST, level, Role::Healer, holding);
    input.upkeepUsePerHour = measure.UsePerHour;
    return {LineOf(Demand(input), DemandSlot::Drink).wantedStock,
            UpkeepNeeds::StockTarget(snapshot, rates, Planner::UpkeepStock::Water)};
}

struct StockVisit
{
    std::uint32_t ms;      // since the visit before
    std::uint32_t before;  // the water held as the visit starts (SampleUse)
    std::uint32_t after;   // held as it ends (NoteStock)
    std::uint8_t level;
    std::uint32_t target;  // the target now (capped)
    std::uint32_t uses;    // the formula's units before the cap (the night's buy row's target where it applies)
    std::uint32_t nonUse;  // units that left without use since the visit before, noted at their sites (NoteNonUse)
    char const* between;
};

// Replays the visits; returns whether each target and both owners' numbers matched
bool ReplayWater(std::string const& title, WorldTravel::SlotMeasure& measure, std::vector<StockVisit> const& visits)
{
    constexpr std::uint8_t PRIEST = 5;
    std::size_t const water = static_cast<std::size_t>(Planner::UpkeepStock::Water);
    UpkeepNeeds::StockLevels levels;
    levels.basis[water] = 1;  // a share bot: upkeep's own count (demand answers no granted kind)
    std::uint32_t now = 1000000;
    bool all = true;
    std::cout << "case " << title << "\n";
    for (StockVisit const& visit : visits)
    {
        now += visit.ms;
        UpkeepNeeds::NoteNonUse(measure, Planner::UpkeepStock::Water, visit.nonUse);
        levels.count[water] = visit.before;
        UpkeepNeeds::SampleUse(measure, levels, PRIEST, visit.level, now);
        std::pair<std::uint32_t, std::uint32_t> const targets = WaterTargets(measure, visit.level);
        float const use = measure.UsePerHour[water] > 0.0f
                              ? measure.UsePerHour[water]
                              : UpkeepNeeds::DefaultUsePerHour(PRIEST, visit.level, Planner::UpkeepStock::Water);
        std::uint32_t const uses = UpkeepNeeds::StockUnits(use, 0.0f, std::numeric_limits<std::uint32_t>::max());
        std::cout << "  +" << visit.ms / 60000.0f << " min, level " << int(visit.level) << ", " << visit.between
                  << ": held " << visit.before << ", use " << measure.UsePerHour[water] << "/h (" << uses
                  << " before the cap), target demand " << targets.first << " upkeep " << targets.second
                  << " (expected " << visit.target << ", " << visit.uses << " before the cap)\n";
        all = all && targets.first == visit.target && targets.second == visit.target && uses == visit.uses;
        levels.count[water] = visit.after;
        UpkeepNeeds::NoteStock(measure, levels, now);
    }
    return all;
}

void StockLifeCases()
{
    std::size_t const water = static_cast<std::size_t>(Planner::UpkeepStock::Water);
    std::uint32_t const cap = UpkeepNeeds::StockCap(Planner::UpkeepStock::Water);
    // The night as recorded: no site noted the wipes (the cleanup had none), so they count as use; the formula grows
    // as it did (12, 71, 252, 750), the cap alone holds the targets at 12, 40, 40, 40
    WorldTravel::SlotMeasure wiped;
    std::vector<StockVisit> const night = {
        {0, 0, 15, 6, 12, 12, 0, "first visit, the default 4/h"},
        {2310000, 0, 75, 8, cap, 71, 0, "15 gone (wiped at the level-ups to 7 and 8)"},
        {1872000, 0, 255, 9, cap, 252, 0, "the level-up to 9 wiped 75"},
        {2163000, 5, 585, 10, cap, 750, 0, "the level-up to 10 wiped 255, 5 looted after"},
    };
    Check(ReplayWater("NE7 stock life: bot 442's water, the wipes counted as use", wiped, night),
          "NE8a: the wiped water counted as use grows the formula to 12, 71, 252, 750, the bag-room cap holds the "
          "targets at 12, 40, 40, 40, demand and upkeep equal (R2 holds, no double count)");

    // The same visits with every wipe noted as no use at its site: no fall is a sample, the default 4/h stays
    WorldTravel::SlotMeasure noted;
    std::vector<StockVisit> const notedNight = {
        {0, 0, 15, 6, 12, 12, 0, "first visit, the default 4/h"},
        {2310000, 0, 75, 8, 12, 12, 15, "15 gone, noted as no use"},
        {1872000, 0, 255, 9, 12, 12, 75, "75 gone, noted as no use"},
        {2163000, 5, 585, 10, 12, 12, 255, "255 gone, noted as no use, 5 looted after"},
    };
    Check(ReplayWater("NE8a stock life: the same visits, the falls noted as no use", noted, notedNight),
          "NE8a: falls noted as no use are no sample: the targets stay 12, 12, 12, 12");

    // The same visits with only real use (about 23 an hour) between them
    WorldTravel::SlotMeasure drunk;
    std::vector<StockVisit> const used = {
        {0, 0, 15, 6, 12, 12, 0, "first visit"},
        {2310000, 0, 75, 8, cap, 71, 0, "15 drunk"},
        {1872000, 63, 71, 9, cap, 70, 0, "12 drunk"},
        {2163000, 57, 71, 10, cap, 70, 0, "14 drunk"},
    };
    Check(ReplayWater("NE7 stock life: the same visits, no wipe", drunk, used),
          "without the wipe the measured use stays about 23/h: 71, 70, 70 before the cap, 40 each after it");

    // Two stacks of 20 destroyed for loot room (or banked) between two visits, beside 14 drunk: the sites note the
    // 40 as no use (NoteNonUse), so only the 14 drunk are a fall; without the note they count as 54 used
    WorldTravel::SlotMeasure destroyed = drunk;
    UpkeepNeeds::StockLevels levels;
    levels.basis[water] = UpkeepNeeds::DEMAND_STOCK_BASIS;
    levels.count[water] = 71;
    UpkeepNeeds::NoteStock(destroyed, levels, 1000000);
    WorldTravel::SlotMeasure unnoted = destroyed;
    UpkeepNeeds::NoteNonUse(destroyed, Planner::UpkeepStock::Water, 40);
    levels.count[water] = 17;
    UpkeepNeeds::SampleUse(destroyed, levels, 5, 12, 1000000 + 2160000);
    UpkeepNeeds::SampleUse(unnoted, levels, 5, 12, 1000000 + 2160000);
    std::uint32_t const unbounded = std::numeric_limits<std::uint32_t>::max();
    std::uint32_t const notedUses = UpkeepNeeds::StockUnits(destroyed.UsePerHour[water], 0.0f, unbounded);
    std::uint32_t const unnotedUses = UpkeepNeeds::StockUnits(unnoted.UsePerHour[water], 0.0f, unbounded);
    std::cout << "case NE8a stock life: 40 destroyed and 14 drunk in 36 min: use noted " << destroyed.UsePerHour[water]
              << "/h (" << notedUses << "), unnoted " << unnoted.UsePerHour[water] << "/h (" << unnotedUses
              << "), target " << WaterTargets(destroyed, 12).first << "\n";
    Check(notedUses == 70 && unnotedUses == 170 && WaterTargets(destroyed, 12).first == cap &&
              WaterTargets(destroyed, 12).second == cap,
          "NE8a: 40 units destroyed for space (or banked) and noted at their site are no use: the formula stays at "
          "70 (170 without the note), the target is the cap 40");
    WorldTravel::SlotMeasure fresh;
    UpkeepNeeds::NoteNonUse(fresh, Planner::UpkeepStock::Water, 40);
    bool const untouched = fresh.UseStock[water] == 0 && !fresh.UseNoted;
    UpkeepNeeds::NoteStock(fresh, levels, 1000000);
    UpkeepNeeds::NoteNonUse(fresh, Planner::UpkeepStock::Water, 40);
    Check(untouched && fresh.UseStock[water] == 0, "NoteNonUse: nothing before the first note, clamped at 0 after it");

    // The cap: 250 an hour (bot 442's level-10 rate) wanted 750 units, 38 stacks of 20; now 2 stacks
    Check(DemandDetail::Stock(250.0f, 0.0f, cap) == 40.0f && DemandDetail::Stock(250.0f, 1.0f, cap) == 40.0f &&
              DemandDetail::Stock(4.0f, 0.0f, cap) == 12.0f && DemandDetail::Stock(4.0f, 0.5f, cap) == 15.0f,
          "NE8a: the stock formula is capped by bag room: 250/h wants 40 (frugal too); 4/h stays 12 (15 at thrift "
          "0.5)");

    // The exit's case: a level 9 bot (one bag: the bag count is no input, two stacks fit the backpack alone) with
    // 250/h measured of every kind holding level-1 bread and water wants the cap of each, upkeep's target the same;
    // a rogue (CoatCases' two daggers, instant and deadly poison) with both hands measured at 250/h wants the poison
    // cap over both hands
    constexpr std::uint32_t TOUGH_BREAD = 4540;
    Planner::Snapshot level9;
    level9.level = 9;
    UpkeepNeeds::NeedRates fast;
    for (float& rate : fast.usePerHour)
        rate = 250.0f;
    bool within = true;
    for (std::uint8_t const cls : {std::uint8_t(1), std::uint8_t(5)})
    {
        level9.cls = cls;
        Holding bags;
        bags.Add(TOUGH_BREAD, 1);
        bags.Add(SPRING_WATER, 1);
        DemandInput input = Bot(cls, 9, cls == 5 ? Role::Healer : Role::Melee, bags);
        input.upkeepUsePerHour = fast.usePerHour;
        DemandAnswer const answer = Demand(input);
        std::uint32_t const food = LineOf(answer, DemandSlot::Food).wantedStock;
        std::uint32_t const drink = LineOf(answer, DemandSlot::Drink).wantedStock;
        within = within && food == cap && drink == cap &&
                 UpkeepNeeds::StockTarget(level9, fast, Planner::UpkeepStock::Food) == cap &&
                 UpkeepNeeds::StockTarget(level9, fast, Planner::UpkeepStock::Water) == cap;
        std::cout << "case NE8a level 9, class " << int(cls) << ", 250/h: food " << food << " drink " << drink << "\n";
    }
    Holding poisons;
    poisons.Add(INSTANT_POISON, 1);
    poisons.Add(DEADLY_POISON, 1);
    DemandInput rogue = Bot(4, 80, Role::Melee, poisons);
    rogue.upkeepUsePerHour = fast.usePerHour;
    rogue.mainHand = Weapon(SUB_DAGGER, 13);
    rogue.offHand = Weapon(SUB_DAGGER, 13);
    rogue.slotUsePerHour[static_cast<std::size_t>(DemandSlot::CoatMain)] = 250.0f;
    rogue.slotUsePerHour[static_cast<std::size_t>(DemandSlot::CoatOff)] = 250.0f;
    DemandAnswer const rogueAnswer = Demand(rogue);
    std::uint32_t const mainHand = LineOf(rogueAnswer, DemandSlot::CoatMain).wantedStock;
    std::uint32_t const offHand = LineOf(rogueAnswer, DemandSlot::CoatOff).wantedStock;
    std::cout << "case NE8a rogue 80, both hands 250/h: main " << mainHand << " off " << offHand << "\n";
    Check(within && mainHand > 0 && offHand > 0 &&
              mainHand + offHand == UpkeepNeeds::StockCap(Planner::UpkeepStock::Poison),
          "NE8a: a level 9 bot with 250/h measured wants 2 stacks of 20 food and water (upkeep the same); a rogue's "
          "two measured hands together stay within 2 stacks of poison");
    level9.cls = 3;
    level9.ammoSubClass = 2;
    Check(UpkeepNeeds::StockStackOf(Planner::UpkeepStock::Ammo) == 1000 &&
              UpkeepNeeds::StockTarget(level9, UpkeepNeeds::NeedRates{}, Planner::UpkeepStock::Ammo) == 600 &&
              UpkeepNeeds::StockTarget(level9, fast, Planner::UpkeepStock::Ammo) == 750 &&
              UpkeepNeeds::StockCap(Planner::UpkeepStock::Ammo) == 2000,
          "NE8a: ammo stacks by 1000 at the vendors: a hunter's default 600 and 750 at 250/h stay below its cap 2000");
}

// NE8a: one predicate, "this food or drink restores health or mana", in demand's classifier and upkeep's kinds
void RestoreCases()
{
    for (std::uint32_t const wine : {2723u, 2593u, 2594u})
    {
        Record const record = Rec(wine);
        Classified const kind = Classify(record);
        bool const restores = Restores(std::span<Record const>(&record, 1));
        std::cout << "case NE8a wine " << wine << ": " << KindWord(kind.kind) << " " << kind.why << ", restores "
                  << restores << "\n";
        Check(kind.kind != Kind::FoodDrink && !restores,
              "NE8a: " + std::to_string(wine) +
                  " (a wine of the drink category) is no water: not food_drink, "
                  "restores nothing");
    }
    for (std::uint32_t const drink : {SPRING_WATER, 8766u})
    {
        Record const record = Rec(drink);
        Classified const kind = Classify(record);
        Check(kind.kind == Kind::FoodDrink && kind.sub == static_cast<std::uint8_t>(Sub::Drink) && kind.rank > 0 &&
                  Restores(std::span<Record const>(&record, 1)),
              "NE8a: " + std::to_string(drink) + " is water: food_drink, sub drink, restores mana");
    }
    // A priest at 10 holding the wines, the wines and real water offered: only the water is bought and counted
    Holding cellar;
    for (std::uint32_t const wine : {2723u, 2593u, 2594u})
        cellar.Offer(wine, 5);
    cellar.Offer(SPRING_WATER);
    DemandAnswer const priest = Demand(Bot(5, 10, Role::Healer, cellar));
    UpkeepNeeds::StockWant const want = StockWantOf(priest, Planner::UpkeepStock::Water);
    std::cout << "case NE8a priest 10, 5 of each wine, the wines and Refreshing Spring Water offered: water held "
              << want.held << ", target " << want.target << ", items " << want.items.size() << "\n";
    bool noWine = LineOf(priest, DemandSlot::Drink).held == 0 && want.held == 0;
    for (std::uint32_t const wine : {2723u, 2593u, 2594u})
        noWine = noWine && KeepOf(priest, wine).verdict == DemandVerdict::None &&
                 std::find(want.items.begin(), want.items.end(), wine) == want.items.end();
    Check(noWine && !want.items.empty() && want.items.front() == SPRING_WATER,
          "NE8a: offered wines are not in the water want, not bought and not counted as water stock");
}

void CoatCases()
{
    Holding poisons;
    poisons.Add(INSTANT_POISON, 10);
    poisons.Add(DEADLY_POISON, 10);
    DemandInput rogue = Bot(4, 80, Role::Melee, poisons);
    rogue.mainHand = Weapon(SUB_DAGGER, 13);
    rogue.offHand = Weapon(SUB_DAGGER, 13);
    DemandAnswer const rogueAnswer = Demand(rogue);
    Show("rogue 80, two daggers, instant and deadly poison", rogueAnswer);
    Check(KeepOf(rogueAnswer, INSTANT_POISON).slot == DemandSlot::CoatMain &&
              KeepOf(rogueAnswer, DEADLY_POISON).slot == DemandSlot::CoatOff &&
              KeepOf(rogueAnswer, INSTANT_POISON).verdict == DemandVerdict::Keep &&
              KeepOf(rogueAnswer, DEADLY_POISON).verdict == DemandVerdict::Keep,
          "coating: a rogue keeps instant poison for the main hand, deadly for the off hand");

    Holding stones;
    stones.Add(SHARPENING_STONE, 2);
    stones.Add(WIZARD_OIL, 2);
    stones.Add(INSTANT_POISON, 2);
    DemandInput warrior = Bot(1, 80, Role::Melee, stones);
    warrior.mainHand = Weapon(SUB_SWORD, 13);
    DemandAnswer const warriorAnswer = Demand(warrior);
    Show("warrior 80, a sword, a stone, an oil, a poison", warriorAnswer);
    Check(KeepOf(warriorAnswer, SHARPENING_STONE).verdict == DemandVerdict::Use &&
              KeepOf(warriorAnswer, INSTANT_POISON).verdict == DemandVerdict::Unusable,
          "coating: a warrior keeps the stone for its sword (2 of 3: use); the rogue's poison is unusable");

    DemandInput priest = Bot(5, 80, Role::Caster, stones);
    priest.mainHand = Weapon(SUB_STAFF, 17);
    DemandAnswer const priestAnswer = Demand(priest);
    Show("priest 80, a staff, a stone, an oil, a poison", priestAnswer);
    Check(LineOf(priestAnswer, DemandSlot::CoatMain).bestEntry == WIZARD_OIL &&
              KeepOf(priestAnswer, WIZARD_OIL).verdict == DemandVerdict::Use,
          "coating: a priest keeps the wizard oil for its staff");

    for (std::uint8_t const cls : {std::uint8_t(3), std::uint8_t(7)})
    {
        DemandInput input = Bot(cls, 80, cls == 3 ? Role::Ranged : Role::Melee, stones);
        input.mainHand = Weapon(SUB_SWORD, 13);
        DemandAnswer const answer = Demand(input);
        Check(KeepOf(answer, SHARPENING_STONE).verdict == DemandVerdict::Unusable &&
                  LineOf(answer, DemandSlot::CoatMain).wantedStock == 0,
              std::string(cls == 3 ? "hunter" : "shaman") + ": coats no weapon");
    }
}

// Class matchups VM10: the poison against players is no hand's stock
void SlowingCases()
{
    auto const demandOf = [](std::uint32_t instant, std::uint32_t slowing)
    {
        Holding poisons;
        poisons.Offer(INSTANT_POISON, instant);
        poisons.Add(SLOWING_POISON, slowing);
        DemandInput rogue = Bot(4, 80, Role::Melee, poisons);
        rogue.mainHand = Weapon(SUB_DAGGER, 13);
        rogue.offHand = Weapon(SUB_DAGGER, 13);
        return Demand(rogue);
    };
    DemandAnswer const without = demandOf(0, 20);
    Check(LineOf(without, DemandSlot::CoatMain).held == 0 &&
              LineOf(without, DemandSlot::CoatMain).buyEntry == INSTANT_POISON &&
              LineOf(without, DemandSlot::CoatMain).buyUnits > 0,
          "a rogue with only a slowing poison still buys the instant one");
    DemandAnswer const both = demandOf(20, 25);
    Check(KeepOf(both, SLOWING_POISON).verdict == DemandVerdict::Keep && KeepOf(both, SLOWING_POISON).keepUnits == 20 &&
              KeepOf(both, SLOWING_POISON).held == 25,
          "a rogue keeps one stack of the slowing poison beside a full stock");
    Holding poisons;
    poisons.Add(SLOWING_POISON, 20);
    poisons.Add(WOUNDING_POISON, 30);
    DemandInput rogue = Bot(4, 80, Role::Melee, poisons);
    rogue.mainHand = Weapon(SUB_DAGGER, 13);
    rogue.offHand = Weapon(SUB_DAGGER, 13);
    DemandAnswer const wounding = Demand(rogue);
    Check(KeepOf(wounding, SLOWING_POISON).keepUnits == 20 && KeepOf(wounding, WOUNDING_POISON).keepUnits == 20,
          "a rogue keeps one stack of the slowing and one of the wounding poison");
}

void SkillCases()
{
    Holding holding;
    holding.Add(SARONITE_BOMB, 3);
    DemandAnswer const without = Demand(Bot(1, 80, Role::Melee, holding));
    holding.skills.push_back({ENGINEERING, 375});
    DemandAnswer const with = Demand(Bot(1, 80, Role::Melee, holding));
    Show("warrior 80, engineer 375, saronite bombs", with);
    Check(KeepOf(without, SARONITE_BOMB).verdict == DemandVerdict::Unusable &&
              KeepOf(with, SARONITE_BOMB).verdict == DemandVerdict::Keep &&
              KeepOf(with, SARONITE_BOMB).slot == DemandSlot::DamageArea,
          "explosive: unusable without engineering, kept in damage_area with it");

    Holding masked;
    masked.Add(INSTANT_POISON, 5);
    DemandInput input = Bot(1, 80, Role::Melee, masked);
    input.mainHand = Weapon(SUB_DAGGER, 13);
    Check(KeepOf(Demand(input), INSTANT_POISON).verdict == DemandVerdict::Unusable,
          "a class-masked item is unusable for another class");

    Holding refused;
    refused.Add(RUNIC_HEALING, 5, false);
    Check(KeepOf(Demand(Bot(1, 80, Role::Melee, refused)), RUNIC_HEALING).verdict == DemandVerdict::Unusable,
          "an item the engine refuses (canUse false) is unusable");
}

void WorthCases()
{
    Holding holding;
    holding.Add(RUNIC_HEALING, 3);
    holding.Add(FLATBREAD, 3);
    holding.Add(SCROLL_STRENGTH, 1);
    holding.Add(SARONITE_BOMB, 1);
    holding.skills.push_back({ENGINEERING, 375});
    DemandAnswer const answer = Demand(Bot(1, 80, Role::Melee, holding));
    Show("warrior 80, worth", answer);
    bool bounded = true;
    for (DemandKeep const& keep : answer.keeps)
    {
        Record const record = Rec(keep.entry);
        std::uint32_t const cap = record.price != PriceSource::None
                                      ? record.replaceCopper
                                      : record.sellCopper * WorldTravel::BUY_PER_SELL_PRICE;
        bounded = bounded && keep.worthCopperEach <= std::max<std::uint32_t>(cap, 1) &&
                  (keep.keepUnits == 0 || keep.worthCopperEach > 0);
    }
    Check(bounded, "worth: never above the replacement cap, above 0 for a kept item");
    Check(WorthEachOf(answer, RUNIC_HEALING) == KeepOf(answer, RUNIC_HEALING).worthCopperEach &&
              WorthEachOf(answer, 999999) == 0 && VerdictOf(answer, 999999) == DemandVerdict::None,
          "worth and verdict of an entry not listed: 0 and none");
}

void CohortCases()
{
    Holding holding;
    holding.Add(RUNIC_HEALING, 3);
    holding.Add(FLATBREAD, 30);
    DemandInput input = Bot(1, 80, Role::Melee, holding);
    input.persistent = false;
    DemandAnswer const none = Demand(input);
    bool empty = none.keeps.empty();
    for (DemandLine const& line : none.lines)
        empty = empty && line.wantedStock == 0 && line.held == 0;
    Check(empty, "not persistent: an empty answer");

    input.persistent = true;
    DemandAnswer const normal = Demand(input);
    input.control = true;
    DemandAnswer const control = Demand(input);
    Show("warrior 80, control cohort", control);
    bool same = control.control && control.keeps.size() == normal.keeps.size();
    for (std::size_t i = 0; same && i < normal.keeps.size(); ++i)
        same = control.keeps[i].verdict == normal.keeps[i].verdict &&
               control.keeps[i].keepUnits == normal.keeps[i].keepUnits;
    Check(same, "control cohort: the same keep and sell answer, flagged");
}

// xorshift64: portable, the same sequence on every compiler
constexpr std::uint64_t SEED = 0x5EED9A0D3ULL;
std::uint64_t rngState = SEED;
std::vector<std::uint32_t> BuysOf(DemandAnswer const& answer, DemandSlot slot)
{
    std::vector<std::uint32_t> entries;
    for (DemandBuy const& buy : answer.buys)
        if (buy.slot == slot)
            entries.push_back(buy.entry);
    return entries;
}

// The buy pick (WI9b): a slot with a usable offered entry wants its stock; the units are wanted minus held; the
// offered entries strongest first; none for control; an offer is never kept
void BuyCases()
{
    Holding none;
    none.Offer(SUPERIOR_HEALING);
    DemandAnswer const empty = Demand(Bot(1, 60, Role::Melee, none));
    Show("warrior 60, no potion, Superior Healing offered", empty);
    DemandLine const& heal = LineOf(empty, DemandSlot::Heal);
    Check(heal.wantedStock == 6 && heal.buyEntry == SUPERIOR_HEALING && heal.buyUnits == 6 &&
              KeepOf(empty, SUPERIOR_HEALING).verdict == DemandVerdict::None,
          "buy: no potion and an offer: want 6, buy 3928 x6, the offer itself not kept");
    for (std::uint32_t const count : {4u, 6u})
    {
        Holding holding;
        holding.Offer(SUPERIOR_HEALING, count);
        DemandAnswer const answer = Demand(Bot(1, 60, Role::Melee, holding));
        Show("warrior 60, " + std::to_string(count) + " Superior Healing held and offered", answer);
        std::uint32_t const units = 6 - count;
        Check(LineOf(answer, DemandSlot::Heal).buyUnits == units &&
                  LineOf(answer, DemandSlot::Heal).buyEntry == (units ? SUPERIOR_HEALING : 0u) &&
                  KeepOf(answer, SUPERIOR_HEALING).keepUnits == count,
              "buy: holding " + std::to_string(count) + " of 6 buys " + std::to_string(units));
    }
    DemandInput control = Bot(1, 60, Role::Melee, none);
    control.control = true;
    DemandAnswer const controlled = Demand(control);
    Check(controlled.buys.empty() && LineOf(controlled, DemandSlot::Heal).buyUnits == 0 &&
              LineOf(controlled, DemandSlot::Heal).wantedStock == 6,
          "buy: the control cohort buys nothing (WI.10), its wanted stock unchanged");

    Holding ranked;
    ranked.Offer(SUPERIOR_HEALING);
    ranked.Offer(SUPER_HEALING);
    DemandAnswer const both = Demand(Bot(1, 60, Role::Melee, ranked));
    Show("warrior 60, Superior and Super Healing offered", both);
    std::vector<std::uint32_t> const order = BuysOf(both, DemandSlot::Heal);
    Check(order.size() == 2 && order[0] == SUPER_HEALING && order[1] == SUPERIOR_HEALING &&
              LineOf(both, DemandSlot::Heal).buyEntry == SUPER_HEALING,
          "buy: the offered entries strongest first (a vendor buys the first it sells)");

    Holding mixed;
    mixed.Offer(SUPERIOR_HEALING);
    mixed.Offer(SUPERIOR_MANA);
    DemandAnswer const mage = Demand(Bot(8, 60, Role::Caster, mixed));
    DemandAnswer const warrior = Demand(Bot(1, 60, Role::Melee, mixed));
    Show("mage 60, healing and mana offered", mage);
    Check(LineOf(mage, DemandSlot::Mana).buyEntry == SUPERIOR_MANA && LineOf(mage, DemandSlot::Mana).buyUnits == 6 &&
              LineOf(mage, DemandSlot::Heal).buyUnits == 6,
          "buy: a mage buys mana and healing potions");
    Check(LineOf(warrior, DemandSlot::Mana).buyUnits == 0 && LineOf(warrior, DemandSlot::Mana).wantedStock == 0 &&
              BuysOf(warrior, DemandSlot::Mana).empty(),
          "buy: a warrior buys no mana potion");

    DemandAnswer const young = Demand(Bot(1, 20, Role::Melee, none));
    Check(young.buys.empty() && LineOf(young, DemandSlot::Heal).wantedStock == 0,
          "buy: an offer above the bot's level is no pick and wants no stock");
}

// What the bot makes (professions WR15): a made entry wants its slot's stock as an offer does, is listed in the makes
// and never bought or kept; nothing held, offered or made wants no stock
constexpr std::uint32_t LINEN_BANDAGE = 1251;  // first aid 1
constexpr std::uint32_t ROASTED_BOAR_MEAT = 2681;
void MakeCases()
{
    auto const madeOf = [](DemandAnswer const& answer, DemandSlot slot, std::uint32_t entry)
    {
        return std::any_of(answer.makes.begin(), answer.makes.end(), [&](DemandMake const& make)
                           { return make.slot == slot && make.entry == entry && make.worthCopperEach > 0; });
    };
    Holding medic;
    medic.Make(LINEN_BANDAGE);
    medic.skills.push_back({129, 1});
    DemandAnswer const bandages = Demand(Bot(1, 20, Role::Melee, medic));
    Show("warrior 20, first aid 1, makes Linen Bandage, holds none", bandages);
    DemandLine const& heal = LineOf(bandages, DemandSlot::Heal);
    Check(heal.wantedStock > 0 && heal.held == 0 && heal.buyEntry == 0 && heal.buyUnits == 0 && bandages.buys.empty() &&
              madeOf(bandages, DemandSlot::Heal, LINEN_BANDAGE) &&
              KeepOf(bandages, LINEN_BANDAGE).verdict == DemandVerdict::None,
          "make: a bandage the bot makes wants the heal stock (" + std::to_string(heal.wantedStock) +
              "), listed, never bought or kept");
    Holding unskilled;
    unskilled.Make(LINEN_BANDAGE);
    DemandAnswer const none = Demand(Bot(1, 20, Role::Melee, unskilled));
    Check(none.makes.empty() && LineOf(none, DemandSlot::Heal).wantedStock == 0,
          "make: a bandage the bot's first aid cannot use is no make and wants no stock");

    Holding cook;
    cook.Make(ROASTED_BOAR_MEAT);
    DemandAnswer const food = Demand(Bot(1, 20, Role::Melee, cook));
    Show("warrior 20, makes Roasted Boar Meat, holds none", food);
    Check(LineOf(food, DemandSlot::Food).wantedStock == 12 && madeOf(food, DemandSlot::Food, ROASTED_BOAR_MEAT) &&
              food.buys.empty(),
          "make: food the cook makes wants upkeep's food target (12 at thrift 0)");
    Holding hungry;
    DemandAnswer const nothing = Demand(Bot(1, 20, Role::Melee, hungry));
    Check(LineOf(nothing, DemandSlot::Food).wantedStock == 0 && nothing.makes.empty(),
          "make: nothing held, offered or made wants no food stock");
}

std::uint32_t Next(std::uint32_t bound)
{
    rngState ^= rngState << 13;
    rngState ^= rngState >> 7;
    rngState ^= rngState << 17;
    return bound == 0 ? 0 : static_cast<std::uint32_t>(rngState % bound);
}
float Unit() { return static_cast<float>(Next(2001)) / 1000.0f - 1.0f; }

// The usable rule, written again from the facts (D2 checks the header against it)
bool UsableFor(DemandInput const& input, std::size_t i, DemandSlot slot)
{
    Record const& record = input.records[i];
    UsableEntry const& entry = input.list[i];
    Needs const& needs = record.needs;
    if (!input.canUse[i] || input.level < needs.level || !entry.consumed || record.conjured)
        return false;
    if ((needs.classMask && !(needs.classMask & input.classBit)) ||
        (needs.raceMask && !(needs.raceMask & input.raceBit)))
        return false;
    if (needs.skill)
    {
        bool known = false;
        for (DemandSkill const& skill : input.skills)
            known = known || (skill.skill == needs.skill && skill.value >= needs.skillRank);
        if (!known)
            return false;
    }
    if (IsBuffDemandSlot(slot))
        return BuffScore(record, input.statWeights.size() >= BUFF_STAT_COUNT ? input.statWeights
                                                                             : RoleWeights(input.role)) > 0.0f;
    if (IsCoatDemandSlot(slot))
    {
        if (input.cls == 3 || input.cls == 7)
            return false;
        bool const fits = (input.mainHand.found && Detail::ItemFits(record, input.mainHand)) ||
                          (input.offHand.found && Detail::ItemFits(record, input.offHand));
        float score = needs.classMask ? 1.0f : 0.0f;
        std::span<float const> const weights = RoleWeights(input.role);
        for (std::size_t s = 0; s < BUFF_STAT_COUNT && i < input.coatStats.size(); ++s)
            if (weights[s] > 0.0f && input.coatStats[i][s] > 0.0f)
                score += weights[s] * input.coatStats[i][s];
        return fits && score > 0.0f;
    }
    if (slot == DemandSlot::Mana)
        return input.usesMana;
    return true;
}

bool SameAnswer(DemandAnswer const& a, DemandAnswer const& b)
{
    if (a.keeps.size() != b.keeps.size() || a.persistent != b.persistent || a.control != b.control)
        return false;
    for (std::size_t s = 0; s < DEMAND_SLOT_COUNT; ++s)
    {
        DemandLine const& x = a.lines[s];
        DemandLine const& y = b.lines[s];
        if (x.wantedStock != y.wantedStock || x.held != y.held || x.usePerHour != y.usePerHour ||
            x.measured != y.measured || x.worthCopperEach != y.worthCopperEach || x.bestEntry != y.bestEntry ||
            x.buyEntry != y.buyEntry || x.buyUnits != y.buyUnits)
            return false;
    }
    if (a.buys.size() != b.buys.size())
        return false;
    for (std::size_t i = 0; i < a.buys.size(); ++i)
        if (a.buys[i].slot != b.buys[i].slot || a.buys[i].entry != b.buys[i].entry)
            return false;
    for (std::size_t i = 0; i < a.keeps.size(); ++i)
    {
        DemandKeep const& x = a.keeps[i];
        DemandKeep const& y = b.keeps[i];
        if (x.entry != y.entry || x.slot != y.slot || x.keepUnits != y.keepUnits || x.held != y.held ||
            x.verdict != y.verdict || x.worthCopperEach != y.worthCopperEach)
            return false;
    }
    return true;
}

struct Trial
{
    Holding holding;
    std::vector<std::uint32_t> buy;
    DemandInput input;
};

Role RoleFor(std::uint8_t cls)
{
    std::vector<Role> roles;
    switch (cls)
    {
        case 1:
        case 6:
            roles = {Role::Tank, Role::Melee};
            break;
        case 2:
            roles = {Role::Tank, Role::Healer, Role::Melee};
            break;
        case 3:
            roles = {Role::Ranged};
            break;
        case 4:
            roles = {Role::Melee};
            break;
        case 5:
            roles = {Role::Healer, Role::Caster};
            break;
        case 7:
            roles = {Role::Healer, Role::Melee, Role::Caster};
            break;
        case 11:
            roles = {Role::Tank, Role::Healer, Role::Melee, Role::Caster};
            break;
        default:
            roles = {Role::Caster};
            break;
    }
    return roles[Next(static_cast<std::uint32_t>(roles.size()))];
}

TargetView RandomWeapon(bool offHand)
{
    struct Kind2
    {
        std::uint32_t sub;
        std::uint32_t inv;
    };
    static std::vector<Kind2> const kinds = {{15, 13}, {7, 13}, {4, 13}, {0, 13}, {13, 13}, {8, 17}, {10, 17}, {5, 17}};
    if (Next(100) < (offHand ? 55u : 10u))
        return TargetView{};
    Kind2 const kind = kinds[Next(offHand ? 5 : static_cast<std::uint32_t>(kinds.size()))];
    TargetView view = Weapon(kind.sub, kind.inv);
    view.itemLevel = static_cast<std::uint16_t>(5 + Next(250));
    view.requiredLevel = static_cast<std::uint16_t>(Next(81));
    return view;
}

// The pool's records per slot they can fill (with or without mana; a coating fills either hand): half the search's
// draws pick a slot first, so a slot with few records is drawn as often as one with many
std::array<std::vector<std::size_t>, DEMAND_SLOT_COUNT> slotPools;

void BuildSlotPools()
{
    for (std::size_t i = 0; i < pool.size(); ++i)
    {
        UsableEntry const entry = EntryOf(pool[i], 0, 1);
        std::array<bool, DEMAND_SLOT_COUNT> seen{};
        for (bool const mana : {false, true})
        {
            DemandSlot slot = DemandSlot::Heal;
            if (DemandSlotOf(entry, pool[i], mana, slot))
                seen[static_cast<std::size_t>(slot)] = true;
        }
        seen[static_cast<std::size_t>(DemandSlot::CoatOff)] = seen[static_cast<std::size_t>(DemandSlot::CoatMain)];
        for (std::size_t s = 0; s < DEMAND_SLOT_COUNT; ++s)
            if (seen[s])
                slotPools[s].push_back(i);
    }
}

void AddSkill(std::vector<DemandSkill>& skills, std::uint16_t skill)
{
    for (DemandSkill const& known : skills)
        if (known.skill == skill)
            return;
    skills.push_back({skill, static_cast<std::uint16_t>(Next(451))});
}

void MakeTrial(Trial& trial)
{
    std::uint8_t cls = static_cast<std::uint8_t>(1 + Next(11));
    if (cls == 10)
        cls = 11;
    std::uint8_t race = static_cast<std::uint8_t>(1 + Next(11));
    if (race == 9)
        race = 10;
    std::uint32_t const entries = 1 + Next(30);
    std::map<std::uint32_t, bool> canUse;  // one answer per item, as the engine gives
    for (std::uint32_t e = 0; e < entries; ++e)
    {
        std::size_t pick = Next(static_cast<std::uint32_t>(pool.size()));
        std::size_t const slot = Next(2) == 0 ? Next(static_cast<std::uint32_t>(DEMAND_SLOT_COUNT)) : DEMAND_SLOT_COUNT;
        if (slot < DEMAND_SLOT_COUNT && !slotPools[slot].empty())
            pick = slotPools[slot][Next(static_cast<std::uint32_t>(slotPools[slot].size()))];
        Record const& record = pool[pick];
        bool const usable = canUse.emplace(record.itemEntry, Next(100) < 90).first->second;
        trial.holding.Add(record, 1 + Next(Next(4) == 0 ? 60 : 12), usable);
        trial.holding.list.back().record = static_cast<std::uint32_t>(&record - pool.data());
        if (record.exclude == Exclude::Coating && !record.needs.classMask)
        {
            BuffWeights& stats = trial.holding.stats.back();
            stats = BuffWeights{};
            std::uint32_t const profile = record.itemEntry % 4;
            if (profile == 1)
                stats[static_cast<std::size_t>(BuffStat::AttackPower)] = 4.0f + record.itemEntry % 20;
            else if (profile == 2)
                stats[static_cast<std::size_t>(BuffStat::SpellPower)] = 4.0f + record.itemEntry % 30;
            else if (profile == 3)
                stats[static_cast<std::size_t>(BuffStat::ManaRegen)] = 2.0f + record.itemEntry % 10;
        }
        trial.buy.push_back(Next(3) == 0 ? 0 : record.sellCopper * (1 + Next(6)));
    }
    // Vendor offers (WI9b) of the live kinds (no coating, food or drink): a held entry flagged, the others a count of 0
    std::uint32_t const offers = Next(2) == 0 ? 1 + Next(8) : 0;
    for (std::uint32_t o = 0; o < offers; ++o)
    {
        std::size_t const slot = Next(static_cast<std::uint32_t>(DemandSlot::Food));
        if (slotPools[slot].empty())
            continue;
        Record const& record = pool[slotPools[slot][Next(static_cast<std::uint32_t>(slotPools[slot].size()))]];
        bool flagged = false;
        for (std::size_t i = 0; i < trial.holding.list.size(); ++i)
            if (trial.holding.list[i].item.entry == record.itemEntry)
            {
                trial.holding.offered[i] = 1;
                flagged = true;
            }
        if (flagged)
            continue;
        bool const usable = canUse.emplace(record.itemEntry, Next(100) < 90).first->second;
        trial.holding.Add(record, 0, usable);
        trial.holding.offered.back() = 1;
        trial.holding.list.back().record = static_cast<std::uint32_t>(&record - pool.data());
        trial.buy.push_back(record.sellCopper * (1 + Next(6)));
    }
    for (Record const& record : trial.holding.records)
        if (record.needs.skill && Next(2) == 0)
            AddSkill(trial.holding.skills, record.needs.skill);
    std::uint32_t const skills = Next(3);
    for (std::uint32_t s = 0; s < skills && !skillsSeen.empty(); ++s)
        AddSkill(trial.holding.skills, skillsSeen[Next(static_cast<std::uint32_t>(skillsSeen.size()))]);

    DemandInput& input = trial.input;
    input = Bot(cls, static_cast<std::uint8_t>(1 + Next(80)), RoleFor(cls), trial.holding, Unit());
    input.race = race;
    input.raceBit = 1u << (race - 1);
    input.daring = Unit();
    input.earnCopperPerMinute = 10 + Next(5000);
    input.deathCopper = DeathCopper(input.earnCopperPerMinute, Next(50000));
    input.control = Next(10) == 0;
    input.buyCopper = trial.buy;
    for (float& rate : input.upkeepUsePerHour)
        rate = Next(2) == 0 ? 0.0f : static_cast<float>(Next(1000)) / 100.0f;
    input.mainHand = RandomWeapon(false);
    input.offHand = input.mainHand.found && input.mainHand.itemInvType == 13 ? RandomWeapon(true) : TargetView{};
}

void Search()
{
    constexpr int TRIALS = 20000;
    BuildSlotPools();
    std::cout << "search: seed 0x" << std::hex << SEED << std::dec << ", " << TRIALS << " trials over " << pool.size()
              << " consumed records\n";
    std::array<int, 10> violations{};
    int buyLines = 0;
    int buyPicks = 0;
    int rebought = 0;
    std::array<int, 5> verdicts{};
    std::array<int, DEMAND_SLOT_COUNT> wanted{};
    int raised = 0;
    int permuted = 0;
    for (int trialIndex = 0; trialIndex < TRIALS; ++trialIndex)
    {
        Trial trial;
        MakeTrial(trial);
        DemandInput const& input = trial.input;
        DemandAnswer const answer = Demand(input);

        for (std::size_t s = 0; s < DEMAND_SLOT_COUNT; ++s)
            if (answer.lines[s].wantedStock > 0)
                ++wanted[s];
        for (DemandKeep const& keep : answer.keeps)
        {
            ++verdicts[static_cast<std::size_t>(keep.verdict)];
            DemandLine const& line = answer.lines[static_cast<std::size_t>(keep.slot)];
            if (keep.verdict == DemandVerdict::Surplus && line.held < line.wantedStock)
                ++violations[0];
            if (keep.verdict == DemandVerdict::Use || keep.verdict == DemandVerdict::Keep)
            {
                bool usable = false;
                std::uint32_t cap = 1;
                for (std::size_t i = 0; i < input.list.size(); ++i)
                    if (input.list[i].item.entry == keep.entry)
                    {
                        usable = usable || UsableFor(input, i, keep.slot);
                        Record const& record = input.records[i];
                        cap = std::max(
                            cap, record.price != PriceSource::None
                                     ? record.replaceCopper
                                     : std::max(trial.buy[i], record.sellCopper * WorldTravel::BUY_PER_SELL_PRICE));
                    }
                if (!usable)
                    ++violations[1];
                if (keep.worthCopperEach > cap)
                    ++violations[4];
                if (keep.worthCopperEach == 0)
                    ++violations[5];
            }
        }

        // D5..D7 (WI9b): a buy pick is a usable offered entry, its units wanted minus held, none when stocked or
        // for the control cohort
        for (DemandLine const& line : answer.lines)
        {
            buyLines += line.buyUnits > 0;
            if (line.buyUnits > 0 && line.held + line.buyUnits > line.wantedStock)
                ++violations[7];
            if (line.buyUnits > 0 && (line.held >= line.wantedStock || input.control))
                ++violations[8];
        }
        for (DemandBuy const& buy : answer.buys)
        {
            ++buyPicks;
            bool usable = false;
            for (std::size_t i = 0; i < input.list.size(); ++i)
                usable = usable ||
                         (input.list[i].item.entry == buy.entry && input.offered[i] && UsableFor(input, i, buy.slot));
            if (!usable)
                ++violations[6];
        }
        // D8: one pick bought (its units held), then asked again: the bought entry is kept
        if (!answer.buys.empty())
        {
            DemandBuy const& buy = answer.buys[Next(static_cast<std::uint32_t>(answer.buys.size()))];
            Holding after = trial.holding;
            for (UsableEntry& entry : after.list)
                if (entry.item.entry == buy.entry)
                    entry.count += answer.lines[static_cast<std::size_t>(buy.slot)].buyUnits;
            DemandInput boughtInput = input;
            boughtInput.list = after.list;
            DemandVerdict const verdict = KeepOf(Demand(boughtInput), buy.entry).verdict;
            ++rebought;
            if (verdict == DemandVerdict::Surplus || verdict == DemandVerdict::Unusable ||
                verdict == DemandVerdict::None)
                ++violations[9];
        }

        // D3: one slot's rate raised, then every slot's and every upkeep rate
        DemandInput one = input;
        std::size_t const slot = Next(static_cast<std::uint32_t>(DEMAND_SLOT_COUNT));
        one.slotUsePerHour[slot] = answer.lines[slot].usePerHour * 1.5f + 0.1f;
        DemandInput every = input;
        for (std::size_t s = 0; s < DEMAND_SLOT_COUNT; ++s)
            every.slotUsePerHour[s] = answer.lines[s].usePerHour * 1.5f + 0.1f;
        for (std::size_t k = 0; k < Planner::UPKEEP_STOCK_COUNT; ++k)
        {
            float const rate =
                input.upkeepUsePerHour[k] > 0.0f
                    ? input.upkeepUsePerHour[k]
                    : UpkeepNeeds::DefaultUsePerHour(input.cls, input.level, static_cast<Planner::UpkeepStock>(k));
            every.upkeepUsePerHour[k] = rate * 1.5f + 0.1f;
        }
        for (DemandInput const* raisedInput : {&one, &every})
        {
            DemandAnswer const higher = Demand(*raisedInput);
            ++raised;
            for (std::size_t s = 0; s < DEMAND_SLOT_COUNT; ++s)
                if (higher.lines[s].wantedStock < answer.lines[s].wantedStock)
                {
                    ++violations[2];
                    break;
                }
        }

        // D4: the same input again, and the list permuted
        bool same = SameAnswer(answer, Demand(input));
        Trial shuffled;
        shuffled.holding.skills = trial.holding.skills;
        std::vector<std::size_t> order(input.list.size());
        for (std::size_t i = 0; i < order.size(); ++i)
            order[i] = i;
        for (std::size_t i = order.size(); i > 1; --i)
            std::swap(order[i - 1], order[Next(static_cast<std::uint32_t>(i))]);
        for (std::size_t const i : order)
        {
            shuffled.holding.list.push_back(trial.holding.list[i]);
            shuffled.holding.records.push_back(trial.holding.records[i]);
            shuffled.holding.canUse.push_back(trial.holding.canUse[i]);
            shuffled.holding.stats.push_back(trial.holding.stats[i]);
            shuffled.holding.kinds.push_back(trial.holding.kinds[i]);
            shuffled.holding.offered.push_back(trial.holding.offered[i]);
            shuffled.buy.push_back(trial.buy[i]);
        }
        DemandInput permutedInput = input;
        permutedInput.skills = shuffled.holding.skills;
        permutedInput.list = shuffled.holding.list;
        permutedInput.records = shuffled.holding.records;
        permutedInput.canUse = shuffled.holding.canUse;
        permutedInput.coatStats = shuffled.holding.stats;
        permutedInput.poisonKinds = shuffled.holding.kinds;
        permutedInput.offered = shuffled.holding.offered;
        permutedInput.buyCopper = shuffled.buy;
        same = same && SameAnswer(answer, Demand(permutedInput));
        ++permuted;
        if (!same)
            ++violations[3];
    }

    char const* words[] = {"D1 sold_below_stock", "D2 kept_unusable", "D3 stock_falls",     "D4 not_same",
                           "W1 worth_above_cap",  "W2 kept_worth_0",  "D5 bought_unusable", "D6 buy_above_stock",
                           "D7 buy_when_stocked", "D8 buy_then_sell"};
    for (std::size_t i = 0; i < violations.size(); ++i)
        Check(violations[i] == 0, std::string("search: ") + words[i] + " = " + std::to_string(violations[i]));

    std::cout << "search: verdicts";
    for (std::size_t v = 0; v < verdicts.size(); ++v)
        std::cout << " " << DEMAND_VERDICT_WORDS[v] << "=" << verdicts[v];
    std::array<int, 2> kinds{};  // summon, resurrect records of the pool, for the print
    for (Record const& record : pool)
    {
        Kind const kind = Classify(record).kind;
        kinds[0] += kind == Kind::Summon;
        kinds[1] += kind == Kind::Resurrect;
    }
    std::cout << "; trials with a wanted stock per slot:";
    bool everySlot = true;
    std::string unreachable;
    for (std::size_t s = 0; s < DEMAND_SLOT_COUNT; ++s)
    {
        std::cout << " " << DEMAND_SLOT_WORDS[s] << "=" << wanted[s];
        everySlot = everySlot && (wanted[s] > 0 || slotPools[s].empty());
        if (slotPools[s].empty())
            unreachable += " " + std::string(DEMAND_SLOT_WORDS[s]);
    }
    std::cout << "; D3 comparisons " << raised << ", D4 comparisons " << permuted << "; buy lines " << buyLines
              << ", buy picks " << buyPicks << ", D8 rebuys " << rebought << "\n";
    std::cout << "search: slots no dump record fills:" << (unreachable.empty() ? " none" : unreachable) << " (pool "
              << kinds[0] << " summon and " << kinds[1]
              << " resurrect records; none answers a need: a summoned creature has sub none, WI12)\n";
    constexpr int FLOOR = 1000;
    Check(verdicts[0] > FLOOR && verdicts[1] > FLOOR && verdicts[2] > FLOOR && verdicts[3] > FLOOR && everySlot &&
              raised >= TRIALS && permuted >= TRIALS && buyLines > FLOOR && rebought > FLOOR,
          "search: not empty (use, keep, surplus and unusable above 1000, every slot with a wanted stock, D3 and D4 "
          "compared, buy lines and D8 rebuys above 1000)");
}
// Economy EC59a (EC.26): what a bot wants from a market, ItemMarketRules.h, over the crafted goods of the committed
// recipe and item dumps (CraftedUses.h). Hand cases, then a search that counts the plan's invariants with a checker
// written from the facts; each invariant's control is a want list broken on purpose, which the checker must catch
std::vector<CraftedUses::Row> craftedRows;
std::vector<CraftedUses::Good> craftedGoods;
std::map<std::uint32_t, AuctionRules::ItemInput> itemInputs;
std::map<std::uint32_t, std::uint32_t> references;

std::string ReadAll(std::string const& path)
{
    std::ifstream in(path, std::ios::binary);
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

bool LoadCrafted(std::string const& root)
{
    Recipes::RecipeIndex index;
    std::string error;
    std::string core;
    std::vector<AuctionRules::ItemInput> inputs;
    if (!Recipes::RecipeIndex::Parse(ReadAll(root + "/tests/fixtures/recipe-index-dump.txt"), index, error) ||
        !AuctionRules::ParseInputs(ReadAll(root + "/tests/fixtures/auction-reference-inputs.txt"), inputs, core, error))
        return false;
    AuctionRules::Table const table = AuctionRules::Build(inputs, index);
    craftedRows = CraftedUses::Rows(index, &table);
    craftedGoods = CraftedUses::Goods(craftedRows);
    for (AuctionRules::ItemInput const& item : table.inputs)
        itemInputs.emplace(item.id, item);
    for (AuctionRules::ItemReference const& row : table.rows)
        references.emplace(row.id, static_cast<std::uint32_t>(row.copper));

    // The table's own rule, against the facts: a good is a use item a player can trade, with a value, once
    int bad = 0;
    std::map<std::uint16_t, int> bySkill;
    std::set<std::uint32_t> seen;
    for (CraftedUses::Good const& good : craftedGoods)
    {
        AuctionRules::ItemInput const& item = itemInputs[good.item];
        bad += item.classId != 0 || item.bonding == 1 || item.bonding == 4 || item.duration != 0 || !good.copper ||
               good.requiredLevel != item.requiredLevel || !seen.insert(good.item).second;
    }
    for (CraftedUses::Row const& row : craftedRows)
        bySkill[row.skill] += row.copper > 0;
    int bound = 0;  // the control: what Goods leaves out is there to leave out
    for (CraftedUses::Row const& row : craftedRows)
        bound += row.copper == 0;
    std::cout << "crafted goods: " << craftedGoods.size() << " of " << craftedRows.size() << " recipes, by skill:";
    for (auto const& [skill, n] : bySkill)
        std::cout << " " << skill << "=" << n;
    std::cout << "; recipes whose product no player can trade " << bound << "\n";
    Check(bad == 0 && craftedGoods.size() > 200 && bound > 0,
          "crafted: every good is a use item a player can trade, with its value, once");
    std::vector<CraftedUses::Row> const early = CraftedUses::Rows(index, nullptr);
    Check(!early.empty() && std::all_of(early.begin(), early.end(),
                                        [](CraftedUses::Row const& row) { return row.supply && row.copper == 0; }),
          "crafted: before the reference table is built only cooking and first aid count");
    return true;
}

// A holding with its market facts; a candidate is flagged offered
struct Market
{
    Holding holding;
    std::vector<MarketFact> facts;

    void Hold(std::uint32_t entry, std::uint32_t count)
    {
        holding.Add(entry, count);
        facts.push_back({});
    }
    void Want(std::uint32_t entry, MarketFact const& fact, std::uint32_t count = 0)
    {
        holding.Offer(entry, count);
        facts.push_back(fact);
    }
};

std::vector<MarketWant> WantsOf(DemandInput const& input, Market const& market, float share = 1.0f)
{
    return MarketWants(input, market.facts, share);
}

MarketWant WantOf(std::vector<MarketWant> const& wants, DemandSlot slot)
{
    for (MarketWant const& want : wants)
        if (want.slot == slot)
            return want;
    return {};
}

void ShowWants(std::string const& title, std::vector<MarketWant> const& wants)
{
    std::cout << "market " << title << ": " << wants.size() << " wants\n";
    for (MarketWant const& want : wants)
        std::cout << "  " << DemandSlotWord(want.slot) << " " << want.entry << " (" << NameOf(want.entry) << ") x"
                  << want.units << " worth " << want.worthCopperEach << " limit " << want.limitCopperEach
                  << (want.ask ? " asks, reference " : " in the house at ") << want.priceCopperEach << "\n";
}

constexpr std::uint32_t ELIXIR_MIGHTY_STRENGTH = 40073;
constexpr std::uint32_t LIONS_STRENGTH = 2454;  // battle, level 1
constexpr std::uint32_t WEIGHTSTONE = 28421;    // Adamantite: blunt weapons
constexpr std::uint32_t SUB_MACE = 4;

constexpr std::uint32_t WATER_BREATHING = 5996;
constexpr std::uint32_t GREATER_WATER_BREATHING = 18294;

// Water movement WM18 (WM.12): one water-breathing item in the bags, none for a bot that breathes by itself
void BreathCases()
{
    Market shop;
    shop.Want(WATER_BREATHING, {100, 400, 0});
    for (float const thrift : {-1.0f, 0.0f, 1.0f})
    {
        DemandInput input = Bot(1, 40, Role::Melee, shop.holding, thrift);
        input.slotUsePerHour[static_cast<std::size_t>(DemandSlot::Breath)] = 5.0f;  // a measured rate asks no second
        DemandAnswer const answer = Demand(input);
        std::vector<MarketWant> const wants = WantsOf(input, shop);
        ShowWants("warrior 40, a water-breathing elixir in the house", wants);
        MarketWant const want = WantOf(wants, DemandSlot::Breath);
        Check(LineOf(answer, DemandSlot::Breath).wantedStock == 1 && wants.size() == 1 &&
                  want.entry == WATER_BREATHING && want.units == 1 && !want.ask && want.priceCopperEach == 100,
              "breath: one wanted and bought, whatever the thrift and the rate");

        // A spell, a form or the race (ItemDemand.cpp reads the spells): none wanted
        input.breathes = true;
        Check(LineOf(Demand(input), DemandSlot::Breath).wantedStock == 0 && WantsOf(input, shop).empty(),
              "breath: a bot that breathes by itself wants none");
    }

    Market owned;
    owned.Hold(WATER_BREATHING, 1);
    owned.Want(GREATER_WATER_BREATHING, {100, 400, 0});
    DemandInput const holder = Bot(1, 40, Role::Melee, owned.holding);
    Check(WantsOf(holder, owned).empty() && KeepOf(Demand(holder), WATER_BREATHING).keepUnits == 1,
          "breath: a held one is kept and no second wanted");
    Holding two;
    two.Add(WATER_BREATHING, 1);
    two.Add(GREATER_WATER_BREATHING, 1);
    DemandAnswer const both = Demand(Bot(1, 40, Role::Melee, two));
    Check(KeepOf(both, WATER_BREATHING).keepUnits + KeepOf(both, GREATER_WATER_BREATHING).keepUnits == 1 &&
              (KeepOf(both, WATER_BREATHING).verdict == DemandVerdict::Surplus ||
               KeepOf(both, GREATER_WATER_BREATHING).verdict == DemandVerdict::Surplus),
          "breath: a second one held is surplus");

    // Every other slot answers the same with and without the breath item
    Market plain;
    plain.Hold(RUNIC_HEALING, 3);
    plain.Want(ELIXIR_MIGHTY_STRENGTH, {2500, 900, 0});
    Market with = plain;
    with.Want(WATER_BREATHING, {100, 400, 0});
    DemandInput const before = Bot(1, 80, Role::Melee, plain.holding);
    DemandInput const after = Bot(1, 80, Role::Melee, with.holding);
    DemandAnswer const a = Demand(before);
    DemandAnswer const b = Demand(after);
    bool same = true;
    for (std::size_t s = 0; s < DEMAND_SLOT_COUNT; ++s)
        if (static_cast<DemandSlot>(s) != DemandSlot::Breath)
            same = same && a.lines[s].held == b.lines[s].held && a.lines[s].wantedStock == b.lines[s].wantedStock &&
                   a.lines[s].bestEntry == b.lines[s].bestEntry &&
                   a.lines[s].worthCopperEach == b.lines[s].worthCopperEach;
    DemandKeep const keptA = KeepOf(a, RUNIC_HEALING);
    DemandKeep const keptB = KeepOf(b, RUNIC_HEALING);
    std::vector<MarketWant> const wantsA = WantsOf(before, plain);
    std::vector<MarketWant> wantsB = WantsOf(after, with);
    std::erase_if(wantsB, [](MarketWant const& want) { return want.slot == DemandSlot::Breath; });
    same =
        same && keptA.keepUnits == keptB.keepUnits && keptA.verdict == keptB.verdict && wantsA.size() == wantsB.size();
    for (std::size_t i = 0; same && i < wantsA.size(); ++i)
        same = wantsA[i].slot == wantsB[i].slot && wantsA[i].entry == wantsB[i].entry &&
               wantsA[i].units == wantsB[i].units && wantsA[i].limitCopperEach == wantsB[i].limitCopperEach;
    Check(same && !wantsA.empty(), "breath: the rest of the answer is unchanged for every other slot");
}

void MarketCases()
{
    // None held, none in the house: today no line (its worth reads held ones only); the want is an ask at its worth
    Market shop;
    shop.Want(ELIXIR_MIGHTY_STRENGTH, {0, 900, 0});
    DemandInput const melee = Bot(1, 80, Role::Melee, shop.holding);
    std::vector<MarketWant> wants = WantsOf(melee, shop);
    ShowWants("warrior 80, an elixir only a player makes", wants);
    std::vector<MarketWant> crafter = wants;
    DropOwnMakes(crafter, std::vector<DemandMake>{{DemandSlot::BattleElixir, LIONS_STRENGTH, 1}});
    Check(crafter.size() == wants.size(), "a crafter still wants from the market what it cannot make");
    DropOwnMakes(crafter, std::vector<DemandMake>{{DemandSlot::BattleElixir, ELIXIR_MIGHTY_STRENGTH, 1}});
    Check(wants.size() == 1 && crafter.empty(), "a crafter makes its own first: no want of what demand has it make");
    MarketWant want = WantOf(wants, DemandSlot::BattleElixir);
    Check(
        wants.size() == 1 && want.entry == ELIXIR_MIGHTY_STRENGTH && want.ask && want.limitCopperEach == 6000 &&
            want.units == 2 && WorthEachOf(Demand(melee), ELIXIR_MIGHTY_STRENGTH) == 0,
        "market: an elixir none is held of is asked for at what it saves (0.2 x 30 min x 1000 c); demand alone says 0");
    Check(WantsOf(Bot(5, 80, Role::Healer, shop.holding), shop).empty(), "market: a healer wants no strength elixir");

    // Dearer than its use: neither bought nor asked for
    Market dear;
    dear.Want(FLASK_RAGE, {7000, 6500, 0});
    Check(WantsOf(Bot(1, 80, Role::Melee, dear.holding), dear).empty(),
          "market: a flask dearer than its use is no want");

    // In the house the most worth above the price wins, and a cheap weak elixir does not beat a good one
    Market house;
    house.Want(ELIXIR_MIGHTY_STRENGTH, {2500, 900, 0});
    house.Want(LIONS_STRENGTH, {20, 40, 0});
    wants = WantsOf(Bot(1, 80, Role::Melee, house.holding), house);
    ShowWants("warrior 80, a good and a cheap weak elixir in the house", wants);
    want = WantOf(wants, DemandSlot::BattleElixir);
    Check(wants.size() == 1 && want.entry == ELIXIR_MIGHTY_STRENGTH && !want.ask && want.priceCopperEach == 2500,
          "market: the strong elixir at 2500 c beats the level 1 one at 20 c");
    Check(DemandDetail::MarketWorth(6000.0f, 4.0f, 50.0f) == 480,
          "market: a weaker item is worth its share of the strongest's strength");
    house.facts[0].houseCopper = 0;
    want = WantOf(WantsOf(Bot(1, 80, Role::Melee, house.holding), house), DemandSlot::BattleElixir);
    Check(want.entry == LIONS_STRENGTH && !want.ask, "market: what stands in the house goes before an ask");

    // A stocking vendor caps the limit; a bot short of gold weighs copper more
    Market potion;
    potion.Want(SUPERIOR_HEALING, {0, 150, 200});
    want = WantOf(WantsOf(Bot(1, 40, Role::Melee, potion.holding), potion), DemandSlot::Heal);
    Check(want.limitCopperEach == 200 && want.worthCopperEach > 200,
          "market: a stocking vendor's price caps the limit");
    want = WantOf(WantsOf(melee, shop, 4.0f), DemandSlot::BattleElixir);
    Check(want.limitCopperEach == 1500 && want.worthCopperEach == 6000,
          "market: at four times the need of gold the limit is a quarter of the worth");

    // The stock
    Market stocked;
    stocked.Want(ELIXIR_MIGHTY_STRENGTH, {500, 900, 0}, 2);
    Check(WantsOf(Bot(1, 80, Role::Melee, stocked.holding), stocked).empty(), "market: a bot at its stock wants none");

    // A flask and the elixirs
    Market ways;
    ways.Want(FLASK_RAGE, {0, 2000, 0});
    ways.Want(ELIXIR_MIGHTY_STRENGTH, {0, 900, 0});
    wants = WantsOf(Bot(1, 80, Role::Melee, ways.holding), ways);
    Check(wants.size() == 1 && wants[0].slot == DemandSlot::BattleElixir, "market: the elixir brings more: no flask");
    ways.facts[1].referenceCopper = 3000;
    wants = WantsOf(Bot(1, 80, Role::Melee, ways.holding), ways);
    Check(wants.size() == 1 && wants[0].slot == DemandSlot::Flask, "market: the flask brings more: no elixir");
    ways.Hold(ELIXIR_MIGHTY_STRENGTH, 1);
    wants = WantsOf(Bot(1, 80, Role::Melee, ways.holding), ways);
    Check(wants.size() == 1 && wants[0].slot == DemandSlot::BattleElixir && wants[0].units == 1,
          "market: a bot with an elixir in its bags fills those up, whatever a flask brings");

    // Stones: the same stone for both hands is one stock; a mace beside a sword takes its own
    Market stones;
    stones.Want(SHARPENING_STONE, {0, 400, 0});
    stones.Want(WEIGHTSTONE, {0, 400, 0});
    DemandInput swords = Bot(1, 80, Role::Melee, stones.holding);
    swords.mainHand = Weapon(SUB_SWORD, 13);
    swords.offHand = Weapon(SUB_SWORD, 13);
    wants = WantsOf(swords, stones);
    ShowWants("warrior 80, two swords", wants);
    Check(wants.size() == 1 && wants[0].slot == DemandSlot::CoatMain && wants[0].entry == SHARPENING_STONE,
          "market: two swords want one kind of stone, one stock");
    swords.offHand = Weapon(SUB_MACE, 13);
    wants = WantsOf(swords, stones);
    ShowWants("warrior 80, a sword and a mace", wants);
    Check(wants.size() == 2 && wants[1].slot == DemandSlot::CoatOff && wants[1].entry == WEIGHTSTONE,
          "market: a mace in the off hand wants its own stone");
    DemandInput rogue = Bot(4, 80, Role::Melee, stones.holding);
    rogue.mainHand = Weapon(SUB_DAGGER, 13);
    Check(WantsOf(rogue, stones).empty(), "market: a rogue's coatings are its poisons, upkeep's");

    // Food stays out
    Market food;
    food.Want(MAMMOTH_MEAL, {10, 20, 0});
    food.Want(FLATBREAD, {10, 20, 0});
    Check(WantsOf(Bot(1, 80, Role::Melee, food.holding), food).empty(), "market: food and buff food stay out (EC.14)");

    // What a crafter makes itself: worth more than its value, the better way only; through to the skill path's claims
    Holding alchemist;
    alchemist.Make(ELIXIR_MIGHTY_STRENGTH);
    alchemist.Make(LIONS_STRENGTH);
    alchemist.Make(FLASK_RAGE);
    std::vector<std::uint32_t> prices = {900, 40, 2000};
    DemandInput maker = Bot(1, 80, Role::Melee, alchemist);
    maker.makeCopper = prices;
    DemandAnswer const makes = Demand(maker);
    Show("warrior 80, makes two elixirs and a flask", makes);
    Check(makes.makes.size() == 2 && makes.makes[0].entry == ELIXIR_MIGHTY_STRENGTH &&
              makes.makes[0].worthCopperEach == 6000 && makes.makes[1].entry == LIONS_STRENGTH && makes.buys.empty() &&
              LineOf(makes, DemandSlot::BattleElixir).wantedStock == 2 &&
              LineOf(makes, DemandSlot::Flask).wantedStock == 0,
          "make: an alchemist makes its own elixirs up to the stock, the strongest first, and no flask beside them");
    prices = {6500, 6500, 9000};
    Check(Demand(maker).makes.empty(),
          "make: what is worth less to it than its value is made for sale, not for itself");
    prices = {900, 40, 2000};
    std::vector<SkillPath::ConsumableWant> const claims = SkillPathBridge::ConsumablesOf(makes);
    Check(claims.size() == 2 && claims[0].group && claims[0].group == claims[1].group && claims[0].wantedStock == 2,
          "make: the claims get both elixirs as one stock");
}

struct MarketTrial
{
    Trial trial;
    std::vector<MarketFact> facts;
    float share{1.0f};
};

void MakeMarketTrial(MarketTrial& out)
{
    MakeTrial(out.trial);
    Trial& trial = out.trial;
    DemandInput& input = trial.input;
    std::fill(trial.holding.offered.begin(), trial.holding.offered.end(), std::uint8_t{0});
    out.facts.assign(trial.holding.list.size(), {});
    // At most of the level's crafted goods, as the visit's list does, and any record of the pool now and then
    std::uint32_t const keep = 5 + Next(96);
    std::vector<Record const*> records;
    for (CraftedUses::Good const& good : craftedGoods)
        if (good.requiredLevel <= input.level && Next(100) < keep)
            for (Record const& record : pool)
                if (record.itemEntry == good.item)
                    records.push_back(&record);
    for (std::uint32_t i = Next(20); i > 0; --i)
        records.push_back(&pool[Next(static_cast<std::uint32_t>(pool.size()))]);
    std::map<std::uint32_t, MarketFact> factOf;
    for (Record const* record : records)
    {
        if (!factOf.count(record->itemEntry))
        {
            MarketFact fact;
            auto const value = references.find(record->itemEntry);
            fact.referenceCopper = value == references.end() ? Next(3000) : value->second;
            if (Next(3) == 0)
                fact.houseCopper = 1 + Next(2 * fact.referenceCopper + 1);
            if (Next(6) == 0)
                fact.vendorCopper = 1 + Next(2 * fact.referenceCopper + 1);
            factOf.emplace(record->itemEntry, fact);
        }
        std::uint32_t const id = static_cast<std::uint32_t>(record - pool.data());
        bool known = false;
        for (std::size_t i = 0; i < trial.holding.list.size(); ++i)
            known = known || trial.holding.list[i].record == id;
        if (known)
            continue;
        trial.holding.Add(*record, 0, Next(100) < 95);
        trial.holding.list.back().record = id;
        BuffWeights& stats = trial.holding.stats.back();
        if (record->exclude == Exclude::Coating && !record->needs.classMask)
            stats[static_cast<std::size_t>(record->itemEntry % 2 ? BuffStat::AttackPower : BuffStat::SpellPower)] =
                4.0f + record->itemEntry % 30;
        trial.buy.push_back(record->sellCopper * 4);
        out.facts.push_back({});
    }
    for (std::size_t i = 0; i < trial.holding.list.size(); ++i)
        if (auto const fact = factOf.find(trial.holding.list[i].item.entry); fact != factOf.end())
        {
            trial.holding.offered[i] = 1;
            out.facts[i] = fact->second;
        }
    input.list = trial.holding.list;
    input.records = trial.holding.records;
    input.canUse = trial.holding.canUse;
    input.offered = trial.holding.offered;
    input.made = trial.holding.made;
    input.coatStats = trial.holding.stats;
    input.poisonKinds = trial.holding.kinds;
    input.buyCopper = trial.buy;
    out.share = Next(2) == 0 ? 1.0f : 1.0f + static_cast<float>(Next(4000)) / 1000.0f;
}

constexpr std::size_t MARKET_RULES = 8;
constexpr std::array<char const*, MARKET_RULES> MARKET_RULE_WORDS = {
    "M1 an item the bot cannot use, or no candidate",
    "M2 a slot at its stock, or units beyond it",
    "M3 a limit above what the item saves or a stocking vendor's price",
    "M4 an ask under the item's reference value, or a price above the limit",
    "M5 a flask and an elixir together",
    "M6 two wants of one slot or one item",
    "M7 food, drink, buff food or a poison",
    "M8 bought, then sold"};

// Which rules a want list breaks, from the facts (not from the header's own picks)
std::array<bool, MARKET_RULES> Broken(MarketTrial const& market, std::vector<MarketWant> const& wants)
{
    std::array<bool, MARKET_RULES> broken{};
    DemandInput const& input = market.trial.input;
    DemandInput holdings = input;
    holdings.offered = {};
    DemandAnswer const demand = Demand(holdings);
    std::set<DemandSlot> slots;
    std::set<std::uint32_t> entries;
    for (MarketWant const& want : wants)
    {
        bool usable = false;
        double saves = 0.0;
        MarketFact fact;
        for (std::size_t i = 0; i < input.list.size(); ++i)
        {
            if (input.list[i].item.entry != want.entry || !input.offered[i])
                continue;
            fact = market.facts[i];
            if (!UsableFor(input, i, want.slot))
                continue;
            usable = true;
            Record const& record = input.records[i];
            // The spend rule by hand: a buff or a coating saves a fifth of at most 30 minutes with a group ahead
            double each = 0.0;
            if (IsBuffDemandSlot(want.slot) || IsCoatDemandSlot(want.slot))
                each = 0.2 * 30.0 * input.earnCopperPerMinute;
            else if (input.list[i].kind == Kind::Breath)
                each = input.deathCopper;  // what a drowned bot costs (WM18)
            else
            {
                double const area = input.list[i].kind == Kind::DamageArea ? AREA_MIN_HITS : 1;
                double const share = DEATH_SHARE[static_cast<std::size_t>(input.list[i].kind)] * area;
                each = std::min(DEMAND_DANGER * share, 1.0) * (1.0 + DARING_SPAN) * input.deathCopper;
            }
            saves = std::max(saves, each + 1.0);
            broken[6] = broken[6] || (record.exclude == Exclude::Coating && record.needs.classMask);
        }
        broken[0] = broken[0] || !usable;
        DemandLine const& line = demand.lines[static_cast<std::size_t>(want.slot)];
        std::uint32_t const stock =
            DemandDetail::SlotStock(input, want.slot, DEMAND_USE_PER_HOUR[static_cast<std::size_t>(want.slot)],
                                    UpkeepNeeds::StockCap(StockKindOf(want.slot)));
        broken[1] = broken[1] || !want.units || line.held + want.units > stock;
        broken[2] = broken[2] || want.limitCopperEach * static_cast<double>(market.share) > saves * 1.0001 ||
                    (fact.vendorCopper && want.limitCopperEach > fact.vendorCopper);
        broken[3] = broken[3] || want.priceCopperEach > want.limitCopperEach ||
                    want.priceCopperEach != (want.ask ? fact.referenceCopper : fact.houseCopper);
        broken[5] = broken[5] || !slots.insert(want.slot).second || !entries.insert(want.entry).second;
        broken[6] = broken[6] || want.slot == DemandSlot::Food || want.slot == DemandSlot::Drink ||
                    want.slot == DemandSlot::WellFed;
    }
    broken[4] = slots.count(DemandSlot::Flask) &&
                (slots.count(DemandSlot::BattleElixir) || slots.count(DemandSlot::GuardianElixir));

    // Every want bought, one after another in any order of the list: demand keeps each
    Holding after = market.trial.holding;
    for (MarketWant const& want : wants)
        for (std::size_t i = 0; i < after.list.size(); ++i)
            if (after.list[i].item.entry == want.entry)
                after.list[i].count += want.units;
    DemandInput bought = holdings;
    bought.list = after.list;
    DemandAnswer const kept = Demand(bought);
    for (MarketWant const& want : wants)
        broken[7] = broken[7] || VerdictOf(kept, want.entry) > DemandVerdict::Keep;
    return broken;
}

bool SameWants(std::vector<MarketWant> const& a, std::vector<MarketWant> const& b)
{
    return std::equal(a.begin(), a.end(), b.begin(), b.end(),
                      [](MarketWant const& x, MarketWant const& y)
                      {
                          return x.slot == y.slot && x.entry == y.entry && x.units == y.units && x.ask == y.ask &&
                                 x.worthCopperEach == y.worthCopperEach && x.limitCopperEach == y.limitCopperEach &&
                                 x.priceCopperEach == y.priceCopperEach;
                      });
}

void MarketSearch()
{
    constexpr int TRIALS = 6000;
    std::array<int, MARKET_RULES> violations{};
    std::array<int, MARKET_RULES> caught{};
    int order = 0;
    int ceilings = 0;
    int held = 0;
    int keptApart = 0;
    int asks = 0;
    int buys = 0;
    int silent = 0;
    std::array<int, DEMAND_SLOT_COUNT> bySlot{};
    for (int t = 0; t < TRIALS; ++t)
    {
        MarketTrial market;
        MakeMarketTrial(market);
        DemandInput const& input = market.trial.input;
        std::vector<MarketWant> const wants = MarketWants(input, market.facts, market.share);
        if (input.control)
        {
            silent += !wants.empty();
            continue;
        }
        std::array<bool, MARKET_RULES> const broken = Broken(market, wants);
        for (std::size_t r = 0; r < MARKET_RULES; ++r)
        {
            if (broken[r] && violations[r] < 3)
                ShowWants("broken: " + std::string(MARKET_RULE_WORDS[r]) + ", trial " + std::to_string(t), wants);
            violations[r] += broken[r];
        }
        for (MarketWant const& want : wants)
        {
            ++bySlot[static_cast<std::size_t>(want.slot)];
            asks += want.ask;
            buys += !want.ask;
            // The line the visit makes of it pays at most the same limit
            MarketFact fact;
            for (std::size_t i = 0; i < input.list.size(); ++i)
                if (input.list[i].item.entry == want.entry && input.offered[i])
                    fact = market.facts[i];
            ceilings += AuctionRules::CeilingOf(AuctionRules::UseLine(want.entry, want.units, want.worthCopperEach,
                                                                      fact.vendorCopper, 0, {1.0f, market.share})) !=
                        want.limitCopperEach;
        }

        // The held units: demand with the crafted goods flagged as the bot's own makes keeps the same units of each
        // entry, at the same verdict and worth
        std::vector<std::uint32_t> prices;
        for (MarketFact const& fact : market.facts)
            prices.push_back(std::max<std::uint32_t>(fact.referenceCopper, 1));
        DemandInput holdings = input;
        holdings.offered = {};
        DemandInput making = holdings;
        making.made = input.offered;
        making.makeCopper = prices;
        DemandAnswer const before = Demand(holdings);
        DemandAnswer const after = Demand(making);
        bool same = before.keeps.size() == after.keeps.size();
        for (std::size_t i = 0; same && i < before.keeps.size(); ++i)
        {
            DemandKeep const& x = before.keeps[i];
            DemandKeep const& y = after.keeps[i];
            same = x.entry == y.entry && x.keepUnits == y.keepUnits && x.verdict == y.verdict &&
                   x.worthCopperEach == y.worthCopperEach;
        }
        held += before.keeps.size() > 0;
        keptApart += !same;

        // The order of the list
        Market shuffled;
        std::vector<BuffWeights> stats;
        std::vector<std::size_t> at(input.list.size());
        for (std::size_t i = 0; i < at.size(); ++i)
            at[i] = i;
        for (std::size_t i = at.size(); i > 1; --i)
            std::swap(at[i - 1], at[Next(static_cast<std::uint32_t>(i))]);
        for (std::size_t const i : at)
        {
            shuffled.holding.Add(input.records[i], input.list[i].count, input.canUse[i] != 0);
            shuffled.holding.list.back().record = input.list[i].record;
            shuffled.holding.stats.back() = input.coatStats[i];
            shuffled.holding.kinds.back() = input.poisonKinds[i];
            shuffled.holding.offered.back() = input.offered[i];
            shuffled.facts.push_back(market.facts[i]);
        }
        DemandInput permuted = input;
        permuted.list = shuffled.holding.list;
        permuted.records = shuffled.holding.records;
        permuted.canUse = shuffled.holding.canUse;
        permuted.offered = shuffled.holding.offered;
        permuted.made = shuffled.holding.made;
        permuted.coatStats = shuffled.holding.stats;
        permuted.poisonKinds = shuffled.holding.kinds;
        permuted.buyCopper = {};
        order += !SameWants(wants, MarketWants(permuted, shuffled.facts, market.share));

        // The controls: the list broken on purpose, one rule at a time
        if (wants.empty())
            continue;
        auto const breaks = [&](std::size_t rule, auto const& change)
        {
            std::vector<MarketWant> bad = wants;
            change(bad);
            caught[rule] += Broken(market, bad)[rule];
        };
        breaks(0, [](std::vector<MarketWant>& bad) { bad[0].entry = 1; });
        breaks(1, [](std::vector<MarketWant>& bad) { bad[0].units += 100; });
        breaks(2, [](std::vector<MarketWant>& bad) { bad[0].limitCopperEach = 4000000000u; });
        breaks(3, [](std::vector<MarketWant>& bad) { bad[0].limitCopperEach = bad[0].priceCopperEach - 1; });
        breaks(4,
               [](std::vector<MarketWant>& bad)
               {
                   bad[0].slot = DemandSlot::Flask;
                   bad.push_back(bad[0]);
                   bad.back().slot = DemandSlot::GuardianElixir;
               });
        breaks(5, [](std::vector<MarketWant>& bad) { bad.push_back(bad[0]); });
        breaks(6, [](std::vector<MarketWant>& bad) { bad[0].slot = DemandSlot::Food; });
        breaks(7, [](std::vector<MarketWant>& bad) { bad[0].entry = 1; });
    }
    for (std::size_t r = 0; r < MARKET_RULES; ++r)
        Check(violations[r] == 0 && caught[r] > TRIALS / 4, std::string("market search: ") + MARKET_RULE_WORDS[r] +
                                                                " = " + std::to_string(violations[r]) +
                                                                " (control caught " + std::to_string(caught[r]) + ")");
    Check(order == 0, "market search: the same wants in any order (" + std::to_string(order) + " apart)");
    Check(ceilings == 0, "market search: a use line made of a want has its limit as the ceiling (" +
                             std::to_string(ceilings) + " apart)");
    Check(keptApart == 0 && held > TRIALS / 2, "market search: held units keep their units, verdict and worth beside " +
                                                   std::string("what the bot makes (") + std::to_string(keptApart) +
                                                   " of " + std::to_string(held) + " apart)");
    Check(silent == 0, "market search: the control cohort wants nothing");
    std::cout << "market search: " << TRIALS << " bots, " << asks << " asks, " << buys << " buys; by slot:";
    for (std::size_t s = 0; s < DEMAND_SLOT_COUNT; ++s)
        std::cout << " " << DEMAND_SLOT_WORDS[s] << "=" << bySlot[s];
    std::cout << "\n";
    Check(asks > 1000 && buys > 1000 && bySlot[static_cast<std::size_t>(DemandSlot::Flask)] > 20 &&
              bySlot[static_cast<std::size_t>(DemandSlot::GuardianElixir)] > 100 &&
              bySlot[static_cast<std::size_t>(DemandSlot::CoatMain)] > 100 &&
              bySlot[static_cast<std::size_t>(DemandSlot::CoatOff)] > 20,
          "market search: not empty (asks, buys, flasks, elixirs, coatings of both hands)");
}

// ---- the print (EC59a): what each class, role and level band wants, asked for in an empty house ----
// The coatings' stats, by hand from the items' tooltips [E]: the dump has none. A stone's weapon damage counts as
// attack power, as in StatsOf. None here for the oils that cast a spell and those that work on one kind of creature:
// nobody wants them in the print
struct CoatingStat
{
    std::uint32_t entry;
    BuffStat stat;
    float amount;
};
constexpr std::array<CoatingStat, 26> COATING_STATS = {{
    {2862, BuffStat::AttackPower, 2.0f},   {2863, BuffStat::AttackPower, 3.0f},  {2871, BuffStat::AttackPower, 4.0f},
    {7964, BuffStat::AttackPower, 6.0f},   {12404, BuffStat::AttackPower, 8.0f}, {18262, BuffStat::Crit, 28.0f},
    {23528, BuffStat::AttackPower, 12.0f}, {3239, BuffStat::AttackPower, 2.0f},  {3240, BuffStat::AttackPower, 3.0f},
    {3241, BuffStat::AttackPower, 4.0f},   {7965, BuffStat::AttackPower, 6.0f},  {12643, BuffStat::AttackPower, 8.0f},
    {28420, BuffStat::AttackPower, 12.0f}, {20744, BuffStat::SpellPower, 8.0f},  {20746, BuffStat::SpellPower, 16.0f},
    {20750, BuffStat::SpellPower, 24.0f},  {20749, BuffStat::SpellPower, 36.0f}, {20749, BuffStat::Crit, 14.0f},
    {22522, BuffStat::SpellPower, 42.0f},  {36900, BuffStat::SpellPower, 58.0f}, {20745, BuffStat::ManaRegen, 4.0f},
    {20747, BuffStat::ManaRegen, 8.0f},    {20748, BuffStat::ManaRegen, 12.0f},  {20748, BuffStat::HealPower, 25.0f},
    {22521, BuffStat::ManaRegen, 14.0f},   {36899, BuffStat::ManaRegen, 19.0f},
}};

BuffWeights PrintStatsOf(std::uint32_t entry)
{
    BuffWeights stats{};
    bool known = false;
    for (CoatingStat const& row : COATING_STATS)
        if (row.entry == entry)
        {
            stats[static_cast<std::size_t>(row.stat)] = row.amount;
            known = true;
        }
    return known ? stats : StatsOf(entry);
}

struct PrintBot
{
    char const* name;
    std::uint8_t cls;
    Role role;
    std::uint32_t mainSub;  // the weapon's sub class
    std::uint32_t mainInv;
    std::uint32_t offSub;  // 0 none
};
constexpr std::array<PrintBot, 20> PRINT_BOTS = {{
    {"warrior tank", 1, Role::Tank, SUB_SWORD, 13, 0},
    {"warrior", 1, Role::Melee, 8, 17, 0},
    {"paladin tank", 2, Role::Tank, SUB_SWORD, 13, 0},
    {"paladin healer", 2, Role::Healer, SUB_MACE, 13, 0},
    {"paladin", 2, Role::Melee, 5, 17, 0},
    {"hunter", 3, Role::Ranged, 6, 17, 0},
    {"rogue", 4, Role::Melee, SUB_DAGGER, 13, SUB_DAGGER},
    {"priest healer", 5, Role::Healer, SUB_STAFF, 17, 0},
    {"priest", 5, Role::Caster, SUB_STAFF, 17, 0},
    {"death knight tank", 6, Role::Tank, 8, 17, 0},
    {"death knight", 6, Role::Melee, 8, 17, 0},
    {"shaman healer", 7, Role::Healer, SUB_MACE, 13, 0},
    {"shaman melee", 7, Role::Melee, SUB_MACE, 13, SUB_MACE},
    {"shaman caster", 7, Role::Caster, SUB_STAFF, 17, 0},
    {"mage", 8, Role::Caster, SUB_STAFF, 17, 0},
    {"warlock", 9, Role::Caster, SUB_STAFF, 17, 0},
    {"druid tank", 11, Role::Tank, SUB_STAFF, 17, 0},
    {"druid healer", 11, Role::Healer, SUB_STAFF, 17, 0},
    {"druid melee", 11, Role::Melee, SUB_STAFF, 17, 0},
    {"druid caster", 11, Role::Caster, SUB_STAFF, 17, 0},
}};
constexpr std::uint16_t FIRST_AID = 129;
constexpr std::uint8_t DEATH_KNIGHT_LEVEL = 55;

// A bot of the print at a level: nothing held, first aid at its level, no other profession, the reserve in its purse;
// every crafted good its level allows a candidate, none in the house, at its reference value
struct PrintCase
{
    Market shop;
    DemandInput input;

    PrintCase(PrintBot const& bot, std::uint8_t level)
    {
        for (CraftedUses::Good const& good : craftedGoods)
            if (good.requiredLevel <= level)
                for (Record const& record : pool)
                    if (record.itemEntry == good.item)
                    {
                        AuctionRules::ItemInput const& item = itemInputs[good.item];
                        shop.holding.Add(record, 0);
                        shop.holding.offered.back() = 1;
                        shop.holding.stats.back() = PrintStatsOf(good.item);
                        shop.facts.push_back(
                            {0, good.copper, item.vendorStocked ? item.buyPrice / std::max(item.buyCount, 1u) : 0});
                    }
        shop.holding.skills = {{FIRST_AID, static_cast<std::uint16_t>(level * 5)}};
        input = Bot(bot.cls, level, bot.role, shop.holding);
        input.earnCopperPerMinute = static_cast<std::uint32_t>(Planner::Goals::BandEarnCopperPerMinute(level));
        input.deathCopper = DeathCopper(input.earnCopperPerMinute, 0);
        input.mainHand = Weapon(bot.mainSub, bot.mainInv);
        input.mainHand.itemLevel = level;
        input.mainHand.requiredLevel = level;
        if (bot.offSub)
        {
            input.offHand = Weapon(bot.offSub, 13);
            input.offHand.itemLevel = level;
            input.offHand.requiredLevel = level;
        }
    }
    PrintCase(PrintCase const&) = delete;  // the input's spans point into the holding
    PrintCase& operator=(PrintCase const&) = delete;
};

bool Exists(PrintBot const& bot, std::uint8_t level) { return bot.cls != 6 || level >= DEATH_KNIGHT_LEVEL; }

std::string SkillWord(std::uint16_t skill)
{
    static std::map<std::uint16_t, std::string> const words = {
        {129, "first aid"}, {164, "blacksmithing"}, {165, "leatherworking"}, {171, "alchemy"},    {185, "cooking"},
        {197, "tailoring"}, {202, "engineering"},   {333, "enchanting"},     {773, "inscription"}};
    auto const found = words.find(skill);
    return found == words.end() ? std::to_string(skill) : found->second;
}

void PrintWants()
{
    std::cout << "# EC59a print: what bots want of what a player can craft\n\n"
              << "Produced by `tests/item-demand-selftest.cpp --wants` (ItemMarketRules.h MarketWants, CraftedUses.h) "
              << "over the committed item, recipe and price dumps.\n\n## Settings\n\n"
              << "- \"Pool\" here is no measured population: one bot per class, role and level band (the band's top "
              << "level), human, with first aid at its level and no other profession, nothing held, its gold at the "
              << "reserve and its band's default earnings a minute.\n"
              << "- Nothing stands in the house: every want is an ask. Prices are copper a unit. Worth: what one saves "
              << "the bot, the most it pays. Reference: the value of the item's materials (AuctionRules::Build).\n"
              << "- Weapons are stand-ins: a sword, axe, mace, staff, polearm or daggers by class and role. The "
              << "coatings' stats are stand-ins too, set by hand from the tooltips [E]; oils that cast a spell and "
              << "those against one kind of creature are left out.\n"
              << "- Food, drink, buff food and poisons are not wanted here (EC.14).\n";
    struct Row
    {
        std::vector<std::string> bots;
        std::uint32_t units{0};
    };
    std::map<std::uint32_t, std::set<std::string>> firstPicks;  // by item, the bands that ask for it
    std::vector<std::string> visits;
    std::uint32_t from = 1;
    for (std::uint32_t const top : WorldTravel::LEVEL_BAND_TOP)
    {
        std::string const band = std::to_string(from) + " to " + std::to_string(top);
        from = top + 1;
        std::map<std::tuple<std::size_t, std::uint32_t, std::uint32_t, std::uint32_t>, Row> rows;
        std::vector<std::size_t> lines;
        std::vector<std::size_t> late;
        std::uint64_t copper = 0;
        for (PrintBot const& bot : PRINT_BOTS)
        {
            if (!Exists(bot, static_cast<std::uint8_t>(top)))
                continue;
            PrintCase const at(bot, static_cast<std::uint8_t>(top));
            std::vector<MarketWant> const wants = MarketWants(at.input, at.shop.facts, 1.0f);
            lines.push_back(wants.size());
            late.push_back(static_cast<std::size_t>(
                std::count_if(wants.begin(), wants.end(), [](MarketWant const& want) { return PaidLate(want.slot); })));
            for (MarketWant const& want : wants)
            {
                Row& row =
                    rows[{static_cast<std::size_t>(want.slot), want.entry, want.limitCopperEach, want.priceCopperEach}];
                row.bots.push_back(bot.name);
                row.units = want.units;
                firstPicks[want.entry].insert(band);
                copper += static_cast<std::uint64_t>(want.units) * want.priceCopperEach;
            }
        }
        std::cout << "\n## Levels " << band << " (read at " << top << ")\n\n"
                  << "| slot | item | units | worth | reference | who |\n|---|---|---|---|---|---|\n";
        for (auto const& [key, row] : rows)
        {
            auto const& [slot, entry, limit, price] = key;
            std::cout << "| " << DEMAND_SLOT_WORDS[slot] << " | " << NameOf(entry) << " | " << row.units << " | "
                      << limit << " | " << price << " | ";
            if (row.bots.size() == lines.size())
                std::cout << "all";
            else
                for (std::size_t i = 0; i < row.bots.size(); ++i)
                    std::cout << (i ? ", " : "") << row.bots[i];
            std::cout << " |\n";
        }
        std::sort(lines.begin(), lines.end());
        std::sort(late.begin(), late.end());
        std::ostringstream visit;
        visit << "| " << band << " | " << lines.size() << " | " << lines.front() << " / " << lines[lines.size() / 2]
              << " / " << lines.back() << " | " << late.front() << " / " << late[late.size() / 2] << " / "
              << late.back() << " | " << copper / lines.size() << " |";
        visits.push_back(visit.str());
    }

    // Why a slot has no ask, or one for a weak item: the crafted item each bot's slot is served best by, whatever it
    // costs (every good of the slot at 1 copper, so the pick is the most worth), against its value
    std::cout << "\n## The best a player can craft for a slot, against its materials\n\n"
              << "Whatever it costs: what the best item of the slot would save the bots at the band's top level, and "
              << "the value of its materials. Where the materials are worth more, nobody asks for it at that value.\n\n"
              << "| levels | slot | worth | best items by role: reference | asked for at that |\n"
              << "|---|---|---|---|---|\n";
    from = 1;
    for (std::uint32_t const top : WorldTravel::LEVEL_BAND_TOP)
    {
        struct Best
        {
            std::uint32_t worth{0};
            std::set<std::uint32_t> items;
        };
        std::map<std::size_t, Best> rows;
        for (PrintBot const& bot : PRINT_BOTS)
        {
            if (!Exists(bot, static_cast<std::uint8_t>(top)))
                continue;
            PrintCase const at(bot, static_cast<std::uint8_t>(top));
            for (std::size_t s = 0; s < DEMAND_SLOT_COUNT; ++s)
            {
                std::vector<MarketFact> facts(at.shop.facts.size());
                for (std::size_t i = 0; i < facts.size(); ++i)
                {
                    DemandSlot slot = DemandSlot::Heal;
                    bool const listed = DemandSlotOf(at.input.list[i], at.input.records[i], at.input.usesMana, slot);
                    facts[i].referenceCopper = listed && static_cast<std::size_t>(slot) == s ? 1 : 0;
                }
                for (MarketWant const& want : MarketWants(at.input, facts, 1.0f))
                {
                    Best& row = rows[static_cast<std::size_t>(want.slot)];
                    row.worth = std::max(row.worth, want.limitCopperEach);
                    row.items.insert(want.entry);
                }
            }
        }
        for (auto const& [slot, row] : rows)
        {
            std::cout << "| " << from << " to " << top << " | " << DEMAND_SLOT_WORDS[slot] << " | " << row.worth
                      << " | ";
            std::size_t asked = 0;
            for (std::uint32_t const item : row.items)
            {
                std::cout << (item == *row.items.begin() ? "" : ", ") << NameOf(item) << ": " << references[item];
                asked += references[item] < row.worth ? 1 : 0;
            }
            std::cout << " | " << (asked == row.items.size() ? "yes" : (asked ? "some" : "no")) << " |\n";
        }
        from = top + 1;
    }

    // A kind has a buyer above its materials: some bot of some level would pay more than its reference value, whatever
    // else it could ask for (the good alone priced, the others still there to be compared with)
    std::set<std::uint32_t> buyers;
    std::uint32_t read = 0;
    for (std::uint32_t level = 5; level <= 80; level += 5)
        for (PrintBot const& bot : PRINT_BOTS)
        {
            if (!Exists(bot, static_cast<std::uint8_t>(level)))
                continue;
            ++read;
            PrintCase const at(bot, static_cast<std::uint8_t>(level));
            for (CraftedUses::Good const& good : craftedGoods)
            {
                if (good.requiredLevel > level || buyers.count(good.item))
                    continue;
                std::vector<MarketFact> alone(at.shop.facts.size());
                for (std::size_t i = 0; i < alone.size(); ++i)
                    if (at.input.list[i].item.entry == good.item)
                        alone[i] = at.shop.facts[i];
                if (!MarketWants(at.input, alone, 1.0f).empty())
                    buyers.insert(good.item);
            }
        }
    struct Kinds
    {
        std::uint32_t goods{0};
        std::uint32_t buyers{0};
        std::uint32_t asked{0};
    };
    std::map<std::uint16_t, Kinds> bySkill;
    std::map<std::uint32_t, std::uint16_t> skillOf;
    for (CraftedUses::Row const& row : craftedRows)
        if (row.copper)
            skillOf.emplace(row.product, row.skill);
    Kinds all;
    for (CraftedUses::Good const& good : craftedGoods)
        for (Kinds* kinds : {&all, &bySkill[skillOf[good.item]]})
        {
            ++kinds->goods;
            kinds->buyers += buyers.count(good.item) ? 1 : 0;
            kinds->asked += firstPicks.count(good.item) ? 1 : 0;
        }
    std::cout << "\n## Kinds with a buyer above their materials\n\n"
              << "\"A buyer\": some bot would pay more than the materials' value for it (" << read
              << " bots read: every class and role at each fifth level). \"First ask\": some bot of the tables above "
              << "asks for it before anything else of its slot. Food and drink count among cooking's kinds and have no "
              << "buyer by rule.\n\n"
              << "| profession | kinds a player can trade | with a buyer | a first ask |\n|---|---|---|---|\n";
    for (auto const& [skill, kinds] : bySkill)
        std::cout << "| " << SkillWord(skill) << " | " << kinds.goods << " | " << kinds.buyers << " | " << kinds.asked
                  << " |\n";
    std::cout << "| **all** | " << all.goods << " | " << all.buyers << " | " << all.asked << " |\n"
              << "\n## Lines a visit gets\n\n"
              << "Per bot with nothing held. Paid late: buffs and coatings, after bags, path materials and gear.\n\n"
              << "| levels | bots | lines, least / middle / most | of them paid late | copper for all at reference, "
              << "average |\n|---|---|---|---|---|\n";
    for (std::string const& visit : visits)
        std::cout << visit << "\n";
}

// Upkeep WU37a (WU.27): demand names the food, water and poison upkeep buys (StockWantOf). Vendor items by level
constexpr std::array<std::uint32_t, 6> VENDOR_FOODS = {4540, 4541, 4542, 4544, 4601, 8950};
constexpr std::array<std::uint32_t, 6> VENDOR_WATERS = {159, 1179, 1205, 1708, 1645, 8766};
constexpr std::array<std::uint32_t, 7> VENDOR_POISONS = {6947, 3775, 5237, 6949, 2892, 10918, 2893};
constexpr std::uint32_t CONJURED_WATER = 5350;
constexpr std::uint32_t ROGUE_LEVEL = 25;

TargetView Dagger(std::uint16_t itemLevel, std::uint16_t requiredLevel)
{
    TargetView view = Weapon(SUB_DAGGER, 13);
    view.itemLevel = itemLevel;
    view.requiredLevel = requiredLevel;
    return view;
}

void ShowWant(std::string const& title, UpkeepNeeds::StockWant const& want)
{
    std::cout << "  want " << title << ": answered " << want.answered << ", target " << want.target << ", held "
              << want.held << ", units " << want.units << ", items";
    for (std::size_t i = 0; i < want.items.size(); ++i)
        std::cout << " " << want.items[i] << " " << NameOf(want.items[i]) << " x" << want.itemUnits[i];
    std::cout << "\n";
}

void StockWantCases()
{
    using Planner::UpkeepStock;
    Holding empty;
    for (std::uint32_t const food : VENDOR_FOODS)
        if (Rec(food).needs.level <= 30)
            empty.Offer(food);
    DemandAnswer const warrior = Demand(Bot(1, 30, Role::Melee, empty));
    UpkeepNeeds::StockWant const food = StockWantOf(warrior, UpkeepStock::Food);
    ShowWant("warrior 30, no food, the foods up to 30 offered", food);
    Check(food.answered && food.held == 0 && food.target == LineOf(warrior, DemandSlot::Food).wantedStock &&
              food.target > 0 && food.units == food.target && food.items == BuysOf(warrior, DemandSlot::Food),
          "stock want: nothing held and an offer: the whole target, demand's buys strongest first");

    Holding two;
    two.Offer(4540, 3);
    two.Offer(4542, 2);
    two.Offer(4541);
    two.Offer(4544);
    DemandAnswer const twoFoods = Demand(Bot(1, ROGUE_LEVEL, Role::Melee, two));
    UpkeepNeeds::StockWant const twoWant = StockWantOf(twoFoods, UpkeepStock::Food);
    ShowWant("warrior 25, 3 Tough Hunk and 2 Moist Cornbread, the baker's four offered", twoWant);
    Check(twoWant.held == 5 && twoWant.units == twoWant.target - 5 && !twoWant.items.empty() &&
              twoWant.items.front() == 4544 && KeepOf(twoFoods, 4540).verdict == DemandVerdict::Use &&
              KeepOf(twoFoods, 4542).verdict == DemandVerdict::Use,
          "stock want (food-pick-A): below the target both foods are kept, the buy is demand's first (4544)");

    // Upkeep WU37b (one keeper): the scenario two-foods-A's bags, a priest with the stronger food up to
    // the keep of 40 (NQ27); demand keeps the apples and leaves the bread surplus, the stock rule no longer keeps it
    Holding atTarget;
    atTarget.Add(4539, 40);
    atTarget.Add(4540, 2);
    DemandAnswer const priest = Demand(Bot(5, ROGUE_LEVEL, Role::Healer, atTarget));
    Show("priest 25, 40 Goldenbark Apple and 2 Tough Hunk of Bread", priest);
    Check(LineOf(priest, DemandSlot::Food).wantedStock == 12 && KeepOf(priest, 4539).verdict == DemandVerdict::Keep &&
              KeepOf(priest, 4539).keepUnits == 40 && KeepOf(priest, 4540).verdict == DemandVerdict::Surplus,
          "two-foods-A: at the keep the stronger food is kept, the weaker one is surplus (sold by demand alone)");

    // Upkeep WU37c: the scenario drink-grade-H's bags, a level-32 priest with 2 Sweet Nectar and 4 Refreshing Spring
    // Water; a drink ranks by the mana its periodic dummy restores, so the nectar is the best and kept, and of the two
    // waters offered the nectar is bought
    constexpr std::uint32_t DRINK_PRIEST_LEVEL = 32;
    Holding drinks;
    drinks.Add(1708, 2);
    drinks.Add(159, 4);
    drinks.Offer(159);
    drinks.Offer(1708);
    DemandAnswer const thirsty = Demand(Bot(5, DRINK_PRIEST_LEVEL, Role::Healer, drinks));
    Show("priest 32, 2 Sweet Nectar and 4 Refreshing Spring Water, both offered", thirsty);
    UpkeepNeeds::StockWant const drinkWant = StockWantOf(thirsty, UpkeepStock::Water);
    ShowWant("priest 32 drink", drinkWant);
    DemandVerdict const nectar = KeepOf(thirsty, 1708).verdict;
    Check(Classify(Rec(1708)).rank > Classify(Rec(159)).rank && LineOf(thirsty, DemandSlot::Drink).bestEntry == 1708 &&
              (nectar == DemandVerdict::Use || nectar == DemandVerdict::Keep) && drinkWant.units > 0 &&
              !drinkWant.items.empty() && drinkWant.items.front() == 1708,
          "drink-grade-H: the stronger drink ranks higher, is the best, kept and bought first (1708 over 159)");

    Holding rogue;
    for (std::uint32_t const poison : VENDOR_POISONS)
        if (Rec(poison).needs.level <= ROGUE_LEVEL)
            rogue.Offer(poison);
    DemandInput rogueInput = Bot(4, ROGUE_LEVEL, Role::Melee, rogue);
    rogueInput.mainHand = Dagger(25, 20);  // Deadly Bronze Poniard 3490, the scenario's
    rogueInput.offHand = Dagger(28, 23);   // Cross Dagger 2819
    DemandAnswer const bare = Demand(rogueInput);
    Show("rogue 25, two daggers, no poison, the vendor's poisons up to 25 offered", bare);
    UpkeepNeeds::StockWant const poison = StockWantOf(bare, UpkeepStock::Poison);
    ShowWant("rogue 25 bare", poison);
    std::uint32_t const mainBuy = LineOf(bare, DemandSlot::CoatMain).buyEntry;
    std::uint32_t const offBuy = LineOf(bare, DemandSlot::CoatOff).buyEntry;
    Check(poison.answered && mainBuy && !poison.items.empty() && poison.items.front() == mainBuy &&
              poison.units == poison.target && poison.target > 0,
          "stock want (rogue-poison): one poison need, the main hand's pick first, the whole stock over both hands");
    Check(!offBuy || offBuy == mainBuy ||
              std::find(poison.items.begin(), poison.items.end(), offBuy) != poison.items.end(),
          "stock want (rogue-poison): the off hand's pick is among the need's items");
    std::cout << "  rogue-poison scenario item: " << mainBuy << " " << NameOf(mainBuy) << " (off hand " << offBuy
              << ")\n";

    Holding conjured;
    conjured.Add(CONJURED_WATER, 20);
    for (std::uint32_t const water : VENDOR_WATERS)
        if (Rec(water).needs.level <= 30)
            conjured.Offer(water);
    DemandAnswer const mage = Demand(Bot(8, 30, Role::Caster, conjured));
    UpkeepNeeds::StockWant const water = StockWantOf(mage, UpkeepStock::Water);
    ShowWant("mage 30, 20 Conjured Water, the waters up to 30 offered", water);
    Check(KeepOf(mage, CONJURED_WATER).verdict == DemandVerdict::None && water.answered && water.held == 0 &&
              water.target == 0 && water.units == 0 && water.items.empty(),
          "stock want: a mage's conjured water is not demand's (it makes it), and upkeep's rate wants no vendor water "
          "of a mage (0 an hour): no water need, as before");

    DemandInput control = Bot(1, 30, Role::Melee, empty);
    control.control = true;
    Check(
        !StockWantOf(Demand(control), UpkeepStock::Food).answered && !StockWantOf(warrior, UpkeepStock::Ammo).answered,
        "stock want: the control cohort and the other kinds are not answered (the offers by level)");
}

// The WU37a invariant over random bots, bags and vendors, the seed logged: for food, water and poison every item the
// shopping list buys is one demand keeps after the purchase (Use or Keep); the stock never passes the target plus one
// lot; a bot that holds nothing usable of the kind gets a want when a usable offer exists
void StockWantInvariant(std::uint64_t seed)
{
    using Planner::UpkeepStock;
    std::cout << "Scenario: the stock want invariant, seed " << seed << "\n";
    rngState = seed ? seed : SEED;
    std::vector<std::uint32_t> entries(VENDOR_FOODS.begin(), VENDOR_FOODS.end());
    entries.insert(entries.end(), VENDOR_WATERS.begin(), VENDOR_WATERS.end());
    entries.insert(entries.end(), VENDOR_POISONS.begin(), VENDOR_POISONS.end());
    entries.push_back(CONJURED_WATER);
    constexpr std::array<std::uint8_t, 6> CLASSES = {1, 4, 4, 5, 8, 11};
    constexpr std::array<UpkeepStock, 3> KINDS = {UpkeepStock::Food, UpkeepStock::Water, UpkeepStock::Poison};
    constexpr std::uint32_t BOTS = 3000;
    std::string broken;
    std::array<std::uint32_t, 3> bought{};
    std::uint32_t split = 0;
    std::uint32_t empties = 0;
    for (std::uint32_t trial = 0; trial < BOTS && broken.empty(); ++trial)
    {
        std::uint8_t const cls = CLASSES[Next(static_cast<std::uint32_t>(CLASSES.size()))];
        std::uint8_t const level = static_cast<std::uint8_t>(1 + Next(60));
        Role const role = RoleFor(cls);
        float const thrift = Unit();
        TargetView const main = RandomWeapon(false);
        TargetView const off = RandomWeapon(true);
        std::map<std::uint32_t, std::uint32_t> held;
        for (std::uint32_t const entry : entries)
            if (Next(100) < 25)
                held[entry] = 1 + Next(30);
        auto const answerNow = [&]()
        {
            Holding holding;
            for (std::uint32_t const entry : entries)
            {
                bool const offered = entry != CONJURED_WATER && Rec(entry).needs.level <= level;
                std::uint32_t const count = held.count(entry) ? held[entry] : 0;
                if (offered)
                    holding.Offer(entry, count);
                else if (count)
                    holding.Add(entry, count);
            }
            DemandInput input = Bot(cls, level, role, holding, thrift);
            input.mainHand = main;
            input.offHand = off;
            return Demand(input);
        };
        for (std::uint32_t visit = 0; visit < 3 && broken.empty(); ++visit)
        {
            DemandAnswer const before = answerNow();
            for (std::size_t k = 0; k < KINDS.size(); ++k)
            {
                UpkeepStock const kind = KINDS[k];
                UpkeepNeeds::StockWant const want = StockWantOf(before, kind);
                bool const usableOffer =
                    kind == UpkeepStock::Poison
                        ? LineOf(before, DemandSlot::CoatMain).wantedStock ||
                              LineOf(before, DemandSlot::CoatOff).wantedStock
                        : LineOf(before, kind == UpkeepStock::Food ? DemandSlot::Food : DemandSlot::Drink).wantedStock;
                if (visit == 0 && want.held == 0 && usableOffer && (!want.units || want.items.empty()))
                    broken = "nothing held, a usable offer, no want";
                std::set<DemandSlot> slots;
                for (std::uint32_t const item : want.items)
                    for (DemandBuy const& buy : before.buys)
                        if (buy.entry == item && IsCoatDemandSlot(buy.slot))
                            slots.insert(buy.slot);
                split += slots.size() > 1 ? 1 : 0;
                // A vendor sells each of demand's items with 70 %; lots of 1, 5 or 20 by entry
                std::size_t pick = want.items.size();
                for (std::size_t i = 0; i < want.items.size() && pick == want.items.size(); ++i)
                    if (Next(100) < 70)
                        pick = i;
                if (!want.units || pick == want.items.size() || !broken.empty())
                    continue;
                std::uint32_t const item = want.items[pick];
                std::uint32_t const lot = std::array<std::uint32_t, 3>{1, 5, 20}[item % 3];
                std::uint32_t const units = (want.itemUnits[pick] + lot - 1) / lot * lot;
                held[item] += units;
                ++bought[k];
                DemandAnswer const after = answerNow();
                DemandVerdict const verdict = VerdictOf(after, item);
                UpkeepNeeds::StockWant const now = StockWantOf(after, kind);
                if (verdict != DemandVerdict::Use && verdict != DemandVerdict::Keep)
                    broken = "bought " + std::to_string(item) + " x" + std::to_string(units) + " is " +
                             std::string(DemandVerdictWord(verdict)) + " after the purchase";
                else if (now.held > want.target + lot)
                    broken = "held " + std::to_string(now.held) + " past the target " + std::to_string(want.target) +
                             " plus a lot of " + std::to_string(lot);
            }
        }
        if (!broken.empty())
            std::cout << "   counterexample at bot " << trial << " (class " << int(cls) << ", level " << int(level)
                      << "): " << broken << "\n";
        empties += held.empty() ? 1 : 0;
    }
    std::cout << "  bought food " << bought[0] << ", water " << bought[1] << ", poison " << bought[2]
              << "; poison wants over both hands " << split << "; bots with empty bags " << empties << "\n";
    Check(broken.empty() && bought[0] > 300 && bought[1] > 300 && bought[2] > 100 && split > 10,
          "stock want invariant at seed " + std::to_string(seed) +
              ": no counterexample (food, water and poison bought above the floors, two-hand wants seen)");
}
}  // namespace

int main(int argc, char** argv)
{
    std::string const root = argc > 1 ? argv[1] : ".";
    bool const wants = argc > 2 && std::string(argv[2]) == "--wants";
    std::uint64_t const stockSeed = argc > 2 && !wants ? std::strtoull(argv[2], nullptr, 10) : 2811;
    bool const loaded = Load(root);
    if (wants)
    {
        if (!loaded || !LoadCrafted(root) || failed)
            return 1;
        PrintWants();
        return 0;
    }
    Check(loaded, "the dump opens and has consumed records (" + root + ")");
    if (loaded)
    {
        PrintTables();
        HealCases();
        ManaCases();
        BuffCases();
        RaidCases();
        FoodCases();
        UpkeepCases();
        StockLifeCases();
        RestoreCases();
        CoatCases();
        SlowingCases();
        SkillCases();
        WorthCases();
        CohortCases();
        BuyCases();
        MakeCases();
        Search();
        Check(LoadCrafted(root), "the recipe and item dumps open");
        MarketCases();
        BreathCases();
        MarketSearch();
        StockWantCases();
        StockWantInvariant(stockSeed);
    }
    std::cout << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}
