/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTBILL_H
#define _PLAYERBOT_QUESTBILL_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <map>
#include <optional>
#include <utility>
#include <vector>

#include "MaterialRules.h"
#include "ProfessionQuests.h"
#include "RecipeIndex.h"
#include "RecipeTerms.h"

// Profession coverage WPC7b (WPC.9, WPC.42): what learning by a quest costs a bot in all, and what it has to do first.
// The bill holds the quest's open earlier quests and its hand-ins; a hand-in is held, got at its cheapest source, or
// made by a recipe the bot still learns, from a trainer, by a recipe item or by another quest, whose bill it then adds.
// Everything counts once, so the parts are not priced one by one: the search weighs whole plans and takes the cheapest,
// and a dearer hand-in never makes a quest cheaper. Pure, any thread, deterministic; SkillPathRules.h fills the World,
// tests/skill-path-selftest.cpp checks it over random worlds
namespace QuestBill
{
constexpr std::size_t MAX_QUESTS = 20;      // quests in one bill
constexpr std::size_t MAX_STATES = 4096;    // states one search looks at
constexpr double OTHER_MAP_MINUTES = 20.0;  // [E] the way to a giver on another map, or at no known place
constexpr double SECONDS_PER_MINUTE = 60.0;
constexpr std::uint32_t MADE_DEPTH = 4;  // materials made of materials that are made

// Why a quest is not available
enum class Why : std::uint8_t
{
    Open,  // it is available
    Rewarded,
    LeftOut,  // the recipe index leaves it out, or a quest index does not know it
    Side,
    Class,
    Level,
    Skill,
    Standing,
    Group,  // another quest of its exclusive group is rewarded, in the log or on the bill
    GivenUp,
    Listed,   // known to be impossible for another cause than its items
    Refused,  // an objective beside the items that the executor does not do
    NoWay,    // a hand-in without any way, or a quest whose next place none leads to (BotQuests::noWay)
    Circle,
    TooMany,  // more than MAX_QUESTS
    TooLong,  // no plan within MAX_STATES
    Count
};
constexpr std::array<char const*, static_cast<std::size_t>(Why::Count)> WHY_WORDS = {
    "open",  "rewarded", "left_out", "side",    "class",  "level",  "skill",    "standing",
    "group", "given_up", "listed",   "refused", "no_way", "circle", "too_many", "too_long"};

constexpr char const* WhyWord(Why why) { return WHY_WORDS[static_cast<std::size_t>(why)]; }

struct Spot
{
    bool known{false};
    std::uint32_t map{0};
    float x{0.0f};
    float y{0.0f};
};

// What the quest index says of a quest for the bot's side
struct Work
{
    bool known{false};
    bool listed{false};       // closed by the list of impossible quests, for more than its items
    bool refused{false};      // the executor does not do an objective beside its items
    double minutes{0.0};      // its objectives but the required items, and the hand-in
    double itemMinutes{0.0};  // a unit of a required item where the executor gets it itself; 0: it does not
    Spot giver;
    Spot ender;
};

// The bot's quests. Each list sorted
struct BotQuests
{
    std::uint8_t race{0};  // 0: not known, its side alone counts
    Spot at;
    std::vector<std::uint32_t> rewarded;
    std::vector<std::uint32_t> active;   // in the log
    std::vector<std::uint32_t> givenUp;  // GIVE_UP_LIMIT times or more
    std::vector<std::uint32_t> noWay;    // WPC45b: a plan found no way to the next place (GoalApply::CraftNoWay)
};

// A unit of an item by its cheapest source with the recipes the bot knows
struct Price
{
    bool ok{false};
    double value{0.0};  // value units
    double copper{0.0};
    double minutes{0.0};
};

// How the bot learns a recipe without a quest
struct Learn
{
    bool known{false};   // or it comes with the skill the bot has
    bool may{false};     // its class and the lock let it learn the recipe
    bool direct{false};  // a trainer or a recipe item teaches it
    std::uint32_t fee{0};
    std::uint32_t skill{0};      // that way's
    std::uint32_t base{1};       // the skill the recipe itself asks for
    std::uint32_t itemSkill{1};  // the skill a recipe item of it asks for
};

struct World
{
    Recipes::RecipeIndex const& index;
    BotQuests const& bot;
    std::uint32_t level{1};
    std::uint8_t side{Recipes::BOTH_SIDES};
    std::uint8_t cls{0};
    double factor{0.0};                                 // value units per copper paid
    double minuteValue{0.0};                            // value units per minute
    double runSpeed{7.0};                               // yards per second
    std::function<std::uint32_t(std::uint16_t)> skill;  // the bot's value in a skill line, 0: not held
    std::function<std::int32_t(std::uint32_t)> rank;    // its rank with a faction (Recipes::RankIn)
    std::function<std::uint32_t(std::uint32_t)> held;   // units of an item in bags and bank
    std::function<Work(std::uint32_t)> work;
    std::function<Price(std::uint32_t)> price;
    std::function<Learn(Recipes::Recipe const&)> learn;
    std::function<bool(std::uint32_t)> knows;  // it knows the ability a recipe item asks for (WPC43)
};

enum class First : std::uint8_t
{
    None,
    Learn,  // a recipe to buy or be taught, the spell
    Get,    // a hand-in to make or buy, the item
    Quest   // the quest itself, ready to be taken or handed in
};

// A hand-in short of the bags
struct Lack
{
    std::uint32_t item{0};
    std::uint32_t units{0};
    std::uint32_t recipe{0};  // the recipe that makes it once the bill's are learned; 0: its cheapest source
};

struct Bill
{
    Why why{Why::LeftOut};
    std::uint32_t at{0};  // the quest or item the cause names
    double value{0.0};    // value units: the copper at the bot's need factor, the minutes at its rate
    double copper{0.0};
    double minutes{0.0};
    std::uint32_t skill{0};                // the skill of the line everything on the bill can be done at
    std::vector<std::uint32_t> quests;     // in the order they are done, the quest itself last
    std::vector<std::uint32_t> recipes;    // the recipes it learns for the hand-ins and their materials, in order
    std::vector<Recipes::ItemCount> asks;  // every hand-in of its quests, held or not, once an item (WPC7e)
    std::vector<Lack> lacks;               // of them, what the bot does not hold
    First first{First::None};
    std::uint32_t firstId{0};
    std::uint32_t states{0};  // the states the search looked at

