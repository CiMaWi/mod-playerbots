/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_NEWRPGACTION_H
#define PLAYERBOTS_NEWRPGACTION_H

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "AttackAction.h"
#include "Duration.h"
#include "HeldTrip.h"
#include "MovementActions.h"
#include "NewRpgBaseAction.h"
#include "NewRpgInfo.h"
#include "NewRpgStrategy.h"
#include "Object.h"
#include "ObjectDefines.h"
#include "ObjectGuid.h"
#include "PlayerbotAI.h"
#include "PvpCoverRules.h"
#include "QuestDef.h"
#include "TravelMgr.h"

class Creature;
class Player;

namespace Planner
{
class NodeTargets;  // NodeTargets.h
}

namespace Planner::QuestFieldExec
{
struct Candidate;  // QuestFieldExec.h
}

namespace TravelLegs
{
struct Decision;  // TravelLegRules.h
}

class TellRpgStatusAction : public NewRpgBaseAction
{
public:
    TellRpgStatusAction(PlayerbotAI* botAI) : NewRpgBaseAction(botAI, "rpg status") {}

    bool Execute(Event event) override;

private:
    static constexpr char const* RPG_STATUS_CHANGED_KEY = "rpg_status_changed";
    static constexpr char const* RPG_STATUS_CHANGED_DEFAULT = "rpg status -> %status";

    void WhisperStatusChange(Player* owner, std::string const& statusName);
};

class StartRpgDoQuestAction : public Action
{
public:
    StartRpgDoQuestAction(PlayerbotAI* botAI) : Action(botAI, "start rpg do quest") {}

    bool Execute(Event event) override;
};

class NewRpgStatusUpdateAction : public NewRpgBaseAction
{
public:
    NewRpgStatusUpdateAction(PlayerbotAI* botAI) : NewRpgBaseAction(botAI, "new rpg status update")
    {
        // int statusCount = RPG_STATUS_END - 1;

        // transitionMat.resize(statusCount, std::vector<int>(statusCount, 0));

        // transitionMat[RPG_IDLE][RPG_GO_GRIND] = 20;
        // transitionMat[RPG_IDLE][RPG_GO_CAMP] = 15;
        // transitionMat[RPG_IDLE][RPG_WANDER_NPC] = 30;
        // transitionMat[RPG_IDLE][RPG_DO_QUEST] = 35;
    }
    bool Execute(Event event) override;

protected:
    // static NewRpgStatusTransitionProb transitionMat;
    const int32 statusWanderNpcDuration = 5 * MINUTE * IN_MILLISECONDS;
    const int32 statusWanderRandomDuration = 5 * MINUTE * IN_MILLISECONDS;
    const int32 statusRestDuration = 30 * IN_MILLISECONDS;
    const int32 statusDoGatherDuration = 15 * MINUTE * IN_MILLISECONDS;
};

class NewRpgGoGrindAction : public NewRpgBaseAction
{
public:
    NewRpgGoGrindAction(PlayerbotAI* botAI) : NewRpgBaseAction(botAI, "new rpg go grind") {}
    bool Execute(Event event) override;
};

class NewRpgGoCampAction : public NewRpgBaseAction
{
public:
    NewRpgGoCampAction(PlayerbotAI* botAI) : NewRpgBaseAction(botAI, "new rpg go camp") {}
    bool Execute(Event event) override;
};

class NewRpgWanderRandomAction : public NewRpgBaseAction
{
public:
    NewRpgWanderRandomAction(PlayerbotAI* botAI) : NewRpgBaseAction(botAI, "new rpg wander random") {}
    bool Execute(Event event) override;
};

class NewRpgWanderNpcAction : public NewRpgBaseAction
{
public:
    NewRpgWanderNpcAction(PlayerbotAI* botAI) : NewRpgBaseAction(botAI, "new rpg move npcs") {}
    bool Execute(Event event) override;

    const uint32 npcStayTime = 8 * IN_MILLISECONDS;
};

