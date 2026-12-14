// Standalone check of the watch's plain words (src/Bot/Debug/WatchWords.h, test tools TT25): each table row gives its
// sentence, an unknown row none, a repeat none, a player only the name, and every goal reason of GoalModel.h has
// words (the files are read, so a new reason without words fails). Run from the repository root.
#include <cstdint>
#include <fstream>
#include <iostream>
#include <regex>
#include <set>
#include <string>
#include <vector>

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

// The goal reasons the model writes: the reason constants and every literal assigned to a reason, without the
// filters' words (an option dropped by them never reaches a goal row) and the offer's and replan's own words
std::set<std::string> GoalReasons(std::string const& path)
{
    std::set<std::string> const filters = {"nofight", "questing_only", "purpose", "first_zone"};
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
    Says(Kind::Goal, "gather:7", "skill_up", none, "Going to gather: to raise a skill");
    Says(Kind::Trip, "start", "errands", none, "Travelling: errands");
    Says(Kind::Trip, "start", "do gather", none, "Travelling: to gather");
    Says(Kind::Trip, "start", "inn", none, "Travelling: to an inn");
    Says(Kind::Trip, "start", "leave", none, "Travelling: away from danger");
    Says(Kind::Errand, "vendor", "bags_full", Names{"William Pestle", "", ""},
         "Going to William Pestle: bags are full");
    Says(Kind::Errand, "vendor", "repair_due", none, "Going to a vendor: gear is damaged");
    Says(Kind::Errand, "trainer", "train_due", none, "Going to a trainer: a new spell to learn");
    Says(Kind::Errand, "bank_deposit", "worth_it", none, "Going to the bank: worth the trip");
    Says(Kind::Errand, "mail", "worth_it", none, "Going to the mailbox: worth the trip");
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
    Says(Kind::Fight, "caught", "flight", none, "Turning to fight");
    Says(Kind::Fight, "bound", "flight", none, "Turning to fight");
    Says(Kind::Fight, "turned", "flight", none, "Turning to fight: the odds are better");
    Says(Kind::Fight, "died", "flight", none, "");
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

    // A row that is not in the table says nothing
    Says(Kind::QuestExec, "hold", "object", all, "");
    Says(Kind::QuestExec, "pass_over", "gone", all, "");
    Says(Kind::QuestExec, "use_done", "use", all, "");
    Says(Kind::QuestUse, "item", "refused", all, "");
    Says(Kind::Target, "left", "strong", all, "");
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
    std::set<std::string> const classQuest = GoalReasons("src/Ai/World/Rpg/ClassQuestRules.h");
    reasons.insert(classQuest.begin(), classQuest.end());
    Check(reasons.size() >= 25, "the goal reasons are read: " + std::to_string(reasons.size()));
    Check(reasons.count("class_quest") && reasons.count("income") && reasons.count("bags_full"),
          "constants, locals and conditions are read");
    for (std::string const& reason : reasons)
        Check(!WatchWords::GoalWhy(reason).empty(), "goal reason without words: " + reason);
    Check(WatchWords::GoalWhy("class_quest_other_map") == "a class quest", "another map's reason");

    std::cout << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
