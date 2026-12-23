/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the circles' rules (living-conversation LC20d, BotCircleRules.h). Random streams of joins, repeated
// draws, deletes, written pasts and level-ups are searched for a broken invariant. The invariants are written here
// from LC.74 and LC.75, not taken from the header. Each mutant is the real draw on falsified input (or another end
// rule), and the same search must find it. "Two or three bots" has one exception: the last holder of a shared
// statement stays alone in its circle.
// Build (Git Bash, module root): clang-cl /std:c++20 /EHsc /W4 /WX /I src/Bot tests/bot-circle-selftest.cpp

#include <algorithm>
#include <cstdio>
#include <functional>
#include <map>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "BotCircleRules.h"
#include "BotStores.h"
#include "PopulationPolicySim.h"

namespace
{
using namespace CircleRules;

int passed = 0;
int failed = 0;

void Check(bool pass, std::string const& name)
{
    std::printf("%s %s\n", pass ? "PASS" : "FAIL", name.c_str());
    (pass ? passed : failed)++;
}

using Bots = std::vector<Bot>;
using Circles = std::vector<Circle>;
using DrawRule = std::function<Answer(Bot, Bots const&, Circles const&)>;
using EndRule = std::function<bool(std::size_t, bool)>;

constexpr uint8_t DWARF = 3;
constexpr uint8_t GNOME = 7;
constexpr uint8_t ORC = 2;
constexpr uint8_t TROLL = 8;
constexpr uint8_t DEATH_KNIGHT = 6;

bool IsHorde(uint8_t race) { return race == ORC || race == 5 || race == 6 || race == TROLL || race == 10; }

bool OneHome(uint8_t a, uint8_t b)
{
    auto pair = [&](uint8_t x, uint8_t y) { return (a == x && b == y) || (a == y && b == x); };
    return a == b || pair(DWARF, GNOME) || pair(ORC, TROLL);
}

bool IsKin(Kind kind) { return kind == Kind::Siblings || kind == Kind::Cousins || kind == Kind::Couple; }

struct World
{
    Bots bots;
    Circles circles;
    std::unordered_map<uint32_t, uint32_t> shared;  // guid -> the shared id of its statements
    uint32_t nextGuid = 1;
    uint32_t nextId = 1;
};

Bot* FindBot(World& world, uint32_t guid)
{
    auto const it =
        std::find_if(world.bots.begin(), world.bots.end(), [&](Bot const& bot) { return bot.Guid == guid; });
    return it == world.bots.end() ? nullptr : &*it;
}

Circle* CircleOf(World& world, uint32_t guid)
{
    for (Circle& circle : world.circles)
        for (Bot const& member : circle.Members)
            if (member.Guid == guid)
                return &circle;

    return nullptr;
}

// The circles hold their members' facts: a changed bot is copied there
void Refresh(World& world, Bot const& bot)
{
    for (Circle& circle : world.circles)
        for (Bot& member : circle.Members)
            if (member.Guid == bot.Guid)
                member = bot;
}

using Broken = std::set<std::string>;

void JudgeTie(Kind kind, Bot const& a, Bot const& b, Broken& broken)
{
    if (IsHorde(a.Race) != IsHorde(b.Race))
        broken.insert("two sides");
    if (!OneHome(a.Race, b.Race))
        broken.insert("two home lands");
    if (IsKin(kind) && a.Race != b.Race)
        broken.insert("kin of two races");
    if (kind == Kind::Couple && a.Female == b.Female)
        broken.insert("a couple of one sex");
    if (std::max(a.Level, b.Level) > std::min(a.Level, b.Level) + 10)
        broken.insert("over ten levels apart");
}

void JudgeDrawn(Bot const& bot, Broken& broken)
{
    if (bot.HasPast)
        broken.insert("a written past was drawn");
    if (bot.Class == DEATH_KNIGHT)
        broken.insert("a death knight was drawn");
}

// Judges an answer against the true world, then applies it
void Apply(World& world, Bot const& newcomer, Answer const& answer, Broken& broken)
{
    if (answer.What == Outcome::Nothing)
        return;

    JudgeDrawn(newcomer, broken);
    if (CircleOf(world, newcomer.Guid))
        broken.insert("a bot in two circles");

    if (answer.What == Outcome::NewCircle)
    {
        Bot const* const with = FindBot(world, answer.With);
        if (!with || with->Guid == newcomer.Guid)
        {
            broken.insert("no such partner");
            return;
        }

        JudgeDrawn(*with, broken);
        JudgeTie(answer.Of, newcomer, *with, broken);
        world.circles.push_back({world.nextId++, answer.Of, {*with, newcomer}});
        return;
    }

    for (Circle& circle : world.circles)
        if (circle.Id == answer.CircleId)
        {
            if (circle.Of != answer.Of && circle.Of != Kind::Couple)
                broken.insert("another kind than the circle's");
            for (Bot const& member : circle.Members)
            {
                JudgeTie(circle.Of, newcomer, member, broken);
                if (member.HasPast)
                    broken.insert("a place beside a written past");
            }

            circle.Members.push_back(newcomer);
            return;
        }

    broken.insert("no such circle");
}

void JudgeWorld(World const& world, Broken& broken)
{
    std::set<uint32_t> seen;
    std::map<uint32_t, uint32_t> circleOf;
    for (Circle const& circle : world.circles)
    {
        for (Bot const& member : circle.Members)
        {
            if (!seen.insert(member.Guid).second)
                broken.insert("a bot in two circles");
            circleOf[member.Guid] = circle.Id;
        }

        std::size_t const size = circle.Members.size();
        auto const held = size == 1 ? world.shared.find(circle.Members[0].Guid) : world.shared.end();
        bool const loneHolder = held != world.shared.end() && held->second == circle.Id;
        if ((size < 2 && !loneHolder) || size > 3)
            broken.insert("not two or three bots");
        if (circle.Of == Kind::Couple && size > 2)
            broken.insert("a couple of three");
    }

    for (auto const& [guid, id] : world.shared)
        if (auto const it = circleOf.find(guid); it == circleOf.end() || it->second != id)
            broken.insert("a holder of a shared statement lost its circle");
}

void Delete(World& world, std::size_t index, EndRule const& ends)
{
    uint32_t const guid = world.bots[index].Guid;
    world.bots[index] = world.bots.back();
    world.bots.pop_back();
    world.shared.erase(guid);
    for (Circle& circle : world.circles)
        std::erase_if(circle.Members, [&](Bot const& member) { return member.Guid == guid; });

    std::erase_if(world.circles,
                  [&](Circle const& circle)
                  {
                      auto const held =
                          circle.Members.empty() ? world.shared.end() : world.shared.find(circle.Members[0].Guid);
                      return ends(circle.Members.size(), held != world.shared.end() && held->second == circle.Id);
                  });
}

// The writer's work: a circle without a past gets shared statements, any other bot its own; a talk may also give a
// member of a circle a statement of its own first
void WritePast(World& world, Bot& bot, bool talk)
{
    if (bot.HasPast)
        return;

    Circle* const circle = CircleOf(world, bot.Guid);
    if (!circle || talk ||
        std::any_of(circle->Members.begin(), circle->Members.end(), [](Bot const& member) { return member.HasPast; }))
    {
        bot.HasPast = true;
        Refresh(world, bot);
        return;
    }

    for (Bot& member : circle->Members)
    {
        member.HasPast = true;
        world.shared[member.Guid] = circle->Id;
        FindBot(world, member.Guid)->HasPast = true;
    }
}

struct Stream
{
    uint32_t seed = 0;
    uint32_t bots = 0;        // the stream ends at this many bots
    uint32_t judgeEvery = 1;  // events between two looks at the whole world and at shuffled lists
};

std::vector<PopulationPolicy::StreamPair> const& Pairs()
{
    static std::vector<PopulationPolicy::StreamPair> const pairs = PopulationPolicy::StreamWotlkPairs();
    return pairs;
}

// Runs one stream up to its first broken invariant; returns the circles as text
std::string Run(Stream const& stream, DrawRule const& draw, EndRule const& ends, Broken& broken)
{
    std::mt19937 random(stream.seed);
    auto roll = [&](uint32_t bound) { return static_cast<uint32_t>(random() % bound); };
    World world;
    Broken found;
    for (uint32_t event = 0; world.bots.size() < stream.bots && found.empty(); ++event)
    {
        bool const look = event % stream.judgeEvery == 0;
        uint32_t const what = world.bots.empty() ? 0 : roll(100);
        std::size_t const index = world.bots.empty() ? 0 : roll(static_cast<uint32_t>(world.bots.size()));
        if (what < 70)
        {
            // A join, or (one in ten) a draw for a bot that is here already
            Bot newcomer;
            if (what < 63)
            {
                PopulationPolicy::StreamPair const& pair = Pairs()[roll(static_cast<uint32_t>(Pairs().size()))];
                newcomer = {world.nextGuid++, pair.race, pair.cls, roll(4) ? 1 : 1 + roll(80), roll(2) == 1, false};
                world.bots.push_back(newcomer);
            }
            else
                newcomer = world.bots[index];

            Answer const answer = draw(newcomer, world.bots, world.circles);
            if (look)
            {
                Bots bots = world.bots;
                Circles circles = world.circles;
                std::shuffle(bots.begin(), bots.end(), random);
                std::shuffle(circles.begin(), circles.end(), random);
                if (!(draw(newcomer, bots, circles) == answer))
                    found.insert("another answer to the same input");
            }

            Apply(world, newcomer, answer, found);
        }
        else if (what < 80)
            Delete(world, index, ends);
        else if (what < 88)
            WritePast(world, world.bots[index], roll(4) == 0);
        else
        {
            world.bots[index].Level = std::min(80u, world.bots[index].Level + roll(20));
            Refresh(world, world.bots[index]);
        }

        if (look)
            JudgeWorld(world, found);
    }

    if (found.empty())
        JudgeWorld(world, found);
    broken.insert(found.begin(), found.end());

    std::string text;
    for (Circle const& circle : world.circles)
    {
        text += std::to_string(circle.Id) + KindWord(circle.Of);
        for (Bot const& member : circle.Members)
            text += " " + std::to_string(member.Guid);
        text += "\n";
    }

    return text;
}

constexpr uint32_t STREAMS = 150;

Broken Search(DrawRule const& draw, EndRule const& ends)
{
    Broken broken;
    for (uint32_t seed = 1; seed <= STREAMS; ++seed)
        Run({seed, 20 + seed, 1}, draw, ends, broken);

    return broken;
}

std::string Text(Broken const& broken)
{
    std::string text;
    for (std::string const& name : broken)
        text += (text.empty() ? "" : ", ") + name;

    return text.empty() ? "nothing" : text;
}

void SearchRule()
{
    Broken const small = Search(&Draw, &Ends);
    Check(small.empty(), "small streams break nothing: " + Text(small));

    Broken large;
    std::string const first = Run({7, 10000, 500}, &Draw, &Ends, large);
    Check(large.empty() && !first.empty(), "a stream up to 10,000 bots breaks nothing: " + Text(large));

    Broken again;
    Check(Run({8, 2000, 100}, &Draw, &Ends, again) == Run({8, 2000, 100}, &Draw, &Ends, again) && again.empty(),
          "the same stream gives the same circles");
}

// The real draw on input that `change` falsified
DrawRule On(std::function<void(Bot&, Bots&, Circles&)> change)
{
    return [change](Bot newcomer, Bots bots, Circles circles)
    {
        change(newcomer, bots, circles);
        return Draw(newcomer, bots, circles);
    };
}

// The same, with a change of every bot; the newcomer's true facts are given with it
DrawRule OnEach(std::function<void(Bot&, Bot const&)> change)
{
    return On(
        [change](Bot& newcomer, Bots& bots, Circles& circles)
        {
            Bot const truth = newcomer;
            change(newcomer, truth);
            for (Bot& bot : bots)
                change(bot, truth);
            for (Circle& circle : circles)
                for (Bot& member : circle.Members)
                    change(member, truth);
        });
}

void Mutants()
{
    struct Mutant
    {
        char const* name;
        char const* breaks;
        DrawRule draw;
        EndRule ends = &Ends;
    };

    uint32_t calls = 0;
    std::vector<Mutant> const mutants = {
        {"draws bots of a circle", "a bot in two circles", On([](Bot&, Bots&, Circles& circles) { circles.clear(); })},
        {"gives a couple a third", "a couple of three",
         On(
             [](Bot&, Bots&, Circles& circles)
             {
                 for (Circle& circle : circles)
                     circle.Of = circle.Of == Kind::Couple ? Kind::Friends : circle.Of;
             })},
        {"gives three a fourth", "not two or three bots",
         On(
             [](Bot&, Bots&, Circles& circles)
             {
                 for (Circle& circle : circles)
                     if (circle.Members.size() == 3)
                         circle.Members.pop_back();
             })},
        {"forgets the sexes", "a couple of one sex",
         OnEach([](Bot& bot, Bot const& newcomer)
                { bot.Female = bot.Guid == newcomer.Guid ? newcomer.Female : !newcomer.Female; })},
        {"forgets the side", "two sides", OnEach([](Bot& bot, Bot const& newcomer) { bot.Race = newcomer.Race; })},
        {"forgets the home land", "two home lands",
         OnEach([](Bot& bot, Bot const& newcomer)
                { bot.Race = IsHorde(bot.Race) == IsHorde(newcomer.Race) ? newcomer.Race : bot.Race; })},
        {"forgets the race of kin", "kin of two races",
         OnEach([](Bot& bot, Bot const&)
                { bot.Race = bot.Race == GNOME   ? DWARF
                             : bot.Race == TROLL ? ORC
                                                 : bot.Race; })},
        {"forgets the levels", "over ten levels apart", OnEach([](Bot& bot, Bot const&) { bot.Level = 1; })},
        {"draws a written past", "a written past was drawn",
         On(
             [](Bot& newcomer, Bots& bots, Circles&)
             {
                 newcomer.HasPast = false;
                 for (Bot& bot : bots)
                     bot.HasPast = false;
             })},
        {"gives a place beside a written past", "a place beside a written past",
         On(
             [](Bot&, Bots&, Circles& circles)
             {
                 for (Circle& circle : circles)
                     for (Bot& member : circle.Members)
                         member.HasPast = false;
             })},
        {"draws death knights", "a death knight was drawn",
         OnEach([](Bot& bot, Bot const&) { bot.Class = bot.Class == DEATH_KNIGHT ? 1 : bot.Class; })},
        {"hangs on the list's order", "another answer to the same input",
         On([](Bot&, Bots& bots, Circles&) { bots.resize((bots.size() + 1) / 2); })},
        {"hangs on earlier draws", "another answer to the same input",
         On([&calls](Bot& newcomer, Bots&, Circles&) { newcomer.Guid += 1000000 * (++calls % 2); })},
        {"keeps a circle of one", "not two or three bots", &Draw, [](std::size_t left, bool) { return !left; }},
        {"ends the last holder's circle", "a holder of a shared statement lost its circle", &Draw,
         [](std::size_t left, bool) { return left < 2; }}};

    for (Mutant const& mutant : mutants)
    {
        Broken const broken = Search(mutant.draw, mutant.ends);
        Check(broken.contains(mutant.breaks),
              std::string("the search finds the mutant that ") + mutant.name + ": " + Text(broken));
    }
}

struct Shares
{
    double inCircle = 0.0;  // percent of the bots
    double three = 0.0;     // percent of the circles that may have three
    std::map<Kind, uint32_t> kinds;
    Broken broken;
};

// 5,000 joins at level 1, race and class in the level-1 stream's order, the sex from the seed
Shares JoinStream(uint32_t seed, DrawRule const& draw)
{
    using namespace PopulationPolicy;
    constexpr uint32_t JOINS = 5000;
    std::vector<StreamCell> const cells = StreamShares(StreamWotlkPairs());
    StreamCensus census = StreamCount({});
    std::mt19937 random(seed);
    World world;
    Shares shares;
    for (uint32_t i = 0; i < JOINS; ++i)
    {
        StreamCell const& cell = cells[StreamPick(cells, census, 0)];
        ++census.total;
        ++census.cells[StreamCellKey(cell.race, cell.cls)];
        Bot const newcomer = {seed * 100000 + i, cell.race, cell.cls, 1, random() % 2 == 1, false};
        world.bots.push_back(newcomer);
        Apply(world, newcomer, draw(newcomer, world.bots, world.circles), shares.broken);
    }

    JudgeWorld(world, shares.broken);
    uint32_t members = 0;
    uint32_t threes = 0;
    uint32_t mayBeThree = 0;
    for (Circle const& circle : world.circles)
    {
        members += static_cast<uint32_t>(circle.Members.size());
        ++shares.kinds[circle.Of];
        mayBeThree += circle.Of != Kind::Couple;
        threes += circle.Members.size() == 3;
    }

    shares.inCircle = 100.0 * members / JOINS;
    shares.three = mayBeThree ? 100.0 * threes / mayBeThree : 0.0;
    return shares;
}

bool SharesHold(Shares const& shares) { return shares.inCircle >= 28.0 && shares.inCircle <= 38.0; }

std::string Text(Shares const& shares)
{
    char text[96];
    std::snprintf(text, sizeof(text), "%.1f %% in a circle, %.1f %% of three;", shares.inCircle, shares.three);
    std::string out = text;
    for (auto const& [kind, count] : shares.kinds)
        out += std::string(" ") + KindWord(kind) + " " + std::to_string(count);

    return out;
}

void JoinShares()
{
    for (uint32_t seed = 1; seed <= 5; ++seed)
    {
        Shares const shares = JoinStream(seed, &Draw);
        Check(SharesHold(shares) && shares.kinds.size() == 5 && shares.three >= 18.0 && shares.three <= 32.0,
              "5,000 joins, seed " + std::to_string(seed) + ": " + Text(shares));
        Check(shares.broken.empty(), "they break nothing: " + Text(shares.broken));
    }

    Shares const half = JoinStream(1, [](Bot const& newcomer, Bots const& bots, Circles const& circles)
                                   { return newcomer.Guid % 2 ? Draw(newcomer, bots, circles) : Answer{}; });
    Check(!SharesHold(half), "the shares find the mutant that draws for every second bot: " + Text(half));

    Shares const peace = JoinStream(1,
                                    [](Bot const& newcomer, Bots const& bots, Circles const& circles)
                                    {
                                        Answer const answer = Draw(newcomer, bots, circles);
                                        return answer.Of == Kind::Rivals ? Answer{} : answer;
                                    });
    Check(peace.kinds.size() == 4, "the shares find the mutant without rivals: " + Text(peace));
}

void Words()
{
    bool same = true;
    for (std::size_t i = 0; i < KINDS.size(); ++i)
        same = same && KINDS[i].Of == static_cast<Kind>(i) && KindOf(KindWord(KINDS[i].Of)) == KINDS[i].Of &&
               KindOf(static_cast<uint8_t>(i)) == KINDS[i].Of;
    Check(same && !KindOf("enemies") && !KindOf(static_cast<uint8_t>(KINDS.size())), "kind words and codes round-trip");
}

// The console's set: the bots a circle of the kind may hold, whatever their levels and pasts
void Forms()
{
    Bot const man{1, DWARF, 1, 1, false, false};
    Bot const woman{2, DWARF, 1, 80, true, true};
    Bot const gnome{3, GNOME, 1, 1, true, false};
    Bot const orc{4, ORC, 1, 1, true, false};
    Bot const knight{5, DWARF, DEATH_KNIGHT, 80, true, false};
    Bot const third{6, DWARF, 1, 1, true, false};
    Check(MayForm(Kind::Couple, {man, woman}) && MayForm(Kind::Siblings, {man, woman, third}) &&
              MayForm(Kind::Friends, {man, woman, gnome}),
          "a set circle: levels far apart and a written past are no matter");
    Check(!MayForm(Kind::Couple, {woman, third}) && !MayForm(Kind::Couple, {man, woman, third}),
          "a set couple is one man and one woman");
    Check(!MayForm(Kind::Siblings, {man, gnome}) && !MayForm(Kind::Friends, {man, orc}) &&
              !MayForm(Kind::Friends, {man, woman, orc}),
          "a set circle keeps the race and the home land of its kind");
    Check(!MayForm(Kind::Friends, {man, knight}) && !MayForm(Kind::Friends, {man}) && !MayForm(Kind::Friends, {}) &&
              !MayForm(Kind::Friends, {man, man}) && !MayForm(Kind::Friends, {man, woman, gnome, third}),
          "a set circle has two or three different bots and no death knight");
}

void DeleteList()
{
    bool listed = false;
    for (BotRow const& row : BotRows)
        listed = listed || (row.db == BotRowDb::Playerbots && std::string_view(row.table) == "playerbots_bot_circle" &&
                            std::string_view(row.column) == "guid" && !row.byItem);
    Check(listed, "the circle table is on the delete list by guid");
}
}  // namespace

int main()
{
    Words();
    Forms();
    DeleteList();
    SearchRule();
    Mutants();
    JoinShares();
    std::printf("bot-circle selftest: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
