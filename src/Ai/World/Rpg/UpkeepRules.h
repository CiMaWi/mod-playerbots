/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_UPKEEPRULES_H
#define _PLAYERBOT_UPKEEPRULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "../../../Bot/Debug/EventTypes.h"

// Honest upkeep of persistent bots: the kinds of free handouts, which of them are honest already and who still gets
// them (a bot that keeps no possessions). Player-free for tests/upkeep-selftest.cpp; Upkeep.h applies it to a bot. Kept
// out of PlayerbotAIConfig.h so that flipping a kind rebuilds only the handout sites.
enum class UpkeepKind : uint8_t
{
    Food,
    Ammo,
    Reagent,
    Poison,
    Consumable,
    Repair,
    Resurrect,
    TrainerSpell,
    WeaponSkill,
    Riding,
    Mount,
    SpecialSpell,
    ClassQuest,
    Pet,
    Glyph,
    Key,
    Reputation,
    Attunement,
    Gold,
    Talent,
    Profession  // the professions plan (WR1): professions, their ranks and recipes the factory hands out
};

namespace Upkeep
{
// word: the kind's honesty row is Honesty<word> (EventTypes.h) and the kind's name in NeedShort events. Every kind is
// honest since upkeep WU40 (the class quests are the completion's, ClassQuestCompletion.h): a handout is off for every
// bot that keeps its possessions (Granted)
struct KindRule
{
    EventLog::HonestyKind kind;
};

constexpr size_t KIND_COUNT = 21;
// One kind per row (clang-format would pack the short rows into columns)
// clang-format off
constexpr std::array<KindRule, KIND_COUNT> KIND_RULES = {{
    {EventLog::HonestyKind::Food},  // food and water
    {EventLog::HonestyKind::Ammo},
    {EventLog::HonestyKind::Reagent},
    {EventLog::HonestyKind::Poison},      // a rogue's InitConsumables
    {EventLog::HonestyKind::Consumable},  // potions, weapon oils and stones
    {EventLog::HonestyKind::Repair},
    {EventLog::HonestyKind::Resurrect},     // in place, or at the spirit healer without sickness and durability loss
    {EventLog::HonestyKind::TrainerSpell},  // class and trainer spells; WU15b: bought at the class trainer (WU13)
    {EventLog::HonestyKind::WeaponSkill},   // InitSkills; WU15b: bought at weapon masters (WU15a)
    {EventLog::HonestyKind::Riding},        // the riding ranks by level (InitSkills); WU15b: bought (WU14)
    {EventLog::HonestyKind::Mount},
    {EventLog::HonestyKind::SpecialSpell},
    {EventLog::HonestyKind::ClassQuest},  // the class-quest completion's rows (WU21a); no handout since WU40
    {EventLog::HonestyKind::Pet},         // the pet; WU21b: tamed at a beast's spawn (pet talents are free points, no handout)
    {EventLog::HonestyKind::Glyph},
    {EventLog::HonestyKind::Key},  // keyring
    {EventLog::HonestyKind::Reputation},
    {EventLog::HonestyKind::Attunement},  // completed attunement quests
    {EventLog::HonestyKind::Gold},
    {EventLog::HonestyKind::Talent},  // the talent reset below the persistence level
    {EventLog::HonestyKind::Profession},  // professions, ranks, tools (the factory, the fishing pole); honest since professions WR5
}};
// clang-format on

// The upkeep's kinds are the first honesty kinds, in the same order (EventTypes.h owns the words)
static_assert(static_cast<size_t>(UpkeepKind::Profession) + 1 == KIND_COUNT &&
                  static_cast<size_t>(UpkeepKind::Profession) ==
                      static_cast<size_t>(EventLog::HonestyKind::Profession) &&
                  static_cast<size_t>(UpkeepKind::Gold) == static_cast<size_t>(EventLog::HonestyKind::Gold),
              "UpkeepKind is the first run of HonestyKind");

constexpr EventLog::HonestyKind HonestyKindOf(UpkeepKind kind)
{
    return KIND_RULES[static_cast<size_t>(kind) < KIND_COUNT ? static_cast<size_t>(kind) : 0].kind;
}

// The kind's word (a NeedShort source; the honesty row is Honesty + the word); "Other" out of range. The words are
// literals: the view's data ends with a NUL
constexpr char const* KindWord(UpkeepKind kind)
{
    size_t const index = static_cast<size_t>(kind);
    return index < KIND_COUNT ? EventLog::HonestyKindWord(KIND_RULES[index].kind).data() : "Other";
}

// A bot gets a handout only when it is not persistent (arena role, ArenaOnly lab, non-random, template bot: test
// tooling), whoever leads it: every persistent bot pays its own way (needs-and-errands NE.2, planner PW.3)
constexpr bool Granted(bool persistentBot) { return !persistentBot; }

// Resurrection sickness, which the core's spirit healer path casts (Player::ResurrectPlayer): while it lasts a bot
// rests (upkeep plan §3.5; the status pick, the status update and the errand start until WU16 gives the planner "sick
// until")
constexpr uint32_t SPELL_RESURRECTION_SICKNESS = 15007;

// The NewRpgStatus values whose activity fights (PlayerbotAIConfig.h; NewRpgBaseAction.cpp asserts them): grinding and
// the wander that picks a grind target, quests, outdoor PvP and gathering among mobs. A bot that needs rest (low on
// health or mana with nothing to eat or drink, §3.6) picks none of them
constexpr uint32_t RPG_STATUS_GO_GRIND = 1;
constexpr uint32_t RPG_STATUS_WANDER_RANDOM = 3;
constexpr uint32_t RPG_STATUS_DO_QUEST = 5;
constexpr uint32_t RPG_STATUS_OUTDOOR_PVP = 8;
constexpr uint32_t RPG_STATUS_DO_GATHER = 9;
constexpr uint32_t RPG_STATUS_FIGHT_MASK = (1u << RPG_STATUS_GO_GRIND) | (1u << RPG_STATUS_WANDER_RANDOM) |
                                           (1u << RPG_STATUS_DO_QUEST) | (1u << RPG_STATUS_OUTDOOR_PVP) |
                                           (1u << RPG_STATUS_DO_GATHER);

constexpr bool StatusFights(uint32_t status) { return status < 32 && ((RPG_STATUS_FIGHT_MASK >> status) & 1u) != 0; }

// A sick bot rests (WU8b-fix 2): revived at the spirit healer, a bot that walked off again (to a vendor, a camp, an
// npc, on a trip) went back through the mobs that had killed it, again and again (WU8b: about 40 deaths while sick in
// each session). Only rest and the idle status that picks it stay open; rest lasts until the sickness ends, as players
// wait at the graveyard
constexpr uint32_t RPG_STATUS_IDLE = 0;
constexpr uint32_t RPG_STATUS_GO_CAMP = 2;
constexpr uint32_t RPG_STATUS_WANDER_NPC = 4;
constexpr uint32_t RPG_STATUS_REST = 7;
constexpr uint32_t RPG_STATUS_TRAVEL = 10;
constexpr uint32_t RPG_STATUS_ERRANDS = 11;
constexpr uint32_t RPG_STATUS_DO_FISH = 12;
constexpr uint32_t RPG_STATUS_SICK_OPEN_MASK = (1u << RPG_STATUS_IDLE) | (1u << RPG_STATUS_REST);

// The sick gate of the status pick, the status update and the errand start: a sick bot is only idle or rests
constexpr bool StatusAllowed(uint32_t status, bool sick)
{
    return !sick || (status < 32 && ((RPG_STATUS_SICK_OPEN_MASK >> status) & 1u) != 0);
}

// The status pick: a sick bot rests, a bot that needs rest picks no status that fights
constexpr bool StatusPickable(uint32_t status, bool sick, bool needsRest)
{
    return StatusAllowed(status, sick) && !(needsRest && StatusFights(status));
}

// Loot is left alone while a sick bot rests (planner-5 PY18b): the walk to a corpse, a chest or a node met the creature
// that killed it. It covers the two statuses the sick gate leaves open; a goal a sick bot may run (SickGoal) loots on
// its way as before, and a bot that follows a person takes its order from that person, not from its status
constexpr bool SickLeavesLoot(uint32_t status, bool sick, bool followsPerson)
{
    return sick && !followsPerson && StatusAllowed(status, true);
}

// The goals a sick bot may run once recover has handed it over (NR3): an errand, the trip to the inn it binds at, and
// (questing-3 QT8) an order of a quest route made only of hand-ins and takes in its safe area (Goals::RoutePlan::
// safeVisits), and (economy EC11) a gathering lap or a fishing trip the sick gate passed (Goals::GatherNode::safe:
// no fight, the safe area). A trip or an order of any other kind is no such goal
constexpr bool SickGoal(uint32_t status, bool bindInnTrip, bool safeRouteOrder, bool safeGatherGoal)
{
    return status == RPG_STATUS_ERRANDS || (status == RPG_STATUS_TRAVEL && bindInnTrip) ||
           (status == RPG_STATUS_DO_QUEST && safeRouteOrder) ||
           ((status == RPG_STATUS_DO_GATHER || status == RPG_STATUS_DO_FISH) && safeGatherGoal);
}

// The status update ends every status a sick bot may not stay in, except a flight in the air (the bot lands, goes
// idle and then rests) and a goal recover handed over after the bot's last rise (SickErrandOpen let it start; it runs
// to its end, NR3): an errand, the trip to the inn it binds at, a safe route's order, a safe lap or fishing trip
// (`goalSinceRise`: the caller's, only for a SickGoal). One from before the death ends as given up, as every other
// status does (WU8b)
constexpr bool SickEndsStatus(uint32_t status, bool sick, bool inFlight, bool goalSinceRise)
{
    return !inFlight && !StatusAllowed(status, sick) &&
           !((status == RPG_STATUS_ERRANDS || status == RPG_STATUS_TRAVEL || status == RPG_STATUS_DO_QUEST ||
              status == RPG_STATUS_DO_GATHER || status == RPG_STATUS_DO_FISH) &&
             goalSinceRise);
}

// Rest ends after its duration (persisted), a sick bot's rest only once the sickness has ended
constexpr bool RestEnds(bool persisted, bool sick) { return persisted && !sick; }

// NQ31 (NQ.19): a hurt bot rests to full, as it loots before its order goes on: the executor's, no goal. The rest
// begins below the base AI's one threshold (Playerbots.LowHealth, MediumMana; every area alike) and lasts until health
// and mana (a bot without mana: health) are full; death ends it. `mana` < 0: no mana
constexpr float REST_FULL_PERCENT = 100.0f;

// AS15 (AS.57): the one "full", the end of a rest to full and of awareness's recovery (AwarenessRules::RecoveryStep's
// `full`): health, and a mana user's mana, at REST_FULL_PERCENT. `mana` < 0: no mana
constexpr bool RestFull(float health, float mana)
{
    return health >= REST_FULL_PERCENT && (mana < 0.0f || mana >= REST_FULL_PERCENT);
}

constexpr bool RestGoesOn(bool resting, float health, float mana, bool dead, float lowHealth, float lowMana)
{
    if (dead)
        return false;
    return !RestFull(health, mana) && (resting || health < lowHealth || (mana >= 0.0f && mana < lowMana));
}

// CN24h (CN.65): a bot that broke off twice at one camp heals first: from any health to full health, then it goes back.
// It ends at full health, or once the bot has no order of its own to go back to (`over`: RestToFullAction::
// HealFirstOver); mana is the rest to full's own matter (RestGoesOn)
constexpr bool HealFirstGoesOn(bool healFirst, float health, bool over)
{
    return healFirst && !over && health < REST_FULL_PERCENT;
}

// CN24h: a rest with no meal gives the tick up, so the bot walks on; a bot that heals first sits until its health came
// back by itself. Under water it does not sit: its breath runs out
constexpr bool RestWaitsUnfed(bool healsFirst, bool underWater) { return healsFirst && !underWater; }

// While it rests a bot takes a new piece only once that kind's meal has ended, and sits while a meal of a pool it
// still fills runs: every hold ends with its meal, every new piece uses up an item, so every rest ends
constexpr bool MealHolds(bool needHealth, bool needMana, bool eating, bool drinking)
{
    return (needHealth && eating) || (needMana && drinking);
}

// PT8: a seated bot whose meal runs (MealHolds) and that is out of combat keeps its seat: a cast that can wait (a
// buff, a self-heal, Life Tap, a conjure) is not started, since the engine stands any cast's caster and the rest sat it
// with a new piece at once (PT7b: the bar never fills). Only a heal of another unit below `criticalPct` health stands
// it. The master's calm tick asks the same with no heal: it stands every bot but one whose meal runs
constexpr bool CastKeepsMeal(bool seated, bool mealRuns, bool inCombat, bool healsOther, float targetHealthPct,
                             float criticalPct)
{
    return seated && mealRuns && !inCombat && !(healsOther && targetHealthPct < criticalPct);
}

// KE5a: a ready mana tool goes before a drink, once the missing mana is at least what the tool gives: not under the
// food cheat (it stops the cast) and, for a tool a healer can take, not while a healer of the group is lower. The rest
// holds its tick while the tool runs: the next step would walk the bot off its channel
enum class ManaToolStep : uint8_t
{
    None,
    Use,
    Hold,
};

constexpr ManaToolStep ManaToolStepOf(bool running, bool beforeDrink, bool foodCheat, bool healerLower,
                                      uint32_t missing, uint32_t gain)
{
    if (running)
        return ManaToolStep::Hold;
    return beforeDrink && !foodCheat && !healerLower && gain && missing >= gain ? ManaToolStep::Use
                                                                                : ManaToolStep::None;
}

// A tool cannot be cast sitting: a seated bot without a meal stands up for it, else that rest gets none
constexpr bool ManaToolStandsUp(ManaToolStep step, bool seated, bool mealRuns)
{
    return step == ManaToolStep::Use && seated && !mealRuns;
}

// AT8 (awareness-3): the rest's tick. A bot that needs a meal starts no piece while it moves (the piece would break),
// while the steering layer has it, while a loot waits (looting comes first) or while the core still flags it in combat
// (no food then). It holds the tick meanwhile, so nothing below the rest takes it away. A bot that is full, or has
// nothing to eat or drink, holds nothing
enum class RestStep : uint8_t
{
    Meal,
    Hold,
};

constexpr RestStep RestStepOf(bool needMeal, bool moving, bool layer, bool loot, bool combat)
{
    return needMeal && (moving || layer || loot || combat) ? RestStep::Hold : RestStep::Meal;
}

// The RPG statuses the errand trigger may interrupt (WT3b): those without a goal of their own, never questing
// (planning 3.19 (3.6): a planner bot's planner weighs a due need against its quest; a questing bot the planner does
// not lead destroys by worth instead, ItemWorthRules.h LootWaitsForTrip). A sick bot starts one only once recover has
// handed it over (SickErrandOpen)
constexpr uint32_t RPG_STATUS_ERRAND_INTERRUPTS_MASK = (1u << RPG_STATUS_IDLE) | (1u << RPG_STATUS_GO_GRIND) |
                                                       (1u << RPG_STATUS_GO_CAMP) | (1u << RPG_STATUS_WANDER_RANDOM) |
                                                       (1u << RPG_STATUS_WANDER_NPC) | (1u << RPG_STATUS_REST) |
                                                       (1u << RPG_STATUS_DO_GATHER);

// NR3 (NR.4): a sick bot takes a goal of its own only once awareness's recover is done with it: it stands on a clear
// point and its recovery is over (AwarenessRules::RecoveryOver, AS15: rested to full, the net or a fight, the same end
// for a bot that is not sick). Which goal then is the goal model's sick gate (a goal that starts no fight and keeps to
// the safe area, SafeLeg); without one the bot rests. The repair is one errand among others, no longer the condition
// (NE11's was)
constexpr bool SickErrandOpen(bool sick, bool restored, bool clear) { return sick && restored && clear; }

constexpr bool ErrandMayStart(uint32_t status, bool sick, bool sickErrandOpen)
{
    bool const interrupts = status < 32 && ((RPG_STATUS_ERRAND_INTERRUPTS_MASK >> status) & 1u) != 0;
    return interrupts && (StatusAllowed(RPG_STATUS_ERRANDS, sick) || sickErrandOpen);
}

// NR3 (NR.4, stage 1): where a sick bot is safe. A place is safe in its own side's capital or a sanctuary city, inside
// the circle of a planner hub that is not the other side's, has a flight master or an innkeeper and no creature member
// hostile to the bot by its own reputation. The map thread fills the facts (PlannerService), the planner job and the
// trip read the answers
struct SafeAreas
{
    uint32_t city = 0;           // the own capital or sanctuary the place lies in: the zone's id, or a sanctuary area's
    std::vector<uint32_t> hubs;  // the safe hubs whose circle holds the place (planner hub indices)
    // Awareness AW38c: the safe hubs a quiet way on foot joins to the place (planner hub indices). Only the bot's own
    // place has any (Planner::SafeAreasHere, Awareness::QuietWalk)
    std::vector<uint32_t> roads;
};

// The city a place lies in: its zone when that is an own capital or a sanctuary, else its area when that alone is one
constexpr uint32_t SafeCity(uint32_t zoneId, uint32_t areaId, bool ownCapital, bool zoneSanctuary, bool areaSanctuary)
{
    return ownCapital || zoneSanctuary ? zoneId : areaSanctuary ? areaId : 0;
}

// A hub member counts as hostile at the reputation rank hostile or below (ReputationRank: hated 0, hostile 1); a
// civilian (the core's flag) never does, it does not attack (NQ.6)
constexpr int32_t HUB_HOSTILE_RANK = 1;
constexpr bool HostileMember(bool civilian, int32_t reaction) { return !civilian && reaction <= HUB_HOSTILE_RANK; }

// The town of the bot's home is safe for it without any test (NQ.6). Any other hub is safe when it is not the other
// side's (its own, neutral or of no side), offers a flight master or an innkeeper, and none of its creature members is
// hostile to the bot
constexpr bool HubSafe(bool home, bool otherSide, bool flightOrInn, bool hostileMember)
{
    return home || (!otherSide && flightOrInn && !hostileMember);
}

// Awareness AW38c: a hub asked for a road from the bot's place is safe for it, does not hold the bot, lies outside the
// bot's own city (there it adds nothing) and has its circle within the errand walk's reach. The bot's
// sickness is the caller's. The nearest SICK_ROAD_HUBS of those are asked (tuning: one route search each)
constexpr bool RoadAsked(bool hubSafe, bool holdsBot, bool inOwnArea, bool withinReach)
{
    return hubSafe && !holdsBot && !inOwnArea && withinReach;
}
constexpr uint32_t SICK_ROAD_HUBS = 3;

inline bool IsSafe(SafeAreas const& place) { return place.city || !place.hubs.empty() || !place.roads.empty(); }

// The world log's word for where a sick bot was handed over (the upkeep row sick_area): the city first, then a hub,
// then a road; `outside` in none
inline char const* SafeAreaWord(SafeAreas const& place)
{
    return place.city ? "city" : !place.hubs.empty() ? "hub" : !place.roads.empty() ? "road" : "outside";
}

// Two places lie in one safe area: the same city or a hub circle holding both, or a hub circle
// holding one that a road joins to the other. Two places that each have a road to one hub share nothing
inline bool ShareArea(SafeAreas const& a, SafeAreas const& b)
{
    if (a.city && a.city == b.city)
        return true;
    auto const anyIn = [](std::vector<uint32_t> const& some, std::vector<uint32_t> const& other)
    {
        return std::any_of(some.begin(), some.end(), [&other](uint32_t hub)
                           { return std::find(other.begin(), other.end(), hub) != other.end(); });
    };
    return anyIn(a.hubs, b.hubs) || anyIn(a.roads, b.hubs) || anyIn(a.hubs, b.roads);
}

// The legs of a sick bot's route. A leg on foot starts and ends in one safe area; a flight or a transport joins two
// safe places; the hearthstone needs only its end safe: the cast moves nobody and it is the way in for a bot that rose
// outside
enum class SafeLegKind : uint8_t
{
    Foot,
    Flight,
    Transport,
    Hearthstone
};

inline bool SafeLeg(SafeLegKind kind, SafeAreas const& from, SafeAreas const& to)
{
    switch (kind)
    {
        case SafeLegKind::Foot:
            return ShareArea(from, to);
        case SafeLegKind::Hearthstone:
            return IsSafe(to);
        case SafeLegKind::Flight:
        case SafeLegKind::Transport:
            return IsSafe(from) && IsSafe(to);
    }
    return false;
}

// Event types of honest upkeep (.claude/docs/world-log.md in the hub): Sick (src spirit_healer, id the spell, amount
// its duration ms), FlightFall
// Batch G (class quests, WU20a-WU21c), registered at once so later steps touch no wide header
constexpr char const* SOURCE_CLASS_QUEST_FAILED = "class_quest_failed";  // a grant after the bot failed the quest
constexpr char const* REASON_CLASS_QUEST = "class_quest";                // a goal row the class-quest bonus decided
}  // namespace Upkeep

#endif
