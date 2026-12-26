// Standalone check of the watch's plain words (src/Bot/Debug/WatchWords.h, test tools TT25): each table row gives its
// sentence, an unknown row none, a repeat none, a player only the name, and every goal reason of the goal model has
// words (the files are read, so a new reason without words fails). Every decision word of the kinds target, walk,
// fight, recover, of an order's end and of a failed leg that the rules can write has a sentence (awareness AT2a: the
// word tables are walked). Run from the repository root.
#include <cstdint>
#include <fstream>
#include <iostream>
#include <regex>
#include <set>
#include <string>
#include <vector>

#include "AwarenessRules.h"
#include "FightShiftRules.h"
#include "GoalTypes.h"
#include "QuestOrderTypes.h"
#include "SteeringRules.h"
#include "TravelLegRules.h"
#include "WalkChoiceRules.h"
#include "WatchWords.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool condition, std::string const& name)
{
    if (condition)
    {
        ++passed;
        return;
    }

    ++failed;
    std::cout << "FAIL: " << name << "\n";
}

using WatchWords::Kind;
using WatchWords::Names;
using WatchWords::Row;

Row Make(Kind kind, std::string const& choice, std::string const& reason)
{
    Row row;
    row.kind = kind;
    row.choice = choice;
    row.reason = reason;
    return row;
}

void Says(Kind kind, std::string const& choice, std::string const& reason, Names const& names,
          std::string const& expected)
{
    std::string const said = WatchWords::Sentence(Make(kind, choice, reason), names);
    Check(said == expected, choice + " " + reason + ": \"" + said + "\", expected \"" + expected + "\"");
}

// The row says something, with no name and no number known
void Worded(Row const& row)
{
    Check(!WatchWords::Sentence(row, {}).empty(),
          "no sentence: kind " + std::to_string(static_cast<int>(row.kind)) + " " + row.choice + " " + row.reason);
}

void Worded(Kind kind, std::string const& choice, std::string const& reason) { Worded(Make(kind, choice, reason)); }

Row Numbered(Kind kind, std::string const& choice, std::string const& reason, float value,
             std::vector<std::pair<std::string, float>> alternatives = {})
{
    Row row = Make(kind, choice, reason);
    row.value = value;
    row.alternatives = std::move(alternatives);
    return row;
}

void Reads(Row const& row, Names const& names, std::string const& expected)
{
    std::string const said = WatchWords::Sentence(row, names);
    Check(said == expected, row.choice + " " + row.reason + ": \"" + said + "\", expected \"" + expected + "\"");
}

