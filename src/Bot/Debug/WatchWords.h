/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_WATCHWORDS_H
#define _PLAYERBOT_WATCHWORDS_H

#include <cmath>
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
// The choices of the rows made from events (awareness AT2a, EventRow): no decision row says these
constexpr char const* ORDER_END = "order_end";    // kind QuestExec, reason the end's word
constexpr char const* DANGER = "danger";          // kind Fight, reason the cause's word
constexpr char const* REFUSED = "refused";        // kind Fight: a leave the forecast refused
constexpr char const* LEG_FAILED = "leg_failed";  // kind Trip, reason the failure's word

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

    // The alternative of that word (nullptr: none)
    float const* Alt(std::string_view word) const
    {
        for (auto const& [name, number] : alternatives)
            if (name == word)
                return &number;
        return nullptr;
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
    std::string place{};    // the area the bot is in
    std::string members{};  // the others of the bot's group, "A, B and C"
};

// The words of a `why` slot
enum class Why : std::uint8_t
{
    None,
    Goal,    // the goal model's reasons (GoalTypes.h)
    Errand,  // an errand trip's start reasons, else the goal's
    Abort,
    Death,
    Profession,
    Danger,   // why an order or a flight raised danger (AwarenessRules::DangerCause)
    Refused,  // why the walk's attack was refused
    Leg,      // why a leg of a trip failed (TravelLegs::FailReason)
    Tie,      // a quest route's first stop (planner PN4): NodeRoute::TIE_WORDS, a need tie with its errand kind
    Leave,    // why a member leaves its questing group
    Share     // why a shared quest is not taken
};

using Word = std::pair<std::string_view, std::string_view>;

// Every goal reason of the goal model but the filters' (the selftest reads its files)
constexpr Word GOAL_WORDS[] = {{"sick", "sick"},
                               {"sick_hearth", "sick, and the inn is safe"},
                               {"bound_hearth", "nothing to do here, home by the stone"},
                               {"training", "new training is due"},
                               {"riding", "time to learn to ride"},
                               {"pet", "the pet needs seeing to"},
                               {"rune", "a weapon needs its rune"},
                               {"charter", "business of a guild"},
                               {"order_mail", "a guildmate waits for it"},
                               {"guild_bank", "something to do there for the guild"},
                               {"guild_meeting", "its guild is meeting"},
                               {"route", "on the quest route"},
                               {"route_far", "better quests farther away"},
                               {"class_quest", "a class quest"},
                               {"craft_quest", "a quest for its profession"},
                               {"gold_short", "short of money"},
                               {"strength_gear", "better gear to buy"},
                               {"earn", "to earn what it lacks"},
                               {"grey_mobs", "the creatures here are too weak"},
                               {"xp", "good experience"},
                               {"skill_up", "to raise a skill"},
                               {"node", "something to gather nearby"},
                               {"interest", "likes it"},
                               {"variation", "a break from questing"},
                               {"session", "to catch up on a profession"},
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
                               {"gear", "my gear needs a dungeon"},
                               {"bind_far", "the inn is far from here"},
                               {"home", "quests call me back here"},
                               {"capital", "the capital is a good home"},
                               {"elite_quest", "an elite quest it can take on"},
                               {"quest", "a quest of the area"},
                               {"reward", "for honor and rewards"},
                               {"defend", "to defend what is ours"},
                               {"pleasure", "in the mood for a fight"}};

constexpr Word ERRAND_WORDS[] = {{"repair_due", "gear is damaged"},
                                 {"stock_due", "supplies are low"},
                                 {"train_due", "a new spell to learn"},
                                 {"weapon_due", "a weapon skill to learn"},
                                 {"profession_due", "profession training"},
                                 {"ride_due", "time to learn to ride"},
                                 {"pet_swap", "swapping pets"},
                                 {"pet_due", "needs a pet"},
                                 {"charter_due", "business of a guild"},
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
                                     {"sale", "to sell"},
                                     {"taught", "learned at the trainer"},
                                     {"killed", "for a material it lacks"}};

constexpr Word DANGER_WORDS[] = {{"no_target", "nothing here I could take"},
                                 {"wait_out", "the place did not clear"},
                                 {"fled_twice", "I had to run twice"},
                                 {"way_blocked", "the way is blocked"}};

