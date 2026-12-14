/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_WATCHWORDS_H
#define _PLAYERBOT_WATCHWORDS_H

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "WorldLogTypes.h"

// The watch's plain words (test tools TT25, TT.4): what the watched bot does and why, from its decision rows.
// One table from a row (kind, choice, reason) to a sentence with slots; a row that is not in it says nothing.
// Game-free: the caller fills the names (BotWatch.cpp, on the world thread). tests/watch-words-selftest.cpp
namespace WatchWords
{
using Kind = WorldLogFormat::DecisionKind;

// The choices of a fight the bot did not choose: no decision row, the awareness hands the fact over (kind Fight)
constexpr char const* ATTACKED = "attacked";
constexpr char const* ATTACKED_PLAYER = "attacked_player";

// A decision row as the watch keeps it: copies, the row's own words end with the writer's call
struct Row
{
    Kind kind = Kind::RpgStatus;
    std::string choice;
    std::string reason;
    float value = 0.0f;
    std::uint32_t ref = 0;
    std::vector<std::pair<std::string, float>> alternatives;

    // The alternative of that word as an id (0: none)
    std::uint32_t Id(std::string_view word) const
    {
        for (auto const& [name, number] : alternatives)
            if (name == word)
                return static_cast<std::uint32_t>(number);
        return 0;
    }