class NewRpgDoQuestAction : public NewRpgBaseAction
{
public:
    NewRpgDoQuestAction(PlayerbotAI* botAI) : NewRpgBaseAction(botAI, "new rpg do quest") {}
    bool Execute(Event event) override;
    // Awareness-3 AT62 (PLAN 3.13 rule 4): the walk's attack on the order's held target is this executor's own
    // engagement, run at once. KillsHeld: whether the held target's engagement is a fight (EngageHeld would reach
    // EngageTarget); EngageOnWay: that engagement, called by the walk only within reach and in sight, so it orders no
    // movement. Both false without a quest status or its executor
    static bool KillsHeld(PlayerbotAI* botAI);
    static bool EngageOnWay(PlayerbotAI* botAI);

protected:
    enum class HeldWork : uint8
    {
        Target,
        Talk,
        Object,
        Use,
        Beat,
        Bring
    };
    // The engagement the held target's work takes (EngageHeld's dispatch)
    HeldWork HeldWorkOf(NewRpgInfo::DoQuest& data);
    // WT35a: the seek of a target among the objective's entries, its engagement, and the end of a hold. only (here and
    // in the other seeks): the kind an order's pick chose, sought alone when the entries list it (questing-2 QS25b)
    // switching: a look for a nearer target than the held one takes only a target in sight and in the height band
    // (planner-3 PV4)
    bool SeekTarget(NewRpgInfo::DoQuest& data, float maxYards, uint32 only = 0, bool switching = false);
    bool EngageTarget(NewRpgInfo::DoQuest& data);
    void TraceGoing(NewRpgInfo::DoQuest& data, bool there, float yards, uint32 entry);
    // nodes: Planner::Nodes(), taken once per seek or tick by the caller (questing-2 QS25a)
    bool ValidTarget(NewRpgInfo::DoQuest& data, Creature* creature, Planner::NodeTargets const* nodes) const;
    // Planner PN42: whether a pick leaves a listed unreached spawn at its spawn point, which the approach would refuse
    // (GoTo::ListedRefusal), with its `quest_exec skip_unreached` row once per status and spawn
    bool SkipListed(NewRpgInfo::DoQuest& data, WorldObject const* target) const;
    // Questing-2 QS16a: awareness's judgement of a creature the bot would fight (Awareness::JudgeTarget), with its
    // row and an order's count; leftRows: the last row's time per creature (at most one a minute, as the grind's)
    Planner::TargetJudgement Judge(NewRpgInfo::DoQuest& data, Creature* creature);
    void ClearTarget(NewRpgInfo::DoQuest& data);
    void PassOver(NewRpgInfo::DoQuest& data, char const* reason);
    // awareness AW54d: an arrived order holds off after a look that left everything (NewRpgQuestWait.cpp)
    bool WaitAside(NewRpgInfo::DoQuest& data);
    // questing WQ33: a refused stand point or walk at a held target counts against its need, an act at one clears the
    // count (QuestFieldExec::StandRefused): the third closes the need
    void StandRefusal(NewRpgInfo::DoQuest& data);
    // The need in work cannot be done (its use, its stand points, its trigger): it closes with the word and the order
    // goes on (QuestFieldExec::CloseNeed), its quest given up unless givesUp is false
    void CloseWorked(NewRpgInfo::DoQuest& data, char const* word, bool givesUp = true);
    void StandWorked(NewRpgInfo::DoQuest& data);
    // A walk toward a held target (id its entry) or a place (id its key); when its record gives it up
    // (WalkRules.h) the target is passed over, a trigger's need counts it, and any other place ends the order as every
    // failed walk to it does (dest by value: travel may end the status, and data with it). The walk is judged (WT68,
    // PLAN 3.20 (8)): a place by GoTo (Away) within reach, a target by its approach within reach; reach is at most the
    // caller's own arrival distance, so the walk never stands while the caller still walks
    bool WalkOn(NewRpgInfo::DoQuest& data, WorldPosition dest, float yards, bool toTarget, uint32 id, float reach);
    void ResetWalk(NewRpgInfo::DoQuest& data);
    // The walk to the held target was given up: its `walk_stall` row and the pass-over
    void PassStalled(NewRpgInfo::DoQuest& data, float yards, uint32 entry);
    // WT35e (NewRpgQuestObject.cpp): the seek of the objective's object or container, and its engagement
    bool SeekObject(NewRpgInfo::DoQuest& data, float maxYards, uint32 only = 0);
    bool EngageObject(NewRpgInfo::DoQuest& data);
    // WT35f: the seek of the objective's talk creature and its gossip (NewRpgQuestTalk.cpp); the walk into the
    // objective's area trigger and its message (NewRpgQuestExplore.cpp)
    bool SeekTalk(NewRpgInfo::DoQuest& data, float maxYards);
    bool EngageTalk(NewRpgInfo::DoQuest& data);
    // Questing-4 QU25: the seek of an event's beaten giver and its engagement (NewRpgQuestTalk.cpp, BeatVerdict)
    bool SeekBeat(NewRpgInfo::DoQuest& data, float maxYards);
    bool EngageBeat(NewRpgInfo::DoQuest& data);
    // centre: the trigger's (an order keeps its aim in data.pos, questing-3 QT32)
    bool EngageTrigger(NewRpgInfo::DoQuest& data, WorldPosition const& centre);
    // Planner-4 PW3: the message of every open explore trigger of the log the bot stands in, from any order's tick
    void CreditTriggersHere(NewRpgInfo::DoQuest& data);
    // WT35b: the seek of a use rule's target and the item's use there (NewRpgQuestUse.cpp)
    bool SeekUse(NewRpgInfo::DoQuest& data, float maxYards, uint32 only = 0);
    bool EngageUse(NewRpgInfo::DoQuest& data);
    // The sources an act brings out (QuestExec::Work::Bring, NewRpgQuestBring.cpp): the look for one that came, else
    // for the act's target; the engagement of a target that is not killed; the act at a place (a trigger, an item),
    // and the same for the open needs of an arrived order
    bool SeekBring(NewRpgInfo::DoQuest& data, float maxYards, uint32 only = 0);
    bool EngageBring(NewRpgInfo::DoQuest& data);
    bool BringHere(NewRpgInfo::DoQuest& data, WorldPosition const& place);
    // Puts on what the quest's start item gives (a disguise) near the work; true while that takes the tick
    bool PutOn(NewRpgInfo::DoQuest& data, float yards);
    bool WorkBring(NewRpgInfo::DoQuest& data);
    bool bringOpen = false;  // WorkBring's last ask has an act of its own clocks (logic cost LH18): the poll goes on
    // Whether what an act brought out is still to be looted: no act before it, which could take the quest again
    bool LootsBrought(NewRpgInfo::DoQuest const& data);
    // The fight a use needs first: the target down or weak (useInFight: UseInFight then uses the item in the fight),
    // or the creature that stands in the way of the use
    bool FightBeforeUse(NewRpgInfo::DoQuest& data, Creature* foe, bool useInFight);
    // The held target's engagement and the seek of the objective being worked, by its work (WT35a-g)
    bool EngageHeld(NewRpgInfo::DoQuest& data);
    // covered: whether the look left a target out for a player
    bool SeekHeld(NewRpgInfo::DoQuest& data, uint32 only = 0, bool* covered = nullptr);
    bool SeekWork(NewRpgInfo::DoQuest& data, uint32 only);
    // The foes an act at the held object or talker brought out: a bot that goes past the players takes covered ones too
    bool SeekFoes(NewRpgInfo::DoQuest& data);
    // World PvP WP67b: a seek asks this last of a target it would take: true leaves it out, for a player the bot keeps
    // away from covers it (`service`: a talk, open to a bot whose flag is down). SeekHeld looks for the players once
    // per seek and seeks again with the covered ones when the bot goes past those players
    bool LeavesCovered(WorldObject const* target, bool service = false);
    // The bot does the status's work here, so nothing but covered targets counts against its patience
    static bool AtWork(NewRpgInfo::DoQuest const& data);
    // The held target is let go on the way to it: such a player came to it (WorldPvp::LetsGoCovered)
    bool LetGoCovered(NewRpgInfo::DoQuest& data);
    // questing WQ19a: the executor on an order (QuestFieldExec.h): its tick, its look (one per kind over every open
    // need's entries) and the need it picks, which becomes the executor's quest and objective
    bool DoOrder(NewRpgInfo::DoQuest& data);
    // The order's danger (NewRpgQuestDanger.cpp): true when the check ends here, the target or spot passed or the order
    // ended `danger`
    bool EndsInDanger(NewRpgInfo::DoQuest& data);
    // The attack on `foe`, whose way there is the order's walk: a give-up of it is heard (EndsInDanger)
    bool AttackFoe(NewRpgInfo::DoQuest& data, ObjectGuid foe);
    bool LookOrder(NewRpgInfo::DoQuest& data);
    // Groups-guilds WS17f (WS.49): at its group's held stop a member walks to the group's spot (`to_spot`) or stands
    // there while another is busy, as its last look answered (QuestOrderRun::spotWord)
    bool StepToSpot(NewRpgInfo::DoQuest& data);
    // Groups-guilds WS18e (WS.56, WS.64; NewRpgQuestCamp.cpp): a questing group's member out of a fight takes first a
    // creature in a fight with a present mate within helpYards (QuestGroupRules::AssistPick) that awareness takes,
    // asked without what an order's judgement writes (JudgeAssist). Its hold (DoQuest::assist) lasts while the
    // creature fights a present member or the bot (AssistHolds)
    bool TakeAssist(NewRpgInfo::DoQuest& data);
    Planner::TargetJudgement JudgeAssist(Creature* creature);
    bool AssistHolds(Creature* creature) const;
    bool EndAssist(NewRpgInfo::DoQuest& data, Creature* creature);
    void AskSpotAgain(NewRpgInfo::DoQuest& data, std::vector<Planner::QuestFieldExec::Candidate>& candidates);
    bool PickNeed(NewRpgInfo::DoQuest& data, uint32 need);
    // Questing-3 QT32 (QT.20): an arrived order's walk into the trigger of an open explore need (QuestFieldExec::
    // PickTrigger; look: the look is due, so a need is picked anew); one whose trigger gave nothing closes
    // (CloseWorked)
    bool WorkTrigger(NewRpgInfo::DoQuest& data, bool look);
    // questing WQ20: whether the order takes a target where it stands (QuestFieldExec::OnOrder: one of its place, or on
    // the way within the allowance); ValidTarget and the seeks ask it, so a nearer target off the way is not held.
    // nodes: Planner::Nodes(), taken once per check or look (questing-2 QS25a)
    bool OnOrder(NewRpgInfo::DoQuest const& data, WorldObject const* target, Planner::NodeTargets const* nodes) const;

public:
    // The bot's AI held through the channel of its pending quest use (PlayerbotAI::UpdateAI, as HoldTameChannel)
    static bool HoldUseChannel(PlayerbotAI* botAI);
    // The use of a quest item that takes a weak target only, in the fight that brought the target down (as
    // HoldTameChannel's recast). True while the bot uses it and waits for the credit instead of fighting. O(1)
    static bool UseInFight(PlayerbotAI* botAI);
    // Planner-5 PY23: the engine's spell hook (AllSpellScript, the caster's map thread): the opening spell the bot cast
    // at its held quest object went off, so the hold after the use starts
    static void NoteOpened(Spell const* spell, Unit* caster);

private:
    std::unordered_map<uint64, std::time_t> leftRows;
    // AX4: the joiners the last Judge or JudgeAssist foresaw, for the attack's row
    uint8 judgedJoins = 0;
    // World PvP WP67b, one look round: the players near, whether it leaves out what they cover, and whether it did.
    // Its seeks ask the running round (LeavesCovered); outside one nothing is left out
    struct CoverRound
    {
        CoverRound(CoverRound*& slot, WorldPvp::Cover players)
            : cover(std::move(players)), running(slot), outer(std::exchange(slot, this))
        {
        }
        ~CoverRound() { running = outer; }
        CoverRound(CoverRound const&) = delete;
        CoverRound& operator=(CoverRound const&) = delete;