    [[nodiscard]] bool Open() const { return why == Why::Open; }
};

// The least reputation a rank stands for (the core's ReputationMgr::PointsInRank, summed)
constexpr std::array<std::int32_t, 8> RANK_POINTS = {-42000, -6000, -3000, 0, 3000, 9000, 21000, 42000};

inline bool Has(std::vector<std::uint32_t> const& sorted, std::uint32_t id)
{
    return std::binary_search(sorted.begin(), sorted.end(), id);
}

inline double WayMinutes(Spot const& from, Spot const& to, double runSpeed)
{
    if (!from.known || !to.known || from.map != to.map || !(runSpeed > 0.0))
        return OTHER_MAP_MINUTES;
    return std::hypot(static_cast<double>(from.x) - to.x, static_cast<double>(from.y) - to.y) / runSpeed /
           SECONDS_PER_MINUTE;
}

class Biller
{
public:
    // line: the profession whose skill the bot may still raise for it; every other line counts as it stands
    Biller(World const& world, std::uint16_t line) : _world(world), _line(line) {}

    [[nodiscard]] Bill Of(std::uint32_t quest)
    {
        State start;
        std::size_t at = 0;
        if (Add(start, quest, at))
            Search(std::move(start));
        Bill bill = _best ? Build() : Bill{};
        if (!_best)
        {
            bill.why = _why == Why::Open ? Why::TooLong : _why;
            bill.at = _whyAt;
        }
        bill.states = static_cast<std::uint32_t>(_states);
        return bill;
    }

private:
    static constexpr std::size_t NONE = static_cast<std::size_t>(-1);