    // The alternative of that word with two decimals (empty: none)
    std::string Figure(std::string_view word) const
    {
        for (auto const& [name, number] : alternatives)
        {
            if (name != word)
                continue;
            char text[32];
            std::snprintf(text, sizeof(text), "%.2f", number);
            return text;
        }
        return {};
    }
};

struct Names
{
    std::string who;        // a creature, object, NPC or player
    std::string quest;      // the quest's title
    std::string item;       // the item the creature drops for the quest (empty: to kill), or the item or spell used
    std::string members{};  // the others of the bot's group, "A, B and C"
};

// The words of a `why` slot
enum class Why : std::uint8_t
{
    None,
    Goal,    // the goal model's reasons (GoalModel.h)
    Errand,  // an errand trip's start reasons, else the goal's
    Abort,
    Death,
    Profession,
    Tie,    // a quest route's first stop (planner PN4): NodeRoute::TIE_WORDS, a need tie with its errand kind
    Leave,  // why a member leaves its questing group
    Share   // why a shared quest is not taken
};

using Word = std::pair<std::string_view, std::string_view>;

// Every goal reason of GoalModel.h but the filters' (the selftest reads the file)
constexpr Word GOAL_WORDS[] = {{"sick", "sick"},
                               {"sick_hearth", "sick, and the inn is safe"},
                               {"training", "new training is due"},
                               {"riding", "time to learn to ride"},
                               {"pet", "the pet needs seeing to"},
                               {"route", "on the quest route"},
                               {"route_far", "better quests farther away"},
                               {"class_quest", "a class quest"},
                               {"gold_short", "short of money"},
                               {"strength_gear", "better gear to buy"},
                               {"earn", "to earn what it lacks"},
                               {"grey_mobs", "the creatures here are too weak"},
                               {"xp", "good experience"},
                               {"skill_up", "to raise a skill"},
                               {"node", "something to gather nearby"},
                               {"interest", "likes it"},
                               {"variation", "a break from questing"},
                               {"use_soon", "needs it soon"},
                               {"income", "to earn money"},
                               {"bags_full", "bags are full"},
                               {"bags_full_vendor_near", "bags are full and a vendor is near"},
                               {"repair", "gear is damaged"},
                               {"stock", "supplies are running low"},
                               {"craft", "materials are ready"},
                               {"bag_worth_price", "a bigger bag is worth it"},
                               {"low_health", "low health"},
                               {"low_mana", "low mana"},
                               {"offer", "asked to join"},
                               {"joins", "joining others"},
                               {"gathering", "others are gathering"},
                               {"city", "to the city"},
                               {"quests", "my quests lead into a dungeon"},
                               {"bind_far", "the inn is far from here"},
                               {"home", "quests call me back here"},
                               {"capital", "the capital is a good home"},
                               {"elite_quest", "an elite quest it can take on"}};

constexpr Word ERRAND_WORDS[] = {{"repair_due", "gear is damaged"},
                                 {"stock_due", "supplies are low"},
                                 {"train_due", "a new spell to learn"},
                                 {"weapon_due", "a weapon skill to learn"},
                                 {"profession_due", "profession training"},
                                 {"ride_due", "time to learn to ride"},
                                 {"pet_swap", "swapping pets"},
                                 {"pet_due", "needs a pet"},
                                 {"worth_it", "worth the trip"}};

constexpr Word ABORT_WORDS[] = {
    {"no_route", "no route"}, {"danger", "too dangerous"},      {"timeout", "took too long"},
    {"stuck", "got stuck"},   {"interrupted", "interrupted"},   {"death", "died"},
    {"sick", "sick"},         {"no_walk", "cannot walk there"}, {"abandoned", "no longer wanted"}};

// A player holding the ghost (reason `player`) has no words: against a player the watch names only the opponent
constexpr Word DEATH_WORDS[] = {{"no_path", "no way to the body"},
                                {"corpse_runs_exhausted", "died too often"},
                                {"corpse_camped", "the body is watched by enemies"},
                                {"no_healer", "no spirit healer found"},
                                {"corpse_away", "the body is too far away"},
                                {"wait_ended", "waited long enough"},
                                {"no_clear_point", "nowhere safe to rise"},
                                {"deadly_ground", "too dangerous at the body"}};

constexpr Word PROFESSION_WORDS[] = {{"use_soon", "needs it soon"},
                                     {"held_recipe", "for a recipe it knows"},
                                     {"access", "to raise the skill"},
                                     {"income", "to earn money"},
                                     {"cheapest_point", "the cheapest skill point"},
                                     {"supply", "to stock up"},
                                     {"on_the_way", "it is on the way"},
                                     {"circuit", "a gathering round"},
                                     {"interest", "likes it"},
                                     {"sale", "to sell"}};

// `none` has no words: a route no tie decided names its first stop alone
constexpr Word TIE_WORDS_SAID[] = {{"at_hand", "it is right here"},    {"under_way", "already on the way"},
                                   {"begun", "already begun"},         {"need_train", "a trainer is there"},
                                   {"need_sell", "a vendor is there"}, {"need_repair", "a repairer is there"},
                                   {"need_shop", "a shop is there"},   {"yellow", "more quests to hand in"},
                                   {"walk", "it is nearest"},          {"draw", "it felt like it"}};

constexpr Word LEAVE_WORDS[] = {
    {"rule", "better off alone"}, {"activity", "something else to do"}, {"away", "away too long"}};

// The core's push checks and the quest log's rule (QuestGroupBoard's share rows)
constexpr Word SHARE_WORDS[] = {{"have", "already has it"},
                                {"finished", "already done"},
                                {"level", "wrong level"},
                                {"prerequisite", "an earlier quest is missing"},
                                {"cant_take", "cannot take it"},
                                {"log_full", "the quest log is full"},
                                {"busy", "busy with another offer"},
                                {"log_rule", "not worth a place in the log"}};

template <std::size_t N>
constexpr std::string_view Find(Word const (&words)[N], std::string_view word)
{
    for (Word const& entry : words)
        if (entry.first == word)
            return entry.second;
    return {};
}

// A goal reason's words; a place on another map (suffix _other_map) is said as the reason alone
inline std::string_view GoalWhy(std::string_view reason)
{
    constexpr std::string_view OTHER_MAP = "_other_map";
    if (reason.ends_with(OTHER_MAP))
        reason.remove_suffix(OTHER_MAP.size());
    return Find(GOAL_WORDS, reason);
}

inline std::string_view WhyWords(Why why, std::string_view reason)
{
    switch (why)
    {
        case Why::Goal:
            return GoalWhy(reason);
        case Why::Errand:
        {
            std::string_view const words = Find(ERRAND_WORDS, reason);
            return words.empty() ? GoalWhy(reason) : words;
        }
        case Why::Abort:
            return Find(ABORT_WORDS, reason);
        case Why::Death:
            return Find(DEATH_WORDS, reason);
        case Why::Profession:
            return Find(PROFESSION_WORDS, reason);
        case Why::Tie:
            return Find(TIE_WORDS_SAID, reason);
        case Why::Leave:
            return Find(LEAVE_WORDS, reason);
        case Why::Share:
            return Find(SHARE_WORDS, reason);
        default:
            return {};
    }
}

// One row of the table. choice: the row's choice (a goal's up to its ':'), empty = any; reason: empty = any. Slots
// of the text: {who}, {quest}, {item}, {why}, {members}, and the row's figures {shared}, {alone}; {who|word} says the
// word for an unknown name; {:why} is left out with its ": " for a reason without words. Any other unfilled slot passes
// on to the next row of the same key
struct Line
{
    Kind kind;
    std::string_view choice;
    std::string_view reason;
    std::string_view text;
    Why why = Why::None;
};

constexpr Line TABLE[] = {
    {Kind::QuestExec, "attack", "", "Attacking {who|a creature}: drops {item} for \"{quest}\""},
    {Kind::QuestExec, "attack", "", "Attacking {who|a creature}: to kill for \"{quest}\""},
    {Kind::QuestExec, "walk", "place", "Going to a place for \"{quest}\""},
    {Kind::QuestExec, "walk", "target", "Going to {who|a target} for \"{quest}\""},
    {Kind::QuestExec, "walk", "ender", "Going to hand in \"{quest}\""},
    {Kind::QuestExec, "object_used", "loot", "Opening {who|an object} for \"{quest}\""},
    {Kind::QuestExec, "object_used", "use", "Using {who|an object} for \"{quest}\""},
    {Kind::QuestExec, "chest", "seen", "Opening {who|a chest}"},
    {Kind::QuestExec, "use_pending", "", "Using a quest item on {who} for \"{quest}\""},
    {Kind::QuestExec, "use_pending", "", "Using a quest item for \"{quest}\""},
    {Kind::QuestExec, "explore_need", "", "Exploring for \"{quest}\""},
    {Kind::QuestExec, "explore_used", "", "Exploring for \"{quest}\""},
    {Kind::QuestExec, "talk_used", "", "Talking to {who|someone} for \"{quest}\""},
    {Kind::QuestExec, "sit", "", "Resting"},
    {Kind::QuestField, "first_hand_in", "", "New quest route: first to hand in \"{quest}\"{:why}", Why::Tie},
    {Kind::QuestField, "first_take", "", "New quest route: first to take \"{quest}\"{:why}", Why::Tie},
    {Kind::QuestField, "first_field", "", "New quest route: first to work on \"{quest}\"{:why}", Why::Tie},
    {Kind::QuestUse, "", "used", "Using {item|a quest item} on {who} for \"{quest}\""},
    {Kind::QuestUse, "", "used", "Using {item|a quest item} for \"{quest}\""},
    {Kind::Target, "grind", "value", "Attacking {who|a creature}: useful for a quest"},
    {Kind::Target, "grind", "plain", "Attacking {who|a creature}: nothing better to do"},
    {Kind::Goal, "rest", "", "Resting: {why}", Why::Goal},
    {Kind::Goal, "errand", "craft", "Going to craft: {why}", Why::Goal},
    {Kind::Goal, "errand", "", "Going on errands: {why}", Why::Goal},
    {Kind::Goal, "hearth", "", "Going home: {why}", Why::Goal},
    {Kind::Goal, "gather", "", "Going to gather: {why}", Why::Goal},
    {Kind::RpgStatus, "rest", "none_available", "Resting: nothing to do"},
    {Kind::RpgStatus, "rest", "fallback_stalled", "Resting: nothing to do"},
    {Kind::RpgStatus, "rest", "weights", "Resting"},
    {Kind::Trip, "start", "leave", "Travelling: away from danger"},
    {Kind::Trip, "start", "inn", "Travelling: to an inn"},
    {Kind::Trip, "start", "errands", "Travelling: errands"},
    {Kind::Trip, "start", "do gather", "Travelling: to gather"},
    {Kind::Trip, "start", "do fish", "Travelling: to fish"},
    {Kind::Trip, "start", "do join", "Travelling: to join others"},
    {Kind::Trip, "abort", "", "Giving up the way: {why}", Why::Abort},
    {Kind::Errand, "vendor", "", "Going to {who|a vendor}: {why}", Why::Errand},
    {Kind::Errand, "sell", "", "Going to {who|a vendor}: {why}", Why::Errand},
    {Kind::Errand, "shop", "", "Going to {who|a vendor}: {why}", Why::Errand},
    {Kind::Errand, "repair", "", "Going to {who|a vendor}: {why}", Why::Errand},
    {Kind::Errand, "buy_bag", "", "Going to {who|a vendor}: {why}", Why::Errand},
    {Kind::Errand, "trainer", "", "Going to {who|a trainer}: {why}", Why::Errand},
    {Kind::Errand, "train", "", "Going to {who|a trainer}: {why}", Why::Errand},
    {Kind::Errand, "ride", "", "Going to {who|a trainer}: {why}", Why::Errand},
    {Kind::Errand, "weapon", "", "Going to {who|a trainer}: {why}", Why::Errand},
    {Kind::Errand, "profession", "", "Going to {who|a trainer}: {why}", Why::Errand},
    {Kind::Errand, "turn_in", "", "Going to {who|hand in a quest}: {why}", Why::Errand},
    {Kind::Errand, "bank_withdraw", "", "Going to the bank: {why}", Why::Errand},
    {Kind::Errand, "bank_deposit", "", "Going to the bank: {why}", Why::Errand},
    {Kind::Errand, "mail", "", "Going to the mailbox: {why}", Why::Errand},
    {Kind::Errand, "auction", "", "Going to the auction house: {why}", Why::Errand},
    {Kind::Errand, "bind_hearth", "", "Going to an inn: {why}", Why::Errand},
    {Kind::Errand, "learn_flight", "", "Going on an errand: {why}", Why::Errand},
    {Kind::Errand, "tame", "", "Going on an errand: {why}", Why::Errand},
    {Kind::Errand, "stable", "", "Going on an errand: {why}", Why::Errand},
    {Kind::Errand, "craft", "", "Going on an errand: {why}", Why::Errand},
    {Kind::Fight, "leave", "open", "Leaving the fight: too many enemies"},
    {Kind::Fight, "leave", "joined", "Leaving the fight: another enemy joined"},
    {Kind::Fight, "leave", "hurt", "Leaving the fight: hurt"},
    // The flight's end (awareness AS29); the take's own stay row, scope fled, says nothing
    {Kind::Fight, "reset", "", "Got away"},
    {Kind::Fight, "caught", "", "Turning to fight"},
    {Kind::Fight, "bound", "", "Turning to fight"},
    {Kind::Fight, "turned", "", "Turning to fight: the odds are better"},
    {Kind::Fight, ATTACKED, "", "Attacking {who|an enemy}: it attacked me"},
    {Kind::Fight, ATTACKED_PLAYER, "", "Fighting {who}"},
    // fight_leave says nothing: its row names no one
    {Kind::FightStart, "", "", "Fighting {who}"},
    {Kind::FightJoin, "", "", "Fighting {who}"},
    {Kind::Death, "corpse_run", "", "Walking back to the body"},
    {Kind::Death, "corpse_walk", "", "Walking back to the body"},
    {Kind::Death, "healer_walk", "", "Walking to the spirit healer{:why}", Why::Death},
    {Kind::Death, "healer_wait", "", "Waiting for the spirit healer{:why}", Why::Death},
    {Kind::Death, "spirit_healer", "", "Reviving at the spirit healer{:why}", Why::Death},
    {Kind::Death, "self_release", "", "Releasing the spirit{:why}", Why::Death},
    {Kind::Death, "wait", "", "Waiting to revive{:why}", Why::Death},
    {Kind::Leave, "leave", "ground", "Leaving: too dangerous here"},
    {Kind::Leave, "leave", "row", "Leaving: died too often here"},
    {Kind::Leave, "hearth", "", "Going home: too dangerous here"},
    {Kind::Leave, "walk", "", "Walking away: too dangerous here"},
    {Kind::Leave, "done", "quiet", "Out of danger"},
    {Kind::Leave, "done", "away", "Out of danger"},
    {Kind::Leave, "done", "bound", "Out of danger"},
    {Kind::Profession, "gather", "", "Gathering {who}: {why}", Why::Profession},
    {Kind::Profession, "gather", "", "Gathering: {why}", Why::Profession},
    {Kind::Profession, "fish", "", "Fishing: {why}", Why::Profession},
    {Kind::Profession, "craft", "", "Crafting: {why}", Why::Profession},
    {Kind::Profession, "learn", "", "Learning {item|a skill}"},
    {Kind::Profession, "rank", "", "Learning {item|a skill}"},
    // Questing groups (WS.44): a refused ask and a stay say nothing. join: the newcomer's two rates
    {Kind::QGroup, "join", "", "Grouping with {members|others}: {shared} a minute together, {alone} alone"},
    {Kind::QGroup, "joined", "", "{who|Someone} joined the group"},
    {Kind::QGroup, "leave", "", "Leaving the group{:why}", Why::Leave},
    {Kind::QGroup, "end", "", "The group ended"},
    {Kind::Share, "given", "", "Sharing \"{quest}\" with the group"},
    {Kind::Share, "taken", "", "Taking the shared quest \"{quest}\""},
    {Kind::Share, "refused", "", "Not taking the shared quest \"{quest}\"{:why}", Why::Share},
};

// The kinds the table holds; any thread (the map threads drop the other rows before they copy one)
constexpr bool Listens(Kind kind)
{
    for (Line const& line : TABLE)
        if (line.kind == kind)
            return true;
    return false;
}

// The text with its slots filled; empty when one cannot be
inline std::string Fill(Line const& line, Row const& row, Names const& names)
{
    std::string out;
    std::string_view rest = line.text;
    while (!rest.empty())
    {
        std::size_t const open = rest.find('{');
        out += rest.substr(0, open);
        if (open == std::string_view::npos)
            break;
        std::size_t const close = rest.find('}', open);
        std::string_view slot = rest.substr(open + 1, close - open - 1);
        rest.remove_prefix(close + 1);

        bool const optional = !slot.empty() && slot.front() == ':';
        if (optional)
            slot.remove_prefix(1);
        std::string_view fallback;
        std::size_t const bar = slot.find('|');
        if (bar != std::string_view::npos)
        {
            fallback = slot.substr(bar + 1);
            slot = slot.substr(0, bar);
        }

        std::string const figure = slot == "shared" || slot == "alone" ? row.Figure(slot) : std::string();
        std::string_view value = slot == "who"                         ? std::string_view(names.who)
                                 : slot == "quest"                     ? std::string_view(names.quest)
                                 : slot == "item"                      ? std::string_view(names.item)
                                 : slot == "members"                   ? std::string_view(names.members)
                                 : slot == "shared" || slot == "alone" ? std::string_view(figure)
                                                                       : WhyWords(line.why, row.reason);
        if (value.empty())
            value = fallback;
        if (value.empty())
        {
            if (optional)
                continue;
            return {};
        }
        if (optional)
            out += ": ";
        out += value;
    }
    return out;
}

// The row's sentence; empty: the row says nothing
inline std::string Sentence(Row const& row, Names const& names)
{
    std::string_view choice = row.choice;
    if (row.kind == Kind::Goal)
        choice = choice.substr(0, choice.find(':'));
    for (Line const& line : TABLE)
    {
        if (line.kind != row.kind || (!line.choice.empty() && line.choice != choice) ||
            (!line.reason.empty() && line.reason != row.reason))
            continue;
        std::string sentence = Fill(line, row, names);
        if (!sentence.empty())
            return sentence;
    }
    return {};
}

// A bot's last sentence is not said again
class Repeats
{
public:
    // Whether the sentence is said (and then kept as the bot's last)
    bool Takes(std::uint32_t bot, std::string const& sentence)
    {
        if (sentence.empty())
            return false;
        std::string& last = _last[bot];
        if (last == sentence)
            return false;
        last = sentence;
        return true;
    }

