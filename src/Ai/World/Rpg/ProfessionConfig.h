/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PROFESSIONCONFIG_H
#define _PLAYERBOT_PROFESSIONCONFIG_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

template <typename Struct>
struct ConfigFamily;

// The numbers of persistent bots' professions (Playerbots.Professions.*), read once at config load
// (PlayerbotAIConfig::Professions) through the rows in ProfessionConfig.cpp; the initial values are the defaults. Kept
// apart from PlayerbotAIConfig.h so that later members do not rebuild every user of that header. Std only, so the
// selftests include it as it is.
struct ProfessionConfig
{
    // Learn.GathererLevel (1-80): the level from which a bot learns its gathering profession (the trainers ask 5)
    std::uint32_t GathererLevel = 5;
    // Craft.VisitDeadlineSeconds (60-3600): seconds a craft visit (the walk to a station included) may take before it
    // is given up
    std::uint32_t CraftVisitDeadlineSeconds = 900;
    // VisitStepSeconds (1-60): seconds one step of a profession visit (a trainer's answer, a cast's result) may wait
    std::uint32_t VisitStepSeconds = 10;
    // Share.<Craft> (0-100): the global share of each craft over the roster, in the order of ProfessionRules::CRAFTS
    // (blacksmithing, leatherworking, tailoring, engineering, jewelcrafting, alchemy, inscription, enchanting); the
    // table is normalised, so the values are weights (WR.2). Equal by default
    std::array<float, 8> CraftShare = {12.5f, 12.5f, 12.5f, 12.5f, 12.5f, 12.5f, 12.5f, 12.5f};
    // Bias.<Class>.<Craft> (0.1-10): how a class leans among the crafts it considers, index class slot * 8 + craft
    // (ProfessionRules::Cell); 0 outside the class's table, which is no option. The initializer is all zero: the
    // family's defaults (ProfessionConfig.cpp) hold the table's values, the hunters' engineering at 2
    std::array<float, 80> ClassBias{};
    // Derived at load (the family's Finish), not a key: each class's chance to roll each craft first, fitted so the
    // roster holds the shares (ProfessionRules::FitChances). All zero until the config loads: a roll then takes the
    // class's crafts evenly
    std::array<double, 80> Chance{};
    // Derived with Chance: the crafts (bit per index) whose share no class can reach
    std::uint32_t UnreachableCrafts = 0;
};

// The words of the crafts whose share the fit could not reach, "blacksmithing, leatherworking"; empty when all are
std::string ProfessionUnreachableCrafts(ProfessionConfig const& config);

extern ConfigFamily<ProfessionConfig> const ProfessionFamily;

// The one instance (ProfessionConfig.cpp), filled by the config walk. Only PlayerbotAIConfig's constructor calls this:
// readers use sPlayerbotAIConfig.Professions.
ProfessionConfig& ProfessionConfigStorage();