    // A recipe the bot learns without a quest
    struct Lesson
    {
        Recipes::Recipe const* recipe{nullptr};
        Learn learn;
    };

    // A recipe that makes a hand-in and needs something learned: itself, or one that makes a material of it
    struct Make
    {
        Recipes::Recipe const* recipe{nullptr};
        Price unit;  // its materials and cast, without the lessons' price
        Learn learn;
        std::vector<Lesson> lessons;  // for its materials, each after those it needs itself
        std::vector<std::pair<std::uint32_t, std::uint32_t>> quests;  // the quests that teach it, the skill to learn at
        bool fromHeld{false};  // it takes held units of materials nothing prices, at no cost (HeldFor)
    };

    using Units = std::map<std::uint32_t, std::uint64_t>;

    struct ItemFacts
    {
        Price base;
        std::vector<Make> makes;
    };

    struct QuestPart
    {
        Recipes::QuestSource const* row{nullptr};
        Work work;
        double minutes{0.0};
        std::vector<std::size_t> after;  // the parts done before it
    };

    struct ItemPart
    {
        std::uint32_t item{0};
        std::uint32_t total{0};
        std::uint32_t lacking{0};         // beyond what is held
        Price base{true};                 // of the lacking units together, without a new recipe
        std::vector<std::size_t> askers;  // the quests short of it
        bool decided{false};
        std::size_t make{NONE};     // of its ItemFacts::makes; NONE: its cheapest source, nothing learned
        std::size_t teacher{NONE};  // the quest that teaches that recipe; NONE: no quest does
        std::uint32_t teachSkill{0};
    };

    struct State
    {
        std::vector<QuestPart> quests;
        std::size_t next{0};  // the first quest whose hand-ins and earlier quests are not on the bill yet
        std::vector<ItemPart> items;
    };

    // The cause kept is the one met furthest on, with the most quests on the bill: not the first alternative's
    void Fail(State const& state, Why why, std::uint32_t at)
    {
        if (_why != Why::Open && state.quests.size() <= _whyQuests)
            return;
        _why = why;
        _whyAt = at;
        _whyQuests = state.quests.size();
    }

    Why Fit(Recipes::QuestSource const& row, Work const& work) const
    {
        using Recipes::QuestOut;
        if (Has(_world.bot.rewarded, row.quest))
            return Why::Rewarded;
        if (!work.known || (row.out != QuestOut::None && row.out != QuestOut::Daily && row.out != QuestOut::Repeatable))
            return Why::LeftOut;
        if (Has(_world.bot.givenUp, row.quest))
            return Why::GivenUp;
        if (Has(_world.bot.noWay, row.quest))
            return Why::NoWay;
        if (work.listed)
            return Why::Listed;
        if (work.refused)
            return Why::Refused;
        if (Has(_world.bot.active, row.quest))
            return Why::Open;
        std::uint8_t const race = _world.bot.race;
        if (!(row.sides & _world.side) || (race && row.races && !(row.races & (1u << (race - 1)))))
            return Why::Side;
        if (row.classes && _world.cls && !(row.classes & (1u << (_world.cls - 1))))
            return Why::Class;
        if (_world.level < row.minLevel)
            return Why::Level;
        if (row.skill && (row.skill == _line ? !_world.skill(_line) : _world.skill(row.skill) < row.points))
            return Why::Skill;
        if (row.standingFaction)
        {
            std::int32_t const rank = _world.rank(row.standingFaction);
            if (rank < 0 || RANK_POINTS[std::min<std::size_t>(rank, RANK_POINTS.size() - 1)] < row.standing)
                return Why::Standing;
        }
        // of a group above 0 only one quest is ever done (Player::SatisfyQuestExclusiveGroup)
        if (row.group > 0)
            for (Recipes::QuestSource const& other : _world.index.Quests())
                if (other.group == row.group && other.quest != row.quest &&
                    (Has(_world.bot.rewarded, other.quest) || Has(_world.bot.active, other.quest)))
                    return Why::Group;
        return Why::Open;
    }

