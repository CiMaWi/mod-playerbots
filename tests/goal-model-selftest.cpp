/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the goal model (travel plan WT14, WT.21): the scenarios of GoalModelHarness.h on synthetic bots
// and places, each about the chosen goal and its reason, and the planner's route cost on a fixture graph
// (PlannerRouteCostHarness.h, planning WN1a) and candidates on every map (PlannerReachHarness.h, WN1b). The time per
// ranking is printed as information only. Questing-4 QU37: it prints the table of kinds first; `--rows <tsv> [--out
// <file>]` orders the world log's recorded goal rows (QU37a's classified export: the best, its reason and value, the
// alternatives, the `quest_field` route columns) by the order of kinds and prints the pairs of the best kind before
// and after, with counts and two examples each (the manifest's run takes no argument). Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/World/Rpg /I src/Mgr/Travel tests/goal-model-selftest.cpp

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "AssemblyRules.h"
#include "CraftQuestHarness.h"
#include "GoalDungeonHarness.h"
#include "GoalMeetHarness.h"
#include "GoalModelHarness.h"
#include "GoalObjectiveHarness.h"
#include "GoalOfferHarness.h"
#include "GoalRoute.h"
#include "GoalStrengthHarness.h"
#include "PlannerReachHarness.h"
#include "PlannerRouteCostHarness.h"
#include "goal-places-cases.h"