// The professions plan's words (PLAN 3.15), fixed here once; .claude/docs/world-log.md lists them
namespace Professions
{
// Event types: ProfessionHeld (a bot's professions and skill, at login and on change). The honesty row of a profession
// grant that still happens is HonestyProfession: EventLog::Honesty(bot, HonestyKind::Profession, site)

// The `profession` decision row's choices and reasons (WorldLogFormat::DecisionKind::Profession)
enum class Choice : std::uint8_t
{
    Learn,
    Rank,
    Recipe,
    Tool,
    Craft,
    Gather,
    Fish,
    Keep,
    Skip,
    Disenchant,
    Estimate,    // WR25a: a circuit's or fishing trip's plan, written beside its start row
    TimedOut,    // WPC8: the trace of a stop written off timed_out at a live node, written beside its stop row
    Town,        // economy EC15b: a lagging line's town run planned, or why none is (a trip's plan, once per change)
    Reagent,     // economy EC15b: a town run's reagents bought at its supply vendor
    Kill,        // economy EC9b: a creature killed on the way for a material the skill path lacks
    SaleInputs,  // economy EC40b: a product's inputs weighed (SaleInputs::REASON_WORDS) or bought, to make for sale
    Quest        // WPC7c: the quest the skill path learns by, chosen, taken, done or left
};
constexpr std::size_t CHOICE_COUNT = 17;
constexpr std::array<std::string_view, CHOICE_COUNT> CHOICE_WORDS = {
    "learn",      "rank",     "recipe",    "tool", "craft",   "gather", "fish",        "keep", "skip",
    "disenchant", "estimate", "timed_out", "town", "reagent", "kill",   "sale_inputs", "quest"};

enum class Reason : std::uint8_t
{
    UseSoon,
    HeldRecipe,
    Access,
    Income,
    CheapestPoint,
    Supply,
    OnTheWay,
    Circuit,
    NotWorthIt,
    DetourTooLong,
    TooDangerous,
    NoSource,
    NoStation,
    GoldShort,
    Locked,
    Interest,  // WR16b: a fishing trip for the fishing interest's pleasure
    Trip,      // WR25a: the estimate row of a fishing trip
    Yield,     // WR19c: what a harvest gave, one row per item looted from a node or a skinned corpse
    Sale,      // auction house WA7b: a craft row of casts whose products the bot sells
    BagsFull,  // WPC9: no gather circuit, the bags are above the gather status's limit (value: percent used)
    Unarmed,   // WPC10: no creature stop, no weapon in the main hand (value: stops refused)
    NoRecipe,  // planner PN9: a craft visit made nothing, its spell is no recipe of the index
    NotReady,  // planner PN9: a craft visit made nothing, the core refused the cast (the debug line names the result)
    WithinReach,        // WPC29d: a status's nodes and hides within reach, taken or not, by cause (WPC.26's counts)
    Bought,             // WPC18: a disenchant of a green the bot bought at auction for its skill path
    WithinReachByLine,  // economy EC2b: WithinReach's status split by gathering line (above skill, no room, untaken)
    Planned,            // economy EC15b: the town row of a run the trip makes
    Taught,             // economy EC17: a trainer taught the learn, rank or recipe (before it `access`, as a refusal)
    Killed,       // economy EC9b: the creature taken on the way is dead by the bot (value: minutes since the pick)
    Lost,         // economy EC9b: the pick ended without a kill (value: minutes; the last alternative names the cause)
    Untaken,      // economy EC57: a target let through and never taken, one row per target as it is counted
    PlacePaid,    // economy EC36b: a greedy bot's lap begins at a place it knows (value: the measured copper a minute)
    PlaceTried,   // a lap begins at a place it does not know
    PlaceUnsold,  // a lap begins at a place whose first haul is not sold yet
    PlaceHaul,    // a greedy bot's lap ended (value: its minutes there)
    PlaceSold,    // a sale or a use settled units of a place (value: copper)
    PlaceStored,  // the memory a login found (value: its places)
    Wanted,       // WPC41: the path taken names a recipe item to buy that the one before did not (value: its price)
    Settled,      // WPC41: the path taken no longer names it: learned, or left out (WPC7c: a quest left undone)
    Cooling,      // WPC42: a craft visit made nothing, the recipe's wait runs
    TooFar,       // WPC45b: the way to the path's quest takes longer than it is worth (value: its minutes)
    Chosen,       // WPC7c: the path taken learns by this quest, the one before did not (value: its worth)
    Taken,        // WPC7c: the bot accepted the path's quest or one that comes before it
    Done,         // WPC7c: the bot handed it in
    NeedsStanding,  // WPC3: a recipe only a standing keeps from it (value: its worth)
    NeedsTokens     // WPC3: a recipe sold for tokens alone
};
constexpr std::size_t REASON_COUNT = 46;
constexpr std::array<std::string_view, REASON_COUNT> REASON_WORDS = {
    "use_soon",       "held_recipe",
    "access",         "income",
    "cheapest_point", "supply",
    "on_the_way",     "circuit",
    "not_worth_it",   "detour_too_long",
    "too_dangerous",  "no_source",
    "no_station",     "gold_short",
    "locked",         "interest",
    "trip",           "yield",
    "sale",           "bags_full",
    "unarmed",        "no_recipe",
    "not_ready",      "within_reach",
    "bought",         "within_reach_by_line",
    "planned",        "taught",
    "killed",         "lost",
    "untaken",        "place_paid",
    "place_tried",    "place_unsold",
    "place_haul",     "place_sold",
    "place_stored",   "wanted",
    "settled",        "cooling",
    "too_far",        "chosen",
    "taken",          "done",
    "needs_standing", "needs_tokens",
};

constexpr std::string_view ChoiceWord(Choice choice)
{
    std::size_t const index = static_cast<std::size_t>(choice);
    return index < CHOICE_COUNT ? CHOICE_WORDS[index] : std::string_view("other");
}

constexpr std::string_view ReasonWord(Reason reason)
{
    std::size_t const index = static_cast<std::size_t>(reason);
    return index < REASON_COUNT ? REASON_WORDS[index] : std::string_view("other");
}
}  // namespace Professions

#endif