    // The quest on the bill, added when it is not yet
    bool Add(State& state, std::uint32_t quest, std::size_t& at)
    {
        for (at = 0; at < state.quests.size(); ++at)
            if (state.quests[at].row->quest == quest)
            {
                return true;
            }
        Recipes::QuestSource const* const row = _world.index.QuestOf(quest);
        auto [known, added] = _fits.try_emplace(quest);
        if (added)
        {
            known->second.second = _world.work(quest);
            known->second.first = row ? Fit(*row, known->second.second) : Why::LeftOut;
        }
        Why why = known->second.first;
        if (why == Why::Open && row->group > 0 &&
            std::any_of(state.quests.begin(), state.quests.end(),
                        [row](QuestPart const& part) { return part.row->group == row->group; }))
            why = Why::Group;
        if (why == Why::Open && state.quests.size() >= MAX_QUESTS)
            why = Why::TooMany;
        if (why != Why::Open)
        {
            Fail(state, why, quest);
            return false;
        }
        QuestPart part;
        part.row = row;
        part.work = known->second.second;
        state.quests.push_back(std::move(part));
        return true;
    }

    static bool Reaches(State const& state, std::size_t from, std::size_t to)
    {
        std::vector<bool> seen(state.quests.size(), false);
        std::vector<std::size_t> open{from};
        while (!open.empty())
        {
            std::size_t const at = open.back();
            open.pop_back();
            if (at == to)
                return true;
            if (seen[at])
                continue;
            seen[at] = true;
            open.insert(open.end(), state.quests[at].after.begin(), state.quests[at].after.end());
        }
        return false;
    }

    // `earlier` is done before `quest`; false when it waits on it
    bool Before(State& state, std::size_t quest, std::size_t earlier)
    {
        if (Reaches(state, earlier, quest))
        {
            Fail(state, Why::Circle, state.quests[quest].row->quest);
            return false;
        }
        state.quests[quest].after.push_back(earlier);
        return true;
    }

    ItemFacts const& FactsOf(std::uint32_t item)
    {
        auto [found, added] = _items.try_emplace(item);
        ItemFacts& facts = found->second;
        if (!added)
            return facts;
        facts.base = _world.price(item);
        for (std::size_t const position : _world.index.MadeBy(item))
        {
            Recipes::Recipe const& recipe = _world.index.Recipes()[position];
            Make make;
            make.recipe = &recipe;
            make.learn = LearnOf(recipe);
            if (!make.learn.may)
                continue;
            if (!make.learn.known)
                for (std::size_t const at : _world.index.QuestsTeaching(Recipes::CastSpell(recipe.spell)))
                {
                    std::uint32_t skill = 0;
                    if (Recipes::QuestSource const& quest = _world.index.Quests()[at];
                        Teaches(quest, recipe, make.learn, _world.rank, _world.knows, skill) && Reaches(recipe, skill))
                        make.quests.emplace_back(quest.quest, skill);
                }
            if (!make.learn.known && !make.learn.direct && make.quests.empty())
                continue;
            // the materials nothing prices from what the bot holds: a way of its own, for as many units as that makes
            Make held = make;
            Units taken;
            held.fromHeld = true;
            if (MakeUnit(recipe, MADE_DEPTH, held.unit, held.lessons, 1, &taken) && !taken.empty())
                facts.makes.push_back(std::move(held));
            // a known recipe that needs no lesson for its materials is in the base price
            if (MakeUnit(recipe, MADE_DEPTH, make.unit, make.lessons) && (!make.learn.known || !make.lessons.empty()))
                facts.makes.push_back(std::move(make));
        }
        return facts;
    }

    [[nodiscard]] bool Reaches(Recipes::Recipe const& recipe, std::uint32_t skill) const
    {
        return recipe.skill == _line || skill <= _world.skill(recipe.skill);
    }

