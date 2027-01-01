/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_WORLDLOGTYPES_H
#define _PLAYERBOT_WORLDLOGTYPES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string_view>

// The world log's types its callers pass (a decision's kind and alternatives, an event row's place); game-free and
// without the row formats (WorldLogFormat.h), so WorldLog.h and EventLog.h hold no formatter.
namespace WorldLogFormat
{
struct Place
{
    uint32_t map = 0;
    uint32_t zone = 0;
    uint32_t area = 0;
    float x = 0.0f;
    float y = 0.0f;
};

// WL7: the decision stream. kind is one of these words (later plans add theirs, WL.9); value and the alternatives'
// values are scores or seconds as the kind says; ref is the trip id the decision belongs to, or 0.
enum class DecisionKind : uint8_t
{
    RpgStatus,
    Route,
    Trip,
    Errand,
    Inn,
    Upkeep,
    Death,
    RouteGap,  // questing-3 QT6b: a plan's way gaps (QuestPlanTypes.h RouteGapRows); the circuit's kind before
    Goal,
    FightStart,  // world PvP (WP1): one row per meeting
    FightJoin,   // world PvP (WP5): one row per bystander and fight
    Mail,
    Bank,
    QuestUse,      // upkeep batch G (WU20b-WU20c): a quest item or spell used where its objective needs it
    FightLeave,    // world PvP (WP24): one row per engaged episode a bot leaves by its enthusiasm
    ItemSpend,     // item use (WI2): the spend rule's verdict on one item
    ItemBuff,      // item use (WI2): the buff picker's choice
    Profession,    // professions (WR1): learn, rank, recipe, tool, craft, gather, fish, keep, skip (ProfessionConfig.h)
    QuestExec,     // questing WT35a: the quest executor's holds, pass-overs, walks and places tried
    CombatAction,  // casttrace (CF1): an executed combat-engine action, reason = its target's kind
    CombatReject,  // casttrace (CF1): a rejected candidate of an idle or no-power tick, reason = why
    CombatKnown,   // casttrace (CF1): once per bot, one row per active class ability it knows
    CombatTable,   // casttrace (CF6): a table row's standing state, at the first traced tick and on each change
    CombatRows,    // casttrace (CF6): at a fight's end, per table row: ticks live, times executed
    CombatSample,  // casttrace (CFM3b): the bot's health, power, target and attackers once a second; the pull
    CombatEffect,  // casttrace (CFM3a): an effect on or off the bot, its pet or its enemies
    CombatCast,    // casttrace (CFM3a): a cast's start, end or stop by its enemies, its pet, the bot's own stops
    CombatHeal,    // casttrace (CFM3a): a heal of the bot or its pet, with overheal
    CombatDealt,   // casttrace (CFM3a): at a fight's end, damage per spell and the fight's totals
    Stand,         // pathing PA47: an approach's stand point (side, its distance, or the rule's word for none)
    CombatOffengine,  // casttrace (CFM12c): an open fight outside the combat engine (open, still, ran, rejects)
    Target,           // awareness (AW14): the grind leaves a candidate by the target judgement (strong, many)
    Auction,          // auction (WA1a): post, hold, relist, buy, bid, skip (AuctionConfig.h); written from WA3b/WA4b
    Gear,             // gear (WG3): equip, an item the upgrade rule's pass newly wears (EquipAction.cpp); buy,
                      // skip: a vendor upgrade bought or refused by its worth (VendorBuyRules.h, WG5)
    Way,              // awareness (AW37b): a trip's route judged by the known danger (refused, least_deadly)
    Leave,            // awareness (AW38b): a risen bot gives up its goal and leaves (leave; its ways and its end)
    Population,       // global progression (GP13): the level-1 stream's creations (create) and its waits; GP52: its
                      // deletes at the ceiling (delete, ceiling) with the share numbers behind the choice
    QuestField,       // questing-2: quest places a plan left out for deadly ground (QS16b); the route on nodes (QS24c)
    Assemble,         // groups and guilds (WS12b): a step's offers, choice the step, value the bots offered
    Offer,            // groups and guilds (WS12c): a candidate's answer to an offer (take, decline), the reason and
                      // the worth, ref the asker
    Fight,            // awareness (AW57): the fight judgement's verdict changed (stay, leave), with its two ends
    Engine,           // combat foundation (CF9e): the engine rule's step (EngineRules.h): stuck_cast, noncombat_cast,
                      // held, enter, wait, leave, drop; reason the hold or the refusal, ref the unit's entry; stall
                      // (CF.101): the flag on 5 min out of combat, reason the nearest creature's victim, value yards
    PlanMoment,       // questing-4 (QU35): a plan job asked for, choice its moment (first, situation, stall, other,
                      // status_end), reason the kind of the goal held, value the seconds since the bot's previous job
    Strength,         // strength (SG6): the choice at a checkpoint, choice the remedy or none, reason holds or why
                      // none, value the sum; the part with its lag, its level with its price, the minutes
    QGroup,           // groups and guilds (WS13c): a questing group's join (join, refused) and stay or leave (WS13c-2),
                      // reason the trigger or why, value shared over alone; alone, shared, step; ref the group or bot
    Share,            // groups and guilds (WS13d): a quest shared in a questing group (given, taken, refused)
    Follow,           // pathing (PA170): a follower's wait where it lost its master (wait; off_floor, apart, no_route,
                      // instance; value the yards to the master)
    Dungeon,          // dungeons (WD5e-ii): a bot's own dungeon request answered on the world thread, choice want or
                      // refused, reason the bot's (quests, gear, console) or the refusal's; value the worth; the
                      // dungeon, its quests, the minutes; ref the catalogue id
    Walk,             // awareness (AS18b): the walk's choice about a creature with attention (round, attack, wait,
                      // danger, again; reason its why), value the yards to it, ref its entry; `back` the detour's
                      // handback (clear, dry, fight, net), value the ms it steered
    Recover,          // awareness (AS15): the recovery's begin (choice begin) and end (rested, net, fight, died),
                      // reason what began it (reset, caught, bound, turned, rise), value the seconds since its begin
    Take,             // dungeons (WD27): a party member's take of its dungeon's quest before the set-out, choice
                      // dungeon_quest, reason taken or why not (no_giver, unreachable, refused, not_offered); value
                      // the giver's yards from the meeting place, ref the quest
    Earn,             // economy (EC4): the earning rate e a bot's rules read, at login (choice login) and at each
                      // closed hour of its income record (roll); reason own, stored or band; value e, alternatives
                      // the band's e and the record's minutes
    CombatHold,       // casttrace (CF14b, CF.142): the crowd-control pick passed a unit over, choice the first failing
                      // test's word, reason the tool, value the fight's danger; spell, guid; ref the unit's entry
    CombatRelieve,    // casttrace (CF14d, CF.152): relieve's pick passed a unit over, combat_hold's layout (value 0)
    BigCooldown,      // combat foundation (CF17b, CF.205): a big damage cooldown used or held (CooldownRules.h), choice
                      // use or hold, reason the rule's word, value the judged danger; danger, skill, fight, place,
                      // ready; ref the spell
    ThreatHold,       // combat foundation (CF16a, CF.234): a grouped non-tank's threat hold per enemy (ThreatRules.h),
                      // choice hold, wait or end, reason the line or the exit, value the share in %; notice or seconds;
                      // ref the creature's entry
    ThreatShift,      // combat foundation (CF16b, CF.258): a Shed or Redirect row due (ThreatRules ShedOf,
                      // RedirectOf) with its spell ready, at the rising edge; choice shed or redirect, reason victim,
                      // limit, pull or lead, value the share in %; ref the creature's entry
    HealDraw,         // combat foundation (CF18c, CF.325): a heal pick's draw ended (an unseen member the heal reach
                      // walked to see), choice end, reason seen, gone, other or contact, value its seconds; ref the
                      // member's guid
    ItemGroup,        // item use (WI21b): a group item held for a wanted need and not used (skip:alone, skip:covered;
                      // reason the need), and a use's reach a second on (reached; reason full or short, value the
                      // members under its aura, asked); ref the item's entry
    Company,          // groups-2 (GR16, GR.9): a company member's wish: wish (said: reason its kind, value the urgency;
                      // its class and the option's reason) and wish_state (reason the new state, value the urgency;
                      // its kind); ref the group
    Shift,            // awareness (AU12a): the bot leads its melee enemies away from a creature that is not in the
                      // fight (lead, reason clear or back, value the yards; reach or call: the creature's yards,
                      // enemies, shift, guid), and the lead's end (end, reason why, value its seconds; left, guid);
                      // ref the creature's entry
    FightAnswer,      // PvP in the open world (VW16): the tool a fleeing bot pressed at a pursuer (hinder, reason the
                      // hold), or none (no_tool, held, late), value the ms since the flight's start; the pursuer's
                      // class, levels: his minus the bot's; ref his guid
    Survive,          // PvP survival (VR): what a bot does to live, in fights with players: break or keep (what holds
                      // it; reason BreakRules' word), protect (reason the row's action), value the seconds to live
                      // it judged by; ref the spell
    SideTask,         // battlegrounds (VB10b): a member's task from its side's plan (choice the task, there or none,
                      // reason the task before or the one it reached, value its seconds; place, wanted, yards), ref
                      // the match
    SidePlace,        // battlegrounds (VB10b): every flag and place of a match when one of them changed (choice the
                      // side it belongs to, reason who assaults it or the flag's state, value the alliance's members
                      // there), ref the match
    Objective,        // outdoor PvP objectives (WOP13b): a visit's steps, choice go (value the yards), arrive (the
                      // bar, 0 horde to 100 alliance), taken (the count in this visit), each with the point's word as
                      // reason, and end (reason the end's word, value the count taken); the area; ref the point's entry
    Guild,            // guilds: a bot's or a guild's choice in guild life. WGU1c, ref 0: found (a place granted to a
                      // founder, value its wish) and lapse (its charter given up, reason the cause, value the
                      // signatures). WGU1d: invite (the inviter's, reason where the invited was found, value its worth
                      // to the guild, ref its guid); join (the invited's answer, value the guild's worth to it) and
                      // census (hourly per bot, reason open or reserved, value its level): ref the guild id. WGU1e:
                      // change (reason stay, friends, raiding or what stopped it, value the other guild's worth to the
                      // bot): ref that guild. attend (a member's answer to a meeting, reason the answer) and party (one
                      // dungeon party split off a meeting, or why none was): ref the guild id
    GuildBank,   // guilds (WGU2b): a move at the guild's bank, choice put, back, take or refused, reason why or what
                 // stopped it, value the units seen to move (refused: asked for); tab; ref the item's entry. Of gold
                 // (WGU2c, ref 0): gift and buy_tab, or refused with no_gift, no_tab: value copper; bank, tabs after it
    GuildOrder,  // guilds (WGU4b): an order to a guildmate, the asker's rows: ask (reason craft or gather), sent and
                 // returning (reason the event), one end (reason GuildOrderRules::END_WORDS); value the seconds in the
                 // state before; guild, crafter, item, units, spell; ref the order id
    Picture,     // PvP class matchups (VM19): a bot saw an enemy player spend a tool that decides fights (noticed or
                 // missed; reason what the bot had thought of it: ready, unseen, spent), value the tool's weight,
                 // ref its spell
    SideCall,    // battlegrounds (VB18): what a member told its side (choice the call, reason chat when a person
                 // on the side read it, else log; value the enemies told of; x, y), ref the match
    SideTurn,    // battlegrounds (VB13): on the way to a flag it turned back before more enemies than its people
                 // there can take on (choice gives_way, reason its task, value the enemies; ref the match)
    Arena,       // arena ladder (VL7b, VL8): join or refused (an arena queue join, reason its word, value the
                 // team size; rated), the answer to a player's queue: answer (reason ladder or world, value the
                 // seconds waited; size, distance; ref the team), meet (value the seconds waited), no_team and
                 // no_answer (bot 0), and kept (bot 0, every 10 min: reason the size, value the whole free
                 // teams; kept, wanted)
    Overlook,    // skill and reaction (VS18b): what newly came up in the bot's spec table and it does not see for a
                 // while, choice the kind (Overlook.h: proc, refresh, upkeep, cooldown, keep, area, situation),
                 // reason the row's action (keep: the reason to keep the spell), value the seconds; wisdom, load;
                 // ref the row's number (keep: the spell); noticed: a stretch ended early, for the bot had nothing
                 // else to press
    // PvE development (WPE21), no bot: a dungeon or raid encounter opened by a person's first clear (reason cleared,
    // value the players inside; map, difficulty) or by a command, or closed by one; ref the DungeonEncounter id
    Encounter,
    FightFeet,  // PvP (pvp-2 VZ4a): an attacked healer's or ranged dealer's walk on free feet, choice walk (reason
                // melee or shooter: who is at it) and end (reason FightStandRules' word for it, with cover, cast and
                // patient for three of them), value the seconds it walked
    ControlChoice,  // PvP (pvp-2 VZ12): a control the bot cast at an enemy player it chose itself, choice what for
                    // (ControlChoice.h Job), reason whom that one attacks, value that one's seconds to live (0 for
                    // nobody), danger 1 where that came first; ref the spell
};

constexpr size_t DECISION_KIND_COUNT = 77;
// clang-format off: a grid of five words per line
constexpr std::array<std::string_view, DECISION_KIND_COUNT> DECISION_KIND_WORDS = {
    "rpg_status",      "route",           "trip",            "errand",          "inn",
    "upkeep",          "death",           "route_gap",       "goal",            "fight_start",
    "fight_join",      "mail",            "bank",            "quest_use",       "fight_leave",
    "item_spend",      "item_buff",       "profession",      "quest_exec",      "combat_action",
    "combat_reject",   "combat_known",    "combat_table",    "combat_rows",     "combat_sample",
    "combat_effect",   "combat_cast",     "combat_heal",     "combat_dealt",    "stand",
    "combat_offengine", "target",         "auction",         "gear",            "way",
    "leave",           "population",      "quest_field",     "assemble",        "offer",
    "fight",           "engine",          "plan_moment",     "strength",        "qgroup",
    "share",           "follow",          "dungeon",         "walk",            "recover",
    "take",            "earn",            "combat_hold",     "combat_relieve",  "big_cooldown",
    "threat_hold",     "threat_shift",    "heal_draw",       "item_group",      "company",
    "shift",           "fight_answer",    "survive",         "side_task",       "side_place",
    "objective",       "guild",           "guild_bank",      "guild_order",     "picture",
    "side_call",       "side_turn",       "arena",           "overlook",        "encounter",
    "fight_feet",      "control_choice"};
// clang-format on
static_assert(static_cast<size_t>(DecisionKind::ControlChoice) + 1 == DECISION_KIND_COUNT,
              "a word for every decision kind");

// The alternatives a row holds (the last two came with awareness AT2a, their columns after `ref`); Offer keeps the
// best OFFERED_ALTERNATIVES
constexpr size_t DECISION_ALTERNATIVES = 5;
constexpr size_t OFFERED_ALTERNATIVES = 3;

// One option the decision weighed: its word (a literal or a view that outlives the Decision call) and its value
struct Alternative
{
    std::string_view word;
    float value = 0.0f;
};

// Up to DECISION_ALTERNATIVES alternatives in a fixed array, no allocation. Add appends while there is room; Offer
// keeps the three best seen so far, best first (the highest values, or the lowest when lowestFirst); ties keep their
// order.
class Alternatives
{
public:
    Alternatives() = default;
    Alternatives(std::initializer_list<Alternative> alternatives)
    {
        for (Alternative const& alternative : alternatives)
            Add(alternative);
    }

    void Add(Alternative const& alternative)
    {
        if (_count < DECISION_ALTERNATIVES)
            _items[_count++] = alternative;
    }

    void Offer(Alternative const& alternative, bool lowestFirst)
    {
        size_t at = _count;
        while (at > 0 && Better(alternative.value, _items[at - 1].value, lowestFirst))
            --at;
        if (at >= OFFERED_ALTERNATIVES)
            return;

        for (size_t i = std::min(_count, OFFERED_ALTERNATIVES - 1); i > at; --i)
            _items[i] = _items[i - 1];
        _items[at] = alternative;
        _count = std::min(_count + 1, OFFERED_ALTERNATIVES);
    }

    size_t Count() const { return _count; }
    Alternative const& operator[](size_t index) const { return _items[index]; }

private:
    static bool Better(float value, float than, bool lowestFirst) { return lowestFirst ? value < than : value > than; }

    std::array<Alternative, DECISION_ALTERNATIVES> _items{};
    size_t _count = 0;
};
}  // namespace WorldLogFormat

#endif
