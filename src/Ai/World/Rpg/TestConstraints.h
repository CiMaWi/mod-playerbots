/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_TESTCONSTRAINTS_H
#define _PLAYERBOT_TESTCONSTRAINTS_H

#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "TestConstraintTypes.h"

// A test's constraints on a bot (`playerbots route constraint|hold|release`, functional tests): named per-bot
// switches, all rows of one table. A choice row is read where the bot already decides; a state row is applied on the
// bot's map thread when it is set and undone when it is cleared (TravelOrders, TestOrders.cpp). Kept in
// PlayerbotAI::testConstraints, not saved. Orders are taken before the idle gate, so a held bot runs an order and holds
// again when it ends. Player-free for the selftest. Adding a constraint: a row, its gate or apply/undo pair, and a
// selftest line
namespace TestConstraints
{
// Every store of a set is a Set (TestConstraintTypes.h): PlayerbotAI::testConstraints, TravelOrder::on and off,
// TestConstraintStates.cpp asserts both
constexpr Set PLANNER = Bit(0);    // planner goals and jobs
constexpr Set STATUS = Bit(1);     // the weighted random status pick
constexpr Set ERRAND = Bit(2);     // an idle bot under water stays there (BreathActions.cpp)
constexpr Set HEARTH = Bit(3);     // hearth and class teleport legs, the off-mesh hearth and the planner's inn goal
constexpr Set NOFIGHT = Bit(4);    // starts no fight; creatures ignore the bot and its pets
constexpr Set NODAMAGE = Bit(5);   // takes no damage
constexpr Set FLYFAIL = Bit(6);    // a fly leg fails in the air past its middle (the way down, upkeep WU26b)
constexpr Set FLYABORT = Bit(7);   // as flyfail, as the trip's last failure: the trip ends once the bot is down
constexpr Set NODESTROY = Bit(8);  // destroys no bag item for space (bank-mail WB7d)
constexpr Set NOTAXI = Bit(9);     // plans no flight leg (travel WT55a: walk-only trips)
// mounts on its own no more (living-conversation LC17a; 1024, not 512, which travel's notaxi takes)
constexpr Set NOMOUNT = Bit(10);
constexpr Set FLEE = Bit(11);     // in PvP combat it flees from the enemy players attacking it (world PvP)
constexpr Set NOUSE = Bit(12);    // uses no item on its own; only the console's requests pass (item use WI2)
constexpr Set NOSPEND = Bit(13);  // counts as a member of the item use control cohort (item use WI10)
// world PvP's rules count its master, in a bot group its leader, as a game client (world-pvp WP37a)
constexpr Set REALMASTER = Bit(14);
// a PvpTest fighter: world PvP's rules leave the bot out (today's attack on sight) and its engaged rows carry the
// pvptest tag (world-pvp WP37b)
constexpr Set ONSIGHT = Bit(15);
// plans no own flying, it flies only on a taxi (travel WT61b; the first bit past 16, the set was 32 bits from
// travel landing 6, 64 since shared-tools ST27b)
constexpr Set NOFLY = Bit(16);
// the bot's own AI starts no spell (living-conversation LC17c; the bridge's ordered cast is exempt)
constexpr Set NOCAST = Bit(17);
// a choice row past the state bits (questing WQ1): the bot accepts no quest and drops none by itself
constexpr Set NOQUEST = Bit(18);
// a wander status's NPC stop sells, buys and repairs at no vendor it meets (planning WT63c; 262144 is questing's
// noquest, landed with WQL1; 1048576 clashes with no other row)
constexpr Set NOVENDOR = Bit(20);
// the planner's job answers are dropped as failed, so the idle step falls back (planning WT63e; 524288 is used by no
// other plan's row)
constexpr Set NOPLAN = Bit(19);
// every ride of a transport link costs the route no time, so a test's case rides (travel WT70c, WT.55;
// 2097152 since travel landing 7: 262144 is questing's noquest)
constexpr Set FREERIDE = Bit(21);
// a quest without progress writes its stall row after QuestFailRows.h's SHORT_LIMIT_MS (questing WQ38; 2097152 is
// travel's freeride on the main line, so the next bit)
constexpr Set SHORTGIVEUP = Bit(22);
// its MeshMiss rows are written where a walk is ordered and where it ends, so a walk's rows are its own (travel
// WT64b; 8388608: 4194304 is questing's shortgiveup)
constexpr Set WALKFLUSH = Bit(23);
// the combat engine writes the bot's combat actions, its idle ticks' rejected candidates and once its known abilities
// as world-log decision rows (combat-foundation CF1; bit 24: 4194304 is questing's shortgiveup on the main line and
// 8388608 travel planning's walkflush on its branch)
constexpr Set CASTTRACE = Bit(24);
// the skill path weighs every learnable recipe and takes the fastest climb whatever its worth, so a test's craft has a
// queue (professions WR14b; bit 25: 8388608 is travel's walkflush, 16777216 combat's casttrace)
constexpr Set ANYPATH = Bit(25);
// the record of failed attempts expires from a 20 s base instead of WorldTravel.StuckAvoidSeconds, the repeat rule and
// its cap unchanged (travel WT64c; bit 26: 33554432 is professions' anypath)
constexpr Set SHORTAVOID = Bit(26);
constexpr std::uint32_t SHORT_AVOID_MS = 20 * 1000;
// the ghost code reads the bot's death as 65 minutes older than it is, as the rotation's hour out of the world aged
// the night's deaths (upkeep WU33b; the core sets no ghost time; bit 27: 33554432 is professions' anypath, 67108864
// travel's shortavoid)
constexpr Set AGEDEATH = Bit(27);
constexpr std::int64_t AGED_DEATH_SECONDS = 65 * 60;
// the bot's own AI runs no action and it stays attackable: a test's patient or puller whose health and threat a script
// drives (combat-foundation CFM4; bit 28: 67108864 is the main line's shortavoid, 134217728 upkeep's agedeath)
constexpr Set PASSIVE = Bit(28);
// the random-bot manager's randomize and refresh skip the bot: a case bot is held still between its setup and its
// verdict (pathing PA64; bit 29)
constexpr Set NOFACTORY = Bit(29);
// upstream's grind pick "attack anything" takes no mob, as for a bot the planner leads while its goal is no chosen
// grind (WQ.45): a case that orders a quest with the planner held keeps the planner's no-grinding rule (questing-3
// QT48, QT.47; bit 30, questing's circuit until QT6b). Attackers, the executor's targets and every other pick are
// unchanged
constexpr Set NOGRIND = Bit(30);
// each walk leg of the bot's own route ends by one teleport to its last waypoint, its rows a walk's: a test skips the
// walks it does not test (test design, the user 2026-11-25; bit 31: bit 30 is questing's nogrind)
constexpr Set FREEWALK = Bit(31);
// the bot's `often` trigger fires at every check, with no random roll and no repeat delay: a timed case does not wait
// for the roll of a held bot whose engine runs few ticks (shared-tools ST7; the first bit past 32)
constexpr Set OFTEN = Bit(32);
// the bot's errand plan gets no profession offer and no tool shop offer: a held pool bot's inn trip is not replaced by
// its profession's trainer or tool vendor (shared-tools ST27c)
constexpr Set NOPROFESSION = Bit(33);
// a walk of the dead (to the corpse, a point, the leader or the grave) is taken as under way and the ghost is stopped:
// it stands, so the walk's progress test decides (awareness AW33b)
constexpr Set GHOSTSTALL = Bit(34);
// the bot's planner jobs take SLOW_PLAN_MS longer on their worker: a test's plan comes late, after the idle step's
// wait (GoalApply::PLAN_WAIT_MS) and after the 30 s a plan might once be old (planner-pool)
constexpr Set SLOWPLAN = Bit(35);
// the bot's errand plan gets no auctioneer stop: no stock, wanted-line or banked-stock offer, so a held bot of another
// plan's case takes no auction detour (auction house 2, AH20)
constexpr Set NOAUCTION = Bit(36);
// the bot takes every assembly offer it may take: the planner makes each a forced Join option (groups and guilds
// WS12c; GoalBuilder::AddOffers), as no provider prices joining yet
constexpr Set JOINS = Bit(37);
// the bot's way to its party's meeting place is refused, as a trip with no way would be: DO_JOIN answers cannot_come
// (groups and guilds WS12d; NewRpgDoJoinAction), so its slot is sought again
constexpr Set NOMEET = Bit(38);
// the leaving's judgement of a rise waits (Awareness::LeaveDue): a case places its risen bot first and turns the row
// off, so the bot is judged where the case puts it (awareness AW55, AW46's cause C)
constexpr Set LEAVEHOLD = Bit(39);
// the bot holds auction stock in its bank whatever its money sense (AuctionRules::Holder): a case's holder is certain,
// its keeps and sales stay drawn (auction house 2, AH11f)
constexpr Set HOLDER = Bit(40);
// the bot bids as one kind of bidder whatever its traits (AuctionRules::BidderOf): the least raise, the worth less the
// margin, or the worth only near a listing's end; a case's bid amounts and waits are its kind's (auction house 2, AH22)
constexpr Set BIDLEAST = Bit(41);
constexpr Set BIDWORTH = Bit(42);
constexpr Set BIDEND = Bit(43);
// the bot is a flipper whatever its greed (AuctionRules::IsFlipper): it builds resale lines at the auctioneer (AH22)
constexpr Set FLIPPER = Bit(44);
// the fight lost trigger never fires: the bot stays in a fight its judgement says to leave (awareness AW17, the stay
// arm of `aw-retreat`)
constexpr Set NORETREAT = Bit(45);
// the bot's followers read none of its travel and its leader rule is off: it is followed as a player is (pathing PA170
// design §8; bit 46, kept free for it on the main line)
constexpr Set ASPLAYER = Bit(46);
// the scripted mover of `aw redirect` runs: the bot follows its course and nothing else acts on it (awareness-2 AS1;
// bit 47: 46 is taken on the awareness branch)
constexpr Set REDIRECT = Bit(47);
// The quest log keeps a client's 25 slots (the core's Player::SetUnlimitedQuestLog off)
constexpr Set CLIENTLOG = Bit(48);  // 46 is taken on an unlanded plan branch
// the steering layer's test source adds its entries (`aw steer`, awareness-2 AS5b; bit 49: 46 is another branch's)
constexpr Set STEER = Bit(49);
// the bot is in the questing draw's control group: its route draws nothing of its own (questing-4 QU49; bit 50)
constexpr Set NODRAW = Bit(50);
// the bot's field orders end a few times sooner: their stay, paid wait and look time are QuestFieldExec::QUICK_DIVISOR
// times shorter, so a test's order ends `time` or `dry` in a minute or two (questing-4 QU55; bit 51)
constexpr Set QUICKORDER = Bit(51);
// the bot is slowed (Hamstring's aura on it: half its speed for 15 s), renewed while no flight is under way, so a
// flight begins held (awareness-2 AS12b, the cases of the flight's get-free tools; bit 52: 46 is another branch's)
constexpr Set SLOW = Bit(52);
constexpr std::uint32_t SLOW_SPELL = 1715;
// groups and guilds WS13c (WS.31): a case bot forms and joins a questing group by itself only under it; a bot with any
// other constraint and without it neither asks nor is asked (QuestGroupBoard's forming; bit 53: 46 is another branch's)
constexpr Set QGROUPS = Bit(53);
// a bot held by noquest still computes and takes its dungeon's quests (dungeons WD27-ii; bit 54): the dungeon take list
// is the one quest choice it passes, every other quest choice stays held
constexpr Set TAKEQUEST = Bit(54);
// groups and guilds WS17c: a questing member's breaks ask the one rule no review (PlannerService SubmitGoals), so it
// never leaves its group by that rule; its activity and interlude leaves stay (bit 55: 54 is another branch's)
constexpr Set NOLEAVE = Bit(55);
// groups and guilds WS18h-c: the group's job reads the near route as spent (no near stop with quest work), so it
// prices the far lane and takes its far stop: a live case of the group's far trip needs no empty area (bit 56)
constexpr Set NEARSPENT = Bit(56);
// awareness-3 AT61b: the walk prices the bot's fight at the first fight's default, whatever fights it has won since
// its login, so a case of the way past against the fight (AT60 rule 2) does not hang on a pool bot's history;
// combat-foundation CF.209: item use's big cooldown rule (BurstsNow) reads no hard fight remembered (bit 57)
constexpr Set FIRSTFIGHT = Bit(57);
// combat-foundation CF19a, bit 58 (56 and 57 are other plans' rows): the pull's wait holds while the bot has the
// strategy
constexpr Set PULLWAIT = Bit(58);
// combat-foundation CF16b (CF.259), bit 59: the bot casts no row of kind Taunt (SpecRowTrigger), so a case's tank
// leaves the enemy to the threat it holds
constexpr Set NOTAUNT = Bit(59);
// test-tools-4 TV.8: a bot under any other constraint asks for a dungeon party (PlannerService DungeonsOf) only under
// it, so no case bot asks where its case does not mean it to (bit 60: 58 and 59 are combat foundation's)
constexpr Set ASKS = Bit(60);
// economy EC4b: each money change closes the bot's open income hour with that change's copper in it, so a case
// reads the hour's `decision earn roll` row at once instead of waiting an hour (bit 61)
constexpr Set EARNHOUR = Bit(61);
// combat-foundation CF21c (CF.335): the bot's tactic mask is the order's set (TravelOrder::tactics, `route constraint
// <bot> tactics=<name>+<name> on`) and the set's strategies are in its engines; off: the mask is empty and the
// strategies leave, those of a base scope stay in an engine of that context (bit 62)
constexpr Set TACTICS = Bit(62);
// planner-4 PW1b: the no-option bound's count and its fallback's clocks at seconds (PlannerService NoOptionBoundOf,
// FallbackAskMsOf, FallbackStatusMsOf): the bound is SHORT_BOUND_ANSWERS unstarted answers, a fallback status asks
// every SHORT_BOUND_ASK_MS and lasts SHORT_BOUND_FALLBACK_MS, so a case sees the stone home within a minute (bit 63)
constexpr Set SHORTBOUND = Bit(63);
constexpr std::uint8_t SHORT_BOUND_ANSWERS = 2;
constexpr std::uint32_t SHORT_BOUND_ASK_MS = 5 * 1000;
constexpr std::uint32_t SHORT_BOUND_FALLBACK_MS = 10 * 1000;
constexpr std::uint32_t SLOW_PLAN_MS = 40 * 1000;
// the far taste reads no zone balance draws (groups-2 GR24e), so a case's far choice does not hang on where the run's
// other bots stand; the bot's own draw is nodraw's (bit 64)
constexpr Set NOZONEDRAW = Bit(64);
// a test bot is set apart from free play: it forms no questing group, asks for no dungeon party and reads only its
// crew's offers by itself. The test tools post it on every bot they hold or constrain; no other row does it (bit 65)
constexpr Set ISOLATED = Bit(65);
// "questing only" for this bot alone (Playerbots.Test.QuestingOnly, WQ37, does it for every bot), so a scenario that
// needs it shares a server start with any other (bit 66)
constexpr Set QUESTONLY = Bit(66);
// the planner offers no move to a far place (events WHE3d), so a case's bot plans the quests where the case put it (bit
// 67)
constexpr Set NOFAR = Bit(67);
// an ordered trip walks to its goal by the mesh's own way however far it is, where the graph's roads would lead it
// round (world PvP WP67a: a case's bot must pass the player its case puts on the way; bit 68)
constexpr Set STRAIGHT = Bit(68);
// an outdoor PvP area the bot may choose is its forced choice, so a case about that choice does not hang on what else
// the bot could do (outdoor-pvp-objectives WOP16; bit 69)
constexpr Set OBJECTIVES = Bit(69);
// at assembly's join the bot counts as between two maps, as the asker or as a taker, until it is taken off (dungeons-4
// WJ3: that moment lasts one update, too short for a case to hit; bit 72)
constexpr Set JOINWAIT = Bit(72);
// pve-development WPE22: what the bot knows of the encounters at its next entry into an instance, in place of
// Playerbots.EncounterKnowledge and the book: every one, or none (none wins), so both sides of a comparison share one
// server start (bits 73 and 74)
constexpr Set KNOWSALL = Bit(73);
constexpr Set KNOWSNONE = Bit(74);
// pve-development WPE34: inside an instance the bot has the simulated flask and food effects (the strategy
// `worldbuff`); without it none has them, a bot uses what it owns (bit 75)
constexpr Set SIMBUFFS = Bit(75);
// class-combat-5 KG6: the bot has full ability (no reaction delay, no overlooks), one bot and not the server setting
// (bit 76)
constexpr Set FULLABILITY = Bit(76);
// awareness-8 BA1b: a flight from creatures does not look round for a free way, the old arm (bit 77)
constexpr Set NOWAY = Bit(77);
// the engine rule answers no shooter behind closed ground (awareness-8 BA3, the old arm)
constexpr Set STANDSHOT = Bit(78);
// a party member in an instance waits without a bound where creatures shut the way to its leader, and gives up as in
// the open world (awareness-9 BE1c, the old arm; bit 79)
constexpr Set FOLLOWWAIT = Bit(79);
// a flight from creatures takes no free way shorter than 50 yd (awareness-9 BE10, the old arm; bit 80)
constexpr Set FIFTYWAY = Bit(80);
constexpr Set FLY_FAILS = FLYFAIL | FLYABORT;

enum class Kind : std::uint8_t
{
    Hold,   // a gate reads the bit where the bot decides (`route hold` sets every one)
    Other,  // any other row: a bit its reader checks, or one with an apply and undo (APPLIED)
    Choice = Hold,
    State = Other
};

struct Row
{
    char const* name;
    Kind kind;
    Set bit;
    char const* where;  // the gate that reads it, or what apply and undo do
};

constexpr Row ROWS[] = {
    {"planner", Kind::Hold, PLANNER, "planner hook and idle gate"},
    {"status", Kind::Hold, STATUS, "idle status pick"},
    {"errand", Kind::Hold, ERRAND,
     "breath trigger: an idle bot under water does not swim up; off: the needs speak their levels again"},
    {"hearth", Kind::Hold, HEARTH, "trip and planner hearth, class teleport, off-mesh hearth"},
    {"noquest", Kind::Hold, NOQUEST,
     "rpg quest pick and a bag item's quest: no quest accepted, none dropped by the log upkeep; planner: no quest "
     "goal offered or kept (a company's share stays: the way to its person)"},
    {"nofight", Kind::Other, NOFIGHT, "immune to NPCs (bot and its pets), no grind or enemy player pick"},
    {"nodamage", Kind::Other, NODAMAGE, "god mode (CHEAT_GOD)"},
    {"flyfail", Kind::Other, FLYFAIL, "fly follower: the fly leg fails in the air past its middle, the trip replans"},
    {"flyabort", Kind::Other, FLYABORT, "fly follower: as flyfail with no replan left, the trip ends once down"},
    {"nodestroy", Kind::Other, NODESTROY, "loot and hand-in: no bag item destroyed to make room"},
    {"notaxi", Kind::Other, NOTAXI, "route request: no taxi known, the route and the bot take no taxi"},
    {"nomount", Kind::Other, NOMOUNT, "check mount state: the bot mounts on its own no more"},
    {"flee", Kind::Other, FLEE, "retreat trigger: in PvP combat it flees from the enemy players attacking it"},
    {"nouse", Kind::Other, NOUSE,
     "use path: the bot uses no item on its own, plans no skill perk and keeps no gem for its sockets; only the "
     "console's requests pass"},
    {"nospend", Kind::Other, NOSPEND, "spend rule and buff picker: the bot counts as a member of the control cohort"},
    {"realmaster", Kind::Other, REALMASTER, "world PvP rules: its master, in a bot group its leader, is a game client"},
    {"onsight", Kind::Other, ONSIGHT,
     "world PvP rules: the bot is outside them (attack on sight), its engaged rows tagged"},
    {"nofly", Kind::Other, NOFLY, "route request: no own flying, the bot flies only on a taxi"},
    {"nocast", Kind::Other, NOCAST,
     "PlayerbotAI::CastSpell: the bot's own AI starts no spell (an ordered cast is exempt)"},
    {"novendor", Kind::Other, NOVENDOR, "wander npc status: no vendor stop (sell, buy, repair)"},
    {"noplan", Kind::Other, NOPLAN, "planner job answer: dropped as failed, the bot falls back (planning WT63e)"},
    {"freeride", Kind::Other, FREERIDE, "route request: every ride of a transport link costs no time"},
    {"shortgiveup", Kind::Other, SHORTGIVEUP,
     "quest executor: the stall row's limit is two minutes without progress; a walk or a rest "
     "held up by a player it keeps away from: goes past after a sixth of its wait; its place given up for a "
     "player and the way off: a twelfth of their times"},
    {"walkflush", Kind::Other, WALKFLUSH,
     "route start, a held trip's end, GoTo's local piece: the MeshMiss rows written where a walk starts and ends"},
    {"casttrace", Kind::Other, CASTTRACE,
     "combat engine and combat record: the bot's actions, rejects, known abilities, effects, casts, heals and damage; "
     "recover: the branch each tick of a recovery ends in (rest_hold recover:<word>)"},
    {"anypath", Kind::Other, ANYPATH,
     "skill path inputs: every learnable recipe weighed, the fastest climb taken whatever its worth"},
    {"shortavoid", Kind::Other, SHORTAVOID,
     "failed-attempt record: the expiry base is 20 s instead of StuckAvoidSeconds (the repeat rule and the cap "
     "unchanged)"},
    {"agedeath", Kind::Other, AGEDEATH,
     "ghost way (corpse walk, spirit healer, repop): the death reads 65 minutes older than it is"},
    {"passive", Kind::Other, PASSIVE,
     "PlayerbotAI::DoNextAction: no engine runs an action (the bot stays attackable; the record's samples go on)"},
    {"nofactory", Kind::Other, NOFACTORY,
     "RandomPlayerbotMgr::Randomize and Refresh: return before they change the bot (gold, gear, level, revive); a dead "
     "bot stays dead"},
    {"freewalk", Kind::Other, FREEWALK,
     "route follower: a walk leg's rest is one teleport to its last waypoint, its rows a walk's"},
    {"often", Kind::Other, OFTEN, "often trigger (OftenTrigger::IsActive): fires at every check, no roll, no delay"},
    {"noprofession", Kind::Other, NOPROFESSION, "errand start: no profession offer and no tool shop offer in the plan"},
    {"ghoststall", Kind::Other, GHOSTSTALL,
     "find corpse and spirit healer: a walk of the dead is taken as under way with no move (its progress test "
     "decides)"},
    {"slowplan", Kind::Other, SLOWPLAN, "planner job (PlannerService SubmitGoals): its worker waits 40 s before it"},
    {"noauction", Kind::Other, NOAUCTION,
     "errand start: no auctioneer stop in the plan (an ordered auction visit stays)"},
    {"joins", Kind::Other, JOINS,
     "planner situation (PlannerService SituationOf): every offer the bot may take is a forced Join option"},
    {"nomeet", Kind::Other, NOMEET,
     "join wait (NewRpgDoJoinAction): the way to the party's meeting place is refused, the bot cannot come"},
    {"leavehold", Kind::Other, LEAVEHOLD,
     "leave danger trigger (Awareness::LeaveDue): a rise's judgement waits until the row is off; a leaving under way "
     "goes on"},
    {"nogrind", Kind::Other, NOGRIND,
     "grind pick (NewRpgGrindMultiplier): attack anything picks no mob, as for a planner bot without a grind goal"},
    {"holder", Kind::Other, HOLDER,
     "auction stock (AuctionVisit.cpp HolderKeeps, DrawUnsold): the bot is a holder; its keeps stay drawn"},
    {"bidleast", Kind::Other, BIDLEAST,
     "auction buy step (AuctionVisit.cpp BuyerAt): the bot bids the least raise, as long as the line waits"},
    {"bidworth", Kind::Other, BIDWORTH,
     "auction buy step (AuctionVisit.cpp BuyerAt): the bot bids the worth less the margin, as long as the line waits"},
    {"bidend", Kind::Other, BIDEND,
     "auction buy step (AuctionVisit.cpp BuyerAt): the bot bids the worth less the margin only near a listing's end"},
    {"flipper", Kind::Other, FLIPPER,
     "auction buy step (AuctionVisit.cpp BuyerAt, BuildResaleLines): the bot is a flipper; its kinds stay drawn"},
    {"noretreat", Kind::Other, NORETREAT,
     "fight lost trigger (awareness AW17): the bot does not retreat from a fight its judgement says to leave"},
    {"asplayer", Kind::Other, ASPLAYER,
     "follow rules (MasterBoardsAt, MasterLegOn, FillFollowers): followers read no travel of the bot and it waits for "
     "none; it is followed as a player"},
    {"redirect", Kind::Other, REDIRECT,
     "scripted mover (AwarenessRedirect.cpp, awareness-2 AS1): `aw redirect` runs only under it; nothing to apply"},
    {"nodraw", Kind::Other, NODRAW,
     "planner route build (GoalRoute::Build): the bot draws nothing among equal new starts, as the control group"},
    {"quickorder", Kind::Other, QUICKORDER,
     "quest executor (QuestFieldExec::End, BeginPaidWait): a field order's stay, paid wait and look time are a quarter "
     "as long"},
    {"clientlog", Kind::Other, CLIENTLOG,
     "applied (TestConstraintStates.cpp): the quest log keeps the 25 slots of a character a client plays"},
    {"steer", Kind::Other, STEER,
     "steering test source (Steering.cpp, awareness-2 AS5b): `aw steer` adds entries only under it; nothing to apply"},
    {"slow", Kind::Other, SLOW,
     "applied (TestConstraintStates.cpp, awareness-2 AS12b): a snare on the bot, renewed while it does not flee"},
    {"qgroups", Kind::Other, QGROUPS,
     "questing group forming (QuestGroupBoard Ask): a bot with other rows, and every bot while "
     "Playerbots.QuestGroup.FreeForming is off, forms and joins a questing group only under it; nothing to apply"},
    {"takequest", Kind::Other, TAKEQUEST,
     "dungeon take list (DungeonQuests.cpp ListOf): computed and acted on although noquest holds the bot; nothing to "
     "apply"},
    {"noleave", Kind::Other, NOLEAVE,
     "questing member's break (PlannerService SubmitGoals): asks no review, so the bot never leaves its group by the "
     "one rule; nothing to apply"},
    {"nearspent", Kind::Other, NEARSPENT,
     "group route build (GroupRoute::Build): a member's group reads its near route as spent and takes the far stop; "
     "nothing to apply"},
    {"firstfight", Kind::Other, FIRSTFIGHT,
     "awareness fight time (Awareness::FightSeconds): the first fight's default, whatever fights the bot has won; "
     "item use's big cooldown rule (BurstsNow): no hard fight remembered; nothing to apply"},
    {"pullwait", Kind::Other, PULLWAIT,
     "the pull's wait holds (WaitForAttackStrategy::ShouldWait) while the bot has the strategy; nothing to apply"},
    {"notaunt", Kind::Other, NOTAUNT,
     "spec row (SpecRowTrigger RuleHolds): a row of kind Taunt is never live, its Instead too; nothing to apply"},
    {"asks", Kind::Other, ASKS,
     "dungeon candidates (PlannerService DungeonsOf): the bot's planner may ask for a dungeon party; nothing to "
     "apply"},
    {"earnhour", Kind::Other, EARNHOUR,
     "income record (EarnFeed::OnMoney): each money change closes the open hour with its copper in it; nothing to "
     "apply"},
    {"tactics", Kind::Other, TACTICS,
     "applied: the mask is the order's set (tactics=<name>+<name>), its strategies in the engines, and its settings "
     "(tune=<key>:<value>+..), and what it plays without (without=<action>+kind:<kind>); off: all of it gone"},
    {"shortbound", Kind::Other, SHORTBOUND,
     "no-option bound (PlannerService): 2 unstarted answers, a fallback asks every 5 s and lasts 10 s; nothing to "
     "apply"},
    {"nozonedraw", Kind::Other, NOZONEDRAW,
     "planner route build (DrawsFor, QuestGroupBoard): the bot's far taste reads no zone balance draws"},
    {"isolated", Kind::Other, ISOLATED,
     "questing groups (FormsQuestGroups), dungeon candidates (MayAskDungeon) and assembly offers (ReadsOffer): the "
     "bot takes no part by itself; nothing to apply"},
    {"questonly", Kind::Other, QUESTONLY,
     "questing only (QuestingOnly: planner situation and idle pick): as Playerbots.Test.QuestingOnly, for this bot; "
     "nothing to apply"},
    {"nofar", Kind::Other, NOFAR,
     "planner's ranking (AddFarRoute): no option moves the lone bot to a far place's quests; nothing to apply"},
    {"straight", Kind::Other, STRAIGHT, "route request: a goal the mesh reaches is walked to directly at any distance"},
    {"objectives", Kind::Other, OBJECTIVES,
     "planner situation (AddObjectives): an outdoor PvP area no rule refuses the bot is a forced option; nothing to "
     "apply"},
    {"joinwait", Kind::Other, JOINWAIT,
     "assembly's join (AssemblyMgr LeadFactsOf, TakerFactsOf): the bot counts as between two maps; nothing to apply"},
    {"knowsall", Kind::Other, KNOWSALL,
     "map entry (PlayerbotAI::TakeEncounterKnowledge): the bot knows every encounter from its next entry on; nothing "
     "to apply"},
    {"knowsnone", Kind::Other, KNOWSNONE,
     "map entry (PlayerbotAI::TakeEncounterKnowledge): the bot knows no encounter from its next entry on; nothing to "
     "apply"},
    {"simbuffs", Kind::Other, SIMBUFFS,
     "instance entry (mod-dungeon-clear ApplyEntryDefaults): simulated flask and food effects from its next entry on; "
     "nothing to apply"},
    {"fullability", Kind::Other, FULLABILITY, "BotSkill::Full: the bot has full ability; nothing to apply"},
    {"noway", Kind::Other, NOWAY,
     "a flight's entries (awareness-8 BA1b LookRound): the flight looks for no free way; nothing to apply"},
    {"standshot", Kind::Other, STANDSHOT,
     "engine rule (awareness-8 BA3 ShotFromClosed): a melee bot shot from ground it may not enter stands there; "
     "nothing to apply"},
    {"followwait", Kind::Other, FOLLOWWAIT,
     "walk's choice (awareness-9 BE1c StepWalk): a party member in an instance never walks on past what shuts the way "
     "to its leader; nothing to apply"},
    {"fiftyway", Kind::Other, FIFTYWAY,
     "a flight's entries (awareness-9 BE10 LookRound): the flight takes no free way shorter than 50 yd; nothing to "
     "apply"},
};

constexpr Set BitsOf(Kind kind)
{
    Set bits = 0;
    for (Row const& row : ROWS)
        if (row.kind == kind)
            bits |= row.bit;
    return bits;
}

constexpr Set CHOICES = BitsOf(Kind::Hold);
constexpr Set STATES = BitsOf(Kind::Other);
// The rows with an apply and undo in STATE_OPS (TestConstraintStates.cpp); a row that only sets a bit its reader
// checks needs no entry there
constexpr Set APPLIED = NOFIGHT | NODAMAGE | CASTTRACE | CLIENTLOG | SLOW | TACTICS;
constexpr Set HOLD = PLANNER | STATUS | ERRAND | HEARTH | NOQUEST;  // `route hold`: every hold row
static_assert(HOLD == CHOICES && !(CHOICES & STATES), "hold is the hold rows; a bit is one row's");
// The bits no row takes yet (the selftest prints them); a new row takes the lowest
constexpr int FREE_BITS = Count(~(CHOICES | STATES));
static_assert(FREE_BITS + static_cast<int>(std::size(ROWS)) == SET_BITS, "a row is one bit of the set");

inline char const* KindName(Kind kind) { return kind == Kind::Hold ? "hold" : "other"; }

// Every row's name, for refusals
inline std::string Names()
{
    std::string out;
    for (Row const& row : ROWS)
        out += (out.empty() ? "" : ", ") + std::string(row.name);
    return out;
}

inline std::string Format(Set set)
{
    std::string out;
    for (Row const& row : ROWS)
    {
        if (!(set & row.bit))
            continue;
        if (!out.empty())
            out += ',';
        out += row.name;
    }
    return out.empty() ? "none" : out;
}

struct Parsed
{
    Set set{0};
    std::string bad;  // the first unknown name; set is then 0
};

// Names separated by commas or spaces
inline Parsed Parse(std::string_view list)
{
    Parsed parsed;
    while (!list.empty())
    {
        std::size_t const start = list.find_first_not_of(", ");
        if (start == std::string_view::npos)
            break;
        list.remove_prefix(start);
        std::string_view const word = list.substr(0, list.find_first_of(", "));
        Set bit = 0;
        for (Row const& row : ROWS)
            if (word == row.name)
                bit = row.bit;
        if (!bit)
            return {0, std::string(word)};
        parsed.set |= bit;
        list.remove_prefix(word.size());
    }
    return parsed;
}

// The set after an order: its off bits cleared, its on bits set
inline Set Next(Set set, Set on, Set off) { return (set & ~off) | on; }

// A hold row turning on ends the bot's current status (it stands idle and the idle gate keeps it there); any other
// row changing never does
inline bool EndsStatus(Set before, Set after) { return (after & ~before & CHOICES) != 0; }

// The errand row turning off forgets the needs' spoken levels (ItemWorthRules.h ForgetSpokenLevels), so a level spoken
// while the hold refused the errand speaks again at the released bot's next look
inline bool FreesErrands(Set before, Set after) { return (before & ~after & ERRAND) != 0; }

// A release: a hold row turning off (`route release`, `route constraint <row> off`). The planner goals the bot holds
// end there (GoalApply::Release), so its first goal after it is chosen under the rows the release keeps (WR30)
inline bool Releases(Set before, Set after) { return (before & ~after & CHOICES) != 0; }

// The gates. What an idle bot's status update may do on its own
struct IdleGate
{
    bool planner{true};  // planner job submits and goals (Planner::PlannerFree: but for a quest it is told to do)
    bool status{true};   // the weighted status pick
};

inline IdleGate GateOf(Set set) { return {!(set & PLANNER), !(set & STATUS)}; }
inline bool HearthAllowed(Set set) { return !(set & HEARTH); }
// the leaving judges a rise only while this holds (awareness AW55: `leavehold` keeps it for the case's placement)
inline bool LeaveJudged(Set set) { return !(set & LEAVEHOLD); }
// the retreat from creatures takes a flight only while this holds (awareness AW17: `noretreat`, the stay arm)
inline bool Retreats(Set set) { return !(set & NORETREAT); }
// a flight looks round for a free way only while this holds (awareness-8 BA1b: `noway`, the old arm)
inline bool LooksForWay(Set set) { return !(set & NOWAY); }
// a melee bot answers a shooter behind closed ground only while this holds (awareness-8 BA3: `standshot`, the old arm)
inline bool AnswersShot(Set set) { return !(set & STANDSHOT); }
// a party member in an instance walks on after its leader only while this holds (awareness-9 BE1c: `followwait`, the
// old arm)
inline bool WalksOnAfter(Set set) { return !(set & FOLLOWWAIT); }
// a flight takes a free way that the ground ends before 50 yd only while this holds (awareness-9 BE10: `fiftyway`, the
// old arm)
inline bool TakesShortWay(Set set) { return !(set & FIFTYWAY); }
// the rpg quest pick accepts and the quest log upkeep drops only while this holds (a turn-in stays allowed)
inline bool QuestChoicesAllowed(Set set) { return !(set & NOQUEST); }
// the dungeon's take list (DungeonQuests.cpp ListOf) is computed while the bot may take a quest, or under takequest
// whatever noquest holds (nothing else passes: every other quest choice reads QuestChoicesAllowed)
inline bool DungeonTakeAllowed(Set set) { return QuestChoicesAllowed(set) || (set & TAKEQUEST) != 0; }
// the giver search (NewRpgHelpers::FindQuestGiver) walks to a giver with a turn-in, or with a quest to accept only
// while the bot may accept one: otherwise it stands at a giver it will take nothing from
inline bool GiverSought(bool canReward, bool canAccept, Set set)
{
    return canReward || (canAccept && QuestChoicesAllowed(set));
}
// the quest a bag item starts (UseStartQuestItem, the accept's row source `other`) is taken on the bot's own only while
// it may accept one (questing-4 QU54: a looted item's quest came in under noquest)
inline bool StartItemQuestTaken(bool accepts, Set set) { return accepts && QuestChoicesAllowed(set); }
// "attack anything" picks no mob the bot could not hit anyway (the engine refuses both directions), and the enemy
// player scan picks no player on sight (one already fighting the bot is still answered)
inline bool StartsFights(Set set) { return !(set & NOFIGHT); }
// "attack anything" picks a mob only while this holds: not under nofight, nor under nogrind (the pick alone: the bot
// still answers attackers and kills what its executor seeks)
inline bool GrindPicks(Set set) { return !(set & (NOFIGHT | NOGRIND)); }
// flyfail and flyabort, read by the fly leg's follower on a tick in the air (NewRpgRoute.cpp; nothing to apply or
// undo): the leg fails as its timeout would, once the bot has flown half the leg's straight 2D length and is in the
// air, so the failure lies where a test chose the leg's middle (over land, over water)
inline bool FlyLegFails(Set set, float flownYards, float legYards, bool inTheAir)
{
    return (set & FLY_FAILS) && inTheAir && flownYards * 2.0f >= legYards;
}
// flyabort: the failure finds the trip's replans spent (TravelLegs::AfterFailure, MAX_REPLANS), so the trip aborts and
// comes down first (AbortDescent)
inline bool FlyFailAborts(Set set) { return (set & FLYABORT) != 0; }
// flee, read by the world PvP retreat trigger (WorldPvpStrategy.cpp); its apply and undo do nothing
inline bool Flees(Set set) { return (set & FLEE) != 0; }
// realmaster, read by world PvP's real master (WorldPvp::RealMasterOf; nothing to apply or undo): the
// bot never starts, joins its master's fights, never leaves by enthusiasm and its ghost waits for no enemy
inline bool HasRealMaster(Set set) { return (set & REALMASTER) != 0; }
// onsight, read by world PvP's place of a bot (FightEnthusiasm.cpp PlaceOf, the engaged rows; nothing to apply or
// undo): PvpTest's fighters keep today's attack on sight and their engaged rows carry the pvptest tag
inline bool OnSight(Set set) { return (set & ONSIGHT) != 0; }
// nodestroy, read by the loot action and the hand-in (LootAction.cpp, NewRpgHelpers.cpp; nothing to apply or undo):
// a held bot keeps the full bags a test gives it, nothing is destroyed to free a slot
inline bool DestroysForSpace(Set set) { return !(set & NODESTROY); }
// notaxi, read by the trip's route request (NewRpgRoute.cpp; nothing to apply or undo): the search knows no flight
// master, so the route and the bot take no taxi (also after the bot learns a flight node on the way)
inline bool TaxiAllowed(Set set) { return !(set & NOTAXI); }
// nofly, read by the trip's route request (NewRpgRoute.cpp; nothing to apply or undo): the search knows no own flying
// (no fly leg, no air link), so a bot with a flying mount flies only on a taxi and walks where a walker walks
inline bool OwnFlyingAllowed(Set set) { return !(set & NOFLY); }
// freeride, read by the trip's route request (NewRpgRoute.cpp; nothing to apply or undo): the search prices every ride
// of a transport link at no time, so a transport case's bot rides where a walk would be quicker
inline bool RidesFree(Set set) { return (set & FREERIDE) != 0; }
// straight, read there too (nothing to apply or undo): the mesh is asked for a direct walk at any distance, and where
// it has one the route is that walk
inline bool WalksStraight(Set set) { return (set & STRAIGHT) != 0; }
// freewalk, read by the route follower's walk step (NewRpgTravelAction::StepTravel, TravelLegs::FreeWalkEnd; nothing
// to apply or undo): the walk leg's rest is one teleport, and the next step ends the leg as a walk's
inline bool WalksFree(Set set) { return (set & FREEWALK) != 0; }
// often, read by the `often` trigger (OftenTrigger::IsActive, GenericTriggers.cpp; nothing to apply or undo): it fires
// at every check. `very often` shares the trigger's name and stays random
inline bool OftenFires(Set set) { return (set & OFTEN) != 0; }
// noprofession, read by the errand start (NewRpgErrandStart.cpp, after CollectOffers; nothing to apply or undo): the
// plan gets neither the profession offers nor the tool shop offer
inline bool ProfessionErrandsOffered(Set set) { return !(set & NOPROFESSION); }
// noauction, read by the errand start (ReadBankMail and WorldTravel::ViewOf; nothing to apply or
// undo): the plan gets no auctioneer stop and no offer for one (stock, wanted lines, banked stock); an ordered
// `playerbots auction visit` is another path and stays
inline bool AuctionStopsOffered(Set set) { return !(set & NOAUCTION); }
// holder, read where a holder's stock is judged (AuctionVisit.cpp, the unsold reaction and the stack's keep; nothing
// to apply or undo): the bot holds stock in its bank whatever its money sense
inline bool HolderForced(Set set) { return (set & HOLDER) != 0; }
// bidleast, bidworth, bidend, read by the auction buy step (AuctionVisit.cpp BuyerAt; nothing to apply or undo): the
// forced kind of bidder in AuctionRules::BidderKind's order (0 least raise, 1 worth, 2 near the end), -1 none; of two
// rows the first wins
constexpr int BIDDER_NONE = -1;
inline int BidderForced(Set set)
{
    if (set & BIDLEAST)
        return 0;
    if (set & BIDWORTH)
        return 1;
    return (set & BIDEND) ? 2 : BIDDER_NONE;
}
// flipper, read by the auction buy step (AuctionVisit.cpp BuyerAt; nothing to apply or undo): the bot is a flipper
inline bool FlipperForced(Set set) { return (set & FLIPPER) != 0; }
// walkflush, read where a walk is ordered and where it ends (TravelOrders::FlushWalk: `route start` ahead of the
// order's Status row, a held trip's end after its Travel row, the end of GoTo's local piece; nothing to apply or
// undo): the bot's MeshMiss rows are written there and not at the travel block's interval, so a test reads a walk's
// rows as that walk's own and not mixed with the moves before it and the status's work after it
inline bool FlushesWalks(Set set) { return (set & WALKFLUSH) != 0; }
// shortavoid, read by the record's one writer (BotTravel::NoteFailure; nothing to apply or undo): an entry expires
// within a test's run, so a case sees the refusal and the new attempt after it
inline bool ShortAvoid(Set set) { return (set & SHORTAVOID) != 0; }
// nomount, read by the check mount state action (CheckMountStateAction::Mount; nothing to apply or undo): an idle
// random bot mounts when it has no target, so a test that orders a fight to a bot on foot keeps it on foot
inline bool MountsOnItsOwn(Set set) { return !(set & NOMOUNT); }
// nouse, read by the item use gates (UseItemAction, UseItemFightAction, PlayerbotAI::ImbueItem), the skill path's perks
// and a gem's item usage (nothing to apply or undo): the bot uses no item on its own, so a test's console request is
// the only use
inline bool UsesItemsOnItsOwn(Set set) { return !(set & NOUSE); }
// nospend, read by the item spend rule and the buff picker (nothing to apply or undo): true when the bot spends
// normally; the control cohort reads !SpendsOnItsOwn
inline bool SpendsOnItsOwn(Set set) { return !(set & NOSPEND); }
// nocast, read by PlayerbotAI::CastSpell (nothing to apply or undo): the bot's own AI casts nothing, so no cast or
// global cooldown of its own meets a test's ordered cast; the bridge's cast clears the bit around its call
inline bool CastsOnItsOwn(Set set) { return !(set & NOCAST); }
// casttrace, read by Engine::DoNextAction (undo clears the known-abilities mark, so a later set writes them again) and
// the combat record's hooks (apply and undo put the bot in and out of its registry): the detail trace (CombatTrace.h)
inline bool CombatTraced(Set set) { return (set & CASTTRACE) != 0; }
// casttrace, read by the recover action (RecoverAction::Trace, awareness-4 AU25; nothing to apply or undo): the branch
// each recovery tick ends in is written once per change. Under casttrace because the 64 bits are all taken
inline bool RecoverTraced(Set set) { return (set & CASTTRACE) != 0; }
// novendor, read by the wander NPC status's stop (NewRpgStatus.cpp; nothing to apply or undo): a met vendor sells,
// buys and repairs nothing, so a test's errand is the bot's only trade
inline bool VendorStops(Set set) { return !(set & NOVENDOR); }
// noplan, read where the bot takes its planner job's answer (PlannerService.cpp TakeGoals; nothing to apply or undo):
// every answer counts as failed, so the idle step falls back (fallback_failed); route release keeps it
inline bool PlansTaken(Set set) { return !(set & NOPLAN); }
// shortgiveup (nothing to apply or undo), read by the stall sum (QuestFailRows.h LimitMs, questing WQ38): an order's
// QuestStall row after two minutes, not ten, without a server-wide limit that would cut a test's other cases; by the
// recovery's net (Awareness.cpp RecoveryTick); by the wait for a player the bot keeps away from (world PvP WP67a,
// SteeringRules::HoldsUp); and by a place given up for a player and the way off (WP68, PvpThreatRules.h PlaceFacts,
// AwarenessRules.h LeavePlayerStep)
inline bool GiveUpShortened(Set set) { return (set & SHORTGIVEUP) != 0; }
// anypath, read where the skill path's inputs are copied (SkillPathLive.cpp PathInputsOf; nothing to apply or undo): a
// test's craft from skill 1 has a chosen stretch and a queue whatever the bot's gold, traits and uses make of its worth
inline bool TakesAnyPath(Set set) { return (set & ANYPATH) != 0; }
// agedeath, read where the ghost code takes its death's age (ReviveFromCorpseAction.cpp: the corpse walk, the spirit
// healer and the death row's dead_seconds; ReleaseSpiritAction.cpp: the repop's grave; nothing to apply or undo): a
// test ghost's death counts AGED_DEATH_SECONDS older, so a case sees the way back of a ghost that was out of the world
inline std::int64_t DeathAgeSeconds(std::int64_t seconds, Set set)
{
    return (set & AGEDEATH) ? seconds + AGED_DEATH_SECONDS : seconds;
}
// ghoststall, read where a walk of the dead is ordered (ReviveFromCorpseAction.cpp; nothing to apply or undo)
inline bool GhostWalksStand(Set set) { return (set & GHOSTSTALL) != 0; }
// nodraw, read where the planner's situation is built (Goals::Situation::noDraw; nothing to apply or undo)
inline bool DrawHeld(Set set) { return (set & NODRAW) != 0; }
// nozonedraw, read where the planner's situation is built (Goals::Situation::noZoneDraw; nothing to apply or undo)
inline bool ZoneDrawHeld(Set set) { return (set & NOZONEDRAW) != 0; }
// nofar, read where the planner's situation is built (Goals::Situation::noFar; nothing to apply or undo)
inline bool FarHeld(Set set) { return (set & NOFAR) != 0; }
// knowsall and knowsnone, read where the bot copies what it knows of the encounters (nothing to apply or undo); none:
// the setting and the book decide
inline std::optional<bool> KnowsEncounters(Set set)
{
    if (set & KNOWSNONE)
        return false;
    if (set & KNOWSALL)
        return true;
    return std::nullopt;
}
// simbuffs, read by mod-dungeon-clear where a bot enters an instance (nothing to apply or undo)
inline bool BuffsSimulated(Set set) { return (set & SIMBUFFS) != 0; }
// quickorder, read where an order starts (NewRpgQuest.cpp StartOrder sets QuestOrderRun::quick; nothing to apply or
// undo): a test's field order ends by its stay, paid wait or look time in a quarter of their length
inline bool OrdersQuickened(Set set) { return (set & QUICKORDER) != 0; }
// slowplan, read where the bot's planner job is submitted (PlannerService.cpp SubmitGoals; nothing to apply or undo)
inline bool PlansSlowed(Set set) { return (set & SLOWPLAN) != 0; }
// joins, read where the planner's situation is built (Goals::Situation::joinsForced; nothing to apply or undo)
inline bool JoinsForced(Set set) { return (set & JOINS) != 0; }
// objectives, read where the planner's situation is built (Goals::Situation::objectivesForced; nothing to apply or
// undo)
inline bool ObjectivesForced(Set set) { return (set & OBJECTIVES) != 0; }
// nomeet, read where a member would walk to its party's meeting place (NewRpgDoJoin.cpp; nothing to apply or undo)
inline bool MeetRefused(Set set) { return (set & NOMEET) != 0; }
// passive, read by PlayerbotAI::DoNextAction before the engine's call (nothing to apply or undo): no combat, non-combat
// or dead engine runs an action, so a test's patients and pullers stand while a script drives their health and threat
inline bool ActsOnItsOwn(Set set) { return !(set & PASSIVE); }
// false: the random-bot manager's Randomize and Refresh leave the bot alone
inline bool FactoryMayRun(Set set) { return !(set & NOFACTORY); }
// redirect, read by AwarenessRedirect::Update before a run starts and at each of its updates (nothing to apply or undo)
inline bool Redirects(Set set) { return (set & REDIRECT) != 0; }
// qgroups (groups and guilds WS13c, WS.31), read where a questing group is asked for or joined: a bot forms freely
// while freeForming (Playerbots.QuestGroup.FreeForming), an isolated one only under qgroups (nothing to apply or undo)
inline bool FormsQuestGroups(Set set, bool freeForming)
{
    return (freeForming && !(set & ISOLATED)) || (set & QGROUPS) != 0;
}
// questonly, read where the planner's situation is built and the idle pick lists its statuses: the questing test's
// setting or the bot's own row (nothing to apply or undo)
inline bool QuestingOnly(Set set, bool setting) { return setting || (set & QUESTONLY) != 0; }
// steer, read by the steering layer's test source when it takes a post and renews its entries (nothing to apply)
inline bool Steers(Set set) { return (set & STEER) != 0; }
// noleave, read where a questing member's break asks the one rule's review (nothing to apply)
inline bool KeepsQuestGroup(Set set) { return (set & NOLEAVE) != 0; }
// nearspent, read where the planner's situation is built (Goals::Situation::nearSpent; nothing to apply or undo)
inline bool NearSpent(Set set) { return (set & NEARSPENT) != 0; }
// firstfight, read where the bot's fight time is priced (Awareness::FightSeconds) and by item use's big cooldown
// rule (BurstsNow; nothing to apply or undo)
inline bool FirstFight(Set set) { return (set & FIRSTFIGHT) != 0; }
// fullability, read by BotSkill::Full (nothing to apply or undo)
inline bool FullAbility(Set set) { return (set & FULLABILITY) != 0; }
// pullwait, read by WaitForAttackStrategy::ShouldWait (nothing to apply)
inline bool PullWaitForced(Set set) { return (set & PULLWAIT) != 0; }
// notaunt, read by a Taunt row's trigger (SpecRowTrigger RuleHolds; nothing to apply or undo)
inline bool Taunts(Set set) { return !(set & NOTAUNT); }
// asks, read where the planner's dungeon candidates are listed (PlannerService DungeonsOf; nothing to apply or undo):
// an isolated bot asks only under asks
inline bool MayAskDungeon(Set set) { return !(set & ISOLATED) || (set & ASKS) != 0; }
// The offer rule (test-tools-4 TV.8), read where the planner lists the bot's assembly offers: a free bot reads the
// offers made with no crew, an isolated one only its own crew's (a case without a crew reads none)
inline bool ReadsOffer(Set set, std::uint32_t botCrew, std::uint32_t offerCrew)
{
    return !(set & ISOLATED) ? offerCrew == 0 : (botCrew != 0 && botCrew == offerCrew);
}
// earnhour, read where the money hook feeds the income record (EarnFeed::OnMoney; nothing to apply or undo)
inline bool ClosesEarnHour(Set set) { return (set & EARNHOUR) != 0; }
// shortbound, read where the planner counts the no-option bound and times a fallback status (PlannerRows.cpp;
// nothing to apply or undo)
inline bool BoundShortened(Set set) { return (set & SHORTBOUND) != 0; }
// joinwait, read by the world thread at assembly's join (nothing to apply)
inline bool JoinHeldUp(Set set) { return (set & JOINWAIT) != 0; }
// asplayer, read by the follow rules (LegReadableAI, FillFollowers): the bot is followed as a player (nothing to
// apply)
inline bool FollowedAsPlayer(Set set) { return (set & ASPLAYER) != 0; }

// A state row's apply and undo on the bot (Target: Player on the server, a model in the selftest). Each is idempotent
template <class Target>
struct StateOps
{
    Set bit;
    void (*apply)(Target&);
    void (*undo)(Target&);
};

template <class Target, std::size_t N>
constexpr Set Covered(StateOps<Target> const (&ops)[N])
{
    Set bits = 0;
    for (StateOps<Target> const& op : ops)
        bits |= op.bit;
    return bits;
}

// The state rows turned on are applied, those turned off undone
template <class Target, std::size_t N>
void ChangeStates(StateOps<Target> const (&ops)[N], Target& target, Set before, Set after)
{
    for (StateOps<Target> const& op : ops)
    {
        bool const was = (before & op.bit) != 0;
        bool const is = (after & op.bit) != 0;
        if (is && !was)
            op.apply(target);
        else if (was && !is)
            op.undo(target);
    }
}

// Every set state row applied again: a pet summoned after the constraint was set gets it too
template <class Target, std::size_t N>
void KeepStates(StateOps<Target> const (&ops)[N], Target& target, Set set)
{
    for (StateOps<Target> const& op : ops)
        if (set & op.bit)
            op.apply(target);
}

// A pending order (TravelOrder): a constraint change (on, off), a placement aboard and/or a trip. A second post merges
// with the first, later wins per bit; the later trip or stop replaces an earlier one, as does a later aboard
template <typename Order>
bool HasTrip(Order const& order)
{
    return order.stop || !order.place.empty() || order.quest || order.errand || !order.status.empty();
}

// The bot's AI update takes its order at once (TravelOrders::TakeAndApply); only an order that moves the bot (a trip,
// a stop, aboard, a talk flight) waits until the bot is out of combat, a constraint change never waits
template <typename Order>
bool TakeNow(Order const& order, bool inCombat)
{
    return !inCombat || (!HasTrip(order) && !order.aboard && !order.talkFlight);
}

// Whether the part of an order that is not a constraint change needs the new rpg strategy: a trip, aboard or flush
// does. A bot in a party runs the group's AI instead, and a test switches its state rows there (combat-foundation CFM5:
// a bench's members turn passive on and off between the segments of one formed party); tests only, no order outside one
template <typename Order>
bool NeedsNewRpg(Order const& order)
{
    return HasTrip(order) || order.aboard || order.flush;
}

template <typename Order>
void Merge(Order& pending, Order&& incoming)
{
    if (incoming.on & TACTICS)  // the later set and its settings win (CF.335)
    {
        pending.tactics = incoming.tactics;
        pending.tune = std::move(incoming.tune);
        pending.without = std::move(incoming.without);
    }
    if (incoming.skill)
        pending.skill = incoming.skill;
    pending.on = Next(pending.on, incoming.on, incoming.off);
    pending.off = Next(pending.off, incoming.off, incoming.on);
    if (HasTrip(incoming))
    {
        pending.dest = incoming.dest;
        pending.place = std::move(incoming.place);
        pending.stop = incoming.stop;
        pending.quest = incoming.quest;
        pending.errand = incoming.errand;
        pending.field = incoming.field;
        pending.minutes = incoming.minutes;
        pending.detour = incoming.detour;  // planner PN48: a field order's allowance
        pending.ghost = incoming.ghost;
        pending.status = std::move(incoming.status);
        pending.entry = incoming.entry;
    }
    if (incoming.aboard)
    {
        pending.aboard = incoming.aboard;
        pending.aboardAt = incoming.aboardAt;
    }
    pending.flush = pending.flush || incoming.flush;  // a flush is no trip: it neither waits nor is replaced
    // a sight probe is no trip either; the later replaces the earlier
    if (incoming.sight)
    {
        pending.sight = incoming.sight;
        pending.sightObject = incoming.sightObject;
    }
    if (incoming.talkFlight)
        pending.talkFlight = incoming.talkFlight;
    if (incoming.forget)  // applied before the memory below, which is posted later
    {
        pending.forget = true;
        pending.rememberNode = 0;
    }
    if (incoming.rememberNode)  // applied after the constraints: a release posted with it does not forget it
    {
        pending.rememberNode = incoming.rememberNode;
        pending.remember = std::move(incoming.remember);
    }
    pending.postedMs = incoming.postedMs;
}
}  // namespace TestConstraints

#endif