namespace
{
using Planner::Goals::GoalKind;
using Planner::Goals::KindPlace;
using Planner::Goals::KindPlaceOf;
using Planner::Goals::Option;
using Planner::Goals::TargetType;

Option Made(GoalKind kind, std::uint32_t target, TargetType type)
{
    Option option;
    option.kind = kind;
    option.target = target;
    option.targetType = type;
    return option;
}

// The table of kinds, one line per place, from options flagged as the builder flags them
void PrintTable()
{
    std::vector<std::pair<char const*, Option>> rows;
    Option forced = Made(GoalKind::SickWait, 0, TargetType::Default);
    forced.forced = true;
    rows.emplace_back("forced: a sick bot's rest, a test's joins, its purpose's meeting place, a bind", forced);
    Option due = Made(GoalKind::Errand, 0, TargetType::Default);
    due.level = Planner::Goals::NeedLevel::Pressing;
    rows.emplace_back("due: an option for a pressing or blocking need (repair, bags, a stop of its own)", due);
    rows.emplace_back("join: an assembly offer", Made(GoalKind::Join, 0, TargetType::Default));
    rows.emplace_back("guild_meet: its guild's meeting", Made(GoalKind::GuildMeet, 0, TargetType::Default));
    rows.emplace_back("errand: sell, craft", Made(GoalKind::Errand, 0, TargetType::Default));
    rows.emplace_back("buy_bag", Made(GoalKind::BuyBag, 0, TargetType::Default));
    rows.emplace_back("hearth: bind at a near inn", Made(GoalKind::Hearth, 0, TargetType::Default));
    rows.emplace_back("quest:camp: a lone trip to a class quest's giver", Made(GoalKind::Quest, 0, TargetType::Camp));
    Option carrier = Made(GoalKind::Quest, 0, TargetType::Route);
    carrier.bonus = 1.0f;
    rows.emplace_back("quest:route_0 that takes a class quest", carrier);
    Option strength = Made(GoalKind::Money, 0, TargetType::Node);
    strength.strength = true;
    rows.emplace_back("strength: the remedy Strength::Choose names at a checkpoint (SG7's buy trip, SG8's earning)",
                      strength);
    Option craft = Made(GoalKind::Quest, 0, TargetType::Camp);
    craft.craftQuest = true;
    rows.emplace_back("quest:camp, quest:step of the skill path's quest (WPC45b)", craft);
    rows.emplace_back("quest:route_0, quest:route_<node> (far)", Made(GoalKind::Quest, 0, TargetType::Route));
    rows.emplace_back("move_zone", Made(GoalKind::MoveZone, 0, TargetType::Camp));
    rows.emplace_back("travel", Made(GoalKind::TravelElsewhere, 0, TargetType::Default));
    rows.emplace_back("dungeon: the asker's party for its dungeon quests",
                      Made(GoalKind::Dungeon, 0, TargetType::Default));
    Option ownGather = Made(GoalKind::Gather, 0, TargetType::Default);
    ownGather.ownInterest = true;
    rows.emplace_back("gather, by a gathering profession", ownGather);
    Option ownFish = Made(GoalKind::Fish, 0, TargetType::Default);
    ownFish.ownInterest = true;
    rows.emplace_back("fish, by the fishing skill or the Fishing interest", ownFish);
    rows.emplace_back("gather", Made(GoalKind::Gather, 0, TargetType::Default));
    rows.emplace_back("fish", Made(GoalKind::Fish, 0, TargetType::Default));
    rows.emplace_back("grind", Made(GoalKind::Grind, 0, TargetType::Default));
    Option ownObjective = Made(GoalKind::Objective, 0, TargetType::Default);
    ownObjective.ownInterest = true;
    rows.emplace_back("objective, by a liking for a fight, an attack on the own side or a reward", ownObjective);
    rows.emplace_back("objective", Made(GoalKind::Objective, 0, TargetType::Default));
    Option questObjective = Made(GoalKind::Objective, 0, TargetType::Default);
    questObjective.reason = Objectives::REASON_QUEST;
    rows.emplace_back("objective: an area's quest", questObjective);
    Option fallback = Made(GoalKind::SickWait, 0, TargetType::Default);
    fallback.fallback = true;
    rows.emplace_back("rest: the sickness rest beside an option that passed the sick gate", fallback);
    std::stable_sort(rows.begin(), rows.end(),
                     [](auto const& a, auto const& b) { return KindPlaceOf(a.second) < KindPlaceOf(b.second); });
    for (auto const& [what, option] : rows)
    {
        KindPlace const place = KindPlaceOf(option);
        std::printf("table: %-11s %u  %s\n", Planner::Goals::TierWord(place.tier), static_cast<unsigned>(place.inner),
                    what);
    }
}

GoalKind KindOfWord(std::string_view word)
{
    for (std::size_t kind = 0; kind < Planner::Goals::KIND_WORDS.size(); ++kind)
        if (word == Planner::Goals::KIND_WORDS[kind])
            return static_cast<GoalKind>(kind);
    return GoalKind::None;
}

// `<kind>:<target>` or `<kind>:<type>_<target>`, an alternative with `=<value per minute>`
bool ParseChoice(std::string_view text, Option& option)
{
    std::size_t const colon = text.find(':');
    if (colon == std::string_view::npos)
        return false;
    option.kind = KindOfWord(text.substr(0, colon));
    std::string_view target = text.substr(colon + 1);
    std::size_t const equals = target.find('=');
    if (equals != std::string_view::npos)
    {
        option.valuePerMinute = std::strtof(std::string(target.substr(equals + 1)).c_str(), nullptr);
        target = target.substr(0, equals);
    }
    std::size_t const under = target.rfind('_');
    if (under != std::string_view::npos)
    {
        for (std::size_t type = 1; type < Planner::Goals::TARGET_WORDS.size(); ++type)
            if (target.substr(0, under) == Planner::Goals::TARGET_WORDS[type])
                option.targetType = static_cast<TargetType>(type);
        target = target.substr(under + 1);
    }
    option.target = static_cast<std::uint32_t>(std::strtoul(std::string(target).c_str(), nullptr, 10));
    return option.kind != GoalKind::None;
}

// QU37a's kinds of the best: the near, the far route and a class trip apart
std::string Label(Option const& option)
{
    if (option.kind == GoalKind::Quest && option.targetType == TargetType::Route)
        return option.target ? "quest_far" : "quest_near";
    if (option.kind == GoalKind::Quest && option.targetType == TargetType::Camp)
        return "quest_class_trip";
    return Planner::Goals::KindWord(option.kind);
}

std::vector<std::string> Split(std::string const& text, char separator)
{
    std::vector<std::string> parts;
    std::size_t start = 0;
    for (std::size_t at = text.find(separator); at != std::string::npos; at = text.find(separator, start))
    {
        parts.push_back(text.substr(start, at - start));
        start = at + 1;
    }
    parts.push_back(text.substr(start));
    return parts;
}

// The best's flags from its reason (GoalModel.h: a pressing repair or own stop, the sick rest, a test's or a purpose's
// join); the alternatives' flags are not logged, and none ranks above a best that has none
void MarkFlags(Option& best)
{
    using Planner::Goals::ErrandPurpose;
    for (ErrandPurpose const purpose : {ErrandPurpose::Repair, ErrandPurpose::Training, ErrandPurpose::Riding,
                                        ErrandPurpose::Pet, ErrandPurpose::Rune, ErrandPurpose::Charter})
        if (best.kind == GoalKind::Errand && best.reason == Planner::Goals::PurposeWord(purpose))
            best.level = Planner::Goals::NeedLevel::Pressing;
    if (best.kind == GoalKind::SickWait && best.reason == Planner::Goals::SICK_REASON)
        best.forced = true;
    if (best.kind == GoalKind::Join && (best.reason == "joins" || best.reason == "gathering" || best.reason == "city"))
        best.forced = true;
}

// The ranking before QU37 (5922783d's RankBefore): forced, due (NQ29: pressing), then the figure across every kind.
// Kept here only to order the logged rows the old way: a goal row's best is the goal taken, which is the running route
// where a plan without a moment replaced its order (world-log `goal`), not always the old ranking's first
bool FigureBefore(Option const& a, Option const& b)
{
    if (a.forced != b.forced)
        return a.forced;
    bool const aDue = a.level >= Planner::Goals::NeedLevel::Pressing;
    if (aDue != (b.level >= Planner::Goals::NeedLevel::Pressing))
        return aDue;
    if (a.valuePerMinute != b.valuePerMinute)
        return a.valuePerMinute > b.valuePerMinute;
    if (a.kind != b.kind)
        return a.kind < b.kind;
    if (a.target != b.target)
        return a.target < b.target;
    return a.targetType < b.targetType;
}

int Rerank(char const* in, char const* out)
{
    std::ifstream file(in);
    if (!file)
    {
        std::printf("rows: cannot read %s\n", in);
        return 2;
    }
    std::ofstream write;
    if (out)
        write.open(out);
    if (out && write)
        write << "instance\tsession\tbot\tt\tlogged\tbefore\tafter\tbefore_kind\tafter_kind\n";
    struct Pair
    {
        std::uint32_t count{0};
        std::vector<std::string> examples;
    };
    std::map<std::pair<std::string, std::string>, Pair> pairs;
    std::uint32_t rows = 0;
    std::uint32_t changed = 0;
    std::uint32_t added = 0;
    std::uint32_t kept = 0;
    std::string line;
    std::getline(file, line);  // the header
    while (std::getline(file, line))
    {
        std::vector<std::string> const fields = Split(line, '\t');
        Option best;
        if (fields.size() < 12 || !ParseChoice(fields[4], best))
            continue;
        best.reason = fields[6];
        best.valuePerMinute = std::strtof(fields[7].c_str(), nullptr);
        MarkFlags(best);
        std::vector<Option> options = {best};
        if (!fields[8].empty())
            for (std::string const& alt : Split(fields[8], ','))
            {
                Option option;
                if (!ParseChoice(alt, option))
                    continue;
                option.fallback = option.kind == GoalKind::SickWait && option.valuePerMinute <= 0.0f;  // the sick rest
                options.push_back(option);
            }
        // A route outside the logged four: its `quest_field option` row
        if (fields[9] == "0" && (!fields[10].empty() || !fields[11].empty()))
        {
            Option route = Made(GoalKind::Quest, fields[10].empty() ? 1 : 0, TargetType::Route);
            route.valuePerMinute = std::strtof((fields[10].empty() ? fields[11] : fields[10]).c_str(), nullptr);
            options.push_back(route);
            ++added;
        }
        std::vector<Option> before = options;
        std::stable_sort(before.begin(), before.end(), FigureBefore);
        std::vector<Option> after = options;
        std::stable_sort(after.begin(), after.end(), Planner::Goals::RankBefore);
        std::string const beforeKind = Label(before.front());
        std::string const afterKind = Label(after.front());
        std::string const beforeWord = Planner::Goals::ChoiceWord(before.front());
        std::string const afterWord = Planner::Goals::ChoiceWord(after.front());
        ++rows;
        if (afterWord != beforeWord)
            ++changed;
        if (beforeWord != fields[4])
            ++kept;
        Pair& pair = pairs[{beforeKind, afterKind}];
        ++pair.count;
        if (pair.examples.size() < 2)
            pair.examples.push_back(fields[0] + " bot " + fields[2] + " t " + fields[3] + ": " + fields[4] + "=" +
                                    fields[7] + " | " + fields[8] + ": " + beforeWord + " -> " + afterWord);
        if (out && write)
            write << fields[0] << '\t' << fields[1] << '\t' << fields[2] << '\t' << fields[3] << '\t' << fields[4]
                  << '\t' << beforeWord << '\t' << afterWord << '\t' << beforeKind << '\t' << afterKind << '\n';
    }
    std::printf(
        "rows: %u rows, %u with another first, %u with a quest route added from quest_field, %u whose logged "
        "goal is not the figure's first\n",
        rows, changed, added, kept);
    for (auto const& [kinds, pair] : pairs)
    {
        std::printf("pair\t%s\t%s\t%u\t%.1f %%", kinds.first.c_str(), kinds.second.c_str(), pair.count,
                    rows ? 100.0 * pair.count / rows : 0.0);
        for (std::string const& example : pair.examples)
            std::printf("\t%s", example.c_str());
        std::printf("\n");
    }
    return rows ? 0 : 1;
}
}  // namespace