    // Only the bots still watched keep their last sentence
    void Keep(std::vector<std::uint32_t> const& bots)
    {
        std::unordered_set<std::uint32_t> const kept(bots.begin(), bots.end());
        std::erase_if(_last, [&kept](auto const& entry) { return !kept.contains(entry.first); });
    }

private:
    std::unordered_map<std::uint32_t, std::string> _last;
};

// What a standing bot waits for
struct Standing
{
    bool plan = false;   // a plan is asked
    bool rests = false;  // its status or posture is a rest
    bool sick = false;   // resurrection sickness
    bool lowMana = false;
    bool lowHealth = false;
    bool respawn = false;  // its quest order waits where the node is empty
};

// The idle line of the chat, e.g. "Waiting for 6 s: resting, low mana"; status: the RPG status's word
inline std::string Waiting(std::uint32_t seconds, Standing const& standing, std::string_view status)
{
    std::string line = "Waiting for " + std::to_string(seconds) + " s: ";
    if (standing.plan)
        return line + "for a plan";
    if (standing.rests)
    {
        line += "resting";
        if (standing.sick)
            return line + ", sick";
        if (standing.lowMana)
            return line + ", low mana";
        return standing.lowHealth ? line + ", low health" : line;
    }
    if (standing.respawn)
        return line + "for a respawn";
    return line + std::string(status);
}
}  // namespace WatchWords

#endif
