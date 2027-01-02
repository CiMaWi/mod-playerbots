/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_NEWRPGHELPERS_H
#define PLAYERBOTS_NEWRPGHELPERS_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "ObjectGuid.h"
#include "TestConstraintTypes.h"

class Object;
class Player;
class PlayerbotAI;
class Quest;
class WorldObject;

namespace BlockedWay
{
struct Spot;
}

namespace Planner
{
struct QuestOrderRun;
struct QuestSlot;
class QuestIndex;
namespace QuestLog
{
struct Held;
struct Record;
enum class Refusal : std::uint8_t;
}  // namespace QuestLog
}  // namespace Planner

// Quest checks shared by the new RPG actions and values. They encode new RPG questing policy
// (solo, non-repeatable, level window), not general quest rules.
namespace NewRpgHelpers
{
// Radius within which a quest giver with something to accept or reward pulls the bot over.
constexpr float QUEST_GIVER_SEARCH_DISTANCE = 80.0f;

// Questing WQ31: the bot is on a quest order: its status is DO_QUEST. O(1)
bool OnOrder(PlayerbotAI* botAI);
// Questing-2 QS7a: the bot sits out its order's quiet wait (QuestFieldExec::SitsDown) and is not in combat; the
// stand-up after a check (PlayerbotAI::DoNextAction) leaves it seated then. O(1)
bool SitsInOrderWait(PlayerbotAI* botAI);
// Logic cost LH18: the ms until the order of a bot that waits at its place can decide next (QuestOrderWait.h); 0: the
// regular poll goes on. Asked after a check that ended in the sit or the wait aside. And whether something stood the
// bot up in its sit. Both O(1) (the book of failures is bounded), the bot's map thread (NewRpgQuestSit.cpp)
uint32 OrderWaitMs(PlayerbotAI* botAI, uint32 now);
bool StoodInOrderWait(PlayerbotAI* botAI);
// Questing-coverage WQC9, WQC17: a quest step keeps the bot off its mount: a giver follows it, or it waits at its
// order's place (QuestFieldExec::KeepsOnFoot). O(1)
bool QuestKeepsOnFoot(PlayerbotAI* botAI);
// Questing-classic QC6: the bot works a quest and its next aim is no ride's worth away (QuestFieldExec::WorksOnFoot):
// its held target, its trip's way or its walk. O(1): a trip's waypoints within that distance
bool QuestWorksOnFoot(PlayerbotAI* botAI);
// A bot seated by its order's wait stands up, with a quest_exec `stand_up` row (reason `why`, value the seconds sat);
// any other bot is left as it is. O(1)
void StandFromOrderWait(PlayerbotAI* botAI, char const* why);
// Awareness-7 AZ13 (AZ.6): a walk of the bot's quest order was given up (Steering::WalkBlocked) at the creatures of
// `shut` and the one its row names: the order remembers their entries (QuestFieldExec::NoteShutBy). A bot on no order
// remembers none. O(shut)
void NoteOrderShutBy(PlayerbotAI* botAI, std::vector<BlockedWay::Spot> const& shut);

// Questing WQ34 (WQ.46): a bot the quest log's one accept and one drop cover (QuestLogRules.h): on an order, or a
// planner bot (Planner::Owns). Any other bot (it keeps no possessions, or a test holds its planner) keeps upstream's
// accept and drop (WQ.39), except on a visit for an objective's quests (ObjectiveQuests::OfVisit). O(1)
bool KeepsLogRule(PlayerbotAI* botAI);
// A holiday's quest (the game's seasonal relation of a game event) whose event is not running. The active events
// change mostly on the world thread (World::Update), but SmartScript actions and Sun's Reach's states start and stop
// some from map threads, so this read can meet such a change, as every map-thread caller of IsActiveEvent can (the
// game's own quest checks among them); a holiday starts and ends at a server start, so a stale answer costs one early
// or late drop at most. O(log events)
bool HolidayEnded(Quest const* quest);
// A holiday's quest whose holiday the event calendar runs now: it does so until the next server start (a command
// aside), so what the quest index says of it holds for the session. O(log events)
bool HolidayRuns(Quest const* quest);
// PN22: the yellow takes the bot's last plan counted (GoalRoute::ListNeeds); 0 without a plan, so the green rule
// holds nothing. Map thread
std::uint32_t YellowTakes(Player* bot);
// The quest of the bot's log as the one drop reads it (QuestLogRules' Abandon). Map thread
Planner::QuestLog::Held LogHeld(Player* bot, Quest const* quest);
// The log's slots one pass over the log reads for its green quests (logic-cost LG7): filled at the first quest that
// needs them and kept while the log stays as it is; the pass clears filled after each drop. Map thread
struct HeldSlots
{
    std::vector<Planner::QuestSlot> slots;
    bool filled = false;
};
Planner::QuestLog::Held LogHeld(Player* bot, Quest const* quest, HeldSlots& kept);

// Questing WQ18b: the failure record of a bot on an order as the accept and the log upkeep read it (QuestLogRules'
// Read), kept by the order's run and read again only after a write to the record (QuestFail::Reread): the executor's
// tick copies no rows and takes no lock. The second form finds the bot's running order; a bot on none reads anew.
// Map thread
std::shared_ptr<Planner::QuestLog::Record const> OrderRecord(Player* bot, Planner::QuestOrderRun& run);
std::shared_ptr<Planner::QuestLog::Record const> OrderRecord(PlayerbotAI* botAI, Player* bot);
// Questing-2 QS25b (QS.25), off an order too (grind's pick): the bot's kill values (NewRpgInternal::KeepKillValues)
// built anew from its log's needs when the log, the level, the group's size or the given-up quests changed since
// `log` (their signature, kept by the caller); nothing while the quest index builds. Bot's thread, no database
void KeepLogKillValues(PlayerbotAI* botAI, Player* bot, std::uint64_t& log);
// Awareness-7 AZ11: appends the creatures the quests in the player's log ask for, done or not: those they name, those
// whose kill credits them and those that drop their items (QuestExec::SeekCreatures). While the quest index builds
// only the named ones. The player's map thread, no database
void AddLogCreatures(Player* player, std::vector<std::uint32_t>& entries);

// Questing WQ34 (WQ.46): whether a bot KeepsLogRule covers takes a quest, QuestLogRules' Accepts with the game's
// answer for that quest (CanTakeQuest, WQ41), its holiday and whether the quest index lists it as impossible (not
// listed while the index builds). The facts (the grey level, the failure record, the path's quest, the index) are read
// at the first quest that asks and kept for the one search or menu; an accept changes none of them. The bot takes
// nothing in another race's start zone, and in its first zone only in its own but a class quest (FarTaste::TakesIn).
// Map thread
class LogAccept
{
public:
    // `objectiveQuests`: as Take::Facts'; empty: those of the outdoor PvP visit the bot is on (WOP15)
    explicit LogAccept(Player* bot, std::span<std::uint32_t const> objectiveQuests = {})
        : _bot(bot), _objectiveQuests(objectiveQuests)
    {
    }
    LogAccept(LogAccept const&) = delete;
    LogAccept& operator=(LogAccept const&) = delete;