constexpr Word REFUSED_WORDS[] = {{"sight", "I cannot see it"},
                                  {"unseen", "I cannot see it"},
                                  {"los", "I cannot see it"},
                                  {"beyond_sight", "it is too far to see"},
                                  {"evading", "it is running home"},
                                  {"tapped", "another has claimed it"},
                                  {"flight", "I am flying"},
                                  {"vehicle", "I am in a vehicle"},
                                  {"already", "I am at it already"},
                                  {"cc", "it is held by crowd control"},
                                  {"immune", "it cannot be hurt"},
                                  {"untargetable", "it cannot be targeted"},
                                  {"dead", "it is dead"},
                                  {"nofight", "I start no fight"},
                                  {"left_alone", "I leave it alone"},
                                  {"range", "it is too far away"}};

constexpr Word LEG_WORDS[] = {{"timeout", "took too long"},
                              {"wrong_map", "on the wrong map"},
                              {"stuck", "got stuck"},
                              {"portal", "the portal is not there"},
                              {"fare", "cannot pay the fare"},
                              {"landing", "landed in the wrong place"},
                              {"unsupported", "cannot travel that way"},
                              {"no_answer", "no route answer"},
                              {"no_route", "no route"},
                              {"taxi", "the flight path failed"},
                              {"hearth", "the hearthstone failed"},
                              {"off_mesh", "off the walkable ground"},
                              {"death", "died too often"},
                              {"transport_lost", "lost the ship"},
                              {"no_exit", "could not get off"},
                              {"takeoff", "could not take off"},
                              {"no_path", "no path"},
                              {"no_walk", "cannot walk there"},
                              {"no_crossing", "no way across"},
                              {"crossing_failed", "could not board"},
                              {"teleport", "the teleport failed"},
                              {"moved", "teleported astray"},
                              {"no_arrival", "the portal led nowhere"},
                              {"way_blocked", "the way is blocked"},
                              {"portal_refused", "the door refused me"},
                              {"dive_blocked", "no way through the water"},
                              {"dive_deep", "too deep for one breath"},
                              {"no_water", "cannot swim there"}};

// `none` has no words: a route no tie decided names its first stop alone
constexpr Word TIE_WORDS_SAID[] = {
    {"at_hand", "it is right here"},      {"under_way", "already on the way"},   {"begun", "already begun"},
    {"need_train", "a trainer is there"}, {"need_sell", "a vendor is there"},    {"need_repair", "a repairer is there"},
    {"need_shop", "a shop is there"},     {"yellow", "more quests to hand in"},  {"walk", "it is nearest"},
    {"draw", "it felt like it"},          {"own_area", "still work around here"}};