        WorldPvp::Cover const cover;
        bool leaves{true};
        bool seen{false};

    private:
        CoverRound*& running;
        CoverRound* const outer;
    };
    CoverRound* coverRound = nullptr;
    // The latest look saw a target the order takes: one it left by judgment does not make the look an empty one
    bool lookHeld = false;
    // Awareness AS.65: the order whose blocked target walks are counted (its start), and how many passed over
    uint32 blockedOrderAt = 0;
    uint8 blockedPasses = 0;
};

// Attacks the target the quest executor or the gather status holds (questing WT35a, professions WR20c;
// SoughtTarget::Held; ported/adapted from mod-playerbots PR #2632, head d4e5d110): selects it, stops the walk,
// dismounts and attacks. One job: the seek and the approach are the executor's
class NewRpgAttackQuestTargetAction : public AttackAction
{
public:
    NewRpgAttackQuestTargetAction(PlayerbotAI* botAI) : AttackAction(botAI, "new rpg attack quest target") {}

    bool Execute(Event event) override;
    Unit* GetTarget() override;

    // A module that owns the bot's fights for a while refuses its own attacks here (mod-dungeon-clear: a member of a
    // live dungeon run, or one walking out of it, dungeons WD23-ii). Every caller of the door is covered: the quest
    // and gather executors and the walk's attack. Set once at startup; null: nothing refuses
    static inline bool (*refusesOwnFight)(PlayerbotAI* botAI) = nullptr;
};