    // Why the bot takes the quest not, the first reason that holds; None: it takes it
    Planner::QuestLog::Refusal Refuses(Quest const* quest);
    bool Allows(Quest const* quest);

private:
    Player* _bot;
    bool _built{false};
    std::int32_t _grayLevel{0};
    std::uint32_t _yellowTakes{0};
    std::uint32_t _craftQuest{0};  // Planner::CraftQuestOf
    std::vector<std::uint32_t> _givenUp;
    std::span<std::uint32_t const> _objectiveQuests;
    std::shared_ptr<Planner::QuestIndex const> _index;  // null while it builds
};

// The one accept for a single quest outside a giver's menu (a start item, a shared quest, a party's escort, the
// accept-all action): LogAccept's for a bot KeepsLogRule covers, else SpecialisesUnchosen beside the caller's own
// checks
bool LogAccepts(PlayerbotAI* botAI, Player* bot, Quest const* quest);

// Whether the quest teaches a specialisation the bot's skill path did not choose (WPC.43): no accept of a bot's own
// takes it, whatever drives the bot. False while the quest index builds
bool SpecialisesUnchosen(Player* bot, Quest const* quest);

// Whether a bot KeepsLogRule does not cover takes a quest a giver offers: upstream's filter (the game's checks, worth
// and capable doing) and SpecialisesUnchosen
bool FreeBotTakes(Player* bot, Quest const* quest);

// Player::CanInteractWithQuestGiver without the distance check.
bool CanInteractWithQuestGiver(Player* bot, Object* questGiver);
// constraints: the bot's test constraints (a TestConstraints::Set, GiverSought); 0 outside a test. A bot KeepsLogRule
// covers asks LogAccept (take: the search's, else one of its own), which holds the game's take check (WQ41): a giver
// offering only takes the one accept refuses is none to seek, and a planned take left open there is no give-up
// (QuestFail cannot_take is a giver that does not offer it, WQ18c)
bool HasQuestToAcceptOrReward(Player* bot, WorldObject* object, TestConstraints::Set constraints = 0,
                              LogAccept* take = nullptr);
// questing WQ43: whether the reward's items (the choice and the fixed ones) fail only for room: the bags are full for
// one of them, stored one after the other as the game does, and the game takes every other (a unique or limited item
// is no matter of room)
bool RoomRefusesReward(Player* bot, Quest const* quest, uint32 choice);
// Whether the bot may own the reward choice: false for a unique item it has (no room helps); full bags are no reason
bool CarriesChoice(Player* bot, Quest const* quest, uint32 choice);
// The first choice the bot may own, 0 without one: what the search for an ender and the plan's listing ask the room
// for. The hand-in itself and the order's end take the best of the choices it may own
// (NewRpgBaseAction::BestRewardIndex)
uint32 AskedChoice(Player* bot, Quest const* quest);
// planner-9 PR5 (PR.4): whether the game refuses a ready quest's reward for more than room (a once-only item the bot
// carries, money short): no hand-in of it can succeed, room or not
bool RefusedBeyondRoom(Player* bot, Quest const* quest);
// With no upgrade among the choices the bot may own, the one the item answer makes worth most: its index. Nothing with
// an upgrade among them (the score picks), and for a bot that keeps no possessions
std::optional<uint32> OutletChoice(PlayerbotAI* botAI, Quest const* quest);
// questing WQ43: whether a ready quest's reward can be had: the game takes it now, or a bot of the living world (on an
// order or planner-owned, KeepsLogRule) may make the room for it (HandInRoomRules.h; constraints: nodestroy). No bag
// scan: the room is made at the hand-in itself (NewRpgBaseAction::MakeRoomForHandIn)
bool HandInRewardable(Player* bot, Quest const* quest, uint32 choice, TestConstraints::Set constraints);
bool IsQuestWorthDoing(Player* bot, Quest const* quest);
bool IsQuestCapableDoing(Player* bot, Quest const* quest);

// Nearest giver in the new RPG target caches with something to accept or reward, leaving out givers
// the book of failures keeps the bot from (Planner::GiverRefused). With a distanceLimit the giver the bot is on its way
// to comes first, at any distance (QuestExec::GiverHeld). A distanceLimit of 0 searches the whole cache.
ObjectGuid FindQuestGiver(PlayerbotAI* botAI, float distanceLimit = 0.0f);

// A shapeshift a spell or an item use is refused in: any form but a stance (SpellInfo::CheckShapeshift; the same
// test as the item-use framework's view, ItemUse.cpp). The quest executor's uses and a craft leave it first (WQL2b
// note 1)
bool RealShapeshift(Player* bot);
}  // namespace NewRpgHelpers

#endif