// The word tables of the rules, walked
void EveryWordHasASentence()
{
    namespace AR = AwarenessRules;

    // target: `left` for the reasons it is written with, the grind's and the order's waits and their end
    Worded(Kind::Target, "left", AR::Word(AR::TargetReason::Strong));
    Worded(Kind::Target, "left", AR::Word(AR::TargetReason::Many));
    for (AR::HoldAct const act : {AR::HoldAct::Wait, AR::HoldAct::Crowded})
        Worded(Kind::Target, AR::Word(act), "order");
    for (AR::PickAct const act : {AR::PickAct::Wait, AR::PickAct::Crowded})
        for (AR::TargetReason const reason : {AR::TargetReason::Strong, AR::TargetReason::Many})
            Worded(Kind::Target, AR::Word(act), AR::Word(reason));
    Worded(Kind::Target, "end", "order");
    Worded(Kind::Target, "grind", "value");
    Worded(Kind::Target, "grind", "plain");

    for (char const* why :
         {"flight", "sight", "vehicle", "already", "other", "nofight", "left_alone", "range", "immune"})
        Worded(Kind::Walk, "refused", why);
    // walk: its one answer, its attack and its hand-back (AV4a)
    Worded(Kind::Walk, "engaged", "wanted");
    using WalkAnswer = WalkChoiceRules::Answer;
    using WalkWhy = WalkChoiceRules::Why;
    for (int why = 0; why <= static_cast<int>(WalkWhy::Struck); ++why)
    {
        char const* const word = WalkChoiceRules::WordOf(static_cast<WalkWhy>(why));
        for (int answer = 1; answer <= static_cast<int>(WalkAnswer::GiveUp); ++answer)
            Worded(Kind::Walk, WalkChoiceRules::WordOf(static_cast<WalkAnswer>(answer)), word);
        Worded(Kind::Walk, "engaged", word);
        Worded(Kind::Walk, "back", word);
    }
    Reads(Numbered(Kind::Walk, "fight", "enters", 22.0f, {{"guid", 7.0f}, {"price", 14.0f}}),
          Names{"Young Forest Bear", "", "", ""},
          "Young Forest Bear is in my way, 22 yd away: fighting it, it takes about 14 s");
    Reads(Numbered(Kind::Walk, "fight", "one_by_one", 22.0f, {{"guid", 7.0f}, {"price", 14.0f}}),
          Names{"Kobold Miner", "", "", ""},
          "Kobold Miner and another are in my way, 22 yd away: fighting it first, it takes about 14 s");
    Reads(Numbered(Kind::Walk, "give_up", "struck", 0.0f), {}, "Giving this way up: I get no farther");
    // The attack door's line of sight (CombatTarget::InvalidCause, EngineRules::Refusal) says why, as `sight` does
    Reads(Numbered(Kind::Walk, "refused", "los", 40.0f), Names{"Young Forest Bear", "", "", ""},
          "Cannot attack Young Forest Bear from here: I cannot see it");
    for (char const* why : {"fight", "net", "taken", "arrived", "other_end"})
        Worded(Kind::Walk, "back", why);

    // shift: a lead's two kinds of ground, its ends
    for (FightShiftRules::Pass const pass : {FightShiftRules::Pass::Clear, FightShiftRules::Pass::Back})
        Worded(Kind::Shift, "lead", FightShiftRules::Word(pass));
    for (int end = 1; end < static_cast<int>(FightShiftRules::End::Count); ++end)
        Worded(Kind::Shift, "end", FightShiftRules::Word(static_cast<FightShiftRules::End>(end)));

    // fight: the verdicts with their moments and scopes, the flight's ends, its refusal and its danger
    for (AR::FightVerdict const verdict : {AR::FightVerdict::Stay, AR::FightVerdict::Leave})
        for (int why = 0; why < static_cast<int>(AR::FightWhy::Count); ++why)
            Worded(Kind::Fight, AR::Word(verdict), AR::Word(static_cast<AR::FightWhy>(why)));
    for (AR::FightScope const scope : {AR::FightScope::Player, AR::FightScope::Helped, AR::FightScope::Instance})
        Worded(Kind::Fight, "stay", AR::Word(scope));
    Check(WatchWords::Sentence(Make(Kind::Fight, "stay", AR::Word(AR::FightScope::Fled)), {}).empty(),
          "the take's own stay row says nothing");
    for (int end = 1; end < static_cast<int>(AR::FlightOutcome::Count); ++end)
        Worded(Kind::Fight, AR::Word(static_cast<AR::FlightOutcome>(end)), "flight");
    Row refused;
    Check(WatchWords::EventRow(WatchWords::Event::Retreat, "refused", refused), "a refused leave is a row");
    Worded(refused);
    for (int cause = 1; cause < static_cast<int>(AR::DangerCause::Count); ++cause)
    {
        Row row;
        Check(WatchWords::EventRow(WatchWords::Event::Retreat, "danger", row), "a danger is a row");
        row.reason = AR::Word(static_cast<AR::DangerCause>(cause));
        Worded(row);
        Check(!WatchWords::Find(WatchWords::DANGER_WORDS, row.reason).empty(), "danger without words: " + row.reason);
    }

    // recover: the begin by what began it, the ends
    for (int from = 1; from <= static_cast<int>(AR::RecoverFrom::Rise); ++from)
        Worded(Kind::Recover, "begin", AR::RecoverWord(static_cast<AR::RecoverFrom>(from)));
    for (int end = 1; end <= static_cast<int>(AR::RecoverEnd::Died); ++end)
        Worded(Kind::Recover, AR::RecoverWord(static_cast<AR::RecoverEnd>(end)), "reset");

    // an order's end: every word with every end
    for (int word = 0; word <= static_cast<int>(Planner::QuestOrderWord::Way); ++word)
        for (int end = 0; end <= static_cast<int>(Planner::QuestOrderEnd::Stall); ++end)
        {
            std::string const source =
                std::string(Planner::QuestOrderWordName(static_cast<Planner::QuestOrderWord>(word))) + ":" +
                Planner::QuestOrderEndName(static_cast<Planner::QuestOrderEnd>(end));
            Row row;
            Check(WatchWords::EventRow(WatchWords::Event::Order, source, row), "an order's end is a row: " + source);
            Worded(row);
        }

    // a failed leg: every reason has words
    for (int reason = 1; reason <= static_cast<int>(TravelLegs::FailReason::WayBlocked); ++reason)
    {
        Row row;
        std::string const source = TravelLegs::LegFailedSource(static_cast<TravelLegs::FailReason>(reason));
        Check(WatchWords::EventRow(WatchWords::Event::Travel, source, row), "a failed leg is a row: " + source);
        Worded(row);
        Check(!WatchWords::Find(WatchWords::LEG_WORDS, row.reason).empty(), "leg reason without words: " + row.reason);
    }
    Row other;
    Check(!WatchWords::EventRow(WatchWords::Event::Travel, "arrived", other), "an arrival is no row");
    Check(!WatchWords::EventRow(WatchWords::Event::Retreat, "take", other), "a take is no row");
}