// The kill on the way the bot holds (economy EC9b; GatherPassBy::NextWayStep): the walk into reach and sight, the
// attack, the wait for its loot. Below the loot actions and their looks, above the grind pick and the status actions
class KillOnTheWayAction : public MovementAction
{
public:
    KillOnTheWayAction(PlayerbotAI* botAI) : MovementAction(botAI, "kill on the way") {}
    bool Execute(Event event) override;

private:
    ObjectGuid _halted;  // the creature the bot left its way for
};

// Walks the trip's stops; at each it sells, buys and repairs at the vendor and turns in the completed quests whose
// ender stands there, then goes IDLE
class NewRpgErrandsAction : public NewRpgBaseAction
{
public:
    NewRpgErrandsAction(PlayerbotAI* botAI) : NewRpgBaseAction(botAI, "new rpg errands") {}
    bool Execute(Event event) override;

    // A vendor that walks along its route stays within this distance of its spawn point
    static constexpr float VENDOR_SEARCH_YARDS = 30.0f;

    // Tame Beast's channel on the bot's AI update (WU21b-2): the bot is in combat through it, so the errand action
    // does not run. True while the channel holds: the bot stands and channels, its AI waits (no attack of the beast
    // it tames); below the break-off health the channel is broken off and the bot fights (false). Without the channel,
    // in the fight of a beast that broke it (stun, knockback): true while it is cast again (TameRecastsInFight)
    static bool HoldTameChannel(PlayerbotAI* botAI);