// WPC44a: the snapshot's supplied quests reach the route's takes: the same items-only quest in the game's answer is a
// take need at its giver with its items held, and none without them
Planner::GoalHarness::Check SuppliedTake()
{
    using namespace Planner;
    constexpr std::uint32_t QUEST = 5283;
    constexpr std::uint32_t GIVER = 5164;
    Snapshot bot = GoalHarness::Bot(40, 0);
    QuestGather gather;
    QuestRecord quest;
    quest.id = QUEST;
    quest.level = 40;
    quest.xpBase = 1000;
    quest.objectives = {{ObjectiveKind::Item, 7937, 4, POI_FIRST_ITEM, {}}};
    gather.quests = {quest};
    QuestIndex index = QuestIndex::Build(std::move(gather));
    QuestPlace giver;
    giver.entry = GIVER;
    giver.mapId = bot.position.map;
    index.places = {giver};
    index.quests[0].givers = {0};
    QuestExec::MarkRefusals(index.quests);
    bot.takeable = {QUEST};
    auto const takes = [&]
    {
        GoalRoute::Listing listing;
        listing.pricing.level = bot.level;
        return QuestFields::TakeNeeds(index, GoalRoute::FactsOf(bot, listing), std::nullopt, bot.takeable,
                                      listing.pricing)
            .size();
    };
    std::size_t const without = takes();
    bot.supplied = {QUEST};
    std::size_t const with = takes();
    return {"WPC44a: an items-only quest is a take need only with its items held", without == 0 && with == 1,
            std::to_string(without) + " then " + std::to_string(with)};
}