    // How a recipe that can make a hand-in is learned; `may` false: it is none
    [[nodiscard]] Learn LearnOf(Recipes::Recipe const& recipe) const
    {
        if (!_world.skill(recipe.skill) || !recipe.productCount || Recipes::Waits(recipe))
            return {};
        Learn learn = _world.learn(recipe);
        learn.direct = learn.direct && Reaches(recipe, learn.skill);
        return learn;
    }

    // What a cast's product costs a unit. A material the bot has no source for is made by the first recipe it can still
    // learn without a quest, a lesson of its own: the choice reads no price, so a dearer material never changes it.
    // taken: such a material comes from what the bot holds instead, at no cost; the units `units` products take
    bool MakeUnit(Recipes::Recipe const& recipe, std::uint32_t depth, Price& unit, std::vector<Lesson>& lessons,
                  std::uint64_t units = 0, Units* taken = nullptr)
    {
        std::uint64_t const casts = (units + recipe.productCount - 1) / recipe.productCount;
        unit = {true, 0.0, 0.0, Materials::CastMinutes(static_cast<float>(recipe.castMs))};
        unit.value = unit.minutes * _world.minuteValue;
        for (Recipes::ItemCount const& reagent : recipe.reagents)
        {
            Price each = _world.price(reagent.item);
            if (!each.ok && taken && _world.held(reagent.item))
            {
                (*taken)[reagent.item] += casts * reagent.count;
                each = Price{true};
            }
            if (!each.ok && depth)
                for (std::size_t const position : _world.index.MadeBy(reagent.item))
                {
                    Recipes::Recipe const& maker = _world.index.Recipes()[position];
                    Learn const learn = LearnOf(maker);
                    std::vector<Lesson> with = lessons;
                    Units more = taken ? *taken : Units{};
                    if (!learn.may || (!learn.known && !learn.direct) ||
                        !MakeUnit(maker, depth - 1, each, with, casts * reagent.count, taken ? &more : nullptr))
                    {
                        each.ok = false;
                        continue;
                    }
                    if (!learn.known && std::none_of(with.begin(), with.end(),
                                                     [&maker](Lesson const& known) { return known.recipe == &maker; }))
                        with.push_back({&maker, learn});
                    lessons = std::move(with);
                    if (taken)
                        *taken = std::move(more);
                    break;
                }
            if (!each.ok)
                return false;
            Sum(unit, each, reagent.count);
        }
        unit = Times(unit, 1.0 / recipe.productCount);
        return true;
    }

    // What is held covers the materials nothing prices (Make::fromHeld) of every hand-in made so far, each unit used
    // once and beside those handed in themselves; else the item that runs short. What they take only grows with the
    // state
    bool HeldFor(State const& state, std::uint32_t& item)
    {
        Units taken;
        for (ItemPart const& part : state.items)
            if (part.decided && part.make != NONE && FactsOf(part.item).makes[part.make].fromHeld)
            {
                Price unit;
                std::vector<Lesson> lessons;
                MakeUnit(*FactsOf(part.item).makes[part.make].recipe, MADE_DEPTH, unit, lessons, part.lacking, &taken);
            }
        for (auto const& [material, units] : taken)
        {
            std::uint64_t handed = 0;
            for (ItemPart const& part : state.items)
                if (part.item == material)
                    handed = part.total - part.lacking;
            item = material;
            if (units + handed > _world.held(material))
                return false;
        }
        return true;
    }

    static void Sum(Price& sum, Price const& unit, double units)
    {
        sum.value += unit.value * units;
        sum.copper += unit.copper * units;
        sum.minutes += unit.minutes * units;
    }

    static Price Times(Price price, double times)
    {
        price.value *= times;
        price.copper *= times;
        price.minutes *= times;
        return price;
    }

