/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTEXECRULES_H
#define _PLAYERBOT_QUESTEXECRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "QuestIndex.h"
#include "QuestPlaceRules.h"
#include "StatusEndTypes.h"

// What the quest executor does next (questing WT35a, PLAN 3.2): one step function over the bot's quest log, the
// index's places, the capability table and the places tried in this run. The log is the state: the function keeps
// nothing, so a fresh start after a fight, a death, an errand or a logout returns what the run would have done next.
// No game header: tests/quest-exec-selftest.cpp checks it over generated quests and logs
namespace Planner
{
namespace QuestExec
{
// The bot is on its way to a giver, or talks to it, until this long after its last try: a bot of a full server acts
// every 5 to 8 s. A longer pause (combat, eating) starts anew
constexpr std::uint32_t GIVER_HELD_MS = 15 * 1000;

// Whether the giver last tried is still the bot's giver, however far its way leads (pathing-2 PB13d): the way round a
// ramp led the bot out of the search's distance, so its trip took it back, and the giver was in reach again
inline bool GiverHeld(std::uint32_t lastTryMs, std::uint32_t nowMs) { return nowMs - lastTryMs <= GIVER_HELD_MS; }

// The time on the bot's giver at this try, its give-up's clock: the sum of the stretches between the tries, a pause
// past the hold starting it over. A stretch in which the bot opened loot adds nothing (planner PQ1): loot outranks the
// walk and the talk, so a bot that loots all along would be given up on a giver it never got a turn for
inline std::uint32_t GiverSpent(std::uint32_t spentMs, std::uint32_t lastTryMs, std::uint32_t nowMs, bool openedLoot)
{
    if (!GiverHeld(lastTryMs, nowMs))
        return 0;
    return openedLoot ? spentMs : spentMs + (nowMs - lastTryMs);
}

// Takes into best (giver, yards) the nearest of the list's givers that offers something, over what best already holds
// (questing-3 QT11). yardsTo answers none for a giver out of the question; offers, the dear check, is asked right after
// it and only for a giver nearer than the best so far
template <class Id, class Givers, class YardsTo, class Offers>
void TakeNearer(Givers const& givers, std::optional<std::pair<Id, float>>& best, YardsTo yardsTo, Offers offers)
{
    for (Id const& giver : givers)
    {
        std::optional<float> const yards = yardsTo(giver);
        if (yards && (!best || *yards < best->second) && offers(giver))
            best.emplace(giver, *yards);
    }
}

// The work an objective asks for, as the capability table names it
enum class Work : std::uint8_t
{
    Kill,
    Loot,
    Object,  // a gameobject the objective names, used once (a goober)
    Chest,   // an item only containers hold, looted through the loot path (WT35e)
    Explore,
    Escort,
    Event,    // a script's event (QuestEvent::Script): a spell, a gossip, a scripted scene
    Item,     // an item no creature or object of the world drops: a vendor's, a made or a used item's
    Talk,     // a kill objective's friendly creature that gives its credit through its gossip (WT35f)
    Use,      // a quest item used at the objective's use rule target, through the item-use framework (WT35b)
    Cast,     // a class spell cast on the objective's use rule target (WT35b)
    Beat,     // questing-4 QU25: an event's giver that turns on the bot taking the quest, fought until it credits it
    Bring,    // an item whose source comes only after an act (QuestBringRules.h): the act, then the loot of what came
    Trade,    // an item only other players have, bought on the bot's visits to the auction house (QuestTradeRules.h)
    Partner,  // an item its partner quest pays, a quest of its own beside this one (QuestRecord::partnerOf)
    Count
};
constexpr std::size_t WORKS = static_cast<std::size_t>(Work::Count);

// A row of the capability table: the work's name, the Status word that refuses it, and whether the executor does it
struct Capability
{
    char const* name;
    char const* refusal;
    bool done;
};

constexpr std::array<Capability, WORKS> CAPABILITIES = {{
    {"kill", "unsupported:kill", true},         // attacks the objective's creature it sought, not whatever stands near
    {"loot", "unsupported:loot", true},         // kills a source creature of the item and loots it
    {"object", "unsupported:object", true},     // uses the objective's object once through its handler (WT35e)
    {"chest", "unsupported:chest", true},       // walks to a container of the item and hands it to the loot path
    {"explore", "unsupported:explore", true},   // walks into the area trigger, its message through its handler
    {"escort", "unsupported:escort", true},     // takes the quest again at the giver and guards its scene (WQC1)
    {"event", "unsupported:event", false},      // unsupported by name (PLAN 3.2: script events)
    {"item", "unsupported:item", false},        // unsupported by name (PLAN 3.2); made and used items WT35g/WT35b
    {"talk", "unsupported:talk_option", true},  // opens the gossip and picks the option the gather ties to the credit
    {"use", "unsupported:use", true},           // seeks the rule's target, walks into its range, uses the item
    {"cast", "unsupported:cast", true},         // casts its own class spell on the rule's target (WT35b)
    {"beat", "unsupported:beat", true},         // takes the quest at the giver again and fights it (BeatVerdict)
    {"bring", "unsupported:bring", true},       // brings the source out, then loots it (NewRpgQuestBring.cpp)
    {"trade", "unsupported:trade", true},       // no order of its own: the buy list's quest lines (PlannerUpkeep.cpp)
    {"partner", "unsupported:partner", true},   // no order of its own: the partner quest's (QuestRecord::partnerOf)
}};

// Whether the work begins with the quest taken again at its giver (BeatVerdict)
inline bool RetakesAtGiver(Work work) { return work == Work::Beat || work == Work::Escort; }

inline Capability const& CapabilityOf(Work work) { return CAPABILITIES[static_cast<std::size_t>(work)]; }

constexpr std::uint8_t ANY_TEAM = 2;  // WorkOf without a side: a creature friendly to either is talked to

// WQC1: whether an event's talker gives it without a use before (QuestRecord::eventUse)
inline bool TalksForEvent(QuestObjective const& objective)
{
    return objective.kind == ObjectiveKind::Turnin && objective.use == UseHow::None && objective.talk.creature != 0 &&
           (objective.talk.how == TalkHow::Hello || objective.talk.how == TalkHow::Select);
}

// The work of an objective of the index; Count for one the executor does not work toward (the turn-in). An item is
// loot when a creature drops it (its corpse or its skin), a chest's when only objects hold it; a kill objective's
// creature friendly to the bot's side with a talk credit is talked to (WT35f)
inline Work WorkOf(QuestObjective const& objective, std::uint8_t team = ANY_TEAM)
{
    std::uint8_t const sides = team < ANY_TEAM ? static_cast<std::uint8_t>(1u << team) : std::uint8_t{3};
    if (objective.bring.how != BringHow::None)
        return Work::Bring;
    switch (objective.act.how)  // a script's credit for an act of its own (QuestActRules.h)
    {
        case ActHow::Fight:
            return Work::Kill;
        case ActHow::Trigger:
            return Work::Explore;
        case ActHow::Near:
        case ActHow::Emote:
        case ActHow::Talk:
            return Work::Talk;
        case ActHow::Click:
            return Work::Object;
        case ActHow::Beat:
            return Work::Beat;
        default:
            break;
    }
    // WT35b: a use rule wins over the objective's kind (QuestUseRules.h is the one source); the object itself used
    // (a rule without a spell) is WT35g's
    if (objective.use == UseHow::Item)
        return Work::Use;
    if (objective.use == UseHow::Spell)
        return Work::Cast;
    switch (objective.kind)
    {
        case ObjectiveKind::Kill:
            if (objective.talk.how == TalkHow::Guard && objective.talk.creature)
                return Work::Escort;  // WQC1: the giver brings the creature out at the accept
            return objective.talk.how != TalkHow::None && (objective.talk.friendlyTo & sides) ? Work::Talk : Work::Kill;
        case ObjectiveKind::Item:
            if (objective.trade)
                return Work::Trade;
            if (objective.partner)
                return Work::Partner;
            if (objective.sourceKinds & (SourceBit(SourceKind::Corpse) | SourceBit(SourceKind::Skin)))
                return Work::Loot;
            if (objective.talk.how != TalkHow::None && (objective.talk.friendlyTo & sides))
                return Work::Talk;
            return (objective.sourceKinds & SourceBit(SourceKind::Object)) ? Work::Chest : Work::Item;
        case ObjectiveKind::Object:
            return Work::Object;
        case ObjectiveKind::Explore:
            return Work::Explore;
        case ObjectiveKind::Turnin:  // questing-4 QU25: an event's giver beaten down for it (QuestRecord::eventUse)
            if (objective.talk.how == TalkHow::Beat)
                return Work::Beat;
            if (objective.talk.how == TalkHow::Guard && objective.talk.creature)
                return Work::Escort;
            // WQC1: an event a talk gives, with a creature that is no foe of the side
            return TalksForEvent(objective) && (objective.talk.friendlyTo & sides) ? Work::Talk : Work::Count;
        default:
            return Work::Count;
    }
}

// Whether awareness judges the target of a work as a foe: not one the work only talks to or uses something on,
// unless it is hostile, already fights the bot or the work ends in a fight with it
inline bool JudgesFight(Work work, bool hostile, bool fighting, bool beaten)
{
    return hostile || fighting || beaten || (work != Work::Talk && work != Work::Use && work != Work::Cast);
}

// Whether the work ends in a fight with the creature of this entry: a use that wants it dead or weakened (`weakPct`,
// UseSpell's), or a foe of a script's act
inline bool Beaten(QuestObjective const& objective, QuestUseRule const* rule, std::uint8_t weakPct, std::uint32_t entry)
{
    return weakPct || (rule && (rule->kind == UseKind::UnitDead || rule->mustBeDead)) ||
           std::find(objective.act.foes.begin(), objective.act.foes.end(), entry) != objective.act.foes.end();
}

// Whether a look that holds no target counts as an empty one: not when it left one by judgment
inline bool EmptyLookCounts(bool look, bool held) { return look && !held; }

// Whether the executor refuses an objective of this work: a row it does not do, or a talk whose option the gather
// could not tell (WT35f)
inline bool Refuses(QuestObjective const& objective, Work work)
{
    return work != Work::Count &&
           (!CapabilityOf(work).done || (work == Work::Talk && objective.talk.how == TalkHow::Unknown));
}

// WT35g: the chain "use, then kill" of a kill objective whose use brings its creature forth (summoned at the anchor,
// the target turned into it), or of an event's use that summons a creature (QuestRecord::eventUse, kind Turnin). It
// keeps no memory: a hostile creature of KillEntries in sight is held and killed, else the use is the step; a friendly
// or neutral one the use made (a cured beast) is left. A missing link ends as the use does (no_item, no_target)
inline bool KillsAfterUse(QuestObjective const& objective)
{
    return (objective.kind == ObjectiveKind::Kill || objective.kind == ObjectiveKind::Turnin) &&
           objective.brings != UseBrings::Credit && (objective.use == UseHow::Item || objective.use == UseHow::Spell);
}

// WT35g: the creatures the kill step holds: a kill objective's own, and those whose kill credits it where none spawns
// as it (QuestIndex seek); an event use's: the creatures it summons
inline std::vector<std::uint32_t> KillEntries(QuestObjective const& objective)
{
    std::vector<std::uint32_t> entries;
    // A script's act: what it is fought for, or the foes it brings
    if (objective.act.how != ActHow::None)
    {
        if (objective.act.how == ActHow::Fight)
            entries = objective.act.entries;
        entries.insert(entries.end(), objective.act.foes.begin(), objective.act.foes.end());
        // The creatures whose own kill credits the objective stay targets
        if (objective.act.how == ActHow::Fight && objective.kind == ObjectiveKind::Kill)
        {
            QuestActs::AddEntry(entries, objective.target);
            for (std::uint32_t const entry : objective.seek)
                QuestActs::AddEntry(entries, entry);
        }
        return entries;
    }
    if (objective.kind == ObjectiveKind::Kill)
        entries.push_back(objective.target);
    if (objective.kind == ObjectiveKind::Kill || objective.kind == ObjectiveKind::Turnin)
        entries.insert(entries.end(), objective.seek.begin(), objective.seek.end());
    return entries;
}

// The creatures a look of this work may hold. A bring's look asks twice: for the sources that came (`acting` false),
// then for the creatures whose death brings one
inline std::vector<std::uint32_t> SeekCreatures(QuestObjective const& objective, Work work, bool acting)
{
    if (work == Work::Bring && acting)
        return objective.bring.how == BringHow::Kill ? objective.bring.entries : std::vector<std::uint32_t>{};
    return work == Work::Loot || work == Work::Bring ? objective.seek : KillEntries(objective);
}

// The gameobjects, in the same way: the containers of the item, then the objects whose click brings a source
inline std::vector<std::uint32_t> SeekContainers(QuestObjective const& objective, Work work, bool acting)
{
    if (work == Work::Bring && acting)
        return objective.bring.how == BringHow::Object ? objective.bring.entries : std::vector<std::uint32_t>{};
    return objective.act.how == ActHow::Click ? objective.act.entries : objective.seekObjects;
}

// Whether the act brings foes the credit asks for: one there that can be fought comes before the act
inline bool FightsAfterAct(QuestObjective const& objective)
{
    return objective.act.how != ActHow::None && objective.act.how != ActHow::Fight && !objective.act.foes.empty();
}

// How near the bot comes for the act at a creature: where a script answers a player in its sight, well inside its range
inline float ActReach(QuestAct const& act, float talkYards)
{
    constexpr float RANGE_SHARE = 0.6f;
    constexpr float FARTHEST = 15.0f;
    return act.how == ActHow::Near ? std::clamp(act.yards * RANGE_SHARE, talkYards, FARTHEST) : talkYards;
}

// The area trigger of an exploring objective's place: its own, or the one of the area nearest to x, y
inline std::uint32_t TriggerAt(QuestObjective const& objective, float x, float y)
{
    if (objective.act.how != ActHow::Trigger)
        return objective.target;
    std::uint32_t trigger = 0;
    float best = 0.0f;
    for (AreaPoint const& area : objective.areas)
        if (float const yards = std::hypot(area.x - x, area.y - y); !trigger || yards < best)
        {
            trigger = area.trigger;
            best = yards;
        }
    return trigger;
}

// WT35g: the chain's last link "talk" of an event's use: the creature whose gossip gives the quest's event (q6001's
// spirit, which Lunaclaw's death brings forth; TalkCredit::creature) is talked to whenever it is in sight, before the
// kill and the use
inline bool TalksAfterUse(QuestObjective const& objective)
{
    return objective.talk.creature != 0 &&
           (objective.talk.how == TalkHow::Hello || objective.talk.how == TalkHow::Select) &&
           (objective.use == UseHow::Item || objective.use == UseHow::Spell);
}

// WT35g: what a chain's use brings forth comes after the use spent its item (q6001's Lunaclaw walks up from 60 yd and
// arrives 20 to 60 s later), so a chain without its item waits at the place this long after its last use or engage
// (ChainUse) before it closes no_item; a bot that never used it (never held the item) closes at once
constexpr std::uint32_t BROUGHT_FORTH_WAIT_MS = 60000;

inline bool AwaitsBroughtForth(QuestObjective const& objective, std::uint32_t sinceEngageMs)
{
    return sinceEngageMs < BROUGHT_FORTH_WAIT_MS && (KillsAfterUse(objective) || TalksAfterUse(objective));
}

// WT35b: the quest's objectives, then its event when a use rule completes it (QuestRecord::eventUse, POI_NONE);
// questing-4 QU25: or when its giver is beaten down for it (TalkHow::Beat); WQC1: or when a talk gives it
inline std::uint32_t ObjectiveCount(QuestRecord const& quest)
{
    bool const worked = quest.eventUse.use != UseHow::None || quest.eventUse.act.how != ActHow::None ||
                        AtGiver(quest.eventUse.talk.how) || TalksForEvent(quest.eventUse);
    return static_cast<std::uint32_t>(quest.objectives.size()) + (worked ? 1 : 0);
}

inline QuestObjective const& ObjectiveAt(QuestRecord const& quest, std::uint32_t i)
{
    return i < quest.objectives.size() ? quest.objectives[i] : quest.eventUse;
}

enum class Act : std::uint8_t
{
    Work,      // work this objective at this place
    TurnIn,    // every objective is met
    Refused,   // an open objective has no capability row: the order ends with its refusal word
    NoPlace,   // no open objective has a usable place on this map
    NoTarget,  // every place of the open objectives was tried in this run without a target
    Done,      // the quest is not in the log
    NoEnder,   // WT35h: complete, and every ender on this map the bot can use was tried in this run
    Elsewhere  // all that is open are items the market or another quest gives: no stand, no give-up
};

struct Step
{
    Act act{Act::Done};
    Work work{Work::Count};
    std::uint32_t objective{0};  // index in QuestRecord::objectives
    std::uint32_t area{0};       // index in that objective's areas
    AreaPoint const* place{nullptr};

