/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_BRIDGEINTENTEFFECT_H
#define PLAYERBOTS_BRIDGEINTENTEFFECT_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <thread>
#include <vector>

class OllamaBotRandomChatter;

namespace PlayerbotBridge
{
// The verbs, append only (the wire's order). The goal verbs (WT18a, from GoTo on) hand the planner a goal of source
// bridge (Planner::BridgeGoal): it outranks the bot's own until it ends, a new bridge goal replaces it, and a group's
// goal is never replaced. Each refuses before any change with a reason:
//   GoTo (go_to), PlaceName: a trip to a known place or x,y,z,map (RPG_TRAVEL); UnknownPlace, AlreadyThere,
//     NoRoute (one route search), CannotNow inside an instance.
//   Quest (quest), QuestId: do this log quest alone, by the rules of every quest (Planner::DoOnlyQuest); NoSuchQuest
//     when it is not in the log or failed, GoalHeld for a member of a questing group or a company.
//   Errands (errands): an errand trip near the bot (RPG_ERRANDS); SetHearth (set_hearth): a trip to the nearest
//     fitting inn on its map and a bind there; NothingHere when no stop or inn is in reach.
//   GrindHere (grind_here), GatherHere (gather_here): around the bot (RPG_GO_GRIND, RPG_DO_GATHER); NothingHere in a
//     town or an inn, or without herbalism or mining; CannotNow inside an instance.
//   MeetAt (meet_at), PlaceName: GoTo with the meeting as its reason.
//   PausePlan (pause_plan): the bot's plan stops, the bot stands idle until ResumePlan (resume_plan) or ten minutes;
//     ResumePlan also ends a bridge goal.
//   Every goal verb: NotPlanner when the planner does not run the bot (a real master such as a
//   player's group, not persistent), GoalHeld when a group's goal holds the slot.
// The social verbs (LC16d) are done at once: Emote (emote) a gesture, Roll (roll) a roll of 1-100, Ready (ready) the
// answer to the group's open ready check, LeaveGroup (leave_group) the bot leaves its group. With a counterpart
// (LC16e): JoinGroup (join_group) the bot joins the partner's group, ShareQuest (share_quest) shares a quest of its
// log with its group, AcceptQuest (accept_quest) takes the quest a group member shared with it, by the quest log's own
// accept rule (LC33). The fight verbs (LC17a): Attack (attack) an enemy creature by name, any the bot sees;
// Pull (pull) one creature near the bot's group, by its tank or a ranged attacker. Cast (cast, LC17b) a helpful spell
// of the bot's own on a friend by name, or on itself. UseItem (use_item, WI10a) an item the bot wears or carries, on
// itself or on a unit by name, through the item-use framework (ItemUse::Use, caller ability); a refusal is the
// framework's cause, collapsed onto these values. The wish verbs (groups-2 GR16, GR.9): WishHold (wish_hold) the person
// asks a company member to wait with the wish it said, WishGo (wish_go) the person agrees to it
// (CompanyWishes::Board::Answer); NoWish when it has said none now. TakeSeat (take_seat, groups-2 GR19b) the person
// takes the seat the bot's assembly offered it (AssemblyMgr::TakeSeat): GroupFull when no open slot takes it, Over when
// the request ended, NoOffer when it offered the person none. GroupAim (group_aim, groups-2 GR20) the person names what
// its company is for, questing or an elite quest of the bot's log (GroupPurposeMgr::SetAim) or a dungeon by name
// (groups-3 GC10, GroupPurposeMgr::NameDungeon): NoCompany when the bot's group holds none, NotWithYou when another
// owns it, Wings* when the name fits several wings, DungeonLevel, NoWay or NotThere when no bot of it goes. LeadWay
// (lead_way, groups-3 GC13) the person of a dungeon party goes first itself or lets the party's tank bot
// (GroupPurposeMgr::HearPerson): NoDungeon outside such a party, NoTank when no bot of it tanks. In such a party
// WishHold and WishGo are the person's words on the run: the pause, the start and the going on.
// SideOrder (side_order, battlegrounds VB20a) the person asks the bots of its side in a battleground to guard, take or
// help a place, to come with it, or to go on as they like (SidePlan::Ask). The only act there, and there alone.
// JoinGuild (join_guild, guilds WGU6c) the person asks for one guild with the bot (GuildBook::JudgePersonAsk): the bot
// comes into the person's guild, out of its own in the same step, or its guild of bots invites the person.
// GuildOrder (guild_order, guilds WGU6g) a guildmate asks the bot to make or gather an item for them, or cancels it.
enum class Intent : uint8_t
{
    Follow,
    Stay,
    Flee,
    Pull,
    Mark,
    FocusHealing,
    Formation,
    GoTo,
    Quest,
    Errands,
    SetHearth,
    GrindHere,
    GatherHere,
    MeetAt,
    PausePlan,
    ResumePlan,
    Emote,
    Roll,
    Ready,
    LeaveGroup,
    JoinGroup,
    ShareQuest,
    AcceptQuest,
    Attack,
    Cast,
    UseItem,
    WishHold,
    WishGo,
    TakeSeat,
    GroupAim,
    SideOrder,
    LeadWay,
    JoinGuild,
    GuildOrder
};

enum class Result : uint8_t
{
    Rejected,
    Unavailable,
    Applied,
    Failed
};

// Why Execute refused an order (Rejected), so the caller can word it for the partner. None for every other result and
// for refusals that are no concern of the partner's: a malformed or stale order, or the caller's own admission.
enum class Refusal : uint8_t
{
    None,
    Dead,              // The bot is dead or a ghost.
    Battleground,      // The bot is in a battleground or an arena.
    Travelling,        // The bot is on a flight path.
    NotWithYou,        // Follow: the partner is not in the bot's group.
    TooFar,            // Follow: the partner is on another map or in another instance.
    NotInGroup,        // Mark, focus healing: the bot has no group; formation: the partner is not in it.
    Unreachable,       // No complete short path (kept as a refusal word; no act gives it since LC17e).
    TargetNotVisible,  // Attack, mark, focus healing: the bot does not see the target.
    NoTarget,          // Attack: the target is not the bot's own.
    CannotNow,     // The verb's own state rule (mounted, no opponent, raid marking, not a healer, an instance, ...).
    NotPlanner,    // Goal verbs: the planner does not run the bot.
    GoalHeld,      // Goal verbs: a group's goal holds the bot.
    UnknownPlace,  // GoTo, MeetAt: no such place.
    NoRoute,       // GoTo, MeetAt: no route from the bot to the place.
    NoSuchQuest,   // Quest: not in the bot's log, or failed.
    NothingHere,   // Errands, SetHearth, GrindHere, GatherHere: nothing to do here.
    AlreadyThere,  // GoTo, MeetAt: the bot is at the place.
    UnknownName,   // Attack, mark, focus healing, quest: nothing of that name the bot sees or has in its log.
    NoWish,        // WishHold, WishGo: the bot has no open wish (groups-2 GR16).
    // JoinGroup, a person into a random bot's group of bots (groups-2 GR18, CompanyRules::PersonJoins), by its term:
    GroupFull,   // a person is in it already, or it holds as many bots as a company may.
    Busy,        // a seat holds the group (a dungeon or an elite party).
    LevelApart,  // a bot's level is too far from the person's.
    NoGain,      // a bot that knows the person would lose by it.
    Stranger,    // a bot that does not know the person would lose by it.
    // TakeSeat (groups-2 GR19b; full is GroupFull):
    Over,     // the bot's call for its party ended.
    NoOffer,  // the bot offered the person no seat.
    // GroupAim (groups-2 GR20):
    NoCompany,  // the bot's group holds no company.
    // AcceptQuest (LC33), the quest log's one accept (QuestLogRules.h) by its reason; one word on the wire:
    QuestGrey,         // beneath the bot by now.
    QuestRepeats,      // daily, weekly or repeatable.
    QuestHolidayOver,  // its holiday is not running.
    QuestGivenUp,      // the bot gave it up before.
    QuestImpossible,   // listed as one no bot can finish.
    QuestOutranked,    // green while enough yellow quests wait.
    QuestAbroad,       // of another race's start zone.
    // LC29a: the partner is a bot and the act is no speech (PartnerRefusal). The catalogue lists it for every
    // such act; no row names it.
    OnlyTalk,
    // AcceptQuest (WPC45a), after the others so that the world log's ids stay: the quest teaches a specialisation the
    // bot's skill path did not choose.
    QuestCraftChoice,
    // GroupAim with a dungeon (groups-3 GC10), after the others for the same reason. No bot of the
    // company goes; the asked one's own reason (DungeonCompanyRules::Answer):
    DungeonLevel,  // its level is outside the dungeon's band.
    NoWay,         // it has no way there on foot.
    NotThere,      // bots cannot run it, or it is closed.
    // The name fits several wings of one map (BridgeDungeonNames.h); one word on the wire, a sentence per map:
    WingsMonastery,
    WingsBlackrockDepths,
    WingsStratholme,
    WingsMaraudon,
    WingsDireMaul,
    // LeadWay (groups-3 GC13):
    NoDungeon,  // the bot is in no dungeon party with the person.
    NoTank,     // no bot of the party tanks.
    // JoinGuild (guilds WGU6c, GuildRules::PersonGuild); a stranger is Stranger:
    NoGuild,       // neither has a guild the other could join.
    NoRight,       // the person may not invite into its guild.
    GuildStays,    // the bot is in another person's guild.
    NotClose,      // the bot does not know the person well enough to leave its guild.
    GuildLoyal,    // it is loyal to its guild.
    GuildFriends,  // its friends are in its guild.
    NotTaken,      // the bot's guild does not take the person.
    AskOfficer,    // another member of the bot's guild would have to invite.
    // GuildOrder (guilds WGU6g):
    NoGuildmate,     // the person and the bot are not in one guild.
    CannotMake,      // the bot neither makes nor gathers it.
    ItemBound,       // it is bound to who makes it.
    CrafterBusy,     // the bot has as many orders to work as it may.
    TooManyOrders,   // the person has as many open orders as it may.
    AlreadyOrdered,  // the person's order of it is open.
    TooSoonAgain,    // one ended unfilled a moment ago.
    NoOrder,         // no open order to cancel.
    NoMail           // the materials cannot be mailed, or one cast of them does not fit a mail (WGU6h).
};

// Formation only: the wire shapes, mapped to playerbots formations (close -> near, spread -> far, line -> line).
enum class FormationShape : uint8_t
{
    None,
    Close,
    Spread,
    Line
};

struct Order
{
    Intent Operation = Intent::Stay;
    uint64_t Bot = 0;
    // The conversation partner: the speaker of the line the bot reacts to (the field keeps the wire's old name).
    uint64_t Controller = 0;
    // The bot's group when the line was captured, 0 for an ungrouped bot; Execute refuses once it no longer matches.
    uint64_t Group = 0;
    uint64_t Target = 0;
    uint8_t Icon = 0;
    // Formation only: the shape; None on every other verb.
    FormationShape Shape = FormationShape::None;
    // GoTo and MeetAt only: a known place's name or "x,y,z,map", at most MaxPlaceName characters; empty otherwise.
    std::string PlaceName = {};
    // Quest only: the quest id; 0 otherwise.
    uint32_t QuestId = 0;
    // A unit's or quest's name instead of Target or QuestId (exactly one of the two), at most MaxName characters:
    // Execute looks it up among what the bot sees or has in its log; empty otherwise. A place name stays in PlaceName.
    std::string TargetName = {};
    std::string QuestName = {};
    // An item the bot carries and a spell it knows, by name (at most MaxName characters), for a row that takes one;
    // empty otherwise. Execute looks them up among the bot's items and spells.
    std::string ItemName = {};
    std::string SpellName = {};
    // A choice parameter's index into its Choices, for a row that takes one (OrderField::Choice); 0 otherwise.
    uint8_t Choice = 0;
    // A count, for a row that takes one: at least 1; 0 otherwise.
    uint32_t Count = 0;
};

constexpr std::size_t MaxPlaceName = 64;
constexpr std::size_t MaxName = MaxPlaceName;

// LC.7: the most steps one order holds.
constexpr std::size_t MaxSteps = 3;

// What one step of an order came to; Why as Execute's why.
struct StepOutcome
{
    Result Outcome = Result::Rejected;
    Refusal Why = Refusal::None;
};

// The group the next step of an order checks (groups-2 GR21c): the captured one, or after an applied join_group,
// take_seat or leave_group the bot's group then (none after a leave). The order's own group change is not a stale
// scope; "join me and follow" follows, "leave them and join me" joins.
constexpr uint64_t StepScope(Intent operation, Result result, uint64_t scope, uint64_t botGroup)
{
    bool const regroups =
        operation == Intent::JoinGroup || operation == Intent::TakeSeat || operation == Intent::LeaveGroup;
    return regroups && result == Result::Applied ? botGroup : scope;
}

// GC25 (GC.23): whether the act ends a "wait here": every order a standing bot cannot carry out does. A new verb must
// choose (no default: the selftest build fails on a verb left out).
constexpr bool EndsStay(Intent operation)
{
    switch (operation)
    {
        case Intent::Stay:
        case Intent::PausePlan:
        case Intent::WishHold:
        case Intent::Emote:
        case Intent::Roll:
        case Intent::Ready:
        case Intent::Mark:
        case Intent::Formation:
        case Intent::FocusHealing:
        case Intent::Cast:
        case Intent::UseItem:
        case Intent::ShareQuest:
        case Intent::AcceptQuest:
        case Intent::JoinGuild:
        case Intent::GuildOrder:
            return false;
        case Intent::Follow:
        case Intent::Flee:
        case Intent::Pull:
        case Intent::GoTo:
        case Intent::Quest:
        case Intent::Errands:
        case Intent::SetHearth:
        case Intent::GrindHere:
        case Intent::GatherHere:
        case Intent::MeetAt:
        case Intent::ResumePlan:
        case Intent::LeaveGroup:
        case Intent::JoinGroup:
        case Intent::Attack:
        case Intent::WishGo:
        case Intent::TakeSeat:
        case Intent::GroupAim:
        case Intent::SideOrder:
        case Intent::LeadWay:
            return true;
    }

    return true;
}

// LC.3: the acts that are speech. A new verb is none until it is named here.
constexpr bool IsSpeech(Intent operation) { return operation == Intent::Emote; }

// LC29a: whether the partner may ask for the act: a person (IsPersonPlayer) for any, a bot for speech only.
constexpr Refusal PartnerRefusal(Intent operation, bool person)
{
    return person || IsSpeech(operation) ? Refusal::None : Refusal::OnlyTalk;
}

// Construct only on the stack in OllamaBotRandomChatter::OnUpdate, after MapMgr::Update joins its workers.
// Friendship restricts ingress; that exact construction site remains a source-audited integration requirement.
class PostMapJoin final
{
public:
    PostMapJoin(PostMapJoin const&) = delete;
    PostMapJoin& operator=(PostMapJoin const&) = delete;
    bool Current() const;

private:
    friend class ::OllamaBotRandomChatter;
    PostMapJoin();
    std::thread::id const _thread;
};

// Synchronous only. The caller owns replay/rate/epoch/deadline/audience admission and supplies its last currentness
// check here. No order, game pointer, callback or phase scope is retained. Failed attempts must never be replayed.
// DS.14: the bot acts as itself in a conversation with the partner (Order::Controller). Execute checks plausibility and
// safety, never who leads the bot: the bot in the world, a bot, not in a battleground, not in flight, alive; the
// partner online and of the bot's team; the captured group still the bot's; then PartnerRefusal and each verb's
// own rule (the goal verbs': Intent's list). A unit, quest or place given by name is looked up only after the common
// and group rules and then passes the same checks as an id.
//
// One order of 1 to MaxSteps steps for one bot and partner, run in order as one command: every step's shape and the
// shared bot, partner, group and visibility distance are checked first, then authorize is called once; each step then
// re-reads the facts, passes its own checks and writes its event. A step that is not Applied ends the order. The result
// is Applied when every step applied, else the ending step's. outcomes, when given, receives one entry per step that
// ran after the admission, in order (empty when the order was refused before it).
Result Execute(PostMapJoin const& phase, std::span<Order const> steps, std::function<bool()> const& authorize,
               std::vector<StepOutcome>* outcomes = nullptr);
}  // namespace PlayerbotBridge

#endif