constexpr Word LEAVE_WORDS[] = {{"rule", "better off alone"},
                                {"activity", "something else to do"},
                                {"away", "away too long"},
                                {"apart", "off to another continent"}};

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
    // An order the record of failed attempts refuses (GoTo::REFUSED_PREFIX, pathing-2 PB18)
    if (reason.starts_with("refused:"))
        return "tried before, waits";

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
        case Why::Danger:
            return Find(DANGER_WORDS, reason);
        case Why::Refused:
            return Find(REFUSED_WORDS, reason);
        case Why::Leg:
            return Find(LEG_WORDS, reason);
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
// of the text: {who}, {quest}, {item}, {place}, {members}, {why}, the row's numbers: {#name} whole, {~name} with one
// decimal, name `value` or an alternative's word, and its figures {shared}, {alone} with two decimals. {who|word} says
// the word for an unknown name; {:why} is left out with its ": " for a reason without words; a part in [ ] is left out
// when a slot in it is unfilled or a whole number in it is 0. Any other unfilled slot passes on to the next row of the
// same key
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
    {Kind::QuestExec, "wait_party", "wait", "Waiting for the others before the fight[: {#value} not here yet]"},
    {Kind::QuestExec, "wait_party", "away", "Going on without the ones not here"},
    {Kind::QuestExec, "spot", "move", "Moving on to where there is more to do"},
    {Kind::QuestField, "first_hand_in", "", "New quest route: first to hand in \"{quest}\"{:why}", Why::Tie},
    {Kind::QuestField, "first_take", "", "New quest route: first to take \"{quest}\"{:why}", Why::Tie},
    {Kind::QuestField, "first_field", "", "New quest route: first to work on \"{quest}\"{:why}", Why::Tie},
    {Kind::QuestField, "kept_first", "", "Keeping to the route: next \"{quest}\""},
    {Kind::QuestField, "spawn_wait", "", "Waiting here for \"{quest}\": it respawns in about {#value} s"},
    {Kind::QuestField, "spawn_hold", "", "Doing other things: \"{quest}\" respawns in about {#value} s"},
    {Kind::QuestUse, "", "used", "Using {item|a quest item} on {who} for \"{quest}\""},
    {Kind::QuestUse, "", "used", "Using {item|a quest item} for \"{quest}\""},
    {Kind::Target, "grind", "value", "Attacking {who|a creature}: useful for a quest"},
    {Kind::Target, "grind", "plain", "Attacking {who|a creature}: nothing better to do"},
    {Kind::Goal, "rest", "", "Resting: {why}", Why::Goal},
    {Kind::Goal, "errand", "craft", "Going to craft: {why}", Why::Goal},
    {Kind::Goal, "errand", "", "Going on errands: {why}", Why::Goal},
    {Kind::Goal, "hearth", "", "Going home: {why}", Why::Goal},
    {Kind::Goal, "gather", "", "Going to gather: {why}", Why::Goal},
    {Kind::Goal, "guild_meet", "", "Going to the meeting of its guild"},
    {Kind::RpgStatus, "rest", "none_available", "Resting: nothing to do"},
    {Kind::RpgStatus, "rest", "fallback_stalled", "Resting: nothing to do"},
    {Kind::RpgStatus, "rest", "weights", "Resting"},
    // The start row names its first stop when it carries one (PW10: `area`, for errands also `entry` and `quest`)
    {Kind::Trip, "start", "leave", "Travelling to {place}: away from danger"},
    {Kind::Trip, "start", "leave", "Travelling: away from danger"},
    {Kind::Trip, "start", "inn", "Travelling to {place}: to an inn"},
    {Kind::Trip, "start", "inn", "Travelling: to an inn"},
    {Kind::Trip, "start", "errands", "Going to {who} in {place} to hand in \"{quest}\""},
    {Kind::Trip, "start", "errands", "Going to {who} in {place}"},
    {Kind::Trip, "start", "errands", "Travelling to {place}: errands"},
    {Kind::Trip, "start", "errands", "Travelling: errands"},
    {Kind::Trip, "start", "do gather", "Travelling to {place}: to gather"},
    {Kind::Trip, "start", "do gather", "Travelling: to gather"},
    {Kind::Trip, "start", "do fish", "Travelling to {place}: to fish"},
    {Kind::Trip, "start", "do fish", "Travelling: to fish"},
    {Kind::Trip, "start", "do join", "Travelling to {place}: to join others"},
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
    {Kind::Errand, "charter", "", "Going to the guild master: {why}", Why::Errand},
    {Kind::Errand, "guild_bank", "", "Going to the guild bank: {why}", Why::Errand},
    {Kind::Fight, "leave", "open", "Leaving the fight: too many enemies"},
    {Kind::Fight, "leave", "joined", "Leaving the fight: another enemy joined"},
    {Kind::Fight, "leave", "hurt", "Leaving the fight: hurt"},
    {Kind::Fight, "leave", "fewer", "Leaving the fight: still too much for me"},
    {Kind::Fight, "leave", "acts", "Leaving the fight: an enemy is back in it"},
    {Kind::Fight, "leave", "mate", "Leaving the fight: one of us is out of it"},
    // A stay after a leave; the take's own stay row, scope fled, says nothing
    {Kind::Fight, "stay", "open", "Staying in the fight after all"},
    {Kind::Fight, "stay", "joined", "Staying in the fight after all"},
    {Kind::Fight, "stay", "hurt", "Staying in the fight after all"},
    {Kind::Fight, "stay", "fewer", "Staying in the fight: fewer enemies now"},
    {Kind::Fight, "stay", "acts", "Staying in the fight after all"},
    {Kind::Fight, "stay", "mate", "Staying in the fight after all"},
    // AT5a: a leave that waits for the kill of the bot's target
    {Kind::Fight, "stay", "finishing", "Staying in the fight: this one is about to fall"},
    {Kind::Fight, "stay", "helped", "Staying in the fight: I am not alone"},
    {Kind::Fight, "stay", "player", "Staying in the fight"},
    {Kind::Fight, "stay", "instance", "Staying in the fight"},
    {Kind::Fight, REFUSED, "", "Staying in the fight: running away would not save me"},
    {Kind::Fight, DANGER, "", "Too dangerous in {place|this place}{:why}", Why::Danger},
    // The flight's end (awareness AS29)
    {Kind::Fight, "reset", "", "Got away"},
    // A creature noticed a bot that runs past (awareness-supervised AV6b); a refused run past is told as its attack
    {Kind::Fight, "pass", "passing", "Running on: {who|a creature} noticed me"},
    {Kind::Fight, "ground", "", "Turning to fight"},
    {Kind::Fight, "bound", "", "Turning to fight"},
    {Kind::Fight, "spot", "", "Turning to fight"},
    {Kind::Fight, "turned", "", "Turning to fight: the odds are better"},
    {Kind::Fight, "died", "flight", "Died running away"},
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
    {Kind::Leave, "leave", "player", "Leaving: an enemy player is near"},
    {Kind::Leave, "stay", "nowhere", "Staying: nothing to do elsewhere"},
    {Kind::Leave, "hearth", "", "Going home: too dangerous here"},
    {Kind::Leave, "walk", "", "Walking away: too dangerous here"},
    {Kind::Leave, "done", "quiet", "Out of danger"},
    {Kind::Leave, "done", "away", "Out of danger"},
    {Kind::Leave, "done", "bound", "Out of danger"},
    {Kind::Leave, "done", "clear", "Out of danger"},
    {Kind::Profession, "gather", "", "Gathering {who}: {why}", Why::Profession},
    {Kind::Profession, "gather", "", "Gathering: {why}", Why::Profession},
    {Kind::Profession, "fish", "", "Fishing: {why}", Why::Profession},
    {Kind::Profession, "craft", "", "Crafting: {why}", Why::Profession},
    {Kind::Profession, "learn", "", "Learning {item|a skill}"},
    {Kind::Profession, "rank", "", "Learning {item|a skill}"},
    // A target left (awareness AT2a): the grind's row has no `ours`, so it names no creature and no numbers
    {Kind::Target, "left", "strong", "Left {who|a creature}: it is too strong for me[ ({~value} against {~ours})]"},
    {Kind::Target, "left", "many",
     "Left {who|a creature}: with [{#others} ]others it is too strong for me[ ({~value} against {~ours})]"},
    {Kind::Target, "left", "town", "Left {who|a creature}: it is one of the other side's people"},
    {Kind::Target, "wait", "order", "Waiting for this place to clear"},
    {Kind::Target, "wait", "", "Waiting for the creatures here to clear"},
    {Kind::Target, "crowded", "", "Too crowded here: giving this place up"},
    {Kind::Target, "end", "", "Done waiting here[ after {#value} s]"},
    // The walk's answers about a creature with attention
    {Kind::Walk, "wait", "cut_short", "Looking for a way past {who|a creature}, {#value} yd away"},
    {Kind::Walk, "wait", "unit_shut", "Waiting for a safe way to the one I follow[: {who} is near, {#value} yd away]"},
    {Kind::Walk, "wait", "",
     "Waiting for {who|a creature}, {#value} yd away[, {#waited} s so far][, out of sight for {#nosight} s]"},
    {Kind::Walk, "round", "", "Going round {who|a creature}, {#value} yd away"},
    {Kind::Walk, "fight", "",
     "{who|A creature} is in my way, {#value} yd away: fighting it[, it takes about {#price} s]"},
    {Kind::Walk, "run_past", "", "Running past {who|a creature}, {#value} yd away"},
    {Kind::Walk, "on", "", "Walking on to the one I follow[, past {who}]"},
    {Kind::Walk, "give_up", "stays_put",
     "Giving this way up: {who|a creature} is in it, {#value} yd away, and no way leads round"},
    {Kind::Walk, "give_up", "ground", "Giving this way up: the ground does not lead on"},
    {Kind::Walk, "give_up", "waited_all", "Giving this way up: waited long enough for {who|a creature}"},
    {Kind::Walk, "give_up", "", "Giving this way up: I get no farther[ with {who} about]"},
    {Kind::Walk, "engaged", "", "Attacking {who|a creature}: it is on my way"},
    {Kind::Walk, "chosen", "no_sight",
     "{who|A creature} is on my way, {#value} yd away: I attack it as soon as I see it"},
    {Kind::Walk, "chosen", "far", "{who|A creature} is on my way, {#value} yd away: I attack it once it is in reach"},
    {Kind::Walk, REFUSED, "", "Cannot attack {who|a creature} from here{:why}", Why::Refused},
    {Kind::Walk, "back", "", "Back on my way"},
    // The fight led away from a creature that is not in it
    {Kind::Shift, "lead", "clear",
     "Leading the fight {#value} yd away from {who|a creature}: it must not join[ (it is {#call} yd away)]"},
    {Kind::Shift, "lead", "back",
     "Leading the fight {#value} yd back the way I came: {who|a creature} must not join[ (it is {#call} yd away)]"},
    {Kind::Shift, "end", "arrived", "Far enough from {who|the creature}: fighting on here"},
    {Kind::Shift, "end", "cause_joined", "{who|The creature} has joined the fight"},
    {Kind::Shift, "end", "", "Fighting on here"},
    // Recovery after a flight or a rise
    {Kind::Recover, "begin", "reset", "Got away: recovering[ (health {#health} %)]"},
    {Kind::Recover, "begin", "rise", "Back on my feet: recovering[ (health {#health} %)]"},
    {Kind::Recover, "begin", "", "Fight over: recovering[ (health {#health} %)]"},
    {Kind::Recover, "rested", "", "Recovered[ after {#value} s]: going on"},
    {Kind::Recover, "net", "", "Still not full[ after {#value} s]: going on"},
    {Kind::Recover, "fight", "", "Recovery broken off[ after {#value} s]: fighting again"},
    {Kind::Recover, "died", "", "Died while recovering"},
    // An order's end, by its end word
    {Kind::QuestExec, ORDER_END, "done", "Finished in {place|this place}: the work here is done"},
    {Kind::QuestExec, ORDER_END, "arrived", "Arrived in {place|this place}"},
    {Kind::QuestExec, ORDER_END, "time", "Leaving {place|this place}: spent long enough here"},
    {Kind::QuestExec, ORDER_END, "dry", "Leaving {place|this place}: nothing more to find"},
    {Kind::QuestExec, ORDER_END, "replaced", "Leaving {place|this place}: new plans"},
    {Kind::QuestExec, ORDER_END, "no_ender", "Leaving {place|this place}: could not hand the quest in"},
    {Kind::QuestExec, ORDER_END, "ender_away", "Leaving {place|this place}: the one I came to see is not here"},
    {Kind::QuestExec, ORDER_END, "bags", "Leaving {place|this place}: no bag space for the hand-in"},
    {Kind::QuestExec, ORDER_END, "danger", "Leaving {place|this place}: too dangerous"},
    {Kind::QuestExec, ORDER_END, "stall_net", "Leaving {place|this place}: no progress here"},
    {Kind::Trip, LEG_FAILED, "", "Gave up part of the way{:why}", Why::Leg},
    // Questing groups (WS.44): an ask (WS18d), a refused ask and a stay say nothing. join: the newcomer's two rates
    {Kind::QGroup, "join", "", "Grouping with {members|others}: {shared} a minute together, {alone} alone"},
    {Kind::QGroup, "joined", "", "{who|Someone} joined the group"},
    {Kind::QGroup, "leave", "", "Leaving the group{:why}", Why::Leave},
    {Kind::QGroup, "end", "", "The group ended"},
    {Kind::Share, "given", "", "Sharing \"{quest}\" with the group"},
    {Kind::Share, "taken", "", "Taking the shared quest \"{quest}\""},
    {Kind::Share, "refused", "", "Not taking the shared quest \"{quest}\"{:why}", Why::Share},
};