    // The hand-in visit's talk with the ender (NewRpgHandInVisit.cpp)
    bool TalkToEnder(ObjectGuid ender) { return InteractWithNpcOrGameObjectForQuest(ender); }

private:
    // The tame part of a stop (NewRpgStable.cpp)
    bool TameAtStop(WorldTravel::ErrandTask& task, NewRpgInfo::Errands& data);
};

// Follows the trip's route leg by leg (RPG_TRAVEL): asks the route service, walks the waypoints, takes portals; a
// failed leg asks for a new route (at most TravelLegs::MAX_REPLANS), never a teleport. Flights come with WT8b
class NewRpgTravelAction : public NewRpgBaseAction
{
public:
    NewRpgTravelAction(PlayerbotAI* botAI) : NewRpgBaseAction(botAI, "new rpg travel") {}
    bool Execute(Event event) override;
    // The held trip's step for an action that runs before the follower: it takes no giver on the way. A call of
    // Execute there recurses without end (the giver search asks an approach that steps the trip again)
    bool StepHeld()
    {
        takesGivers = false;
        return Execute(Event());
    }
    static bool ConsumeScheduledWork(PlayerbotAI* botAI);
    // World PvP WP67a, for the steering layer's walk past a player (the bot's map thread). WayOn: the held trip's way
    // on past its order, whose own end is (endX, endY): the stored points left of its link, the waypoint in hand and
    // those after it on this map, as many as `points` takes; 0 when the order is not its walk leg's. AtTransport: its
    // transport leg is past the approach, so it waits at the dock, rides or steps off
    static std::size_t WayOn(PlayerbotAI* botAI, float endX, float endY, std::span<TravelRoute::Point> points);
    // Names the time at which the trip's next piece of way is ordered
    void NameNextPiece();
    // Whether the bot walks the last yards of a piece of way: its end is an event
    bool InLastYards() const;
    static bool AtTransport(PlayerbotAI* botAI);

private:
    bool takesGivers{true};
    // The far walk of the follower's legs (NewRpgTravelWalk.cpp); a status walks by GoTo and cannot call it (WT64b).
    // ownEnd (AT61b): the walk's own end where dest is a point on the way to it (a link's stored point, a probed
    // point); empty: dest
    bool MoveFarTo(WorldPosition dest, WorldPosition const& ownEnd = WorldPosition());
    // The trip's one order: through the node in hand onto the next link where the rule gives one (pathing-2 PB11,
    // TravelLegs::OrderThrough), else to dest
    bool OrderWalk(HeldTrip& travel, WorldPosition const& dest, WorldPosition const& ownEnd);
    // through: dest is that place beyond the node (TravelLegs::ThroughOrder::point). None: the mesh's way to it was
    // refused and nothing was ordered; only a through order answers so
    std::optional<bool> MoveFarToImpl(HeldTrip& travel, WorldPosition dest, WorldPosition const& ownEnd,
                                      std::optional<std::uint32_t> through);
    // A waypoint of a walk behind the bot: the row of the link walked to it (none: not on a link) and, where the walk
    // reached it by itself, its trace on the leg it was on
    void BookWaypoint(HeldTrip const& data, TravelWalk::LinkWalk const& walked, bool reached, uint32 leg,
                      uint32 legStartMs);
    // AT61b: a walk order's own end, the waypoint (the follower's last target before the order replaced it) or the
    // stand point round the goal; a stored or probed point ordered on the way there is a piece of the walk
    static WorldPosition WalkOwnEnd(HeldTrip& data, TravelRoute::Point const& order);
    bool StepTravel(HeldTrip* data, TravelProgress::Overdue overdue);
    bool RequestRoute(HeldTrip& data);
    bool TakeRoute(HeldTrip& data);
    // A route whose start reached no graph node (pathing PA160), or a walk with no polygon under the bot (PA199f): the
    // refusal at the bot's spot and its rescue on a floor nothing joined (joinsNone; FailedAttempts::Rules::RescueOf)
    bool StartRefused(HeldTrip& data, bool joinsNone);
    // A search that found every way out of the bot's spot refused (planner-8 PQ14, TravelRoute::ShutIn)
    bool SpotShutIn(HeldTrip& data, uint32 opensMs);
    // Drops the legs; the follower asks a new route from where the bot stands, REPLAN_DELAY_MS from now
    void AskRouteAgain(HeldTrip& data);
    bool UsePortal(HeldTrip& data);
    bool DoorRefused(HeldTrip& data, uint32 targetMap, uint8 state);
    bool UseStaticPortal(HeldTrip& data);
    bool TalkFlightMaster(HeldTrip& data);
    bool UseHearth(HeldTrip& data);
    // The class teleport leg's cast (TravelLegs::TeleportRefusalWord: a refusal fails the leg)
    bool CastTeleport(HeldTrip& data);
    void ClickObject(GameObject* object);  // as a player's client does: off the mount, standing, facing it
    // cause: a stuck leg's classified give-up cause, the record's word for it (BotTravel::NoteFailure)
    bool LegFailed(HeldTrip& data, TravelLegs::FailReason reason, char const* cause = nullptr);
    // After a fly leg failed in the air: the flight down or the fall (TravelLegs::StartDescent, StepDescent)
    bool FlyDown(HeldTrip& data, TravelLegs::Decision const& down);
    bool Arrive(HeldTrip& data, bool stuck = false);
    // why: the log's word; source: the Travel event's ("abort:<reason>", TravelLegs::AbortSource)
    // A ship's rider gets off first (TravelLegs::BeginOffFirst): the end waits. noted: the record of failed attempts
    // has this end already (a failed leg's, LegFailed; an end that waited for the deck)
    void EndTrip(HeldTrip& data, StatusEnd::Outcome outcome, char const* why, char const* source, bool noted = false);
};

// A trip at a transport leg past its approach (waiting at the dock, boarding, aboard, walking off) keeps the bot on
// foot: the boarding and exit moves dismount it, and the mount check would mount it again before the next one (WT54)
bool TravelKeepsOnFoot(PlayerbotAI* botAI);
// A vessel's edge holds the bot's eating and drinking: the held trip's transport leg from its dock on to its end,
// unless it waits or rides with its docking far ahead (TravelLegs::HoldsUpkeep, PA91), a get-off without a trip and a
// follower with a docking near (CN.110)
bool TravelHoldsUpkeep(PlayerbotAI* botAI);

class NewRpgTravelFlightAction : public NewRpgBaseAction
{
public:
    NewRpgTravelFlightAction(PlayerbotAI* botAI) : NewRpgBaseAction(botAI, "new rpg travel flight") {}
    bool Execute(Event event) override;
};

#endif
