/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTLOGRULES_H
#define _PLAYERBOT_QUESTLOGRULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "ClassQuestRules.h"
#include "PursuitRules.h"
#include "QuestFailBook.h"
#include "QuestTakeRules.h"

// The quest log's one accept and one drop (questing WQ34, decision WQ.46 items 2-5; before it WQ31, WQ.40), asked
// for every bot the plan covers, on an order or not, on every way a quest enters its log (a giver, a start item, a
// shared quest, a party's escort). The accept: the game lets the bot take the quest, it is not grey by the game's
// colour line, not daily, weekly or repeatable (but an objective's quest on a visit for it, WOP15, one that pays
// what a held quest asks for, and one whose reward starts a wanted class quest, planner-7 PX8a), its holiday has not
// ended, the bot has not given it up, it is not listed as impossible (playerbots_quest_impossible, questing-4 QU28) and
// it is not green beside yellow (GreenBesideYellow, planner PN22). The quest its skill path chose has no colour here,
// and one that teaches a specialisation is taken only as that quest (profession coverage WPC45a). Nothing else is
// asked: not the quest's kind, not whether the executor can do it, not room (WQ40). The drop: a quest that is not
// complete leaves the log when it is grey, its holiday has ended, the game marks it failed (which notes a give-up) or
// it is green beside yellow; a complete one never does, and a held listed one stays. The two cannot disagree: whatever
// the drop reads, the accept refuses, and the route plans no take the accept refuses as green (GoalRoute::ListNeeds).
// What else a held quest is worth is the plan's valuation, not the log's. The plan is due once the givers in reach
// offer nothing more or PLAN_DUE_MS after the round's first accept. Pure; tests/quest-log-selftest.cpp checks it
namespace Planner
{
namespace QuestLog
{
constexpr std::uint32_t PLAN_DUE_MS = 30 * 1000;  // from the round's first accept
// The failure row of a planned take that ended without the accept (WQ18c, WQ.44 item 2): one give-up, as any cause
constexpr std::string_view CANNOT_TAKE = Pursuit::CANNOT_TAKE;
// The quests the accept refuses by their kind: daily, weekly, repeatable (WQ.46 item 5). A holiday's quest is not one
constexpr std::uint16_t REPEATS = QuestFlag::DAILY | QuestFlag::WEEKLY | QuestFlag::REPEATABLE;

// Grey by the game's colour line: at or below the bot's grey level (Acore::XP::GetGrayLevel, which the caller reads).
// A quest without a level (0 or below) is of the bot's own level and never grey
inline bool IsGrey(std::int32_t questLevel, std::int32_t grayLevel)
{
    return questLevel > 0 && questLevel <= grayLevel;
}

// Planner PN22 (PN.31): a green quest with more than this share of its work left is not worth its slot while the
// last plan counted at least this many yellow takes on the bot's map [E]
constexpr float GREEN_WORK_SHARE = 0.25f;
constexpr std::uint32_t YELLOW_TAKES_IN_REACH = 3;

// The work left the green rule weighs: `workLeft` (QuestFields::WorkLeft) of a green quest that is no class's,
// else 0. The accept and the route's takes weigh the whole work (that of an empty slot), so they refuse whatever the
// drop reads; a quest with no worked objective (a delivery, a talk) has none
inline float GreenWork(QuestRecord const& quest, std::uint8_t level, std::uint32_t craftQuest, float workLeft)
{
    return !quest.classMask && Take::ColourOf(quest, level, craftQuest) == Take::Colour::Green ? workLeft : 0.0f;
}

inline bool GreenBesideYellow(float greenWork, std::uint32_t yellowTakes)
{
    return yellowTakes >= YELLOW_TAKES_IN_REACH && greenWork > GREEN_WORK_SHARE;
}

// The bot's failure record as the accept and the plan read it
struct Record
{
    std::vector<std::uint32_t> givenUp;  // sorted; Take::Facts::givenUp
};

// Given up: GIVE_UP_LIMIT give-ups of any cause (a refused take too, WQ.44 item 2; a failed hand-in too, questing-4
// QU18; an ender that is away (dead, respawn pending) writes no row at all: planner PT5 ends the order `ender_away`
// and QuestAway holds the hand-in out of the route until the respawn)
inline Record Read(std::vector<std::pair<std::uint32_t, QuestFail::Row>> const& rows)
{
    Record record;
    for (auto const& [quest, row] : rows)
        if (row.giveUps >= ClassQuests::GIVE_UP_LIMIT)
            record.givenUp.push_back(quest);
    std::sort(record.givenUp.begin(), record.givenUp.end());
    return record;
}

// A quest offered to the bot, as the accept reads it
struct Offer
{
    std::uint32_t id{0};
    std::int32_t level{0};     // the quest's level; 0 or below: the bot's
    bool repeats{false};       // daily, weekly or repeatable (REPEATS), no partner's (partnerOf), no starter (starts)
    std::uint32_t starts{0};   // QuestRecord::starts; the game's answer then says whether it is wanted
    bool holidayEnded{false};  // a holiday's quest whose holiday is not running
    bool gameAllows{false};    // the game's answer: the core's CanTakeQuest on the bot's thread (WQ41)
    bool listed{false};        // listed in playerbots_quest_impossible (QuestIndex's Listed)
    float greenWork{0.0f};     // GreenWork of the whole quest
    bool specialises{false};   // it teaches a specialisation (QuestFlag::SPECIALISATION)
};

// `supplied`: the quests whose items the bot holds (ListedFor)
inline Offer OfferOf(QuestRecord const& quest, bool gameAllows, bool holidayEnded,
                     std::span<std::uint32_t const> supplied = {})
{
    return {.id = quest.id,
            .level = quest.level,
            .repeats = (quest.flags & REPEATS) && !quest.partnerOf && !quest.starts,
            .starts = quest.starts,
            .holidayEnded = holidayEnded,
            .gameAllows = gameAllows,
            .listed = ListedFor(quest, supplied),
            .specialises = quest.Has(QuestFlag::SPECIALISATION)};
}

// The bot's facts for the accept
struct Facts
{
    std::int32_t grayLevel{0};                         // Acore::XP::GetGrayLevel of the bot's level
    std::span<std::uint32_t const> givenUp;            // sorted: Record::givenUp
    std::uint32_t yellowTakes{0};                      // the last plan's (Goals::RoutePlan::yellowTakes); 0 without one
    std::span<std::uint32_t const> objectiveQuests{};  // Take::Facts::objectiveQuests: these may repeat
    std::uint32_t craftQuest{0};                       // WPC45a: Take::Facts::craftQuest, no colour refuses it
};

// Why the accept refuses a quest, in the order it asks: the first that holds
enum class Refusal : std::uint8_t
{
    None,
    Game,
    Grey,
    Repeats,
    HolidayEnded,
    GivenUp,  // the give-up count bounds the retakes (WQ.33 item 3, WQ.46 item 5)
    Listed,   // the bot cannot finish it (questing-4 QU28, QU.11)
    GreenBesideYellow,
    Abroad,       // LogAccept's, asked before these: the far start zones' rule (FarTaste::TakesIn)
    CraftChoice,  // WPC45a: it teaches a specialisation and the bot's skill path did not choose it; asked after Game
    Count
};
constexpr std::array<char const*, static_cast<std::size_t>(Refusal::Count)> REFUSALS = {
    "none",   "game",        "grey", "repeats", "holiday_ended", "given_up", "listed", "green_beside_yellow",
    "abroad", "craft_choice"};

inline char const* Word(Refusal refusal) { return REFUSALS[static_cast<std::size_t>(refusal)]; }

// WPC.43: a quest that teaches a specialisation, a choice for life, is taken by the bot whose skill path chose it
// alone: asked of every bot, also one the log's rule does not cover (NewRpgHelpers::SpecialisesUnchosen)
constexpr bool SpecialisesUnchosen(std::uint32_t quest, bool specialises, std::uint32_t craftQuest)
{
    return specialises && !Take::IsCraftQuest(quest, craftQuest);
}

inline Refusal Refuses(Offer const& quest, Facts const& bot)
{
    if (!quest.gameAllows)
        return Refusal::Game;
    bool const chosen = Take::IsCraftQuest(quest.id, bot.craftQuest);
    if (SpecialisesUnchosen(quest.id, quest.specialises, bot.craftQuest))
        return Refusal::CraftChoice;
    if (!chosen && IsGrey(quest.level, bot.grayLevel))
        return Refusal::Grey;
    if (quest.repeats && !Take::Holds(bot.objectiveQuests, quest.id))
        return Refusal::Repeats;
    if (quest.holidayEnded)
        return Refusal::HolidayEnded;
    if (Take::GivenUp(quest.id, quest.starts, bot.givenUp))
        return Refusal::GivenUp;
    if (quest.listed)
        return Refusal::Listed;
    if (QuestLog::GreenBesideYellow(quest.greenWork, bot.yellowTakes))
        return Refusal::GreenBesideYellow;
    return Refusal::None;
}

// The one accept: every way into the log asks it
inline bool Accepts(Offer const& quest, Facts const& bot) { return Refuses(quest, bot) == Refusal::None; }

// A quest in the bot's log, as Abandon reads it
struct Held
{
    std::uint32_t id{0};
    std::int32_t level{0};         // the quest's level; 0 or below: the bot's
    bool ready{false};             // complete, to be handed in
    bool failed{false};            // the game marks it failed (QUEST_STATUS_FAILED)
    bool holidayEnded{false};      // a holiday's quest whose holiday is not running
    float greenWork{0.0f};         // GreenWork of the work left
    std::uint32_t yellowTakes{0};  // Facts::yellowTakes
    std::uint32_t craftQuest{0};   // Facts::craftQuest
};

enum class Drop : std::uint8_t
{
    Keep,
    Grey,
    HolidayEnded,
    Failed,
    GreenBesideYellow,
    Count
};
constexpr std::array<char const*, static_cast<std::size_t>(Drop::Count)> WORDS = {"keep", "grey", "holiday_ended",
                                                                                  "failed", "green_beside_yellow"};

inline char const* Word(Drop drop) { return WORDS[static_cast<std::size_t>(drop)]; }

// The one drop: a quest that is not complete leaves the log when it is grey, its holiday has ended, the game marks
// it failed or it is green beside yellow; the first that holds names the drop. A complete quest is handed in, even a
// grey one. The path's quest is never grey (WPC45a)
inline Drop Abandon(Held const& quest, std::int32_t grayLevel)
{
    if (quest.ready)
        return Drop::Keep;
    if (!Take::IsCraftQuest(quest.id, quest.craftQuest) && IsGrey(quest.level, grayLevel))
        return Drop::Grey;
    if (quest.holidayEnded)
        return Drop::HolidayEnded;
    if (quest.failed)
        return Drop::Failed;
    if (QuestLog::GreenBesideYellow(quest.greenWork, quest.yellowTakes))
        return Drop::GreenBesideYellow;
    return Drop::Keep;
}

// The give-up a failed quest's drop notes in the bot's failure record, so GIVE_UP_LIMIT failures end its retakes
// (questing-4 QU28); null: the drop notes none
constexpr char const* QUEST_FAILED = "quest_failed";
inline char const* GiveUpWord(Drop drop) { return drop == Drop::Failed ? QUEST_FAILED : nullptr; }

// The accepts of one round: open from the first accept until the plan is due
struct Round
{
    bool open{false};
    std::uint32_t firstAcceptMs{0};
};

inline void NoteAccept(Round& round, std::uint32_t nowMs)
{
    if (round.open)
        return;
    round.open = true;
    round.firstAcceptMs = nowMs;
}

// After an accept the plan is due when no giver in reach still offers a quest Accepts passes, or PLAN_DUE_MS after
// the round's first accept. Clock wrap-safe (getMSTime)
inline bool PlanDue(Round const& round, std::uint32_t nowMs, bool giverStillOffers)
{
    return round.open && (!giverStillOffers || nowMs - round.firstAcceptMs >= PLAN_DUE_MS);
}
}  // namespace QuestLog
}  // namespace Planner

#endif