    // A quest asks for units of an item: what is held covers the first asked for
    bool Ask(State& state, std::size_t quest, std::uint32_t item, std::uint32_t count)
    {
        auto part = std::find_if(state.items.begin(), state.items.end(),
                                 [item](ItemPart const& known) { return known.item == item; });
        if (part == state.items.end())
        {
            ItemPart fresh;
            fresh.item = item;
            part = state.items.insert(state.items.end(), std::move(fresh));
        }
        std::uint32_t const held = _world.held(item);
        part->total += count;
        std::uint32_t const lacking = part->total > held ? part->total - held : 0;
        std::uint32_t const more = lacking - part->lacking;
        if (!more)
            return true;
        part->lacking = lacking;
        part->askers.push_back(quest);
        Price unit = FactsOf(item).base;
        double const itemMinutes = state.quests[quest].work.itemMinutes;
        double const own = itemMinutes * _world.minuteValue;
        if (itemMinutes > 0.0 && (!unit.ok || own < unit.value))
            unit = {true, own, 0.0, itemMinutes};
        part->base.ok = part->base.ok && unit.ok;
        Sum(part->base, unit, more);
        // its cheapest source was taken before this quest, which has none, was on the bill
        if (part->decided && part->make == NONE && !part->base.ok)
        {
            Fail(state, Why::NoWay, item);
            return false;
        }
        std::size_t const teacher = part->teacher;
        return teacher == NONE || Before(state, quest, teacher);
    }

    // What a part's lacking units cost, without what is learned for them
    Price PriceOf(ItemPart const& part)
    {
        if (part.make != NONE)
            return Times(FactsOf(part.item).makes[part.make].unit, part.lacking);
        return part.base;
    }

    // The recipes learned without a quest for a decided part, in the order they are learned
    std::vector<Lesson> LessonsOf(ItemPart const& part)
    {
        if (!part.decided || part.make == NONE)
            return {};
        Make const& make = FactsOf(part.item).makes[part.make];
        std::vector<Lesson> lessons = make.lessons;
        if (part.teacher == NONE && !make.learn.known)
            lessons.push_back({make.recipe, make.learn});
        return lessons;
    }

    // What the bill costs so far: it only grows as parts are added
    Price CostOf(State const& state)
    {
        Price cost{true};
        for (QuestPart const& part : state.quests)
        {
            cost.minutes += part.minutes;
            cost.value += part.minutes * _world.minuteValue;
        }
        std::vector<Recipes::Recipe const*> learned;
        for (ItemPart const& part : state.items)
        {
            if (!part.decided)
                continue;
            Sum(cost, PriceOf(part), 1.0);
            for (Lesson const& lesson : LessonsOf(part))
            {
                if (std::find(learned.begin(), learned.end(), lesson.recipe) != learned.end())
                    continue;
                learned.push_back(lesson.recipe);
                cost.copper += lesson.learn.fee;
                cost.value += lesson.learn.fee * _world.factor;
            }
        }
        return cost;
    }

    void Search(State state)
    {
        if (++_states > MAX_STATES)
            return;
        double const value = CostOf(state).value;
        if (_best && value >= _bestValue)
            return;
        if (std::uint32_t item = 0; !HeldFor(state, item))
        {
            Fail(state, Why::NoWay, item);
            return;
        }
        if (state.next < state.quests.size())
        {
            Expand(std::move(state));
            return;
        }
        for (std::size_t at = 0; at < state.items.size(); ++at)
        {
            ItemPart& part = state.items[at];
            if (part.decided || !part.lacking)
                continue;
            part.decided = true;
            bool ways = false;
            if (part.base.ok)
            {
                ways = true;
                Search(state);
            }
            std::vector<Make> const& makes = FactsOf(part.item).makes;
            for (std::size_t make = 0; make < makes.size(); ++make)
            {
                if (makes[make].learn.known || makes[make].learn.direct)
                {
                    ways = true;
                    part.make = make;
                    Search(state);
                    part.make = NONE;
                }
                for (auto const& [quest, skill] : makes[make].quests)
                {
                    ways = true;
                    State with = state;
                    std::size_t teacher = 0;
                    if (!Add(with, quest, teacher))
                        continue;
                    ItemPart& taught = with.items[at];
                    taught.make = make;
                    taught.teacher = teacher;
                    taught.teachSkill = skill;
                    std::vector<std::size_t> const askers = taught.askers;
                    if (std::all_of(askers.begin(), askers.end(),
                                    [this, &with, teacher](std::size_t asker) { return Before(with, asker, teacher); }))
                        Search(std::move(with));
                }
            }
            if (!ways)
                Fail(state, Why::NoWay, part.item);
            return;
        }
        if (!_best || value < _bestValue)
        {
            _best = std::move(state);
            _bestValue = value;
        }
    }