// The sentences with their numbers and places
void Numbers()
{
    Names const bear{"Young Forest Bear", "", "", ""};
    Names const place{"", "", "", "Northshire Valley"};

    Reads(Numbered(Kind::Target, "left", "many", 2.4f, {{"ours", 1.5f}, {"others", 2.0f}, {"call", 475.0f}}), bear,
          "Left Young Forest Bear: with 2 others it is too strong for me (2.4 against 1.5)");
    Reads(Numbered(Kind::Target, "left", "strong", 2.4f, {{"ours", 1.5f}, {"others", 0.0f}}), bear,
          "Left Young Forest Bear: it is too strong for me (2.4 against 1.5)");
    // The grind's row has no `ours`: it names no creature and no numbers
    Reads(Numbered(Kind::Target, "left", "many", 2.4f, {{"careful", 1.0f}}), {},
          "Left a creature: with others it is too strong for me");
    Reads(Numbered(Kind::Shift, "lead", "clear", 12.0f, {{"call", 9.4f}, {"enemies", 1.0f}}), bear,
          "Leading the fight 12 yd away from Young Forest Bear: it must not join (it is 9 yd away)");
    Reads(Numbered(Kind::Shift, "lead", "back", 6.0f, {{"reach", 14.0f}}), bear,
          "Leading the fight 6 yd back the way I came: Young Forest Bear must not join");
    Reads(Numbered(Kind::Walk, "wait", "moves", 22.4f, {{"guid", 7.0f}}), bear,
          "Waiting for Young Forest Bear, 22 yd away");
    Reads(Numbered(Kind::Walk, "wait", "moves", 22.0f, {{"waited", 6.0f}, {"nosight", 4.0f}}), bear,
          "Waiting for Young Forest Bear, 22 yd away, 6 s so far, out of sight for 4 s");
    Reads(Numbered(Kind::Walk, "round", "free", 18.0f), bear, "Going round Young Forest Bear, 18 yd away");
    Reads(Numbered(Kind::Walk, "run_past", "passes", 18.0f, {{"guid", 7.0f}, {"health", 61.0f}}), bear,
          "Running past Young Forest Bear, 18 yd away");
    Reads(Numbered(Kind::Fight, "pass", "passing", 17.0f, {{"health", 55.0f}, {"chasers", 1.0f}}), bear,
          "Running on: Young Forest Bear noticed me");
    Reads(Numbered(Kind::Walk, "give_up", "waited_here", 18.0f), bear,
          "Giving this way up: waited long enough for Young Forest Bear");
    Reads(Numbered(Kind::Walk, "give_up", "stays_put", 18.0f), bear,
          "Giving this way up: Young Forest Bear is in it, 18 yd away, and no way leads round");
    Reads(Numbered(Kind::Walk, "refused", "sight", 18.0f), bear,
          "Cannot attack Young Forest Bear from here: I cannot see it");
    Reads(Numbered(Kind::Recover, "begin", "reset", 0.0f, {{"health", 41.6f}}), {},
          "Got away: recovering (health 42 %)");
    Reads(Numbered(Kind::Recover, "rested", "reset", 12.0f), {}, "Recovered after 12 s: going on");
    Reads(Numbered(Kind::Recover, "rested", "reset", 0.3f), {}, "Recovered: going on");

    Row row;
    WatchWords::EventRow(WatchWords::Event::Order, "field:danger", row);
    Reads(row, place, "Leaving Northshire Valley: too dangerous");
    WatchWords::EventRow(WatchWords::Event::Retreat, "danger", row);
    row.reason = "way_blocked";
    Reads(row, place, "Too dangerous in Northshire Valley: the way is blocked");
    WatchWords::EventRow(WatchWords::Event::Travel, "leg_failed:no_walk", row);
    Reads(row, {}, "Gave up part of the way: cannot walk there");

    // What the walk waits for, said by the idle line with the seconds it stands
    WatchWords::Standing standing;
    standing.awaits = WatchWords::Awaited(Numbered(Kind::Walk, "wait", "moves", 22.4f), bear);
    Check(WatchWords::Waiting(6, standing, "do quest") == "Waiting for 6 s: for Young Forest Bear, 22 yd away",
          "idle: the walk's creature");
    standing = {};
    standing.quest = "Kobold Camp Cleanup";
    Check(WatchWords::Waiting(2, standing, "do quest") == "Waiting for 2 s: do quest: Kobold Camp Cleanup",
          "idle: the quest");
    Check(WatchWords::Waiting(2, standing, "errands") == "Waiting for 2 s: errands", "idle: another status");
    standing.respawn = true;
    Check(
        WatchWords::Waiting(2, standing, "do quest") == "Waiting for 2 s: for a respawn, do quest: Kobold Camp Cleanup",
        "idle: a respawn names the quest");
}