// Groups and guilds WS18i (WS.67): the line the watch says when it starts on a grouped bot; `members` are the others,
// "A, B and C" (empty: the bot is alone, nothing is said)
inline std::string GroupLine(std::string_view members)
{
    return members.empty() ? std::string() : "In a group with " + std::string(members);
}

// The kinds the table holds; any thread (the map threads drop the other rows before they copy one)
constexpr bool Listens(Kind kind)
{
    for (Line const& line : TABLE)
        if (line.kind == kind)
            return true;
    return false;
}

// A {#name} or {~name} slot's number; empty: the row has no such alternative
inline std::string Number(Row const& row, std::string_view name, bool whole)
{
    float const* const number = name == "value" ? &row.value : row.Alt(name);
    if (!number)
        return {};
    if (whole)
        return std::to_string(std::lround(*number));
    char text[32];
    std::snprintf(text, sizeof(text), "%.1f", static_cast<double>(*number));
    return text;
}

// The text with its slots filled; empty when one cannot be
inline std::string Fill(Line const& line, Row const& row, Names const& names)
{
    std::string out;
    std::string_view rest = line.text;
    std::size_t part = std::string::npos;  // where the open [ ] part begins in the text so far
    bool dropPart = false;
    while (!rest.empty())
    {
        std::size_t const open = rest.find_first_of("{[]");
        out += rest.substr(0, open);
        if (open == std::string_view::npos)
            break;
        if (rest[open] != '{')
        {
            if (rest[open] == '[')
                part = out.size();
            else
            {
                if (dropPart)
                    out.resize(part);
                part = std::string::npos;
                dropPart = false;
            }
            rest.remove_prefix(open + 1);
            continue;
        }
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

        std::string number;
        std::string_view value;
        if (!slot.empty() && (slot.front() == '#' || slot.front() == '~'))
        {
            number = Number(row, slot.substr(1), slot.front() == '#');
            value = number;
            // A whole number of 0 says nothing: its optional part is left out
            if (value == "0" && part != std::string::npos)
                dropPart = true;
        }
        else if (slot == "shared" || slot == "alone")
        {
            number = row.Figure(slot);
            value = number;
        }
        else
            value = slot == "who"       ? std::string_view(names.who)
                    : slot == "quest"   ? std::string_view(names.quest)
                    : slot == "item"    ? std::string_view(names.item)
                    : slot == "place"   ? std::string_view(names.place)
                    : slot == "members" ? std::string_view(names.members)
                                        : WhyWords(line.why, row.reason);
        if (value.empty())
            value = fallback;
        if (value.empty())
        {
            if (optional)
                continue;
            if (part == std::string::npos)
                return {};
            dropPart = true;
            continue;
        }
        if (optional)
            out += ": ";
        out += value;
    }
    return out;
}