    // The next quest's hand-ins, then its earlier quests: one of them opens it (the core's prevQuests)
    void Expand(State state)
    {
        std::size_t const at = state.next++;
        Recipes::QuestSource const& row = *state.quests[at].row;
        Work const work = state.quests[at].work;
        for (Recipes::QuestAsk const& ask : row.asks)
            if (!ask.given && !Ask(state, at, ask.item, ask.count))
                return;
        bool const active = Has(_world.bot.active, row.quest);
        auto const minutes = [&](Spot const& from)
        {
            return work.minutes + (active ? WayMinutes(from, work.ender, _world.runSpeed)
                                          : WayMinutes(from, work.giver, _world.runSpeed) +
                                                WayMinutes(work.giver, work.ender, _world.runSpeed));
        };
        if (active || row.before.empty() ||
            std::any_of(row.before.begin(), row.before.end(),
                        [this](std::int32_t before) { return Waiting(before).empty(); }))
        {
            state.quests[at].minutes = minutes(_world.bot.at);
            Search(std::move(state));
            return;
        }
        for (std::int32_t const before : row.before)
        {
            State with = state;
            Spot from;
            bool ok = true;
            for (std::uint32_t const quest : Waiting(before))
            {
                std::size_t earlier = 0;
                ok = ok && Add(with, quest, earlier) && Before(with, at, earlier);
                if (ok)
                    from = with.quests[earlier].work.ender;
            }
            if (!ok)
                continue;
            with.quests[at].minutes = minutes(from);
            Search(std::move(with));
        }
    }

    // The quests still to do for an earlier quest of a row: above 0 it is rewarded, with its whole group where that
    // is below 0; below 0 it is in the log
    std::vector<std::uint32_t> Waiting(std::int32_t before) const
    {
        std::uint32_t const quest = static_cast<std::uint32_t>(std::abs(before));
        if (before < 0)
            return Has(_world.bot.active, quest) ? std::vector<std::uint32_t>{} : std::vector<std::uint32_t>{quest};
        std::vector<std::uint32_t> waiting;
        Recipes::QuestSource const* const row = _world.index.QuestOf(quest);
        if (row && row->group < 0)
            for (Recipes::QuestSource const& member : _world.index.Quests())
                if (member.group == row->group && member.quest != quest && !Has(_world.bot.rewarded, member.quest))
                    waiting.push_back(member.quest);
        if (!Has(_world.bot.rewarded, quest))
            waiting.push_back(quest);
        return waiting;
    }

    void Order(State const& state, std::size_t at, std::vector<bool>& seen, std::vector<std::size_t>& order) const
    {
        if (seen[at])
            return;
        seen[at] = true;
        for (std::size_t const earlier : state.quests[at].after)
            Order(state, earlier, seen, order);
        order.push_back(at);
    }