int main(int argc, char** argv)
{
    char const* rows = nullptr;
    char const* out = nullptr;
    for (int i = 1; i + 1 < argc; i += 2)
    {
        std::string_view const option = argv[i];
        if (option == "--rows")
            rows = argv[i + 1];
        else if (option == "--out")
            out = argv[i + 1];
    }
    PrintTable();
    if (rows)
        return Rerank(rows, out);

    int passed = 0;
    int failed = 0;
    std::vector<Planner::GoalHarness::Check> checks = Planner::GoalHarness::SyntheticChecks();
    for (Planner::GoalHarness::Check& check : Planner::RouteCostHarness::RouteCostChecks())
        checks.push_back(std::move(check));
    for (Planner::GoalHarness::Check& check : Planner::ReachHarness::ReachChecks())
        checks.push_back(std::move(check));
    for (Planner::GoalHarness::Check& check : Planner::GoalHarness::OfferChecks())
        checks.push_back(std::move(check));
    for (Planner::GoalHarness::Check& check : Planner::GoalHarness::MeetChecks())
        checks.push_back(std::move(check));
    for (Planner::GoalHarness::Check& check : Planner::GoalHarness::StrengthChecks())
        checks.push_back(std::move(check));
    for (Planner::GoalHarness::Check& check : Planner::GoalHarness::DungeonChecks())
        checks.push_back(std::move(check));
    for (Planner::GoalHarness::Check& check : Planner::GoalHarness::ObjectiveChecks())
        checks.push_back(std::move(check));
    for (Planner::GoalHarness::Check& check : Planner::GoalHarness::PlacesChecks())
        checks.push_back(std::move(check));
    checks.push_back(SuppliedTake());
    for (Planner::GoalHarness::Check& check : Planner::GoalHarness::CraftQuestChecks())
        checks.push_back(std::move(check));
    // The model's copy of assembly's roles (GoalModel.h OfferRoleFits) agrees with the manager's (groups and guilds
    // WS12c), every purpose kind has a provider entry, and its Gathering number is the manager's (WS12d)
    bool rolesAgree =
        Planner::Goals::OFFER_SPEC_ROLES == AssemblyRules::SPEC_ROLES &&
        Planner::Goals::OFFER_ROLE_COUNT == AssemblyRules::ROLE_WORDS.size() &&
        Planner::Goals::OFFER_KINDS >= GroupPurposeRules::KIND_WORDS.size() &&
        Planner::Goals::PURPOSE_GATHERING == static_cast<std::uint8_t>(GroupPurposeRules::State::Gathering);
    for (std::uint8_t role = 0; role < Planner::Goals::OFFER_ROLE_COUNT; ++role)
        for (std::uint8_t roles = 0; roles < 16; ++roles)
            rolesAgree = rolesAgree && Planner::Goals::OfferRoleFits(role, roles) ==
                                           AssemblyRules::RolesFit(static_cast<AssemblyRules::Role>(role), roles);
    checks.push_back({"offers: the model's roles agree with assembly's", rolesAgree, ""});
    for (Planner::GoalHarness::Check const& check : checks)
    {
        std::printf("%s %s: %s\n", check.pass ? "PASS" : "FAIL", check.name.c_str(), check.text.c_str());
        (check.pass ? passed : failed)++;
    }
    std::printf("info: rank over 40 spots and 40 hubs %.1f us\n", Planner::GoalHarness::RankMicroseconds());
    std::printf("goal model selftest: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