// The events the watch words (awareness AT2a): an order's end, a retreat's danger or refusal, a failed leg
enum class Event : std::uint8_t
{
    Order,
    Retreat,
    Travel
};

// An event's source as a row of the table; false: the watch says nothing of it. A danger's reason is its cause's
// word, which the caller sets from the event's id
inline bool EventRow(Event event, std::string_view source, Row& row)
{
    std::size_t const colon = source.find(':');
    std::string_view const tail = colon == std::string_view::npos ? std::string_view() : source.substr(colon + 1);
    switch (event)
    {
        case Event::Order:
            if (tail.empty())
                return false;
            row.kind = Kind::QuestExec;
            row.choice = ORDER_END;
            break;
        case Event::Retreat:
            if (source != DANGER && source != REFUSED)
                return false;
            row.kind = Kind::Fight;
            row.choice = source;
            break;
        case Event::Travel:
            if (source.substr(0, colon) != LEG_FAILED || tail.empty())
                return false;
            row.kind = Kind::Trip;
            row.choice = LEG_FAILED;
            break;
        default:
            return false;
    }
    row.reason = tail;
    return true;
}

// What the walk waits for, from its `wait` row, for the idle line
inline std::string Awaited(Row const& row, Names const& names)
{
    return (names.who.empty() ? std::string("a creature") : names.who) + ", " + Number(row, "value", true) + " yd away";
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
    std::string quest;     // the title of the quest it does
    std::string awaits;    // the creature its walk waits for (Awaited)
};

// The idle line of the chat, e.g. "Waiting for 6 s: resting, low mana" or "... do quest: <title>"; status: the RPG
// status's word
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
    if (!standing.awaits.empty())
        return line + "for " + standing.awaits;
    std::string const quest =
        status == "do quest" && !standing.quest.empty() ? "do quest: " + standing.quest : std::string();
    if (standing.respawn)
        return line + "for a respawn" + (quest.empty() ? quest : ", " + quest);
    return line + (quest.empty() ? std::string(status) : quest);
}
}  // namespace WatchWords

#endif