// The goal reasons the model writes: the reason constants and every literal assigned to a reason, without the
// filters' words (an option dropped by them never reaches a goal row) and the offer's and replan's own words
std::set<std::string> GoalReasons(std::string const& path)
{
    std::set<std::string> const filters = {"nofight", "questing_only", "purpose",  "first_zone",
                                           "qgroup",  "company",       "left_area"};
    std::regex const assigns(R"((\b\w*REASON(_WORD)?|\breason)\s*\+?=[^=])");
    std::regex const quoted("\"([a-z0-9_]+)\"");
    std::set<std::string> words;
    std::ifstream file(path);
    std::string line;
    while (std::getline(file, line))
    {
        line = line.substr(0, line.find("//"));
        if (line.find("answer.reason") != std::string::npos || line.find("replan.reason") != std::string::npos ||
            !std::regex_search(line, assigns))
            continue;
        for (std::sregex_iterator it(line.begin(), line.end(), quoted), end; it != end; ++it)
        {
            std::string const word = (*it)[1];
            if (word.front() != '_' && !filters.count(word))
                words.insert(word);
        }
    }
    return words;
}
}  // namespace

int main()
{
    EveryWordHasASentence();
    Numbers();

    Names const all{"Kobold Vermin", "Gold Dust Exchange", "Gold Dust"};
    Names const kill{"Kobold Vermin", "Gold Dust Exchange", ""};
    Names const quest{"", "Gold Dust Exchange", ""};
    Names const none;

    // The plan's table, row by row
    Says(Kind::QuestExec, "attack", "creature", all,
         "Attacking Kobold Vermin: drops Gold Dust for \"Gold Dust Exchange\"");
    Says(Kind::QuestExec, "attack", "creature", kill, "Attacking Kobold Vermin: to kill for \"Gold Dust Exchange\"");
    Says(Kind::Target, "grind", "plain", Names{"Young Wolf", "", ""}, "Attacking Young Wolf: nothing better to do");
    Says(Kind::Target, "grind", "value", Names{"Young Wolf", "", ""}, "Attacking Young Wolf: useful for a quest");
    Says(Kind::QuestExec, "walk", "place", all, "Going to a place for \"Gold Dust Exchange\"");
    Says(Kind::QuestExec, "walk", "target", all, "Going to Kobold Vermin for \"Gold Dust Exchange\"");
    Says(Kind::QuestExec, "walk", "ender", all, "Going to hand in \"Gold Dust Exchange\"");
    Says(Kind::QuestExec, "object_used", "use", all, "Using Kobold Vermin for \"Gold Dust Exchange\"");
    Says(Kind::QuestExec, "object_used", "loot", quest, "Opening an object for \"Gold Dust Exchange\"");
    Says(Kind::QuestExec, "chest", "seen", none, "Opening a chest");
    Says(Kind::QuestExec, "explore_used", "trigger", quest, "Exploring for \"Gold Dust Exchange\"");
    Says(Kind::QuestExec, "use_pending", "use", quest, "Using a quest item for \"Gold Dust Exchange\"");
    Says(Kind::QuestUse, "item", "used", all, "Using Gold Dust on Kobold Vermin for \"Gold Dust Exchange\"");
    Says(Kind::QuestExec, "sit", "wait", quest, "Resting");

    // The first stop of a new quest route (planner PN4, PN.11): each kind, each tie word
    std::string const handIn = "New quest route: first to hand in \"Gold Dust Exchange\"";
    Says(Kind::QuestField, "first_hand_in", "none", quest, handIn);
    Says(Kind::QuestField, "first_take", "none", quest, "New quest route: first to take \"Gold Dust Exchange\"");
    Says(Kind::QuestField, "first_field", "none", quest, "New quest route: first to work on \"Gold Dust Exchange\"");
    std::pair<char const*, char const*> const ties[] = {
        {"at_hand", "it is right here"},    {"under_way", "already on the way"},
        {"begun", "already begun"},         {"need_train", "a trainer is there"},
        {"need_sell", "a vendor is there"}, {"need_repair", "a repairer is there"},
        {"need_shop", "a shop is there"},   {"yellow", "more quests to hand in"},
        {"walk", "it is nearest"},          {"draw", "it felt like it"}};
    for (auto const& [word, said] : ties)
        Says(Kind::QuestField, "first_hand_in", word, quest, handIn + ": " + said);
    Says(Kind::QuestField, "route", "ok", quest, "");
    Says(Kind::QuestField, "tie_service", "sell", quest, "");
    Says(Kind::Goal, "rest:0", "low_mana", none, "Resting: low mana");
    Says(Kind::Goal, "rest:0", "sick", none, "Resting: sick");
    Says(Kind::RpgStatus, "rest", "none_available", none, "Resting: nothing to do");
    Says(Kind::Goal, "errand:0", "craft", none, "Going to craft: materials are ready");
    Says(Kind::Goal, "errand:12", "bags_full", none, "Going on errands: bags are full");
    Says(Kind::Goal, "hearth:0", "bind_far", none, "Going home: the inn is far from here");
    Says(Kind::Goal, "guild_meet:31", "guild_meeting", none, "Going to the meeting of its guild");
    Says(Kind::Goal, "gather:7", "skill_up", none, "Going to gather: to raise a skill");
    Says(Kind::Trip, "start", "errands", none, "Travelling: errands");
    // The start row's first stop (PW10): a hand-in stop, an errand stop with no quest, a trip with only an area
    Names const stopNames{"Marshal Dughan", "Gold Dust Exchange", "", "Goldshire"};
    Names const stopWho{"William Pestle", "", "", "Goldshire"};
    Names const areaOnly{"", "", "", "Goldshire"};
    Reads(Numbered(Kind::Trip, "start", "errands", 0.0f, {{"area", 87}, {"entry", 240}, {"quest", 47}}), stopNames,
          "Going to Marshal Dughan in Goldshire to hand in \"Gold Dust Exchange\"");
    Reads(Numbered(Kind::Trip, "start", "errands", 0.0f, {{"area", 87}, {"entry", 1}}), stopWho,
          "Going to William Pestle in Goldshire");
    Reads(Numbered(Kind::Trip, "start", "errands", 0.0f, {{"area", 87}}), areaOnly, "Travelling to Goldshire: errands");
    Reads(Numbered(Kind::Trip, "start", "do gather", 0.0f, {{"area", 87}}), areaOnly,
          "Travelling to Goldshire: to gather");
    Reads(Numbered(Kind::Trip, "start", "inn", 0.0f, {{"area", 87}}), areaOnly, "Travelling to Goldshire: to an inn");
    // The kept order (MarkOrderKept): its quest, any order word
    Says(Kind::QuestField, "kept_first", "hand_in", quest, "Keeping to the route: next \"Gold Dust Exchange\"");
    Says(Kind::QuestField, "kept_working", "field", quest, "");
    Says(Kind::Trip, "start", "do gather", none, "Travelling: to gather");
    Says(Kind::Trip, "start", "inn", none, "Travelling: to an inn");
    Says(Kind::Trip, "start", "leave", none, "Travelling: away from danger");
    Says(Kind::Errand, "vendor", "bags_full", Names{"William Pestle", "", ""},
         "Going to William Pestle: bags are full");
    Says(Kind::Errand, "vendor", "repair_due", none, "Going to a vendor: gear is damaged");
    Says(Kind::Errand, "trainer", "train_due", none, "Going to a trainer: a new spell to learn");
    Says(Kind::Errand, "bank_deposit", "worth_it", none, "Going to the bank: worth the trip");
    Says(Kind::Errand, "mail", "worth_it", none, "Going to the mailbox: worth the trip");
    Says(Kind::Errand, "mail", "order_mail", none, "Going to the mailbox: a guildmate waits for it");
    Says(Kind::Errand, "guild_bank", "guild_bank", none,
         "Going to the guild bank: something to do there for the guild");
    Says(Kind::Errand, "guild_bank", "joined", all, "");
    Says(Kind::Errand, "auction", "worth_it", none, "Going to the auction house: worth the trip");
    Says(Kind::Errand, "turn_in", "worth_it", none, "Going to hand in a quest: worth the trip");
    Says(Kind::Trip, "abort", "no_route", none, "Giving up the way: no route");
    Says(Kind::Trip, "abort", "danger", none, "Giving up the way: too dangerous");
    Says(Kind::Trip, "abort", "timeout", none, "Giving up the way: took too long");
    Says(Kind::Fight, "leave", "open", none, "Leaving the fight: too many enemies");
    Says(Kind::Fight, "leave", "joined", none, "Leaving the fight: another enemy joined");
    Says(Kind::Fight, "leave", "hurt", none, "Leaving the fight: hurt");
    // AS29 (AS.42): the flight speaks its end; the take's own stay row (scope fled) says nothing
    Says(Kind::Fight, "stay", "fled", none, "");
    Says(Kind::Fight, "reset", "flight", none, "Got away");
    Says(Kind::Fight, "ground", "flight", none, "Turning to fight");
    Says(Kind::Fight, "bound", "flight", none, "Turning to fight");
    Says(Kind::Fight, "turned", "flight", none, "Turning to fight: the odds are better");
    Says(Kind::Fight, "died", "flight", none, "Died running away");
    Says(Kind::Fight, WatchWords::ATTACKED, "", Names{"Defias Thug", "", ""}, "Attacking Defias Thug: it attacked me");
    Says(Kind::Death, "corpse_run", "first_run", none, "Walking back to the body");
    Says(Kind::Death, "spirit_healer", "corpse_camped", none,
         "Reviving at the spirit healer: the body is watched by enemies");
    Says(Kind::Death, "wait", "player", none, "Waiting to revive");
    Says(Kind::Leave, "leave", "ground", none, "Leaving: too dangerous here");
    Says(Kind::Profession, "gather", "on_the_way", Names{"Copper Vein", "", ""},
         "Gathering Copper Vein: it is on the way");
    Says(Kind::Profession, "gather", "circuit", none, "Gathering: a gathering round");
    Says(Kind::Profession, "fish", "income", none, "Fishing: to earn money");
    Says(Kind::Profession, "craft", "sale", none, "Crafting: to sell");
    Says(Kind::Profession, "learn", "access", Names{"", "", "Mining"}, "Learning Mining");

    // Questing groups (WS.44): the join's members and figures, a member's own word of the newcomer, leave, end, share
    Row join = Make(Kind::QGroup, "join", "tap");
    join.alternatives = {{"alone", 0.41f}, {"shared", 0.62f}, {"step", 1.0f}};
    Names party;
    party.members = "Horto and Yurina";
    std::string said = WatchWords::Sentence(join, party);
    Check(said == "Grouping with Horto and Yurina: 0.62 a minute together, 0.41 alone", "join: " + said);
    said = WatchWords::Sentence(join, none);
    Check(said == "Grouping with others: 0.62 a minute together, 0.41 alone", "join without names: " + said);
    Says(Kind::QGroup, "joined", "tap", Names{"Horto", "", ""}, "Horto joined the group");
    Says(Kind::QGroup, "leave", "rule", none, "Leaving the group: better off alone");
    Says(Kind::QGroup, "leave", "activity", none, "Leaving the group: something else to do");
    Says(Kind::QGroup, "leave", "away", none, "Leaving the group: away too long");
    Says(Kind::QGroup, "stay", "rule", none, "");
    Says(Kind::QGroup, "refused", "gain", none, "");
    Says(Kind::QGroup, "end", "purpose_end", none, "The group ended");
    Says(Kind::Share, "given", "plan", quest, "Sharing \"Gold Dust Exchange\" with the group");
    Says(Kind::Share, "taken", "party", quest, "Taking the shared quest \"Gold Dust Exchange\"");
    Says(Kind::Share, "refused", "have", quest, "Not taking the shared quest \"Gold Dust Exchange\": already has it");

    // The line the watch says as it starts on a grouped bot (WS.67): the others by name, one other, nobody
    Check(WatchWords::GroupLine("Horto, Yurina and Bo") == "In a group with Horto, Yurina and Bo", "group line, three");
    Check(WatchWords::GroupLine("Horto") == "In a group with Horto", "group line, one other");
    Check(WatchWords::GroupLine("").empty(), "group line, alone says nothing");

    // A row that is not in the table says nothing
    Says(Kind::QuestExec, "hold", "object", all, "");
    Says(Kind::QuestExec, "pass_over", "gone", all, "");
    Says(Kind::QuestExec, "use_done", "use", all, "");
    Says(Kind::QuestUse, "item", "refused", all, "");
    Says(Kind::Target, "left", "strong", all, "Left Kobold Vermin: it is too strong for me");
    Says(Kind::Goal, "none:0", "no_options", all, "");
    Says(Kind::Goal, "skipped:questing_only", "questing_only", all, "");
    Says(Kind::Goal, "quest:30", "route", all, "");
    Says(Kind::Trip, "start", "do quest", all, "");
    Says(Kind::Trip, "start", "order", all, "");
    Says(Kind::Trip, "abort", "order", all, "");
    Says(Kind::Trip, "abort", "finished", all, "");
    Says(Kind::Trip, "walk_start", "leg", all, "");
    Says(Kind::Errand, "skip", "not_worth", all, "");
    Says(Kind::Errand, "mail", "detour", all, "");
    Says(Kind::Errand, "bank_deposit", "detour_not_worth", all, "");
    Says(Kind::Errand, "vendor", "vendor_drop", all, "");
    Says(Kind::Profession, "gather", "no_source", all, "");
    Says(Kind::Profession, "skip", "too_dangerous", all, "");
    Says(Kind::Profession, "estimate", "trip", all, "");
    Says(Kind::Leave, "wait", "no_place", all, "");
    Says(Kind::CombatAction, "attack", "creature", all, "");
    Check(!WatchWords::Listens(Kind::CombatAction), "the combat trace's rows are not kept");
    Check(WatchWords::Listens(Kind::QuestExec), "the quest executor's rows are kept");

    // Against a player the name and nothing more; a fight's leave names no one
    Names const player{"Garrosh", "Gold Dust Exchange", "Gold Dust"};
    Says(Kind::FightStart, "start", "enthusiasm", player, "Fighting Garrosh");
    Says(Kind::FightJoin, "join", "faction", player, "Fighting Garrosh");
    Says(Kind::Fight, WatchWords::ATTACKED_PLAYER, "", player, "Fighting Garrosh");
    Says(Kind::FightLeave, "leave", "fled", player, "");
    Says(Kind::FightStart, "start", "enthusiasm", none, "");

    // The same sentence as the last one is not said again; each bot has its own, forgotten with the watch
    WatchWords::Repeats repeats;
    Check(repeats.Takes(1, "Resting"), "a first sentence is said");
    Check(!repeats.Takes(1, "Resting"), "a repeat is not");
    Check(repeats.Takes(2, "Resting"), "another bot says it");
    Check(!repeats.Takes(1, ""), "no sentence is not said");
    Check(!repeats.Takes(1, "Resting"), "and does not forget the last one");
    Check(repeats.Takes(1, "Got away"), "a new sentence is said");
    Check(repeats.Takes(1, "Resting"), "and the old one again after it");
    repeats.Keep({2});
    Check(repeats.Takes(1, "Resting"), "a bot no longer watched is forgotten");
    Check(!repeats.Takes(2, "Resting"), "a watched one is not");

    // The idle line
    WatchWords::Standing standing;
    standing.rests = true;
    standing.lowMana = true;
    Check(WatchWords::Waiting(6, standing, "rest") == "Waiting for 6 s: resting, low mana", "idle: resting");
    standing = {};
    standing.plan = true;
    Check(WatchWords::Waiting(2, standing, "idle") == "Waiting for 2 s: for a plan", "idle: a plan");
    standing = {};
    standing.respawn = true;
    Check(WatchWords::Waiting(5, standing, "do quest") == "Waiting for 5 s: for a respawn", "idle: a respawn");

    // Every goal reason of the model has words
    std::set<std::string> reasons = GoalReasons("src/Ai/World/Rpg/GoalModel.h");
    for (char const* header : {"GoalTypes.h", "GoalSituation.h", "GoalOptions.h"})
    {
        std::set<std::string> const more = GoalReasons(std::string("src/Ai/World/Rpg/") + header);
        reasons.insert(more.begin(), more.end());
    }
    std::set<std::string> const classQuest = GoalReasons("src/Ai/World/Rpg/ClassQuestRules.h");
    reasons.insert(classQuest.begin(), classQuest.end());
    // The errand's words come from its purpose list
    using Planner::Goals::ErrandPurpose;
    for (int value = static_cast<int>(ErrandPurpose::None) + 1; value < static_cast<int>(ErrandPurpose::Count); ++value)
        reasons.insert(Planner::Goals::PurposeWord(static_cast<ErrandPurpose>(value)));
    reasons.insert(Planner::Goals::PurposeWord(ErrandPurpose::BagsFull, true));
    Check(reasons.size() >= 25, "the goal reasons are read: " + std::to_string(reasons.size()));
    Check(reasons.count("class_quest") && reasons.count("income") && reasons.count("bags_full"),
          "constants, locals and conditions are read");
    for (std::string const& reason : reasons)
        Check(!WatchWords::GoalWhy(reason).empty(), "goal reason without words: " + reason);
    Check(WatchWords::GoalWhy("class_quest_other_map") == "a class quest", "another map's reason");

    std::cout << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