    bool operator==(Step const& other) const
    {
        return act == other.act && work == other.work && objective == other.objective && area == other.area;
    }
};

// A place of the run, by its objective and area; the places tried are kept only while the run lasts
using PlaceKey = std::uint16_t;
constexpr PlaceKey Key(std::uint32_t objective, std::uint32_t area)
{
    return static_cast<PlaceKey>((objective << 8) | (area & 0xFFu));
}
constexpr PlaceKey KeyOf(Step const& step) { return Key(step.objective, step.area); }
constexpr std::uint32_t ObjectiveOf(PlaceKey key) { return static_cast<std::uint32_t>(key >> 8); }

inline bool WasTried(std::vector<PlaceKey> const& tried, PlaceKey key)
{
    return std::find(tried.begin(), tried.end(), key) != tried.end();
}

// What the log says of the quest as a whole
struct LogState
{
    bool inLog{false};
    bool complete{false};
};

// A place the run may go to next
struct Candidate
{
    std::uint32_t objective{0};
    std::uint32_t area{0};
    AreaPoint const* place{nullptr};
    float yards{0.0f};  // from the bot, in the plane
};

// The refusal at an order's start, before any walk: an event or an open objective the executor has no interaction
// for (Act::Refused with its work and objective), else Act::Done. `open` as Next's. WT36a: the quest feed asks it
// with every objective open (MarkRefusals), so a quest the executor would refuse is never offered
template <typename Open>
Step StartRefusal(QuestRecord const& quest, std::uint8_t team, Open open)
{
    Work const eventWork = quest.event == QuestEvent::Script ? WorkOf(quest.eventUse, team) : Work::Count;
    if (quest.event != QuestEvent::None && open(POI_NONE) &&
        (eventWork == Work::Count || !CapabilityOf(eventWork).done))
        return {Act::Refused,
                quest.event == QuestEvent::Escort ? Work::Escort : (eventWork == Work::Count ? Work::Event : eventWork),
                static_cast<std::uint32_t>(quest.objectives.size())};
    for (std::uint32_t i = 0; i < ObjectiveCount(quest); ++i)
    {
        QuestObjective const& objective = ObjectiveAt(quest, i);
        Work const work = WorkOf(objective, team);
        if (Refuses(objective, work) && open(objective.poiIndex))
            return {Act::Refused, work, i};
    }
    return {Act::Done};
}

// WT36a: the first refusal of a quest for a side, every objective open but the items the quest's taking gives
// (QuestObjective::given): what the order's start would end it with
inline Step FirstRefusal(QuestRecord const& quest, std::uint8_t team)
{
    return StartRefusal(quest, team,
                        [&quest](std::int32_t slot)
                        {
                            return std::none_of(quest.objectives.begin(), quest.objectives.end(),
                                                [slot](QuestObjective const& objective)
                                                { return objective.given && objective.poiIndex == slot; });
                        });
}

// WT36a: fills each record's QuestRecord::refused for both sides after the index's build, on its worker: the one
// capability table is the source (WQ.12), so the feed's Eligible offers no quest the executor refuses
inline void MarkRefusals(std::vector<QuestRecord>& quests)
{
    for (QuestRecord& quest : quests)
        for (std::uint8_t team = 0; team < SIDES; ++team)
        {
            Step const refused = FirstRefusal(quest, team);
            quest.refused[team] = refused.act == Act::Refused
                                      ? static_cast<std::uint8_t>(static_cast<std::uint8_t>(refused.work) + 1)
                                      : 0;
        }
}

// WT36a: the work a record's refusal names for a side; Count when the executor does all of it
inline Work RefusedWork(QuestRecord const& quest, std::uint8_t team)
{
    return team < SIDES && quest.refused[team] ? static_cast<Work>(quest.refused[team] - 1) : Work::Count;
}

// WPC44a: whether the quest is closed for its items alone and asks for nothing but items: the executor refuses it for
// them, or it is listed as `items` (WPC44b: a creature no bot finds drops one, so the executor refuses nothing). A kill
// or an event beside the items disqualifies it even where the executor does that work: a refused quest in the log gives
// no need (QuestFields::Needs), so a quest taken for its items must be complete at once. No item's work depends on the
// side
inline bool AsksItemsOnly(QuestRecord const& quest)
{
    bool const refused = RefusedWork(quest, 0) == Work::Item && RefusedWork(quest, 1) == Work::Item;
    return (refused || quest.impossible == ITEMS_CAUSE) && quest.event == QuestEvent::None &&
           std::all_of(quest.objectives.begin(), quest.objectives.end(), [](QuestObjective const& objective)
                       { return objective.kind == ObjectiveKind::Item || objective.kind == ObjectiveKind::Turnin; });
}

// The next step. `open(poiIndex)` says whether the objective in that quest-log slot still needs progress, and
// open(POI_NONE) whether the quest's exploration or event has not happened yet (one flag in the log for both);
// `hasSkill(id, rank)` as AreaUsable; `prefer(candidates)` is a planner's pick among the candidates (nearest
// first), -1 for the nearest. `skip` is the place a stay with progress left (WT33b), passed over while the objective
// has another; `tried` the places tried in this run without a target
template <typename Open, typename HasSkill, typename Prefer>
Step Next(QuestRecord const& quest, LogState log, Open open, std::uint32_t mapId, float x, float y, std::uint8_t team,
          HasSkill hasSkill, std::vector<PlaceKey> const& tried, QuestPlaces::Skip const& skip, Prefer prefer)
{
    if (!log.inLog)
        return {Act::Done};
    if (log.complete)
        return {Act::TurnIn};

    // Refused at the order's start, before any walk: an event or an open objective the executor has no interaction for
    if (Step const refused = StartRefusal(quest, team, open); refused.act == Act::Refused)
        return refused;

    std::vector<Candidate> candidates;
    bool placed = false;  // an open objective has a usable place on this map, tried or not
    bool elsewhere = false;
    bool worked = false;  // an open objective the bot would have to work for itself
    for (std::uint32_t i = 0; i < ObjectiveCount(quest); ++i)
    {
        QuestObjective const& objective = ObjectiveAt(quest, i);
        if (!open(objective.poiIndex))
            continue;
        if (objective.ComesElsewhere())
        {
            elsewhere = true;
            continue;
        }
        if (WorkOf(objective, team) == Work::Count)
            continue;
        // Questing-coverage: a use waits for the item its own objective fetches (QuestFetchRules.h)
        if (WaitsForSlot(objective, open))
            continue;
        worked = true;
        std::size_t const first = candidates.size();
        std::size_t left = SIZE_MAX;
        for (std::uint32_t a = 0; a < objective.areas.size(); ++a)
        {
            AreaPoint const& area = objective.areas[a];
            if (area.mapId != mapId || !AreaUsable(area, team, hasSkill))
                continue;
            placed = true;
            if (WasTried(tried, Key(i, a)))
                continue;
            if (skip.on && std::fabs(area.x - skip.x) < 1.0f && std::fabs(area.y - skip.y) < 1.0f)
                left = candidates.size();
            candidates.push_back({i, a, &area, std::hypot(area.x - x, area.y - y)});
        }
        // The place a stay left is passed over while the objective has another (QuestPlaces::PlaceOf)
        if (left != SIZE_MAX && candidates.size() - first > 1)
            candidates.erase(candidates.begin() + static_cast<std::ptrdiff_t>(left));
    }
    if (candidates.empty())
    {
        if (elsewhere && !worked)
            return {Act::Elsewhere};
        return {placed ? Act::NoTarget : Act::NoPlace};
    }

    std::stable_sort(candidates.begin(), candidates.end(),
                     [](Candidate const& a, Candidate const& b) { return a.yards < b.yards; });
    int const preferred = prefer(static_cast<std::vector<Candidate> const&>(candidates));
    Candidate const& chosen = candidates[preferred >= 0 && static_cast<std::size_t>(preferred) < candidates.size()
                                             ? static_cast<std::size_t>(preferred)
                                             : 0];
    return {Act::Work, WorkOf(ObjectiveAt(quest, chosen.objective), team), chosen.objective, chosen.area, chosen.place};
}

// Whether a step being worked still stands: its objective is open and its place not tried. A step that does not
// stand is taken again by Next
template <typename Open>
bool Stands(QuestRecord const& quest, Step const& step, Open open, std::vector<PlaceKey> const& tried)
{
    return step.act == Act::Work && step.objective < ObjectiveCount(quest) &&
           open(ObjectiveAt(quest, step.objective).poiIndex) && !WasTried(tried, KeyOf(step));
}

// The word a step ends the order with (refused, no place, no target), nullptr for a step that does not end it. The
// order's start and a status pick ask it right after the start, so a refusal comes before any walk or fight.
// `locked`: the run passed over a container it could not open (WT35e), so places that ran out end as locked
constexpr char const* LOCKED = "locked";
inline char const* EndWord(Step const& step, bool locked = false)
{
    switch (step.act)
    {
        case Act::Refused:
            return CapabilityOf(step.work).refusal;
        case Act::NoPlace:
            return "no_place";
        case Act::NoTarget:
            return locked ? LOCKED : "no_target";
        case Act::NoEnder:
            return "no_ender";
        case Act::Elsewhere:
            return "elsewhere";  // no give-up word (PursuitRules.h): the item may be on its way
        default:
            return nullptr;
    }
}

// The outcome a status ends with at such a step: an item on its way is no reason to give the quest up
inline StatusEnd::Outcome EndOutcome(Step const& step)
{
    return step.act == Act::Elsewhere ? StatusEnd::Outcome::TimedOut : StatusEnd::Outcome::Abandoned;
}

// WT35h: the turn-in's ender, nearest first: a Turnin area on the map the bot can use, not tried in this run (TurnIn
// with its key); every one tried or unusable is NoEnder, none on the map NoPlace
inline Step NextEnder(QuestRecord const& quest, std::uint32_t mapId, float x, float y, std::uint8_t team,
                      std::vector<PlaceKey> const& tried)
{
    Step next{Act::NoPlace};
    float best = 0.0f;
    for (std::uint32_t i = 0; i < quest.objectives.size(); ++i)
        for (std::uint32_t a = 0;
             quest.objectives[i].kind == ObjectiveKind::Turnin && a < quest.objectives[i].areas.size(); ++a)
        {
            AreaPoint const& area = quest.objectives[i].areas[a];
            if (area.mapId != mapId)
                continue;
            float const yards = std::hypot(area.x - x, area.y - y);
            if (next.act == Act::NoPlace)
                next.act = Act::NoEnder;
            if (AreaUsable(area, team, [](std::uint16_t, std::uint16_t) { return true; }) &&
                !WasTried(tried, Key(i, a)) && (!next.place || yards < best))
            {
                next = {Act::TurnIn, Work::Count, i, a, &area};
                best = yards;
            }
        }
    return next;
}

// WT35h: whether a walk to the ender `key` that gained nothing tries that ender: only while another usable ender on the
// map is left untried. The last one's walk starts again instead (travel's refusals mid-route pass: WT35h's matrix,
// q791 and q86), bounded by the order's give-up clock (Pursuit NO_ENDER); a look at the ender still tries it for good
inline bool StallTries(QuestRecord const& quest, std::uint32_t mapId, float x, float y, std::uint8_t team,
                       std::vector<PlaceKey> tried, PlaceKey key)
{
    tried.push_back(key);
    return NextEnder(quest, mapId, x, y, team, tried).act == Act::TurnIn;
}

// What a seek or an engagement sees of an object (WT35e): spawned and ready (not in use, selectable, active for the
// bot's quests), passed over in this run, a container and whether it holds an item the bot needs, in reach, and
// whether the bot in reach can open it: a container by the loot path (its key or skill, LootObject::IsLootPossible),
// any other object by its lock (OpeningOf)
struct ObjectSeen
{
    bool present{false};
    bool ready{false};
    bool passed{false};
    bool chest{false};
    bool needed{false};
    bool inReach{false};
    bool opens{false};
    // The held object's approach answered There, or cannot end on its stand point (pathing G352): a use within reach
    // waits for the walk to the point, as the visits do. A seek does not ask (true)
    bool approached{true};
    // Questing-2 QS.28: out of the bot's reach but within the core's own (a container's spell also in sight), and the
    // approach cannot end nearer (a floor the mesh does not join): the act from here
    bool shortReach{false};
};

enum class ObjectAct : std::uint8_t
{
    Skip,    // gone, passed over, or a container with nothing the bot needs: the next object
    Wait,    // in use (another's use, a goober's close time): not held, but the place is not tried while it lasts
    Walk,    // into reach
    Locked,  // one the bot cannot open: passed over, and the run remembers it
    Loot,    // a container: the loot path opens and loots it
    Use      // any other object: one use as a client makes it (OpeningOf)
};

// Planner-5 PY23: one case of an object's lock, as the bot meets it (ObjectUse.cpp reads it from the lock and the bags)
struct LockCase
{
    enum class Kind : std::uint8_t
    {
        None,  // no case (a lock of only these is free)
        Key,
        Skill,
        Other  // a lock's spell or an unknown kind: never opened here
    };
    Kind kind{Kind::None};
    bool held{false};        // a key: in the bags
    bool opensLocks{false};  // a key: its own use casts at the lock
    bool needsSkill{false};  // a skill case with a skill line behind it (picking, herbs, ore): its value counts
    bool hasSpell{false};    // a skill case: an opening spell for its lock type exists
};

// How a client opens an object: the plain use, the lock's opening spell cast at it, or the key used on it
enum class ObjectWay : std::uint8_t
{
    Use,
    Spell,
    Key,
    Locked
};

struct ObjectOpening
{
    ObjectWay way{ObjectWay::Locked};
    std::size_t slot{0};  // the lock case that opens it (Spell, Key)
};

// Planner-5 PY23: the core takes the plain use only of an object without a lock case, or when the first key held opens
// no lock by its use (GameObject::CanBeUsedDirectlyBy); it drops every other one without a word
template <std::size_t N>
constexpr ObjectOpening OpeningOf(std::array<LockCase, N> const& lock)
{
    bool any = false;
    std::size_t key = N;
    std::size_t spell = N;
    for (std::size_t i = 0; i < N; ++i)
    {
        LockCase const& entry = lock[i];
        any = any || entry.kind != LockCase::Kind::None;
        if (key == N && entry.kind == LockCase::Kind::Key && entry.held)
            key = i;
        if (spell == N && entry.kind == LockCase::Kind::Skill && !entry.needsSkill && entry.hasSpell)
            spell = i;
    }
    if (!any || (key < N && !lock[key].opensLocks))
        return {ObjectWay::Use, 0};
    if (spell < N)
        return {ObjectWay::Spell, spell};
    if (key < N)
        return {ObjectWay::Key, key};
    return {};
}

inline ObjectAct ObjectVerdict(ObjectSeen const& seen)
{
    if (!seen.present || seen.passed)
        return ObjectAct::Skip;
    if (!seen.ready)
        return ObjectAct::Wait;
    if (seen.chest && !seen.needed)
        return ObjectAct::Skip;
    if (!(seen.inReach || seen.shortReach) || !seen.approached)
        return ObjectAct::Walk;
    if (seen.chest)
        return seen.opens ? ObjectAct::Loot : ObjectAct::Locked;
    return seen.opens ? ObjectAct::Use : ObjectAct::Locked;
}

// What a seek or an engagement sees of a talk creature (WT35f): alive and in the world, passed over in this run, one
// the bot can talk to (an npc flag, not hostile), in reach and in sight; for a held one whether the credit needs an
// option, whether its hello and its select were sent, whether the open menu shows the option and the hold is over
struct TalkSeen
{
    bool present{false};
    bool passed{false};
    bool usable{false};
    bool inReach{false};
    bool select{false};
    bool helloSent{false};
    bool selected{false};
    bool optionShown{false};
    bool holdOver{false};
    // Questing-2 QS.28: out of the bot's reach but within the core's own (the hello asks no sight), and the approach
    // cannot end nearer (a floor the mesh does not join): the hello from here
    bool shortReach{false};
    // WQC1: the open menu shows an option that leads on toward the credit's page; the last page is read; the pages
    // turned in this talk
    bool wayShown{false};
    bool pageRead{false};
    std::uint32_t pages{0};
};

constexpr std::uint32_t TALK_PAGES = 12;  // a talk of more pages goes round in circles: passed over

enum class TalkAct : std::uint8_t
{
    Skip,        // gone or passed over: the next creature
    NoInteract,  // no talk now (no npc flag, hostile, a script's phase): not held, the place's look clock runs
    Walk,        // into reach
    Hello,       // the gossip opened through its handler
    Page,        // WQC1: an option of the way picked, the next page opens
    Select,      // the option picked through its handler
    NoOption,    // the open menu lacks the option (a condition hides it): passed over
    Hold,        // the handler's credit: the log decides
    Done         // the hold is over: written off
};

inline TalkAct TalkVerdict(TalkSeen const& seen)
{
    if (seen.helloSent)
    {
        if (seen.select && !seen.selected)
        {
            bool const leadsOn = seen.wayShown && seen.pages < TALK_PAGES;
            if (!seen.optionShown && !leadsOn)
                return TalkAct::NoOption;
            // A talk of several pages is read page by page
            if (!seen.pageRead && (leadsOn || seen.pages))
                return TalkAct::Hold;
            return seen.optionShown ? TalkAct::Select : TalkAct::Page;
        }
        return seen.holdOver ? TalkAct::Done : TalkAct::Hold;
    }
    if (!seen.present || seen.passed)
        return TalkAct::Skip;
    if (!seen.usable)
        return TalkAct::NoInteract;
    return seen.inReach || seen.shortReach ? TalkAct::Hello : TalkAct::Walk;
}

// Questing-4 QU25 (QU.10): the giver of an event beaten out of it (TalkHow::Beat). Taking the quest turns it on the
// bot, the fight runs until it credits the event and makes peace; a bot holding the quest unfinished (a death, a
// flight, an evade, a restart) starts it again by taking it again at the giver, as a player does. What an engagement
// sees: alive and in the world, passed over in this run, hostile to the bot (the fight's), in a fight or its evade, in
// the take's reach and in sight, the bot in a fight, the restarts at this hold, and whether the hold's start or the
// last restart is so recent that the giver's script has yet to turn it hostile (planner-5 PY26)
struct BeatSeen
{
    bool present{false};
    bool passed{false};
    bool hostile{false};
    bool busy{false};
    bool inReach{false};
    bool inCombat{false};
    std::uint8_t restarts{0};
    bool settling{false};
    bool away{false};  // it offers no quest while the scene it began for another player lasts
};

enum class BeatAct : std::uint8_t
{
    Skip,     // gone or passed over: the next giver
    Hold,     // a fight, its evade, another's fight or scene with the giver: wait, the pursuit clock bounds it
    Walk,     // into reach
    Restart,  // friendly and idle in reach: the quest dropped and taken again in one call, which starts the fight
    PassOver  // BEAT_RESTARTS restarts at this hold gave no credit
};

constexpr std::uint8_t BEAT_RESTARTS = 3;
constexpr std::uint32_t BEAT_SETTLE_MS = 5000;         // longer than the 3 s a giver's script takes to turn hostile
constexpr std::uint32_t BEAT_AWAY_MS = 6 * 60 * 1000;  // the longest wait at a giver that serves another player

inline BeatAct BeatVerdict(BeatSeen const& seen)
{
    if (!seen.present || seen.passed)
        return BeatAct::Skip;
    if (seen.inCombat || seen.hostile || seen.busy || seen.settling || (seen.away && seen.inReach))
        return BeatAct::Hold;
    if (!seen.inReach)
        return BeatAct::Walk;
    return seen.restarts < BEAT_RESTARTS ? BeatAct::Restart : BeatAct::PassOver;
}

// An area trigger (WT35f): outside it the bot walks to its centre (a sphere counts its height, a box is reached at
// its centre); inside it the client's message goes once through the handler; then a hold, and the place is tried
// when the log's flag stays unset (a script swallowed the message)
enum class ExploreAct : std::uint8_t
{
    Walk,
    Send,
    Hold,
    Tried
};

inline ExploreAct ExploreVerdict(bool inside, bool sent, bool holdOver)
{
    if (sent)
        return holdOver ? ExploreAct::Tried : ExploreAct::Hold;
    return inside ? ExploreAct::Send : ExploreAct::Walk;
}

// Planner-4 PW3: a trigger the bot stands in credits its quest whatever order the bot is on (a player's client sends
// the message on any entry): out of combat, on the trigger's map, inside it, the exploration still unset.
inline bool CreditsTrigger(bool inCombat, bool sameMap, bool inside, bool explored)
{
    return !inCombat && sameMap && inside && !explored;
}

// The walk's aim and reach at a trigger (WT68 fix). The trigger fires inside its own size, so the reach is that size
// less a margin, never below what the mesh gives (the floor). The aim is the mesh point nearest the centre (within
// its size across, twice it up and down): a centre more than 7 yd from every polygon the bot may walk (q870's
// trigger 216 lies under a lake, 10 yd below its surface polygon) is answered "far from polygon" and refused whatever
// the reach. `gap` is the aim's
// distance from the centre, so the reach along the mesh is what is left of the size; a gap past it is a dive, which
// the walk ends with (NewRpgQuestExplore.cpp)
constexpr float TRIGGER_REACH_MARGIN_YARDS = 0.5f;
constexpr float TRIGGER_REACH_FLOOR_YARDS = 1.0f;

// A sphere's radius; a box's smallest half side (the ball inside it)
inline float TriggerSize(float radius, float length, float width, float height)
{
    return radius > 0.0f ? radius : std::min({length, width, height}) / 2.0f;
}

inline float TriggerReach(float size, float gap)
{
    float const along = size > gap ? std::sqrt(size * size - gap * gap) : 0.0f;
    return std::max(along - TRIGGER_REACH_MARGIN_YARDS, TRIGGER_REACH_FLOOR_YARDS);
}

// The executor's clocks (WT35a; WT35c owns the pursuit later). Each counts the time between the executor's ticks, a
// pause longer than CLOCK_GAP_MS (a fight, the loot, another action) as CLOCK_GAP_MS: a pause holds a clock, never
// restarts it, and every clock still runs out
constexpr std::uint32_t CLOCK_GAP_MS = 5000;
constexpr std::uint32_t PURSUIT_MS = 45000;     // the time in reach a held target has to confirm, then passed over
constexpr std::uint32_t WALK_STALL_MS = 30000;  // a walk that gains nothing this long is given up (travel's own: 90 s)
constexpr float WALK_GAIN_YARDS = 5.0f;         // a gain: this much closer than the walk's nearest so far
constexpr std::size_t PASSED_TARGETS = 4;       // the targets passed over last, which a seek skips

// What a tick saw between it and the one before
enum class Pause : std::uint8_t
{
    None,
    Combat,  // the tick is in a fight: the pursuit holds
    Gap      // the ticks lie more than CLOCK_GAP_MS apart
};

inline std::uint32_t Counted(bool first, std::uint32_t sinceLastMs)
{
    return first ? 0 : std::min(sinceLastMs, CLOCK_GAP_MS);
}

// One tick of the pursuit of a held target. `ticking`: the tick before counted (false before the first and in a fight).
// Only a tick within reach of the target (`inReach`: the caller does not walk to it) adds to `engagedMs`; the walk has
// its own bound (WalkStalled)
inline Pause Pursue(std::uint32_t& engagedMs, bool& ticking, bool inCombat, bool inReach, std::uint32_t sinceLastMs)
{
    if (inCombat)
    {
        bool const was = ticking;
        ticking = false;
        return was ? Pause::Combat : Pause::None;
    }
    Pause const pause = ticking && sinceLastMs > CLOCK_GAP_MS ? Pause::Gap : Pause::None;
    if (inReach)
        engagedMs += Counted(!ticking, sinceLastMs);
    ticking = true;
    return pause;
}

inline bool PursuitOver(std::uint32_t engagedMs, std::uint32_t mostMs = PURSUIT_MS) { return engagedMs >= mostMs; }

// Planner-3 PV4: a kill or loot candidate's class for the pick, 0 best (AwarenessRules::PickCandidate::tier): in sight
// and within `bandYards` of the bot's height, else 1. One the picture does not hold has no known sight and counts as
// seen; its height is the creature's own
inline std::uint8_t TargetTier(bool known, bool inSight, float dz, float bandYards)
{
    return std::fabs(dz) <= bandYards && (!known || inSight) ? 0 : 1;
}

// The pick's candidates, at most `cap`: the best class first, each class in the order given (nearest first), so a
// reachable target beyond `cap` nearer ones out of reach is still offered
template <typename T, typename TierOf>
void OrderCandidates(std::vector<T>& items, std::size_t cap, TierOf&& tierOf)
{
    std::stable_sort(items.begin(), items.end(), [&tierOf](T const& a, T const& b) { return tierOf(a) < tierOf(b); });
    if (items.size() > cap)
        items.resize(cap);
}

// A held kill or loot target the bot has come within `reachYards` of and cannot see is passed over at once: the walk
// has nothing left to gain and would stand until its stall clock
inline bool BlindReached(float yards, float reachYards, bool inSight) { return yards <= reachYards && !inSight; }

// The walk's watch (WalkStalled) starts anew: none runs, the kind changed, or a walk to a place has another point. A
// held target that moves keeps the watch, else a chase would never stall (a new hold resets the watch itself)
inline bool WalkRestarts(bool watching, bool toTarget, bool wasToTarget, bool samePoint)
{
    return !watching || toTarget != wasToTarget || (!toTarget && !samePoint);
}

// One tick of a walk toward a held target or a place, `yards` from its end; `nearest` < 0 before its first tick.
// A gain restarts its watch. A tick after a pause (travel carries the walk, or a fight moved the bot) first counts a
// gain over `best`, the nearest any gain has reached, so pacing between two points is none; then the walk is measured
// from where the bot stands. A tick while the steering layer goes round a creature for the walk (`steered`, AS18b) is
// such a pause and counts nothing. True: the walk is given up (the target passed over, the place tried), before
// travel's give-up would end the order
inline bool WalkStalled(float& nearest, float& best, std::uint32_t& stalledMs, bool first, std::uint32_t sinceLastMs,
                        float yards, bool steered = false)
{
    bool const pause = steered || (!first && sinceLastMs > CLOCK_GAP_MS);
    if (!steered)
        stalledMs += Counted(first, sinceLastMs);
    if (nearest < 0.0f)
        nearest = best = yards;
    else if (yards + WALK_GAIN_YARDS < (pause ? best : nearest))
    {
        nearest = yards;
        best = std::min(best, yards);
        stalledMs = 0;
    }
    else if (pause)
        nearest = yards;
    return stalledMs >= WALK_STALL_MS;
}

// A quest's choice reward the item usage admits: its index among the choices, its score for the bot (which can be 0
// or less) and what a vendor pays for it
struct RewardChoice
{
    std::uint32_t index{0};
    float score{0.0f};
    std::uint32_t price{0};
};

// The reward to take: the highest score, among equal ones the highest price, then the first; 0 with none admitted
inline std::uint32_t PickReward(std::vector<RewardChoice> const& choices)
{
    auto const best = std::max_element(choices.begin(), choices.end(), [](RewardChoice const& a, RewardChoice const& b)
                                       { return a.score != b.score ? a.score < b.score : a.price < b.price; });
    return best == choices.end() ? 0 : best->index;
}

// The targets passed over last, a ring of PASSED_TARGETS (an empty id is none)
template <typename Id, std::size_t N>
void Remember(std::array<Id, N>& passed, std::uint8_t& next, Id const& id)
{
    static_assert(N == PASSED_TARGETS, "the passed set holds PASSED_TARGETS");
    passed[next % N] = id;
    next = static_cast<std::uint8_t>((next + 1) % N);
}

template <typename Id, std::size_t N>
bool Remembered(std::array<Id, N> const& passed, Id const& id)
{
    return id != Id{} && std::find(passed.begin(), passed.end(), id) != passed.end();
}

// Planner-3 PVL1 (pv-spawn-wait): a look that passed over a live target the order seeks within the look's reach
// (`heldNear`) found the node held, not empty: the pass-over is a reach problem (sight, height), not an absence
template <typename Id, std::size_t N, typename HeldNear>
bool PassedHoldsNode(std::array<Id, N> const& passed, HeldNear const& heldNear)
{
    return std::any_of(passed.begin(), passed.end(), [&heldNear](Id const& id) { return id != Id{} && heldNear(id); });
}

// Awareness AS13 (AS.38): after a survived flight the executor looks again. A pass-over of the moment (`moment`: the
// creature invalid, still running home from the flight, or left by awareness at the bot's health after it) made within
// a survived flight's time, wherever the bot stands (`afterFlight`: AwarenessRules::AfterSurvivedFlight, ASL1), is kept
// RELOOK_MS after the newest such one, then forgotten, so the next look asks about it again. The executor's own
// give-ups (its clocks, a stalled walk) and every pass-over outside that time are kept as before. Tuning value: about a
// creature's run home
constexpr std::uint32_t RELOOK_MS = 5000;

// A pass-over of `id` (after Remember): `relook` holds the pass-overs to look at again (an empty id is none, the
// oldest dropped when full), `lastMs` the newest one's time
template <typename Id, std::size_t N>
void NotePassed(std::array<Id, N>& relook, std::uint32_t& lastMs, Id const& id, bool afterFlight, bool moment,
                std::uint32_t now)
{
    std::replace(relook.begin(), relook.end(), id, Id{});
    if (!afterFlight || !moment || id == Id{})
        return;
    auto free = std::find(relook.begin(), relook.end(), Id{});
    if (free == relook.end())
    {
        std::rotate(relook.begin(), relook.begin() + 1, relook.end());
        free = relook.end() - 1;
    }
    *free = id;
    lastMs = now;
}

// The executor's tick: once RELOOK_MS have passed since the newest pass-over to look at again, they leave `passed`;
// the count left (0: none). Out of a flight's time none is looked at again: the pass-overs stay as before
template <typename Id, std::size_t N>
std::size_t Relook(std::array<Id, N>& relook, std::uint32_t& lastMs, std::array<Id, N>& passed, bool afterFlight,
                   std::uint32_t now)
{
    bool const any = std::any_of(relook.begin(), relook.end(), [](Id const& id) { return id != Id{}; });
    if (afterFlight && (!any || now - lastMs < RELOOK_MS))
        return 0;
    std::size_t forgotten = 0;
    for (Id& id : passed)
        if (afterFlight && id != Id{} && std::find(relook.begin(), relook.end(), id) != relook.end())
        {
            id = Id{};
            ++forgotten;
        }
    relook.fill(Id{});
    lastMs = 0;
    return forgotten;
}
}  // namespace QuestExec
}  // namespace Planner

#endif