    Bill Build()
    {
        State const& state = *_best;
        Bill bill;
        bill.why = Why::Open;
        Price const cost = CostOf(state);
        bill.value = cost.value;
        bill.copper = cost.copper;
        bill.minutes = cost.minutes;
        std::vector<std::size_t> order;
        std::vector<bool> seen(state.quests.size(), false);
        Order(state, 0, seen, order);
        auto const learn = [this, &bill](Recipes::Recipe const* recipe, std::uint32_t skill)
        {
            if (recipe->skill == _line)
                bill.skill = std::max(bill.skill, skill);
            if (std::find(bill.recipes.begin(), bill.recipes.end(), recipe->spell) == bill.recipes.end())
                bill.recipes.push_back(recipe->spell);
        };
        for (std::size_t const at : order)
        {
            Recipes::QuestSource const& row = *state.quests[at].row;
            bill.quests.push_back(row.quest);
            if (row.skill == _line)
                bill.skill = std::max(bill.skill, row.points);
            for (ItemPart const& part : state.items)
            {
                if (std::find(part.askers.begin(), part.askers.end(), at) == part.askers.end())
                    continue;
                for (Lesson const& lesson : LessonsOf(part))
                    learn(lesson.recipe, lesson.learn.skill);
                if (part.teacher != NONE)
                    learn(FactsOf(part.item).makes[part.make].recipe, part.teachSkill);
            }
        }
        for (ItemPart const& part : state.items)
        {
            bill.asks.push_back({part.item, part.total});
            if (part.lacking)
                bill.lacks.push_back({part.item, part.lacking,
                                      part.make == NONE ? 0 : FactsOf(part.item).makes[part.make].recipe->spell});
        }
        FirstStep(state, order.front(), bill);
        return bill;
    }

    // The first quest of the order waits on no other: its recipes, then its hand-ins, then itself
    void FirstStep(State const& state, std::size_t quest, Bill& bill)
    {
        Recipes::QuestSource const& row = *state.quests[quest].row;
        bill.first = First::Quest;
        bill.firstId = row.quest;
        for (Recipes::QuestAsk const& ask : row.asks)
        {
            if (ask.given || _world.held(ask.item) >= ask.count)
                continue;
            auto const part = std::find_if(state.items.begin(), state.items.end(),
                                           [&ask](ItemPart const& known) { return known.item == ask.item; });
            if (std::vector<Lesson> const lessons =
                    part == state.items.end() ? std::vector<Lesson>{} : LessonsOf(*part);
                !lessons.empty())
            {
                bill.first = First::Learn;
                bill.firstId = lessons.front().recipe->spell;
                return;
            }
            if (bill.first == First::Quest)
            {
                bill.first = First::Get;
                bill.firstId = ask.item;
            }
        }
    }

public:
    // Whether the quest teaches the bot the recipe, and the skill it learns it at: a reward spell as the quest allows,
    // a recipe item by the item's own terms
    template <class RankOf, class Knows>
    static bool Teaches(Recipes::QuestSource const& quest, Recipes::Recipe const& recipe, Learn const& learn,
                        RankOf const& rank, Knows const& knows, std::uint32_t& skill)
    {
        bool found = false;
        for (Recipes::QuestTeach const& teach : quest.teaches)
        {
            if (teach.spell != Recipes::CastSpell(recipe.spell))
                continue;
            std::uint32_t itemRank = 0;  // WPC49: the rewarded item's own
            if (teach.item && std::any_of(recipe.items.begin(), recipe.items.end(),
                                          [&](Recipes::RecipeSource const& source)
                                          {
                                              if (source.item != teach.item)
                                                  return false;
                                              itemRank = source.rank;
                                              return !Recipes::HoldsStanding(source, rank) ||
                                                     (source.ability && !knows(source.ability));
                                          }))
                continue;
            std::uint32_t const at =
                teach.item ? std::max(learn.base, itemRank ? itemRank : learn.itemSkill) : learn.base;
            skill = found ? std::min(skill, at) : at;
            found = true;
        }
        return found;
    }

private:
    World const& _world;
    std::uint16_t const _line;
    std::map<std::uint32_t, std::pair<Why, Work>> _fits;
    std::map<std::uint32_t, ItemFacts> _items;  // a std::map: its references stay
    std::size_t _states{0};
    std::optional<State> _best;
    double _bestValue{0.0};
    Why _why{Why::Open};
    std::uint32_t _whyAt{0};
    std::size_t _whyQuests{0};
};

// What learning by a quest costs the bot in all, and its first open step
inline Bill BillOf(std::uint32_t quest, World const& world, std::uint16_t line)
{
    return Biller(world, line).Of(quest);
}
}  // namespace QuestBill

#endif
