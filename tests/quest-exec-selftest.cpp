/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the quest executor's step function (questing WT35a, QuestExecRules.h): dispatch by kind through
// the capability table (kill, loot; object, explore, escort, a script's event and an item without a world source
// refused by name), a loot objective's seek among its item's sources (QuestIndex.h SeekEntries), a met objective
// never worked, a place without a target leading to the objective's next place, places running out as no_target (none
// on the map: no_place), the place a stay left passed over, a planner's pick; and the resume invariant, searched over
// generated quests and logs: at every point of a run (progress, an empty place, an interruption) a fresh start over the
// same log and the same tried places returns the step the run itself takes next; the end at the order's start (an
// escort refused before any work, no place, no target); the pursuit and walk clocks (a fight or a gap holds them, never
// restarts them, and they still run out; a walk gives up before travel's 90 s) and the set of targets passed over; a
// skipped quest giver coming back after its time and the nearest offering giver of both lists (questing-3 QT11).
// Mutants that break each rule must fail. Build (Git Bash, module root): clang-cl /std:c++20 /EHsc /W4 /WX /I
// src/Ai/World/Rpg /I src/Bot
//   tests/quest-exec-selftest.cpp
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "GoToRules.h"
#include "GoalInterface.h"
#include "PursuitRules.h"
#include "QuestAside.h"
#include "QuestAway.h"
#include "QuestExecRules.h"

using namespace Planner;
using namespace Planner::QuestExec;

namespace
{
constexpr std::uint32_t MAP_A = 0;
constexpr std::uint32_t MAP_B = 1;
constexpr std::uint8_t ALLIANCE = 0;
constexpr std::uint8_t HORDE = 1;
constexpr std::size_t SLOTS = 10;  // 4 creature or object slots, 6 item slots
constexpr int RUNS = 600;
constexpr int RUN_STEPS = 200;

struct Tally
{
    int passed{0};
    int failed{0};
    bool print{true};
};

Tally total;
Tally* tally = &total;

void Check(bool pass, std::string const& text)
{
    if (pass)
        ++tally->passed;
    else
    {
        ++tally->failed;
        if (tally->print)
            std::printf("FAIL: %s\n", text.c_str());
    }
}

// The bot's quest and its log: the counts it has per quest-log slot, its position, the places tried in this run
struct Situation
{
    QuestRecord quest;
    std::array<std::uint32_t, SLOTS> have{};
    bool inLog{true};
    std::uint32_t mapId{MAP_A};
    float x{0.0f};
    float y{0.0f};
    std::uint8_t team{ALLIANCE};
    std::vector<PlaceKey> tried;
    bool explored{false};  // the log's one flag for the quest's exploration or event
    QuestPlaces::Skip skip;
    bool plan{false};  // a planner bot: it prefers the candidate nearest its plan's point
    float planX{0.0f};
    float planY{0.0f};
};

bool SlotOpen(Situation const& s, std::int32_t slot)
{
    if (slot == POI_NONE)
    {
        bool flagged = s.quest.event != QuestEvent::None;
        for (QuestObjective const& objective : s.quest.objectives)
            flagged = flagged || objective.kind == ObjectiveKind::Explore;
        return flagged && !s.explored;
    }
    if (slot < 0 || static_cast<std::size_t>(slot) >= SLOTS)
        return false;
    for (QuestObjective const& objective : s.quest.objectives)
        if (objective.poiIndex == slot)
            return s.have[static_cast<std::size_t>(slot)] < objective.count;
    return false;
}

bool AnyOpen(Situation const& s)
{
    for (QuestObjective const& objective : s.quest.objectives)
        if (objective.kind != ObjectiveKind::Turnin && SlotOpen(s, objective.poiIndex))
            return true;
    return SlotOpen(s, POI_NONE);
}

LogState Log(Situation const& s) { return {s.inLog, s.inLog && !AnyOpen(s)}; }

using StepFn = std::function<Step(Situation const&)>;
using Maker = std::function<StepFn()>;

int PlanPick(Situation const& s, std::vector<Candidate> const& candidates)
{
    if (!s.plan)
        return -1;
    int best = -1;
    float bestYards = 0.0f;
    for (std::size_t i = 0; i < candidates.size(); ++i)
    {
        float const yards = std::hypot(candidates[i].place->x - s.planX, candidates[i].place->y - s.planY);
        if (best < 0 || yards < bestYards)
        {
            best = static_cast<int>(i);
            bestYards = yards;
        }
    }
    return best;
}

template <typename Open>
Step RealStep(Situation const& s, Open open, std::vector<PlaceKey> const& tried)
{
    return Next(
        s.quest, Log(s), open, s.mapId, s.x, s.y, s.team, [](std::uint16_t, std::uint16_t) { return true; }, tried,
        s.skip, [&s](std::vector<Candidate> const& candidates) { return PlanPick(s, candidates); });
}

Step Real(Situation const& s)
{
    return RealStep(s, [&s](std::int32_t slot) { return SlotOpen(s, slot); }, s.tried);
}

Maker const REAL = [] { return StepFn(Real); };

// Mutants: each breaks one rule the checks below must see
Maker const WORKS_MET = []
{
    return StepFn([](Situation const& s) { return RealStep(s, [](std::int32_t slot) { return slot >= 0; }, s.tried); });
};
Maker const FORGETS_TRIED = []
{
    return StepFn([](Situation const& s)
                  { return RealStep(s, [&s](std::int32_t slot) { return SlotOpen(s, slot); }, {}); });
};
Maker const GRINDS_UNSUPPORTED = []
{
    return StepFn(
        [](Situation const& s)
        {
            auto const supported = [&s](std::int32_t slot)
            {
                if (slot == POI_NONE)
                    return false;
                for (QuestObjective const& objective : s.quest.objectives)
                    if (objective.poiIndex == slot && Refuses(objective, WorkOf(objective, s.team)))
                        return false;
                return SlotOpen(s, slot);
            };
            return RealStep(s, supported, s.tried);
        });
};
Maker const NO_PLACE_FOR_NO_TARGET = []
{
    return StepFn(
        [](Situation const& s)
        {
            Step step = Real(s);
            if (step.act == Act::NoTarget)
                step.act = Act::NoPlace;
            return step;
        });
};
// Hidden state: keeps to the objective it worked last while it has a place, which a fresh start does not know
Maker const STICKY = []
{
    auto last = std::make_shared<std::uint32_t>(UINT32_MAX);
    return StepFn(
        [last](Situation const& s)
        {
            Step const step = Next(
                s.quest, Log(s), [&s](std::int32_t slot) { return SlotOpen(s, slot); }, s.mapId, s.x, s.y, s.team,
                [](std::uint16_t, std::uint16_t) { return true; }, s.tried, s.skip,
                [&s, last](std::vector<Candidate> const& candidates)
                {
                    for (std::size_t i = 0; i < candidates.size(); ++i)
                        if (candidates[i].objective == *last)
                            return static_cast<int>(i);
                    return PlanPick(s, candidates);
                });
            if (step.act == Act::Work)
                *last = step.objective;
            return step;
        });
};

AreaPoint Area(std::uint32_t mapId, float x, float y)
{
    AreaPoint area;
    area.mapId = mapId;
    area.x = x;
    area.y = y;
    area.radius = 20.0f;
    area.points = 5;
    return area;
}

QuestObjective Objective(ObjectiveKind kind, std::int32_t slot, std::uint32_t count, std::vector<AreaPoint> areas)
{
    QuestObjective objective;
    objective.kind = kind;
    objective.target = 100u + static_cast<std::uint32_t>(slot);
    objective.count = count;
    objective.poiIndex = slot;
    objective.areas = std::move(areas);
    if (kind == ObjectiveKind::Item)
        objective.sourceKinds = SourceBit(SourceKind::Corpse);
    return objective;
}

Situation OneQuest(std::vector<QuestObjective> objectives)
{
    Situation s;
    s.quest.id = 7;
    s.quest.objectives = std::move(objectives);
    return s;
}

bool IsWork(Step const& step, Work work, std::uint32_t objective, std::uint32_t area)
{
    return step.act == Act::Work && step.work == work && step.objective == objective && step.area == area;
}

void Dispatch(Maker const& make)
{
    StepFn const step = make();
    Situation kill = OneQuest({Objective(ObjectiveKind::Kill, 0, 10, {Area(MAP_A, 50, 0)})});
    Check(IsWork(step(kill), Work::Kill, 0, 0), "a kill objective is worked by kill");

    Situation loot = OneQuest({Objective(ObjectiveKind::Item, POI_FIRST_ITEM, 4, {Area(MAP_A, 50, 0)})});
    Check(IsWork(step(loot), Work::Loot, 0, 0), "an item objective is worked by loot");

    Situation object = OneQuest({Objective(ObjectiveKind::Kill, 0, 10, {Area(MAP_A, 5, 0)}),
                                 Objective(ObjectiveKind::Object, 1, 1, {Area(MAP_A, 500, 0)})});
    Check(IsWork(step(object), Work::Kill, 0, 0), "an open object objective refuses nothing: the nearer kill first");
    object.have[0] = 10;
    Check(IsWork(step(object), Work::Object, 1, 0), "an object objective is worked by object (WT35e)");
    object.have[1] = 1;
    Check(step(object).act == Act::TurnIn, "the object used and the kills made: the turn-in");

    // An area trigger's objective has no quest-log slot: the log's exploration flag says whether it is open (WT35f)
    Situation explore = OneQuest({Objective(ObjectiveKind::Kill, 0, 10, {Area(MAP_A, 5, 0)}),
                                  Objective(ObjectiveKind::Explore, POI_NONE, 1, {Area(MAP_A, 50, 0)})});
    Check(IsWork(step(explore), Work::Kill, 0, 0), "an unexplored trigger refuses nothing: the nearer kill first");
    explore.have[0] = 10;
    Check(IsWork(step(explore), Work::Explore, 1, 0), "an unexplored trigger is worked by explore");
    explore.explored = true;
    Check(step(explore).act == Act::TurnIn, "explored and killed: the turn-in");

    // A kill objective's creature with a talk credit is talked to by the sides it is friendly to; one whose option
    // the gather could not tell is refused before any walk, as talk_option; a foe's stays a kill (WT35f)
    std::uint8_t const alliance = 1u << ALLIANCE;
    std::uint8_t const horde = 1u << (ALLIANCE + 1);
    Situation talk = OneQuest({Objective(ObjectiveKind::Kill, 0, 1, {Area(MAP_A, 50, 0)})});
    talk.quest.objectives[0].talk = {TalkHow::Hello, 0, 0, alliance};
    Check(IsWork(step(talk), Work::Talk, 0, 0), "a hello credit of a friendly creature is worked by talk");
    talk.quest.objectives[0].talk = {TalkHow::Select, 2871, 0, alliance};
    Check(IsWork(step(talk), Work::Talk, 0, 0), "a select credit too");
    talk.quest.objectives[0].talk.friendlyTo = horde;
    Check(IsWork(step(talk), Work::Kill, 0, 0), "a talk creature hostile to the bot's side stays a kill");
    talk.quest.objectives[0].talk = {TalkHow::Unknown, 0, 0, alliance};
    Step const optionStep = step(talk);
    Check(optionStep.act == Act::Refused && optionStep.work == Work::Talk &&
              std::string(EndWord(optionStep)) == "unsupported:talk_option",
          "a friendly gossip creature without a credit row is refused as unsupported:talk_option");
    talk.have[0] = 1;
    Check(step(talk).act == Act::TurnIn, "a talk met refuses nothing: the turn-in");
    talk.quest.objectives[0].talk.friendlyTo = horde;
    talk.have[0] = 0;
    Check(IsWork(step(talk), Work::Kill, 0, 0), "an unknown credit of a foe's creature stays a kill");
    // An item a creature hands out in its talk; one with a dropper too is looted
    Situation handed = OneQuest({Objective(ObjectiveKind::Item, 0, 1, {Area(MAP_A, 50, 0)})});
    handed.quest.objectives[0].sourceKinds = 0;
    handed.quest.objectives[0].talk = {TalkHow::Select, 9155, 0, alliance, 25342};
    Check(IsWork(step(handed), Work::Talk, 0, 0), "an item handed out in a talk is asked for");
    handed.quest.objectives[0].talk.friendlyTo = horde;
    Check(step(handed).act == Act::Refused, "not from a foe");
    handed.quest.objectives[0].sourceKinds = SourceBit(SourceKind::Corpse);
    handed.quest.objectives[0].talk.friendlyTo = alliance;
    Check(IsWork(step(handed), Work::Loot, 0, 0), "nor one a creature drops");

    // An escort or a script's event (the exploration flag without a trigger) is refused before any walk
    Situation escort = OneQuest({Objective(ObjectiveKind::Kill, 0, 10, {Area(MAP_A, 5, 0)})});
    escort.quest.event = QuestEvent::Escort;
    Step const escortStep = step(escort);
    Check(escortStep.act == Act::Refused && std::string(CapabilityOf(escortStep.work).refusal) == "unsupported:escort",
          "an escort is refused as unsupported:escort, though a kill is open");
    escort.quest.event = QuestEvent::Script;
    Check(std::string(CapabilityOf(step(escort).work).refusal) == "unsupported:event", "a script's event by its name");
    escort.explored = true;
    Check(IsWork(step(escort), Work::Kill, 0, 0), "a happened event refuses nothing");
    Situation onlyEscort = OneQuest({});
    onlyEscort.quest.event = QuestEvent::Escort;
    Check(step(onlyEscort).act == Act::Refused, "an escort without another objective is refused, not turned in");

    // Questing-4 QU25 (QU.10): an event beaten out of its giver (q1640) is worked at the giver's spawn; the same event
    // without the gather's mark stays refused, and a happened event closes the step
    Situation beat = OneQuest({});
    beat.quest.event = QuestEvent::Script;
    beat.quest.eventUse.talk = {TalkHow::Beat, 0, 0, alliance, 6090};
    beat.quest.eventUse.seek = {6090};
    beat.quest.eventUse.areas = {Area(MAP_A, 20, 0)};
    Check(StartRefusal(beat.quest, ALLIANCE, [](std::int32_t) { return true; }).act == Act::Done &&
              IsWork(step(beat), Work::Beat, 0, 0) &&
              KillEntries(beat.quest.eventUse) == std::vector<std::uint32_t>{6090},
          "a beaten giver's event is not refused: worked by beat at the giver, sought as its creature");
    Situation unmarked = beat;
    unmarked.quest.eventUse.talk = {};
    Check(std::string(EndWord(step(unmarked))) == "unsupported:event", "the event without the mark stays refused");

    // Questing-coverage WQC1: an event of a scene its giver starts is worked at the giver
    Situation scene = beat;
    scene.quest.eventUse.talk.how = TalkHow::Guard;
    Check(ObjectiveCount(scene.quest) == 1 && IsWork(step(scene), Work::Escort, 0, 0),
          "a giver's scene is worked by escort at the giver");
    scene.quest.eventUse.talk.creature = 0;
    Check(step(scene).act == Act::Refused, "a scene without its giver stays refused");

    // Questing-coverage WQC1: a creature to kill its giver brings out at the accept is the giver's scene too
    Situation brought = OneQuest({Objective(ObjectiveKind::Kill, 0, 1, {Area(MAP_A, 5, 0)})});
    brought.quest.objectives[0].talk = {TalkHow::Guard, 0, 0, 0, 6546};
    Check(IsWork(step(brought), Work::Escort, 0, 0), "a creature the giver brings out is worked by escort");

    // Questing-coverage WQC1: an event a talk gives is worked by talk at the talker, for a side it is no foe of
    Situation told = OneQuest({Objective(ObjectiveKind::Kill, 0, 10, {Area(MAP_A, 50, 0)})});
    told.quest.event = QuestEvent::Script;
    told.quest.eventUse.talk = {TalkHow::Select, 1322, 0, alliance, 8479, {{1321, 0}}};
    told.quest.eventUse.areas = {Area(MAP_A, 20, 0)};
    Check(ObjectiveCount(told.quest) == 2 && IsWork(step(told), Work::Talk, 1, 0),
          "a talk's event is worked by talk, nearest first");
    Situation foe = told;
    foe.quest.eventUse.talk.friendlyTo = horde;
    Check(step(foe).act == Act::Refused, "a foe's talk gives no event: refused");
    Situation untold = told;
    untold.quest.eventUse.talk.how = TalkHow::Unknown;
    Check(ObjectiveCount(untold.quest) == 1 && step(untold).act == Act::Refused,
          "an event whose option no page leads to stays refused");
    told.explored = true;
    Check(IsWork(step(told), Work::Kill, 0, 0), "the event told: the kill is left");
    beat.explored = true;
    Check(step(beat).act == Act::TurnIn, "the beaten giver's event happened: the turn-in");

    // An item's work follows its sources: a creature's corpse or skin is loot, an object's is object, none is item
    Situation skin = loot;
    skin.quest.objectives[0].sourceKinds = SourceBit(SourceKind::Skin);
    Check(IsWork(step(skin), Work::Loot, 0, 0), "a skinned item is loot");
    Situation chest = loot;
    chest.quest.objectives[0].sourceKinds = SourceBit(SourceKind::Object);
    Check(IsWork(step(chest), Work::Chest, 0, 0), "an item only objects hold is worked by chest (WT35e)");
    chest.quest.objectives[0].sourceKinds |= SourceBit(SourceKind::Corpse);
    Check(IsWork(step(chest), Work::Loot, 0, 0), "an item creatures drop too is loot");
    Situation vendor = loot;
    vendor.quest.objectives[0].sourceKinds = 0;
    Step const vendorStep = step(vendor);
    Check(vendorStep.act == Act::Refused && std::string(CapabilityOf(vendorStep.work).refusal) == "unsupported:item",
          "an item without a world source is refused as item");

    Check(std::string(CapabilityOf(Work::Escort).name) == "escort" &&
              std::string(CapabilityOf(Work::Escort).refusal) == "unsupported:escort" &&
              CapabilityOf(Work::Escort).done && RetakesAtGiver(Work::Escort) && RetakesAtGiver(Work::Beat) &&
              !RetakesAtGiver(Work::Talk),
          "escort is a row the executor does, begun at the giver as a beat (WQC1)");
    Check(CapabilityOf(Work::Kill).done && CapabilityOf(Work::Loot).done, "kill and loot are rows the executor does");
    Check(CapabilityOf(Work::Beat).done && std::string(CapabilityOf(Work::Beat).name) == "beat" &&
              std::string(CapabilityOf(Work::Beat).refusal) == "unsupported:beat",
          "beat is a row the executor does (QU25)");
    Check(CapabilityOf(Work::Explore).done && CapabilityOf(Work::Talk).done &&
              std::string(CapabilityOf(Work::Talk).name) == "talk" &&
              std::string(CapabilityOf(Work::Talk).refusal) == "unsupported:talk_option" &&
              std::string(CapabilityOf(Work::Explore).refusal) == "unsupported:explore",
          "explore and talk are rows the executor does (WT35f)");
    Check(CapabilityOf(Work::Object).done && CapabilityOf(Work::Chest).done &&
              std::string(CapabilityOf(Work::Object).refusal) == "unsupported:object" &&
              std::string(CapabilityOf(Work::Chest).refusal) == "unsupported:chest",
          "object and chest are rows the executor does (WT35e)");

    Situation complete = kill;
    complete.have[0] = 10;
    Check(step(complete).act == Act::TurnIn, "every objective met: the turn-in");
    Situation gone = kill;
    gone.inLog = false;
    Check(step(gone).act == Act::Done, "not in the log: done");
}

ItemSource Source(SourceKind kind, std::uint32_t entry, float chance, std::uint32_t spawns = 3)
{
    ItemSource source;
    source.kind = kind;
    source.entry = entry;
    source.chance = chance;
    source.spawns = spawns;
    return source;
}

// The seek of a loot objective: the item's corpse sources a place is built from, the likeliest first
void SeekSources()
{
    std::vector<ItemSource> const mixed = {
        Source(SourceKind::Corpse, 11, 0.3f),    Source(SourceKind::Object, 12, 0.9f),
        Source(SourceKind::Corpse, 13, 0.8f),    Source(SourceKind::Corpse, 14, 0.01f),
        Source(SourceKind::Corpse, 15, 0.9f, 0), Source(SourceKind::Skin, 16, 0.9f),
        Source(SourceKind::Corpse, 13, 0.5f)};
    Check(SeekEntries(mixed) == std::vector<std::uint32_t>{13, 11},
          "the seek takes the corpses above the floor with spawns, the likeliest first, each once");
    Check(SourceKindsOf(mixed) ==
              (SourceBit(SourceKind::Corpse) | SourceBit(SourceKind::Object) | SourceBit(SourceKind::Skin)),
          "the source kinds are those a place is built from");
    std::vector<ItemSource> const skinned = {Source(SourceKind::Skin, 21, 0.9f), Source(SourceKind::Object, 22, 0.9f)};
    Check(SeekEntries(skinned) == std::vector<std::uint32_t>{21}, "without a corpse source the skinned creatures");
    Check(SeekEntries({Source(SourceKind::Object, 31, 0.9f), Source(SourceKind::Corpse, 32, 0.001f)}).empty(),
          "no creature to seek for an item only objects hold");
    std::vector<ItemSource> many;
    for (std::uint32_t i = 0; i < 20; ++i)
        many.push_back(Source(SourceKind::Corpse, 100 + i, 0.05f + 0.01f * static_cast<float>(i)));
    std::vector<std::uint32_t> const capped = SeekEntries(many);
    Check(capped.size() == SEEK_ENTRIES && capped.front() == 119, "at most SEEK_ENTRIES, the likeliest kept");
}

// Planner-5 PY23: how a client opens an object by its lock (OpeningOf); the core drops the plain use of the others
void ObjectOpenings()
{
    using Kind = LockCase::Kind;
    using Lock = std::array<LockCase, 8>;
    auto const way = [](Lock const& lock) { return OpeningOf(lock).way; };
    LockCase const skill{.kind = Kind::Skill, .hasSpell = true};
    LockCase const picked{.kind = Kind::Skill, .needsSkill = true, .hasSpell = true};
    LockCase const plainKey{.kind = Kind::Key, .held = true};
    LockCase const openingKey{.kind = Kind::Key, .held = true, .opensLocks = true};
    LockCase const noKey{.kind = Kind::Key};
    LockCase const noOpeningKey{.kind = Kind::Key, .opensLocks = true};

    Check(way(Lock{}) == ObjectWay::Use, "no lock case: the plain use");
    // Quest 953's objects (lock 43), quest 1884's heaps (lock 99) and the raid's objects (lock 1635: its case names a
    // skill value of 1, but no skill line stands behind its type)
    Check(way(Lock{skill}) == ObjectWay::Spell, "a skill case without a skill line: its opening spell at the object");
    Check(OpeningOf(Lock{noKey, skill}).slot == 1 && way(Lock{noKey, skill}) == ObjectWay::Spell,
          "a key case not held beside such a skill case: the spell of the skill's case");
    Check(way(Lock{LockCase{.kind = Kind::Skill}}) == ObjectWay::Locked, "a skill case no spell opens is locked");
    Check(OpeningOf(Lock{LockCase{.kind = Kind::Skill}, skill}).slot == 1, "either skill case serves (lock 57)");
    Check(way(Lock{picked}) == ObjectWay::Locked, "a skill case that asks a skill's value is locked");
    Check(way(Lock{noKey}) == ObjectWay::Locked, "a key not held is locked");
    Check(way(Lock{noOpeningKey}) == ObjectWay::Locked, "an opening key not held is locked");
    Check(way(Lock{plainKey}) == ObjectWay::Use, "a key held whose use opens no lock: the plain use");
    Check(way(Lock{openingKey}) == ObjectWay::Key && OpeningOf(Lock{picked, openingKey}).slot == 1,
          "a key held whose use opens locks: the key used on the object");
    Check(way(Lock{skill, plainKey}) == ObjectWay::Use, "a plain key held decides before the skill case, as the core");
    Check(way(Lock{openingKey, plainKey}) == ObjectWay::Key, "the first key held decides, as the core");
    Check(way(Lock{LockCase{.kind = Kind::Other}}) == ObjectWay::Locked, "a lock's own spell is locked");
}

// WT35e: what the executor does with an object it sees, and the locked end. The seek of a chest objective takes its
// item's object sources, the likeliest first
void ObjectVerdicts()
{
    ObjectSeen goober;
    goober.present = true;
    goober.ready = true;
    Check(ObjectVerdict(goober) == ObjectAct::Walk, "an object out of reach is walked to");
    goober.inReach = true;
    Check(ObjectVerdict(goober) == ObjectAct::Locked, "an object whose lock the bot cannot open is locked");
    goober.opens = true;
    Check(ObjectVerdict(goober) == ObjectAct::Use, "an object in reach is used once through its handler");
    // G352: Syrise used the Shrine 2.6 yd short of her stand point, in reach while her approach still walked
    ObjectSeen early = goober;
    early.approached = false;
    Check(ObjectVerdict(early) == ObjectAct::Walk && ObjectVerdict(goober) == ObjectAct::Use,
          "an object in reach is used only once its approach is there (mutant killed: the use on the distance alone)");
    ObjectSeen earlyChest = early;
    earlyChest.chest = true;
    earlyChest.needed = true;
    earlyChest.opens = true;
    Check(ObjectVerdict(earlyChest) == ObjectAct::Walk, "a container in reach is opened once its approach is there");
    // Questing-2 QS.28: an object on a floor the mesh does not join (a dais) is used from short of the bot's own
    // reach, within the core's, once the approach cannot end nearer; out of the core's reach it is walked to (a
    // failed walk there passes it over)
    ObjectSeen dais = goober;
    dais.inReach = false;
    dais.shortReach = true;
    ObjectSeen daisChest = dais;
    daisChest.chest = true;
    daisChest.needed = true;
    daisChest.opens = true;
    ObjectSeen beyond = dais;
    beyond.shortReach = false;
    Check(ObjectVerdict(dais) == ObjectAct::Use && ObjectVerdict(daisChest) == ObjectAct::Loot &&
              ObjectVerdict(beyond) == ObjectAct::Walk,
          "an object the approach cannot reach is used from within the core's reach; beyond it, walked to");
    ObjectSeen inUse = goober;
    inUse.ready = false;
    Check(ObjectVerdict(inUse) == ObjectAct::Wait, "an object in use is waited for, not passed over");
    ObjectSeen chestInUse = inUse;
    chestInUse.chest = true;
    Check(ObjectVerdict(chestInUse) == ObjectAct::Wait, "a container being opened by another is waited for");
    ObjectSeen gone = goober;
    gone.present = false;
    Check(ObjectVerdict(gone) == ObjectAct::Skip, "an object gone leads to the next");
    ObjectSeen passed = goober;
    passed.passed = true;
    Check(ObjectVerdict(passed) == ObjectAct::Skip, "an object passed over in this run is not taken again");

    ObjectSeen chest = goober;
    chest.chest = true;
    chest.needed = true;
    chest.opens = true;
    Check(ObjectVerdict(chest) == ObjectAct::Loot, "a container the bot can open goes to the loot path");
    ObjectSeen locked = chest;
    locked.opens = false;
    Check(ObjectVerdict(locked) == ObjectAct::Locked, "a container without its key or skill is locked");
    ObjectSeen far = locked;
    far.inReach = false;
    Check(ObjectVerdict(far) == ObjectAct::Walk, "a container's lock is read in reach: walked to first");
    ObjectSeen spent = chest;
    spent.needed = false;
    Check(ObjectVerdict(spent) == ObjectAct::Skip, "a container with nothing the bot needs leads to the next");

    Step const noTarget{Act::NoTarget};
    Check(std::string(EndWord(noTarget, true)) == "locked" && std::string(EndWord(noTarget)) == "no_target",
          "places run out after a locked container: locked, else no_target");
    Step const refused{Act::Refused, Work::Escort};
    Check(std::string(EndWord(refused, true)) == "unsupported:escort", "a refusal keeps its word in a locked run");
    Check(!EndWord(Step{Act::Work}, true) && !EndWord(Step{Act::TurnIn}, true), "a locked run goes on while it works");

    std::vector<ItemSource> const sources = {
        Source(SourceKind::Corpse, 11, 0.9f),    Source(SourceKind::Object, 12, 0.3f),
        Source(SourceKind::Object, 13, 0.8f),    Source(SourceKind::Object, 14, 0.01f),
        Source(SourceKind::Object, 15, 0.9f, 0), Source(SourceKind::Object, 12, 0.2f)};
    Check(SeekObjects(sources) == std::vector<std::uint32_t>{13, 12},
          "the container seek takes the object sources above the floor with spawns, the likeliest first, each once");
    Check(SeekObjects({Source(SourceKind::Corpse, 21, 0.9f)}).empty(), "no container to seek for a corpse's item");
}

void MetNeverWorked(Maker const& make)
{
    StepFn const step = make();
    Situation s = OneQuest({Objective(ObjectiveKind::Kill, 0, 8, {Area(MAP_A, 10, 0)}),
                            Objective(ObjectiveKind::Item, POI_FIRST_ITEM, 3, {Area(MAP_A, 300, 0)})});
    Check(IsWork(step(s), Work::Kill, 0, 0), "the nearest open objective first");
    s.have[0] = 8;
    Check(IsWork(step(s), Work::Loot, 1, 0), "the met kill objective is passed over for the farther item");
    s.have[0] = 7;
    s.have[POI_FIRST_ITEM] = 3;
    Check(IsWork(step(s), Work::Kill, 0, 0), "the met item objective is passed over");
}

void LostTargetNextPlace(Maker const& make)
{
    StepFn const step = make();
    Situation s = OneQuest({Objective(ObjectiveKind::Kill, 0, 8, {Area(MAP_A, 10, 0), Area(MAP_A, 90, 0)}),
                            Objective(ObjectiveKind::Kill, 1, 8, {Area(MAP_A, 60, 0)})});
    Check(IsWork(step(s), Work::Kill, 0, 0), "the nearest place first");
    s.tried.push_back(Key(0, 0));
    Check(IsWork(step(s), Work::Kill, 1, 0), "a place without a target leads to the nearest untried place");
    s.tried.push_back(Key(1, 0));
    Check(IsWork(step(s), Work::Kill, 0, 1), "then the objective's next place");
}

void PlacesRunOut(Maker const& make)
{
    StepFn const step = make();
    Situation s = OneQuest({Objective(ObjectiveKind::Kill, 0, 8, {Area(MAP_A, 10, 0), Area(MAP_A, 90, 0)}),
                            Objective(ObjectiveKind::Item, POI_FIRST_ITEM, 2, {Area(MAP_B, 60, 0)})});
    s.tried = {Key(0, 0), Key(0, 1)};
    Check(step(s).act == Act::NoTarget, "every place tried: no_target");
    s.have[0] = 8;
    Check(step(s).act == Act::NoPlace, "the open objective has no place on this map: no_place");

    Situation side = OneQuest({Objective(ObjectiveKind::Kill, 0, 8, {Area(MAP_A, 10, 0)})});
    side.quest.objectives[0].areas[0].notTeams = 1u << ALLIANCE;
    Check(step(side).act == Act::NoPlace, "an area the bot's side cannot use is no place");
    side.team = HORDE;
    Check(IsWork(step(side), Work::Kill, 0, 0), "the other side uses it");
}

// Questing-coverage: an item that the market or another quest gives gets no stand, and alone it gives the quest up not
void ElsewhereItems(Maker const& make)
{
    StepFn const step = make();
    Situation s = OneQuest({Objective(ObjectiveKind::Kill, 0, 8, {Area(MAP_A, 90, 0)}),
                            Objective(ObjectiveKind::Item, POI_FIRST_ITEM, 2, {Area(MAP_A, 10, 0)})});
    s.quest.objectives[1].trade = true;
    Check(IsWork(step(s), Work::Kill, 0, 0), "a quest with a kill and a market item goes to the kill");
    s.have[0] = 8;
    Step const left = step(s);
    char const* const word = EndWord(left);
    Check(left.act != Act::Work && word && !Pursuit::IsGiveUpWord(word),
          "with only the market item left it has no step and no give-up word");
    Check(!Pursuit::WritesFailure(false, EndOutcome(left), word),
          "its end writes no failure for a bot without an order");
}

// The start asks the step function once (EndWord): an escort ends before any work, a quest without a place or with
// every place tried ends by that word, a workable quest and a turn-in go on
void RefusalAtStart(Maker const& make)
{
    StepFn const step = make();
    Situation escort = OneQuest({Objective(ObjectiveKind::Kill, 0, 10, {Area(MAP_A, 5, 0)})});
    escort.quest.event = QuestEvent::Escort;
    char const* const refused = EndWord(step(escort));
    Check(refused && std::string(refused) == "unsupported:escort",
          "an escort ends at the order's start as unsupported:escort, before its kill is worked");
    Situation kill = OneQuest({Objective(ObjectiveKind::Kill, 0, 10, {Area(MAP_A, 5, 0)})});
    Check(!EndWord(step(kill)), "a kill quest goes on at the start");
    Situation away = OneQuest({Objective(ObjectiveKind::Kill, 0, 10, {Area(MAP_B, 5, 0)})});
    char const* const noPlace = EndWord(step(away));
    Check(noPlace && std::string(noPlace) == "no_place", "no place on the bot's map ends the start as no_place");
    kill.tried = {Key(0, 0)};
    char const* const noTarget = EndWord(step(kill));
    Check(noTarget && std::string(noTarget) == "no_target", "every place tried ends as no_target");
    kill.have[0] = 10;
    Check(!EndWord(step(kill)), "a met quest's turn-in ends nothing");
}

void SkipAndPlan(Maker const& make)
{
    StepFn const step = make();
    Situation s = OneQuest({Objective(ObjectiveKind::Kill, 0, 8, {Area(MAP_A, 10, 0), Area(MAP_A, 90, 0)})});
    s.skip = {true, 10.0f, 0.0f};
    Check(IsWork(step(s), Work::Kill, 0, 1), "the place a stay left is passed over while the objective has another");
    s.tried.push_back(Key(0, 1));
    Check(IsWork(step(s), Work::Kill, 0, 0), "and taken again when it is the only one left");

    Situation p = OneQuest({Objective(ObjectiveKind::Kill, 0, 8, {Area(MAP_A, 10, 0), Area(MAP_A, 90, 0)})});
    p.plan = true;
    p.planX = 100.0f;
    Check(IsWork(step(p), Work::Kill, 0, 1), "a planner bot takes the place its plan picks");
}

Situation Generate(std::mt19937& rng)
{
    auto const roll = [&rng](int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); };
    Situation s;
    s.quest.id = 1;
    int const objectives = 1 + roll(4);
    std::int32_t creatureSlot = 0;
    std::int32_t itemSlot = POI_FIRST_ITEM;
    for (int i = 0; i < objectives; ++i)
    {
        int const kind = roll(12);
        ObjectiveKind const k = kind < 5    ? ObjectiveKind::Kill
                                : kind < 9  ? ObjectiveKind::Item
                                : kind < 11 ? ObjectiveKind::Object
                                            : ObjectiveKind::Explore;
        std::int32_t const slot = k == ObjectiveKind::Explore ? POI_NONE
                                  : k == ObjectiveKind::Item  ? itemSlot++
                                                              : creatureSlot++;
        std::vector<AreaPoint> areas;
        int const count = roll(5);
        for (int a = 0; a < count; ++a)
        {
            AreaPoint area = Area(roll(6) == 0 ? MAP_B : MAP_A, static_cast<float>(roll(800)) - 400.0f,
                                  static_cast<float>(roll(800)) - 400.0f);
            if (roll(8) == 0)
                area.notTeams = static_cast<std::uint8_t>(1u << roll(2));
            areas.push_back(area);
        }
        QuestObjective objective = Objective(k, slot, 1 + static_cast<std::uint32_t>(roll(6)), std::move(areas));
        if (k == ObjectiveKind::Item && roll(8) == 0)
            objective.sourceKinds = static_cast<std::uint8_t>(roll(2) ? SourceBit(SourceKind::Object) : 0);
        s.quest.objectives.push_back(std::move(objective));
        if (slot != POI_NONE)
            s.have[static_cast<std::size_t>(slot)] = static_cast<std::uint32_t>(roll(3));
    }
    if (roll(12) == 0)
        s.quest.event = roll(2) ? QuestEvent::Escort : QuestEvent::Script;
    s.explored = roll(2) == 0;
    s.team = static_cast<std::uint8_t>(roll(2));
    s.x = static_cast<float>(roll(600)) - 300.0f;
    s.y = static_cast<float>(roll(600)) - 300.0f;
    s.plan = roll(3) == 0;
    s.planX = static_cast<float>(roll(800)) - 400.0f;
    s.planY = static_cast<float>(roll(800)) - 400.0f;
    return s;
}

// A run as the executor does it: it takes a step and keeps it while it stands; progress, an empty place and an
// interruption (nothing changes, as a fight) happen at random. After each event a fresh start must agree
void Invariant(Maker const& make)
{
    std::mt19937 rng(20261120u);
    int mismatches = 0;
    int workedMet = 0;
    int unended = 0;
    int refusedLate = 0;
    for (int run = 0; run < RUNS; ++run)
    {
        Situation s = Generate(rng);
        StepFn const runner = make();
        auto const open = [&s](std::int32_t slot) { return SlotOpen(s, slot); };
        Step held = runner(s);
        bool first = true;
        int steps = 0;
        for (; steps < RUN_STEPS && held.act == Act::Work; ++steps)
        {
            if (!open(s.quest.objectives[held.objective].poiIndex))
                ++workedMet;
            first = false;
            switch (rng() % 3)
            {
                case 0:
                    // Progress: a kill, an item or an object counts in its slot; an area trigger sets the log's flag
                    if (s.quest.objectives[held.objective].poiIndex == POI_NONE)
                        s.explored = true;
                    else
                        ++s.have[static_cast<std::size_t>(s.quest.objectives[held.objective].poiIndex)];
                    break;
                case 1:
                    s.tried.push_back(KeyOf(held));
                    break;
                default:
                    break;
            }
            if (!Stands(s.quest, held, open, s.tried))
                held = runner(s);
            if (!(make()(s) == held))
                ++mismatches;
        }
        if (held.act == Act::Work)
            ++unended;
        if (held.act == Act::Refused && !first)
            ++refusedLate;
    }
    Check(mismatches == 0, "resume invariant: a fresh start returns the run's next step (" +
                               std::to_string(mismatches) + " mismatches)");
    Check(workedMet == 0, "no run works a met objective (" + std::to_string(workedMet) + ")");
    Check(unended == 0, "every run ends: turn-in, no_target, no_place or refused (" + std::to_string(unended) + ")");
    Check(refusedLate == 0, "a refusal comes only at the order's start (" + std::to_string(refusedLate) + ")");
}

// The executor's clocks and its passed set, with rules a mutant may replace
using PursueFn = std::function<Pause(std::uint32_t&, bool&, bool, bool, std::uint32_t)>;
using StalledFn = std::function<bool(float&, float&, std::uint32_t&, bool, std::uint32_t, float)>;
using Ring = std::array<std::uint64_t, PASSED_TARGETS>;
using RememberFn = std::function<void(Ring&, std::uint8_t&, std::uint64_t)>;

struct ClockRules
{
    PursueFn pursue = [](std::uint32_t& engaged, bool& ticking, bool combat, bool reach, std::uint32_t since)
    { return Pursue(engaged, ticking, combat, reach, since); };
    std::function<bool(bool, bool, bool, bool)> restarts =
        [](bool watching, bool toTarget, bool wasToTarget, bool samePoint)
    { return WalkRestarts(watching, toTarget, wasToTarget, samePoint); };
    StalledFn stalled = [](float& nearest, float& best, std::uint32_t& stalledMs, bool first, std::uint32_t since,
                           float yards) { return WalkStalled(nearest, best, stalledMs, first, since, yards); };
    RememberFn remember = [](Ring& ring, std::uint8_t& next, std::uint64_t id) { Remember(ring, next, id); };
    std::function<Step(QuestRecord const&, std::uint8_t, std::vector<PlaceKey> const&)> ender =
        [](QuestRecord const& quest, std::uint8_t team, std::vector<PlaceKey> const& tried)
    { return NextEnder(quest, MAP_A, 0.0f, 0.0f, team, tried); };
    std::function<bool(QuestRecord const&, std::uint8_t, std::vector<PlaceKey> const&, PlaceKey)> stallTries =
        [](QuestRecord const& quest, std::uint8_t team, std::vector<PlaceKey> const& tried, PlaceKey key)
    { return StallTries(quest, MAP_A, 0.0f, 0.0f, team, tried, key); };
};

// AS18b: a walk the steering layer steers round a creature counts nothing toward its stall; after the detour the
// clock goes on from its balance, measured from where the bot stands, and still runs out
void SteeredWalk()
{
    float nearest = -1.0f;
    float best = -1.0f;
    std::uint32_t stalled = 0;
    bool fired = WalkStalled(nearest, best, stalled, true, 0, 100.0f);
    for (int i = 0; i < 20; ++i)
        fired = WalkStalled(nearest, best, stalled, false, 1000, 100.0f) || fired;
    for (int i = 0; i < 120; ++i)
        fired = WalkStalled(nearest, best, stalled, false, 1000, 100.0f + static_cast<float>(i % 7), true) || fired;
    Check(!fired && stalled == 20000, "a walk the layer steers round a creature counts nothing toward its stall");
    for (int i = 0; i < 9; ++i)
        fired = WalkStalled(nearest, best, stalled, false, 1000, 100.0f) || fired;
    Check(!fired && WalkStalled(nearest, best, stalled, false, 1000, 100.0f),
          "after the detour the walk's clock goes on from its balance and still runs out");
}

// Planner-3 PV4: the pick's order and the pass-over of a target reached and not seen
using TierFn = std::function<std::uint8_t(bool, bool, float, float)>;
using BlindFn = std::function<bool(float, float, bool)>;
bool TargetReachHolds(TierFn const& tier, bool ordered, BlindFn const& blind)
{
    struct Seen
    {
        int id;
        bool known;
        bool inSight;
        float dz;
    };
    float const band = 5.0f;
    auto const tierOf = [&tier, band](Seen const& seen) { return tier(seen.known, seen.inSight, seen.dz, band); };
    // eight kobolds in the mine below nearer than the surface one, one behind a wall, one not in the picture
    std::vector<Seen> items;
    for (int i = 0; i < 8; ++i)
        items.push_back(Seen{i, true, false, -25.0f});
    items.push_back(Seen{100, true, false, 1.0f});
    items.push_back(Seen{101, true, true, 2.0f});
    items.push_back(Seen{102, false, false, -3.0f});
    items.push_back(Seen{103, true, true, 9.0f});
    if (ordered)
        OrderCandidates(items, 8, tierOf);
    else
        items.resize(8);
    bool holds = items.size() == 8 && items[0].id == 101 && items[1].id == 102;
    // the rest keep the nearest-first order among themselves
    holds = holds && items[2].id == 0 && items[3].id == 1;
    // a bot with only targets below still has candidates
    std::vector<Seen> below(3, Seen{1, true, false, -25.0f});
    OrderCandidates(below, 8, tierOf);
    holds = holds && below.size() == 3;
    holds = holds && blind(4.0f, 5.0f, false) && !blind(4.0f, 5.0f, true) && !blind(12.0f, 5.0f, false);
    return holds;
}

// Planner-3 PVL1 (pv-spawn-wait): a node is not seen empty while a live sought target the look passed over is in
// reach, and a live spawn gives no respawn to wait or hold for (mutants: every pass-over ignored, a live spawn timed)
using HeldFn =
    std::function<bool(std::array<std::uint64_t, PASSED_TARGETS> const&, std::function<bool(std::uint64_t)> const&)>;
using ReturnFn = std::function<std::optional<QuestAside::Respawn>(bool, std::int64_t, std::int64_t, std::uint64_t)>;

bool SpawnWaitHolds(HeldFn const& held, ReturnFn const& spawnReturn)
{
    std::array<std::uint64_t, PASSED_TARGETS> passed{};
    std::uint8_t next = 0;
    auto const liveNear = [](std::uint64_t id) { return id == 7; };
    bool holds = !held(passed, liveNear);  // nothing passed over: the look may report the node empty
    Remember(passed, next, std::uint64_t{5});
    holds = holds && !held(passed, liveNear);  // passed over, but dead, far or not sought
    Remember(passed, next, std::uint64_t{7});
    holds = holds && held(passed, liveNear);           // the live sought target in reach holds the node
    holds = holds && !spawnReturn(true, 0, 1000, 60);  // alive: no return to wait for
    std::optional<QuestAside::Respawn> const dead = spawnReturn(false, 1030, 1000, 60);
    holds = holds && dead && dead->dead && dead->pendingMs == 30000 && dead->fullMs == 60000;
    std::optional<QuestAside::Respawn> const unknown = spawnReturn(false, 0, 1000, 60);
    holds = holds && unknown && !unknown->dead && unknown->pendingMs == 60000;
    return holds;
}

void SpawnWait()
{
    HeldFn const held = [](auto const& passed, auto const& near) { return PassedHoldsNode(passed, near); };
    ReturnFn const spawnReturn = QuestAside::SpawnReturn;
    Check(SpawnWaitHolds(held, spawnReturn),
          "a passed-over live target in reach holds its node and a live spawn gives no respawn");
    Check(!SpawnWaitHolds([](auto const&, auto const&) { return false; }, spawnReturn),
          "mutant the pass-over ignored (seen_empty beside a live target) is caught");
    Check(!SpawnWaitHolds(held, [](bool, std::int64_t at, std::int64_t now, std::uint64_t full)
                          { return QuestAside::SpawnReturn(false, at, now, full); }),
          "mutant a live spawn timed by its respawn (spawn_hold beside a live target) is caught");
}

void TargetReach()
{
    TierFn const tier = TargetTier;
    BlindFn const blind = BlindReached;
    Check(TargetReachHolds(tier, true, blind),
          "the pick takes targets in sight and in the height band first and a target reached unseen is passed over");
    Check(!TargetReachHolds(tier, false, blind), "mutant nearest first without the order is caught");
    Check(!TargetReachHolds([](bool, bool, float, float) { return std::uint8_t{0}; }, true, blind),
          "mutant no classes is caught");
    Check(!TargetReachHolds([](bool known, bool inSight, float, float band)
                            { return TargetTier(known, inSight, 0.0f, band); }, true, blind),
          "mutant no height band is caught");
    Check(!TargetReachHolds([](bool, bool, float dz, float band) { return TargetTier(false, false, dz, band); }, true,
                            blind),
          "mutant no sight is caught");
    Check(!TargetReachHolds(tier, true, [](float, float, bool) { return false; }),
          "mutant no sight pass-over is caught");
    Check(!TargetReachHolds(tier, true, [](float, float, bool inSight) { return !inSight; }),
          "mutant sight pass-over at any range is caught");
}

// WT35h: the turn-in's enders. Nearest usable first, an unusable or tried one passed over, every one tried no_ender
// (none on the map no_place), a fresh start over the same tried set the same ender; a walk that gains nothing tries
// its ender while another is left, the last one's walk starts again and the order's give-up clock ends it no_ender
// (mutants: no walk watch, the tried enders forgotten, the last ender tried on a stall)
void TurnIns(ClockRules const& rules)
{
    QuestRecord quest;
    quest.objectives.resize(2);
    quest.objectives[1].kind = ObjectiveKind::Turnin;
    quest.objectives[1].areas = {
        {MAP_A, 300.0f, 0.0f}, {MAP_A, 100.0f, 0.0f}, {MAP_B, 10.0f, 0.0f}, {MAP_A, 200.0f, 0.0f}};
    quest.objectives[1].areas[1].notTeams = 1u << HORDE;
    Check(rules.ender(quest, ALLIANCE, {}) == Step{Act::TurnIn, Work::Count, 1, 1}, "the nearest ender first");
    Check(rules.ender(quest, HORDE, {}).area == 3, "an ender unusable for the side is passed over");
    Check(rules.ender(quest, ALLIANCE, {Key(1, 1)}).area == 3, "a tried ender is passed over");
    Check(rules.ender(quest, ALLIANCE, {Key(1, 1)}) == rules.ender(quest, ALLIANCE, {Key(1, 1)}),
          "a fresh start over the same tried set takes the same ender");
    Step const none = rules.ender(quest, ALLIANCE, {Key(1, 0), Key(1, 1), Key(1, 3)});
    Check(none.act == Act::NoEnder && std::string(EndWord(none)) == "no_ender", "every ender tried: no_ender");
    Check(std::string(EndWord(NextEnder(quest, 9, 0.0f, 0.0f, ALLIANCE, {}))) == "no_place",
          "none on the map: no_place");
    // WQ19b's entry (night lab5-20261122, quest 9476): an object ender at the bot's position is an ender, the nearest
    // over a creature one; never no_ender
    QuestRecord remains;
    remains.objectives.resize(1);
    remains.objectives[0].kind = ObjectiveKind::Turnin;
    remains.objectives[0].areas = {{MAP_A, -369.67f, -3005.33f, 111.79f}, {MAP_A, -200.0f, -3005.33f, 92.0f}};
    remains.objectives[0].areas[0].ender = 181643;
    remains.objectives[0].areas[0].enderObject = true;
    remains.objectives[0].areas[1].ender = 3391;
    Step const object = NextEnder(remains, MAP_A, -369.67f, -3005.33f, ALLIANCE, {});
    Check(object.act == Act::TurnIn && object.objective == 0 && object.area == 0 && !EndWord(object),
          "an object ender at the bot's position is its ender, not no_ender");

    Check(rules.stallTries(quest, ALLIANCE, {}, Key(1, 1)), "a stall tries the ender while others are left");
    Check(!rules.stallTries(quest, ALLIANCE, {Key(1, 1), Key(1, 3)}, Key(1, 0)), "a stall keeps the last ender");
    Check(!rules.stallTries(quest, HORDE, {Key(1, 3)}, Key(1, 0)),
          "an ender unusable for the side does not count as left");

    // Every walk gains nothing, 1 s ticks: the first two enders are tried at their stalls, the last one's walk starts
    // again until the order's give-up clock (10 minutes without progress) ends the turn-in no_ender
    std::vector<PlaceKey> tried;
    Pursuit::Clock clock;
    std::uint32_t const limit = Pursuit::LimitMs(10, false);
    char const* cause = nullptr;
    int ticks = 0;
    int restarts = 0;
    Step step = rules.ender(quest, ALLIANCE, tried);
    float nearest = -1.0f;
    float best = -1.0f;
    std::uint32_t stalledMs = 0;
    bool first = true;
    for (; step.act == Act::TurnIn && !cause && ticks < 10000; ++ticks)
    {
        Pursuit::Tick(clock, true, 1, ticks ? 1000 : 0, 0);
        cause = Pursuit::Decide(clock, limit, nullptr, Pursuit::NO_ENDER);
        if (cause || !rules.stalled(nearest, best, stalledMs, first, first ? 0 : 1000, 90.0f))
        {
            first = false;
            continue;
        }
        if (rules.stallTries(quest, ALLIANCE, tried, KeyOf(step)))
        {
            tried.push_back(KeyOf(step));
            step = rules.ender(quest, ALLIANCE, tried);
        }
        else
            ++restarts;
        nearest = -1.0f;
        stalledMs = 0;
        first = true;
    }
    Check(cause && std::string(cause) == "no_ender" && step.act == Act::TurnIn && KeyOf(step) == Key(1, 0) &&
              tried == std::vector<PlaceKey>{Key(1, 1), Key(1, 3)} && restarts >= 10 &&
              ticks == static_cast<int>(limit / 1000) + 1,
          "stalled turn-in walks try the enders nearest first, restart the last and end no_ender on the order clock (" +
              std::to_string(ticks) + " ticks, " + std::to_string(restarts) + " restarts)");
    // At the last ender a look without the hand-in still tries it: nothing is left
    tried.push_back(KeyOf(step));
    Check(rules.ender(quest, ALLIANCE, tried).act == Act::NoEnder, "the last ender looked at: no_ender");
}

void Clocks(ClockRules const& rules)
{
    TurnIns(rules);
    // Steady ticks of 1 s: the pursuit runs out at PURSUIT_MS of engage time
    std::uint32_t engaged = 0;
    bool ticking = false;
    int ticks = 0;
    while (!PursuitOver(engaged) && ticks < 1000)
    {
        rules.pursue(engaged, ticking, false, true, ticks ? 1000 : 0);
        ++ticks;
    }
    Check(ticks == 46, "1 s engage ticks pass a target over after 45 s (" + std::to_string(ticks) + " ticks)");

    // A fight holds it: no time counts in the fight, nor across it, and the pause is seen once
    engaged = 0;
    ticking = false;
    for (int i = 0; i < 21; ++i)
        rules.pursue(engaged, ticking, false, true, i ? 1000 : 0);
    std::uint32_t const before = engaged;
    int combats = 0;
    for (int i = 0; i < 30; ++i)
        if (rules.pursue(engaged, ticking, true, true, 1000) == Pause::Combat)
            ++combats;
    rules.pursue(engaged, ticking, false, true, 30000);
    Check(before == 20000 && engaged == before && combats == 1,
          "a fight holds the pursuit, never restarts it (" + std::to_string(engaged) + " ms)");

    // A gap holds it too: a pause counts as CLOCK_GAP_MS
    Pause const gap = rules.pursue(engaged, ticking, false, true, 60000);
    Check(gap == Pause::Gap && engaged == before + CLOCK_GAP_MS,
          "a 60 s gap counts 5 s and is seen (" + std::to_string(engaged) + " ms)");

    // Sparse ticks still run the pursuit out
    engaged = 0;
    ticking = false;
    ticks = 0;
    while (!PursuitOver(engaged) && ticks < 1000)
    {
        rules.pursue(engaged, ticking, false, true, ticks ? 20000 : 0);
        ++ticks;
    }
    Check(ticks <= 10, "ticks 20 s apart pass a target over within 10 ticks (" + std::to_string(ticks) + ")");

    // A walk that gains goes on; one that gains nothing stops at WALK_STALL_MS, before travel's 90 s give-up
    float nearest = -1.0f;
    float best = -1.0f;
    std::uint32_t stalledMs = 0;
    bool stall = false;
    for (int i = 0; i < 100 && !stall; ++i)
        stall = rules.stalled(nearest, best, stalledMs, i == 0, i ? 1000 : 0, 800.0f - 7.0f * static_cast<float>(i));
    Check(!stall, "a walk that gains 7 yd/s is never given up");
    nearest = -1.0f;
    stalledMs = 0;
    ticks = 0;
    for (stall = false; !stall && ticks < 1000; ++ticks)
        stall = rules.stalled(nearest, best, stalledMs, ticks == 0, ticks ? 1000 : 0, 120.0f);
    Check(ticks == 31, "a walk without gain is given up after 30 s (" + std::to_string(ticks) + " ticks), not 90 s");

    // PY13a: the pursuit counts in reach only. A 90 s walk that gains arrives with the clock at 0, then 45 s in reach
    engaged = 0;
    ticking = false;
    nearest = -1.0f;
    stalledMs = 0;
    stall = false;
    for (int i = 0; i <= 90; ++i)
    {
        rules.pursue(engaged, ticking, false, false, i ? 1000 : 0);
        stall = rules.stalled(nearest, best, stalledMs, i == 0, i ? 1000 : 0, 700.0f - 6.5f * static_cast<float>(i)) ||
                stall;
    }
    Check(!stall && engaged == 0,
          "a 90 s walk that gains arrives with the pursuit at 0 (" + std::to_string(engaged) + " ms)");
    ticks = 0;
    while (!PursuitOver(engaged) && ticks < 1000)
    {
        rules.pursue(engaged, ticking, false, true, 1000);
        ++ticks;
    }
    Check(ticks == 45,
          "in reach and never confirmed, the target is passed over after 45 s (" + std::to_string(ticks) + " ticks)");
    // Out of reach without gain the walk's stall ends it, not the pursuit
    engaged = 0;
    ticking = false;
    nearest = -1.0f;
    stalledMs = 0;
    for (stall = false, ticks = 0; !stall && ticks < 1000; ++ticks)
    {
        rules.pursue(engaged, ticking, false, false, ticks ? 1000 : 0);
        stall = rules.stalled(nearest, best, stalledMs, ticks == 0, ticks ? 1000 : 0, 120.0f);
    }
    Check(ticks == 31 && engaged == 0, "out of reach without gain the walk's stall ends it");
    // A held target that moves keeps the walk's watch; a place walk to another point, another kind or none starts one
    Check(!rules.restarts(true, true, true, false), "a moving target does not restart the walk's watch");
    Check(rules.restarts(true, false, false, false) && !rules.restarts(true, false, false, true),
          "a walk to another place starts a new watch");
    Check(rules.restarts(false, true, true, true) && rules.restarts(true, true, false, true),
          "no watch or another kind starts a new one");

    // After a pause the walk is measured from where the bot stands, its time held
    nearest = -1.0f;
    stalledMs = 0;
    for (int i = 0; i < 21; ++i)
        rules.stalled(nearest, best, stalledMs, i == 0, i ? 1000 : 0, 120.0f);
    rules.stalled(nearest, best, stalledMs, false, 40000, 140.0f);
    Check(stalledMs == 20000 + CLOCK_GAP_MS && nearest == 140.0f,
          "a pause moves the walk's base, holds its time (" + std::to_string(stalledMs) + " ms)");
    bool const gained = !rules.stalled(nearest, best, stalledMs, false, 1000, 130.0f) && stalledMs == 0;
    Check(gained, "a gain after the pause restarts the watch");

    // Sparse ticks without gain still stop the walk
    nearest = -1.0f;
    stalledMs = 0;
    ticks = 0;
    for (stall = false; !stall && ticks < 1000; ++ticks)
        stall = rules.stalled(nearest, best, stalledMs, ticks == 0, ticks ? 20000 : 0, 120.0f);
    Check(ticks <= 8, "walk ticks 20 s apart are given up within 8 ticks (" + std::to_string(ticks) + ")");

    // QT47: while travel carries a walk its ticks lie 5 to 35 s apart. A closing walk is never given up, a standing
    // one and one pacing between two points still are
    std::array<std::uint32_t, 5> const apart{5001, 34000, 8900, 6000, 35000};
    nearest = -1.0f;
    stalledMs = 0;
    stall = false;
    float yards = 5000.0f;
    for (int i = 0; i < 40 && !stall; ++i)
    {
        std::uint32_t const since = i ? apart[i % apart.size()] : 0;
        yards -= static_cast<float>(since) / 1000.0f * 3.0f;
        stall = rules.stalled(nearest, best, stalledMs, i == 0, since, yards);
    }
    Check(!stall, "a closing walk with ticks 5 to 35 s apart is never given up");
    nearest = -1.0f;
    stalledMs = 0;
    for (int i = 0; i < 27; ++i)
        rules.stalled(nearest, best, stalledMs, i == 0, i ? 1000 : 0, 88.0f);
    Check(!rules.stalled(nearest, best, stalledMs, false, 8900, 28.0f) && stalledMs == 0,
          "a gain across a pause restarts the watch (QT44: 26 s held, 60 yd gained)");
    for (bool const paces : {false, true})
    {
        nearest = -1.0f;
        stalledMs = 0;
        ticks = 0;
        for (stall = false; !stall && ticks < 1000; ++ticks)
            stall = rules.stalled(nearest, best, stalledMs, ticks == 0, ticks ? apart[ticks % apart.size()] : 0,
                                  paces && ticks % 2 ? 140.0f : 120.0f);
        Check(ticks <= 12, std::string(paces ? "a pacing" : "a standing") + " walk with sparse ticks is given up (" +
                               std::to_string(ticks) + " ticks)");
    }

    // The passed set keeps the last PASSED_TARGETS and never an empty id
    Ring ring{};
    std::uint8_t next = 0;
    for (std::uint64_t id = 1; id <= 5; ++id)
        rules.remember(ring, next, id);
    Check(
        !Remembered(ring, std::uint64_t{1}) && Remembered(ring, std::uint64_t{2}) && Remembered(ring, std::uint64_t{5}),
        "the passed set holds the last four targets");
    Check(!Remembered(ring, std::uint64_t{0}), "an empty id is never passed over");
}

// WT35f: the talk engagement's and the trigger's decisions
// WT68 fix, q870: trigger 216 (radius 9) has its centre 8.9 yd from the mesh. The model of the engine's answer: a
// target more than 7 yd from every polygon is FARFROMPOLY_END (refused whatever the reach); else a walk ends 0.8 yd
// from the target. The rule's walk (aim on the ground above the centre) is carried and ends inside the radius; the
// fixed 2 yd reach on the centre is refused
using ReachRule = float (*)(float, float);

float FixedReach(float, float) { return 2.0f; }

bool ExploreWalkCarried(float radius, float depth, bool aimOnGround, ReachRule rule)
{
    float const gap = aimOnGround ? depth : 0.0f;
    float const aimToMesh = aimOnGround ? 0.0f : depth;
    bool const far = aimToMesh > 7.0f;
    std::uint32_t const type = far ? 0x84u : 0x1u;
    float const endToAim = far ? aimToMesh : 0.8f;
    float const reach = rule(TriggerSize(radius, 0.0f, 0.0f, 0.0f), gap);
    return GoTo::Carried(type, endToAim, reach);
}

void ExploreReaches(ReachRule rule, bool aimOnGround)
{
    Check(ExploreWalkCarried(9.0f, 8.9f, aimOnGround, rule), "a trigger centred 8.9 yd from the mesh is walked to");
    Check(ExploreWalkCarried(9.0f, 0.0f, aimOnGround, rule), "a trigger on the mesh is walked to");
    // The walk's end 0.8 yd from the aim lies inside the radius (the trigger fires there)
    float const reach = rule(9.0f, 8.9f);
    Check(std::sqrt(8.9f * 8.9f + reach * reach) < 9.0f, "the arrival at the reach is inside the trigger");
}

void ExploreRules()
{
    Check(TriggerSize(9.0f, 0, 0, 0) == 9.0f && TriggerSize(0.0f, 10.0f, 6.0f, 8.0f) == 3.0f,
          "a sphere's radius; a box's smallest half side");
    Check(std::fabs(TriggerReach(9.0f, 0.0f) - 8.5f) < 0.001f, "the reach is the size less the margin");
    Check(TriggerReach(1.0f, 0.0f) == TRIGGER_REACH_FLOOR_YARDS, "a small trigger: the floor");
    Check(
        TriggerReach(9.0f, 8.9f) >= TRIGGER_REACH_FLOOR_YARDS && TriggerReach(9.0f, 12.0f) == TRIGGER_REACH_FLOOR_YARDS,
        "the reach along the ground is what is left of the size, never below the floor");
    ExploreReaches(TriggerReach, true);
}

void TalkVerdicts()
{
    TalkSeen npc;
    npc.present = true;
    npc.usable = true;
    Check(TalkVerdict(npc) == TalkAct::Walk, "a talk creature out of reach is walked to");
    npc.inReach = true;
    Check(TalkVerdict(npc) == TalkAct::Hello, "in reach and in sight: the hello through its handler");
    // Questing-2 QS.28: a creature on a floor the mesh does not join (Thrall's dais) is greeted from within the core's
    // reach once the approach cannot end nearer; beyond it, walked to
    TalkSeen dais = npc;
    dais.inReach = false;
    dais.shortReach = true;
    TalkSeen beyond = dais;
    beyond.shortReach = false;
    Check(TalkVerdict(dais) == TalkAct::Hello && TalkVerdict(beyond) == TalkAct::Walk,
          "a talk creature the approach cannot reach is greeted from within the core's reach; beyond it, walked to");
    TalkSeen busy = npc;
    busy.usable = false;
    Check(TalkVerdict(busy) == TalkAct::NoInteract, "a creature the bot cannot talk to now is not held");
    TalkSeen passed = npc;
    passed.passed = true;
    Check(TalkVerdict(passed) == TalkAct::Skip, "a creature passed over in this run is not taken again");
    TalkSeen gone = npc;
    gone.present = false;
    Check(TalkVerdict(gone) == TalkAct::Skip, "a creature gone leads to the next");

    TalkSeen hello = npc;
    hello.helloSent = true;
    Check(TalkVerdict(hello) == TalkAct::Hold, "a hello credit: the hello alone, then the hold");
    hello.holdOver = true;
    Check(TalkVerdict(hello) == TalkAct::Done, "the hold over: written off, the log decides");
    TalkSeen select = npc;
    select.select = true;
    Check(TalkVerdict(select) == TalkAct::Hello, "a select credit opens the gossip first");
    select.helloSent = true;
    select.optionShown = true;
    Check(TalkVerdict(select) == TalkAct::Select, "then picks the option the open menu shows");
    // Questing-coverage WQC1: a talk of several pages: each is read, then the option that leads on is picked
    TalkSeen pages = select;
    pages.optionShown = false;
    pages.wayShown = true;
    Check(TalkVerdict(pages) == TalkAct::Hold, "a page that leads on is read first");
    pages.pageRead = true;
    Check(TalkVerdict(pages) == TalkAct::Page, "then its option on the way is picked");
    pages.pages = TALK_PAGES;
    Check(TalkVerdict(pages) == TalkAct::NoOption, "a talk that goes round in circles is passed over");
    TalkSeen lastPage = select;
    lastPage.pages = 3;
    Check(TalkVerdict(lastPage) == TalkAct::Hold, "the last page is read too");
    lastPage.pageRead = true;
    Check(TalkVerdict(lastPage) == TalkAct::Select, "then its option is picked");
    TalkSeen hidden = select;
    hidden.optionShown = false;
    Check(TalkVerdict(hidden) == TalkAct::NoOption, "an option the menu hides: passed over");
    select.selected = true;
    Check(TalkVerdict(select) == TalkAct::Hold, "picked: the hold");
    select.holdOver = true;
    Check(TalkVerdict(select) == TalkAct::Done, "the hold over after the select: written off");

    // Questing-4 QU25: a beaten giver: taken again when friendly and idle in reach, held through any fight or its evade
    BeatSeen giver;
    giver.present = true;
    giver.inReach = true;
    Check(BeatVerdict(giver) == BeatAct::Restart, "a friendly idle giver in reach: the quest dropped and taken again");
    BeatSeen settling = giver;
    settling.settling = true;
    BeatSeen settlingSpent = settling;
    settlingSpent.restarts = BEAT_RESTARTS;
    BeatSeen settlingGone = settling;
    settlingGone.present = false;
    Check(BeatVerdict(settling) == BeatAct::Hold && BeatVerdict(settlingSpent) == BeatAct::Hold &&
              BeatVerdict(settlingGone) == BeatAct::Skip,
          "PY26: just after the hold's start or a restart the giver is not taken again, and not yet passed over");
    BeatSeen far = giver;
    far.inReach = false;
    Check(BeatVerdict(far) == BeatAct::Walk, "out of reach: walked to");
    BeatSeen fight = giver;
    fight.hostile = true;
    fight.busy = true;
    fight.inCombat = true;
    Check(BeatVerdict(fight) == BeatAct::Hold, "hostile and fighting the bot: held, the combat actions fight");
    BeatSeen evade = giver;
    evade.hostile = true;
    Check(BeatVerdict(evade) == BeatAct::Hold, "still hostile after the fight (its evade): held until it makes peace");
    BeatSeen other = giver;
    other.busy = true;
    Check(BeatVerdict(other) == BeatAct::Hold, "friendly but in another's fight: held, no take into that fight");
    BeatSeen away = giver;
    away.away = true;
    BeatSeen awayFar = away;
    awayFar.inReach = false;
    Check(BeatVerdict(away) == BeatAct::Hold && BeatVerdict(awayFar) == BeatAct::Walk &&
              !PursuitOver(PURSUIT_MS, BEAT_AWAY_MS) && PursuitOver(BEAT_AWAY_MS, BEAT_AWAY_MS),
          "in another player's scene, no quest on offer: walked to, then waited for beyond the pursuit clock");
    BeatSeen ownFight = giver;
    ownFight.inCombat = true;
    Check(BeatVerdict(ownFight) == BeatAct::Hold, "the bot in a fight of its own: held");
    BeatSeen absent = giver;
    absent.present = false;
    BeatSeen skipped = giver;
    skipped.passed = true;
    Check(BeatVerdict(absent) == BeatAct::Skip && BeatVerdict(skipped) == BeatAct::Skip,
          "a giver gone or passed over: the next");
    BeatSeen spent = giver;
    spent.restarts = BEAT_RESTARTS;
    BeatSeen last = giver;
    last.restarts = BEAT_RESTARTS - 1;
    Check(BeatVerdict(spent) == BeatAct::PassOver && BeatVerdict(last) == BeatAct::Restart,
          "the restarts of a hold run out: passed over");

    Check(ExploreVerdict(false, false, false) == ExploreAct::Walk, "outside the trigger: the walk to its centre");
    Check(ExploreVerdict(true, false, false) == ExploreAct::Send, "inside: the message once through its handler");
    Check(ExploreVerdict(true, true, false) == ExploreAct::Hold, "sent: the hold");
    Check(ExploreVerdict(true, true, true) == ExploreAct::Tried, "the hold over, the flag unset: the place is tried");

    // Planner-4 PW3: a trigger the bot stands in credits its quest from any order's tick
    Check(CreditsTrigger(false, true, true, false), "inside an open trigger, out of combat: the credit");
    Check(!CreditsTrigger(false, true, true, true), "explored already: none");
    Check(!CreditsTrigger(false, false, true, false), "another map: none");
    Check(!CreditsTrigger(false, true, false, false), "outside the trigger: none");
    Check(!CreditsTrigger(true, true, true, false), "in combat: none");
    // Mutants: each one drops a rule, and a row above must then fail
    auto const dropsCombat = [](bool, bool sameMap, bool inside, bool explored)
    { return sameMap && inside && !explored; };
    auto const dropsMap = [](bool inCombat, bool, bool inside, bool explored)
    { return !inCombat && inside && !explored; };
    auto const dropsExplored = [](bool inCombat, bool sameMap, bool inside, bool)
    { return !inCombat && sameMap && inside; };
    auto const dropsInside = [](bool inCombat, bool sameMap, bool, bool explored)
    { return !inCombat && sameMap && !explored; };
    Check(dropsCombat(true, true, true, false) != CreditsTrigger(true, true, true, false),
          "the mutant without the combat rule is caught");
    Check(dropsMap(false, false, true, false) != CreditsTrigger(false, false, true, false),
          "the mutant without the map rule is caught");
    Check(dropsExplored(false, true, true, true) != CreditsTrigger(false, true, true, true),
          "the mutant without the explored rule is caught");
    Check(dropsInside(false, true, false, false) != CreditsTrigger(false, true, false, false),
          "the mutant without the radius rule is caught");
    ExploreRules();
}

// WT36a: the feed's refusal (MarkRefusals, read back by RefusedWork) is the order start's: every refused kind by name,
// every supported kind passes, a talk by side, a mixed quest refused at its refused objective; Next with every
// objective open ends with the same work. `marked` is the marker under test (a mutant replaces it)
using Marker = std::function<Work(QuestRecord const&, std::uint8_t)>;

Work Marked(QuestRecord const& quest, std::uint8_t team)
{
    std::vector<QuestRecord> one{quest};
    MarkRefusals(one);
    return RefusedWork(one[0], team);
}

// Questing-3 QT7: the best reward also when none scores above 0, then the higher price
void Rewards()
{
    Check(PickReward({{0, 0.0f, 10}, {1, -1.0f, 900}, {2, 0.0f, 50}}) == 2,
          "scores 0, -1, 0: the dearer of the two best");
    Check(PickReward({{1, -3.0f, 90}, {2, -1.0f, 5}}) == 2, "all below 0: the highest score among the admitted");
    Check(PickReward({{1, 4.0f, 1}, {2, 3.0f, 900}}) == 1, "a higher score beats a higher price");
    Check(PickReward({{1, 0.0f, 7}, {3, 0.0f, 7}}) == 1, "a full tie: the first");
    Check(PickReward({}) == 0, "none admitted: the first reward");
}

void Capabilities(Marker const& marked)
{
    auto const objective = [](ObjectiveKind kind) { return Objective(kind, 0, 4, {Area(MAP_A, 30, 0)}); };
    struct Case
    {
        char const* name;
        Situation s;
        Work alliance;
        Work horde;
    };
    std::vector<Case> cases;
    auto const add = [&cases](char const* name, Situation s, Work alliance, Work horde)
    { cases.push_back({name, std::move(s), alliance, horde}); };
    std::uint8_t const alliance = 1u << ALLIANCE;
    Situation escort = OneQuest({objective(ObjectiveKind::Kill)});
    escort.quest.event = QuestEvent::Escort;
    add("an escort", escort, Work::Escort, Work::Escort);
    Situation event = OneQuest({objective(ObjectiveKind::Kill)});
    event.quest.event = QuestEvent::Script;
    add("a script's event without a use rule", event, Work::Event, Work::Event);
    Situation eventUse = event;
    eventUse.quest.eventUse.use = UseHow::Item;
    add("a script's event its use rule completes", eventUse, Work::Count, Work::Count);
    Situation beaten = event;
    beaten.quest.eventUse.talk = {TalkHow::Beat, 0, 0, alliance, 6090};
    add("a script's event beaten out of its giver (QU25)", beaten, Work::Count, Work::Count);
    Situation vendor = OneQuest({objective(ObjectiveKind::Item)});
    vendor.quest.objectives[0].sourceKinds = 0;
    add("an item no creature or object holds", vendor, Work::Item, Work::Item);
    Situation delivery = vendor;
    delivery.quest.objectives[0].given = true;  // the start item: met at the taking, as the log then says
    delivery.have[0] = 4;
    add("a delivery of the item the taking gives", delivery, Work::Count, Work::Count);
    Situation unknown = OneQuest({objective(ObjectiveKind::Kill)});
    unknown.quest.objectives[0].talk = {TalkHow::Unknown, 0, 0, alliance};
    add("a talk without its option, friendly to the Alliance", unknown, Work::Talk, Work::Count);
    Situation hello = OneQuest({objective(ObjectiveKind::Kill)});
    hello.quest.objectives[0].talk = {TalkHow::Hello, 0, 0, alliance};
    add("a hello talk", hello, Work::Count, Work::Count);
    add("a kill", OneQuest({objective(ObjectiveKind::Kill)}), Work::Count, Work::Count);
    add("a loot", OneQuest({objective(ObjectiveKind::Item)}), Work::Count, Work::Count);
    Situation chest = OneQuest({objective(ObjectiveKind::Item)});
    chest.quest.objectives[0].sourceKinds = SourceBit(SourceKind::Object);
    add("a chest", chest, Work::Count, Work::Count);
    add("an object", OneQuest({objective(ObjectiveKind::Object)}), Work::Count, Work::Count);
    add("an exploration", OneQuest({objective(ObjectiveKind::Explore)}), Work::Count, Work::Count);
    Situation use = OneQuest({objective(ObjectiveKind::Item)});
    use.quest.objectives[0].sourceKinds = 0;
    use.quest.objectives[0].use = UseHow::Item;  // a use rule wins over the item's want of a source
    add("an item use", use, Work::Count, Work::Count);
    Situation cast = OneQuest({objective(ObjectiveKind::Kill)});
    cast.quest.objectives[0].use = UseHow::Spell;
    add("a class spell's cast", cast, Work::Count, Work::Count);
    Situation mixed = OneQuest({objective(ObjectiveKind::Kill), Objective(ObjectiveKind::Item, 4, 2, {})});
    mixed.quest.objectives[1].sourceKinds = 0;
    add("a kill beside a vendor's item", mixed, Work::Item, Work::Item);
    for (Case const& c : cases)
        for (std::uint8_t team : {ALLIANCE, HORDE})
        {
            Work const want = team == ALLIANCE ? c.alliance : c.horde;
            Work const got = marked(c.s.quest, team);
            std::string const side = team == ALLIANCE ? " (Alliance)" : " (Horde)";
            Check(got == want, std::string("feed: ") + c.name + side + " marks " +
                                   (want == Work::Count ? "nothing" : CapabilityOf(want).name));
            Situation s = c.s;
            s.team = team;
            Step const start = Real(s);
            Check((start.act == Act::Refused) == (got != Work::Count) && (got == Work::Count || start.work == got),
                  std::string("feed and order start agree: ") + c.name + side);
        }
    Check(FirstRefusal(mixed.quest, ALLIANCE).objective == 1, "the mixed quest is refused at its item objective");
}

// WPC44a: a quest is items-only when it is refused for items and asks for nothing else, whatever other items a world
// source holds; another work beside them, done by the executor or refused, disqualifies it
// DECISIONS WQC.13: only a fight is judged, and a look that left its target by judgment is not empty
void Fights()
{
    for (Work const work : {Work::Talk, Work::Use, Work::Cast})
    {
        std::string const name = CapabilityOf(work).name;
        Check(!JudgesFight(work, false, false, false), "walks up to a neutral elite to " + name);
        Check(JudgesFight(work, true, false, false), "judges a hostile one, " + name);
        Check(JudgesFight(work, false, true, false), "judges one that fights the bot, " + name);
        Check(JudgesFight(work, false, false, true), "judges one the work beats, " + name);
    }
    Check(JudgesFight(Work::Kill, false, false, false), "judges a kill on a neutral one");
    Check(JudgesFight(Work::Loot, false, false, false), "judges a loot kill on a neutral one");

    QuestObjective const plain{};
    QuestUseRule alive;
    QuestUseRule dead;
    dead.kind = UseKind::UnitDead;
    QuestUseRule corpse;
    corpse.mustBeDead = true;
    QuestObjective acted;
    acted.act.foes = {12, 34};
    Check(!Beaten(plain, &alive, 0, 12), "a use on a living one beats nothing");
    Check(!Beaten(plain, nullptr, 0, 12), "work without a rule beats nothing");
    Check(Beaten(plain, &dead, 0, 12), "a use on a dead one");
    Check(Beaten(plain, &corpse, 0, 12), "a use that asks for a dead one");
    Check(Beaten(plain, &alive, 20, 12), "a use on a weakened one");
    Check(Beaten(acted, nullptr, 0, 34), "an act's foe");
    Check(!Beaten(acted, nullptr, 0, 56), "an act's other creature");

    Check(EmptyLookCounts(true, false), "a look with nothing is empty");
    Check(!EmptyLookCounts(true, true), "a look that left its target is not empty");
    Check(!EmptyLookCounts(false, false), "no look, no empty one");
}

void ItemsOnly()
{
    auto const marked = [](std::vector<QuestObjective> objectives, QuestEvent event = QuestEvent::None)
    {
        QuestRecord quest;
        quest.objectives = std::move(objectives);
        quest.event = event;
        std::vector<QuestRecord> one{quest};
        MarkRefusals(one);
        return AsksItemsOnly(one[0]);
    };
    auto const item = [](std::int32_t slot, std::uint8_t sources)
    {
        QuestObjective objective = Objective(ObjectiveKind::Item, slot, 2, {});
        objective.sourceKinds = sources;
        return objective;
    };
    QuestObjective const made = item(4, 0);
    QuestObjective const looted = item(5, SourceBit(SourceKind::Corpse));
    QuestObjective given = item(6, 0);
    given.given = true;
    QuestObjective const turnin{ObjectiveKind::Turnin, 0, 0, POI_TURNIN, {}};
    Check(marked({made, turnin}), "items-only: one made item");
    Check(marked({made, looted, turnin}), "items-only: a made item beside a looted one");
    Check(marked({made, given, turnin}), "items-only: a made item beside the start item");
    Check(!marked({looted, turnin}), "items-only: a looted item alone is not refused");
    Check(!marked({given, turnin}), "items-only: a delivery is not refused");
    Check(!marked({turnin}), "items-only: a talk is not refused");
    Check(!marked({made, Objective(ObjectiveKind::Kill, 0, 4, {Area(MAP_A, 30, 0)}), turnin}),
          "items-only: a kill beside the item");
    Check(!marked({made, Objective(ObjectiveKind::Explore, POI_NONE, 1, {Area(MAP_A, 30, 0)}), turnin}),
          "items-only: an exploration beside the item");
    for (QuestEvent const event : {QuestEvent::Script, QuestEvent::Escort})
        Check(!marked({made, turnin}, event), "items-only: an event beside the item");
}

void CapabilityMutant(char const* name, Marker const& marked)
{
    Tally local;
    local.print = false;
    tally = &local;
    Capabilities(marked);
    tally = &total;
    Check(local.failed > 0, std::string("mutant ") + name + " is caught");
}

void All(Maker const& make)
{
    Dispatch(make);
    RefusalAtStart(make);
    SeekSources();
    ObjectOpenings();
    ObjectVerdicts();
    TalkVerdicts();
    MetNeverWorked(make);
    LostTargetNextPlace(make);
    PlacesRunOut(make);
    ElsewhereItems(make);
    SkipAndPlan(make);
    Invariant(make);
}

void Mutant(char const* name, Maker const& make)
{
    Tally local;
    local.print = false;
    tally = &local;
    All(make);
    tally = &total;
    Check(local.failed > 0, std::string("mutant ") + name + " is caught");
}

void ExploreMutant()
{
    Tally local;
    local.print = false;
    tally = &local;
    ExploreReaches(FixedReach, false);
    tally = &total;
    Check(local.failed > 0, "mutant the fixed 2 yd reach on the buried centre is caught");
}

void ClockMutant(char const* name, ClockRules const& rules)
{
    Tally local;
    local.print = false;
    tally = &local;
    Clocks(rules);
    tally = &total;
    Check(local.failed > 0, std::string("mutant ") + name + " is caught");
}

// Awareness AS13 (AS.38): the look again after a survived flight, with rules a mutant may replace
using Relooked = std::array<std::uint64_t, PASSED_TARGETS>;
struct RelookRules
{
    std::function<void(Relooked&, std::uint32_t&, std::uint64_t, bool, bool, std::uint32_t)> note =
        [](Relooked& relook, std::uint32_t& lastMs, std::uint64_t id, bool afterFlight, bool moment, std::uint32_t now)
    { NotePassed(relook, lastMs, id, afterFlight, moment, now); };
    std::function<std::size_t(Relooked&, std::uint32_t&, Ring&, bool, std::uint32_t)> relook =
        [](Relooked& relook, std::uint32_t& lastMs, Ring& passed, bool afterFlight, std::uint32_t now)
    { return Relook(relook, lastMs, passed, afterFlight, now); };
};

// The executor's passed set with its look again, as PassOver and DoOrder drive it
struct Passes
{
    Ring ring{};
    std::uint8_t next = 0;
    Relooked relook{};
    std::uint32_t lastMs = 0;
    void Pass(RelookRules const& rules, std::uint64_t id, bool afterFlight, bool moment, std::uint32_t now)
    {
        Remember(ring, next, id);
        rules.note(relook, lastMs, id, afterFlight, moment, now);
    }
    std::size_t Tick(RelookRules const& rules, bool afterFlight, std::uint32_t now)
    {
        return rules.relook(relook, lastMs, ring, afterFlight, now);
    }
};

// The reference, written apart: a target's latest pass-over decides; one of the moment in a flight's stretch is marked
// until the next resolution (a look again or a tick out of the stretch); an in-stretch tick RELOOK_MS after the newest
// mark since the last resolution empties the ring's marked entries
struct PassesReference
{
    Ring ring{};
    std::uint8_t next = 0;
    std::unordered_map<std::uint64_t, bool> marked;
    std::uint32_t newest = 0;
    void Pass(std::uint64_t id, bool afterFlight, bool moment, std::uint32_t now)
    {
        Remember(ring, next, id);
        marked.erase(id);
        if (afterFlight && moment)
        {
            marked[id] = true;
            newest = now;
        }
    }
    std::size_t Tick(bool afterFlight, std::uint32_t now)
    {
        if (!afterFlight)
        {
            marked.clear();
            return 0;
        }
        if (marked.empty() || now - newest < RELOOK_MS)
            return 0;
        std::size_t count = 0;
        for (std::uint64_t& id : ring)
            if (id && marked.count(id))
            {
                id = 0;
                ++count;
            }
        marked.clear();
        return count;
    }
};

void Relooks(RelookRules const& rules)
{
    // Named cases
    {
        Passes passes;
        passes.Pass(rules, 7, false, true, 1000);
        Check(passes.Tick(rules, false, 1000 + 10 * RELOOK_MS) == 0 && Remembered(passes.ring, std::uint64_t{7}),
              "an order without a flight keeps its pass-overs as before");
    }
    {
        Passes passes;
        passes.Pass(rules, 7, true, true, 1000);
        bool const early = passes.Tick(rules, true, 1000 + RELOOK_MS - 1) == 0;
        Check(early && Remembered(passes.ring, std::uint64_t{7}), "a pass-over of the moment is kept RELOOK_MS");
        Check(passes.Tick(rules, true, 1000 + RELOOK_MS) == 1 && !Remembered(passes.ring, std::uint64_t{7}),
              "after a flight a pass-over of the moment is looked at again RELOOK_MS later");
    }
    {
        Passes passes;
        passes.Pass(rules, 7, true, false, 1000);
        Check(passes.Tick(rules, true, 1000 + 10 * RELOOK_MS) == 0 && Remembered(passes.ring, std::uint64_t{7}),
              "the executor's own give-ups after a flight are kept");
    }
    {
        Passes passes;
        passes.Pass(rules, 3, false, true, 500);
        passes.Pass(rules, 7, true, true, 1000);
        passes.Tick(rules, true, 1000 + RELOOK_MS);
        Check(Remembered(passes.ring, std::uint64_t{3}) && !Remembered(passes.ring, std::uint64_t{7}),
              "a pass-over before the flight is kept, the one after it looked at again");
    }
    {
        Passes passes;
        passes.Pass(rules, 7, true, true, 1000);
        passes.Pass(rules, 7, true, false, 2000);
        Check(passes.Tick(rules, true, 2000 + 10 * RELOOK_MS) == 0 && Remembered(passes.ring, std::uint64_t{7}),
              "a later give-up of the same target keeps it");
    }
    {
        Passes passes;
        passes.Pass(rules, 7, true, true, 1000);
        bool const out = passes.Tick(rules, false, 2000) == 0;
        Check(out && passes.Tick(rules, true, 1000 + 10 * RELOOK_MS) == 0 && Remembered(passes.ring, std::uint64_t{7}),
              "the stretch's end keeps the pass-overs of the moment as before");
    }
    {
        Passes passes;
        passes.Pass(rules, 7, true, true, 0);
        passes.Pass(rules, 8, true, true, 3000);
        bool const waits = passes.Tick(rules, true, RELOOK_MS) == 0;
        Check(waits && passes.Tick(rules, true, 3000 + RELOOK_MS) == 2 && !Remembered(passes.ring, std::uint64_t{7}) &&
                  !Remembered(passes.ring, std::uint64_t{8}),
              "two pass-overs of the moment are looked at again RELOOK_MS after the newer");
    }
    // Generated sequences against the reference; with no flight the ring is Remember's alone
    std::mt19937 rng(1313);
    int differ = 0;
    int changedWithoutFlight = 0;
    for (int run = 0; run < RUNS; ++run)
    {
        Passes passes;
        PassesReference reference;
        Ring plain{};
        std::uint8_t plainNext = 0;
        bool const flights = run % 3 != 0;
        bool afterFlight = false;
        std::uint32_t now = 1000;
        for (int step = 0; step < RUN_STEPS / 4; ++step)
        {
            now += std::uniform_int_distribution<std::uint32_t>(0, 4000)(rng);
            if (flights && std::uniform_int_distribution<int>(0, 9)(rng) == 0)
                afterFlight = !afterFlight;
            if (std::uniform_int_distribution<int>(0, 2)(rng) == 0)
            {
                std::uint64_t const id = std::uniform_int_distribution<std::uint64_t>(1, 6)(rng);
                bool const moment = std::uniform_int_distribution<int>(0, 2)(rng) != 0;
                passes.Pass(rules, id, afterFlight, moment, now);
                reference.Pass(id, afterFlight, moment, now);
                Remember(plain, plainNext, id);
            }
            else if (passes.Tick(rules, afterFlight, now) != reference.Tick(afterFlight, now))
                ++differ;
            if (passes.ring != reference.ring)
                ++differ;
            if (!flights && passes.ring != plain)
                ++changedWithoutFlight;
        }
    }
    Check(differ == 0, "the look again after a flight matches the reference (" + std::to_string(differ) + ")");
    Check(changedWithoutFlight == 0,
          "without a flight the passed set is Remember's alone (" + std::to_string(changedWithoutFlight) + ")");
}

void RelookMutant(char const* name, RelookRules const& rules)
{
    Tally local;
    local.print = false;
    tally = &local;
    Relooks(rules);
    tally = &total;
    Check(local.failed > 0, std::string("mutant ") + name + " is caught");
}
}  // namespace

// WT35g: the chain "use, then kill" is a kill objective's whose use brings its creature forth; the step function
// works it as the use (the kill step is the action's, by the held creature), and a missing link ends as the use does
void UseChains()
{
    QuestObjective summon = Objective(ObjectiveKind::Kill, 0, 1, {Area(MAP_A, 10, 0)});
    summon.use = UseHow::Item;
    summon.useKind = UseKind::Focus;
    summon.brings = UseBrings::Summon;
    Check(KillsAfterUse(summon), "a summoning use is followed by the kill");
    QuestObjective transform = summon;
    transform.useKind = UseKind::UnitAlive;
    transform.brings = UseBrings::Transform;
    Check(KillsAfterUse(transform), "a transforming use is followed by the kill");
    QuestObjective plain = summon;
    plain.brings = UseBrings::Credit;
    Check(!KillsAfterUse(plain), "a use that credits has no kill step");
    QuestObjective cast = transform;
    cast.use = UseHow::Spell;
    Check(KillsAfterUse(cast), "a class spell that transforms is followed by the kill");
    Situation s = OneQuest({summon});
    Check(IsWork(REAL()(s), Work::Use, 0, 0), "the chain's step is the use at the anchor");
    s.tried = {Key(0, 0)};
    Check(REAL()(s).act == Act::NoTarget, "the anchor tried without the creature: no_target");
    Situation nowhere = OneQuest({summon});
    nowhere.quest.objectives[0].areas.clear();
    Check(REAL()(nowhere).act == Act::NoPlace, "a summon without an anchor's place: no_place");
}

// Questing-3 QT11: the giver the bot walks to stays its giver; the nearest giver that offers, over both lists
void Givers()
{
    Check(GiverHeld(1000, 1000 + GIVER_HELD_MS) && !GiverHeld(1000, 1001 + GIVER_HELD_MS),
          "the giver last tried is the bot's until the pause is over");
    Check(GiverHeld(0xFFFFFF00u, 500), "held across the clock's wrap");
    Check(GIVER_HELD_MS > 8000, "a full server's 8 s between two acts lose no giver (PB13d)");

    // PQ1: the give-up's clock over tries every step up to the time, loot opened between each two or never
    auto const spentBy = [](std::uint32_t step, std::uint32_t until, bool opened)
    {
        std::uint32_t spent = 0;
        for (std::uint32_t now = step; now <= until; now += step)
            spent = GiverSpent(spent, now - step, now, opened);
        return spent;
    };
    Check(spentBy(3000, 120000, true) == 0, "120 s of tries with loot opened between each two leave the sum at 0");
    Check(spentBy(1000, 60000, false) == 60000 && spentBy(1000, 61000, false) == 61000,
          "without loot a try every second sums the time since the first");
    Check(spentBy(7000, 56000, false) == 56000 && spentBy(7000, 63000, false) == 63000,
          "without loot a try every 7 s sums the time since the first");
    Check(GiverSpent(30000, 0, GIVER_HELD_MS + 1, false) == 0, "a pause past the hold starts the sum over");

    std::unordered_map<int, float> const places{{1, 30.0f}, {2, 10.0f}, {3, 5.0f}, {4, 20.0f}, {5, 40.0f}};
    std::vector<int> asked;
    auto yardsTo = [&](int giver) -> std::optional<float>
    {
        auto const found = places.find(giver);
        return found == places.end() ? std::nullopt : std::optional<float>(found->second);
    };
    auto offers = [&](int giver)
    {
        asked.push_back(giver);
        return giver != 3;  // the nearest of all offers nothing
    };
    std::optional<std::pair<int, float>> best;
    TakeNearer<int>(std::vector<int>{1, 6, 2, 5}, best, yardsTo, offers);
    Check(best && best->first == 2, "the nearest of a list, not its first");
    TakeNearer<int>(std::vector<int>{3, 4}, best, yardsTo, offers);
    Check(best && best->first == 2, "the second list does not beat a nearer giver of the first");
    Check(asked == std::vector<int>{1, 2, 3}, "only a giver nearer than the best so far is asked for its offer");
    std::optional<std::pair<int, float>> second;
    TakeNearer<int>(std::vector<int>{5}, second, yardsTo, offers);
    TakeNearer<int>(std::vector<int>{4}, second, yardsTo, offers);
    Check(second && second->first == 4, "a nearer giver of the second list wins");
}

// PT5: the rule of an ender that is away. Away: no living ender and the quest open holds it out until the respawn time
// passes (then it is offered again); an ender that stands and refuses is no_ender at once, no strike, never held; the
// third away in a row is no_ender; a refusal ends the count, a hand-in (the quest leaving the log) clears it
using AwayJudge =
    std::function<QuestAway::Verdict(GoalApply::BotGoals&, std::uint32_t, std::uint64_t, std::optional<std::uint64_t>)>;
using AwayHeld = std::function<std::vector<std::uint32_t>(GoalApply::BotGoals&, std::uint64_t,
                                                          std::function<bool(std::uint32_t)> const&)>;
constexpr std::uint8_t AWAY_LEVEL = 10;

// As the planner asks: the quests that left the log first (SettleFailures), then the book
std::vector<std::uint32_t> HeldAway(GoalApply::BotGoals& goals, std::uint64_t now,
                                    std::function<bool(std::uint32_t)> const& inLog)
{
    FailureBook::ReadProgress(
        goals.failures,
        [&inLog](std::uint32_t quest) { return inLog(quest) ? std::optional<std::uint32_t>(0) : std::nullopt; }, now);
    return FailureBook::QuestsRefused(goals.failures, AWAY_LEVEL, [](std::uint32_t) { return true; }, inLog, now).held;
}

struct AwayRules
{
    AwayJudge judge{
        [](GoalApply::BotGoals& goals, std::uint32_t quest, std::uint64_t now, std::optional<std::uint64_t> hold)
        { return QuestAway::Judge(goals, quest, AWAY_LEVEL, now, hold).verdict; }};
    AwayHeld held{HeldAway};
};

void EnderAway(AwayRules const& rules)
{
    using QuestAway::Verdict;
    constexpr std::uint32_t QUEST = 39;
    constexpr std::uint64_t HOLD = 50000;
    auto const inLog = [](std::uint32_t) { return true; };
    {
        GoalApply::BotGoals book;
        for (std::uint32_t quest = 1; quest <= 25; ++quest)
            rules.judge(book, quest, 1000, HOLD);
        Check(rules.held(book, 1000, inLog).size() == 25, "away: a full log of 25 quests holds all 25, none dropped");
    }
    {
        GoalApply::BotGoals book;
        Check(rules.judge(book, QUEST, 1000, HOLD) == Verdict::Away, "away: no living ender is Away");
        Check(rules.held(book, 1000, inLog) == std::vector<std::uint32_t>{QUEST}, "away: the quest is held");
        Check(rules.held(book, 50999, inLog) == std::vector<std::uint32_t>{QUEST}, "away: held until the respawn");
        Check(rules.held(book, 51000, inLog).empty(), "away: offered again once the respawn time has passed");
    }
    {
        GoalApply::BotGoals book;
        Check(rules.judge(book, QUEST, 1000, std::nullopt) == Verdict::NoEnder,
              "refused: an ender that stands is no_ender");
        Check(rules.held(book, 1000, inLog).empty(), "refused: never held");
    }
    {
        GoalApply::BotGoals book;
        bool const first = rules.judge(book, QUEST, 0, HOLD) == Verdict::Away;
        bool const second = rules.judge(book, QUEST, 60000, HOLD) == Verdict::Away;
        bool const third = rules.judge(book, QUEST, 120000, HOLD) == Verdict::NoEnder;
        Check(first && second && third, "three times away: the third is no_ender, the first two Away");
        Check(rules.held(book, 120000, inLog).empty(), "three times away: nothing held after the give-up");
        GoalApply::BotGoals mixed;
        rules.judge(mixed, QUEST, 0, HOLD);
        rules.judge(mixed, QUEST, 60000, HOLD);
        bool const refusal = rules.judge(mixed, QUEST, 120000, std::nullopt) == Verdict::NoEnder;
        bool const fresh = rules.judge(mixed, QUEST, 180000, HOLD) == Verdict::Away &&
                           rules.judge(mixed, QUEST, 240000, HOLD) == Verdict::Away;
        Check(refusal && fresh, "away, away, refused: no_ender, and the count starts again");
        GoalApply::BotGoals handedIn;
        rules.judge(handedIn, QUEST, 0, HOLD);
        rules.judge(handedIn, QUEST, 60000, HOLD);
        auto const left = [](std::uint32_t) { return false; };
        rules.held(handedIn, 70000, left);  // the quest left the log: its entry goes
        bool const again = rules.judge(handedIn, QUEST, 80000, HOLD) == Verdict::Away &&
                           rules.judge(handedIn, QUEST, 140000, HOLD) == Verdict::Away;
        Check(again, "a quest that left the log (a hand-in) restarts the count");
    }
    {
        GoalApply::BotGoals book;
        rules.judge(book, QUEST, 0, HOLD);
        rules.judge(book, 40, 0, HOLD);
        Check(rules.held(book, 10, inLog) == std::vector<std::uint32_t>{39, 40}, "two quests held, sorted");
        Check(rules.held(book, 10, [](std::uint32_t quest) { return quest == 40; }) == std::vector<std::uint32_t>{40},
              "the held set is what the route reads: only quests in the log");
        GoalApply::BotGoals capped;
        rules.judge(capped, QUEST, 0, 100 * 60 * 1000);
        Check(rules.held(capped, 10 * 60 * 1000 - 1, inLog).size() == 1 &&
                  rules.held(capped, 10 * 60 * 1000, inLog).empty(),
              "a long respawn holds at most the cap");
    }
}

// Consolidation-4 CN24e2: a planned take whose giver is away. No give-up and held to the respawn; the third time in a
// row is one give-up; a giver that stands and does not offer the quest is one at once
using GiverJudge = std::function<QuestAway::Judged(GoalApply::BotGoals&, std::uint64_t, std::vector<std::uint32_t>,
                                                   std::uint64_t, std::optional<std::uint64_t>)>;

void GiverAway(GiverJudge const& judge)
{
    using QuestAway::Verdict;
    using Quests = std::vector<std::uint32_t>;
    constexpr std::uint64_t HOLD = 50000;
    std::uint64_t const giver = QuestAway::GiverId(false, 80684);
    auto const noLog = [](std::uint32_t) { return false; };
    {
        GoalApply::BotGoals book;
        QuestAway::Judged const first = judge(book, giver, {106, 107}, 1000, HOLD);
        Check(first.verdict == Verdict::Away && first.strikes == 1, "giver away: no give-up, once for two quests");
        Check(HeldAway(book, 50999, noLog) == Quests{106, 107} && HeldAway(book, 51000, noLog).empty(),
              "giver away: its quests are held until the respawn");
        Check(HeldAway(book, 1000, [](std::uint32_t quest) { return quest == 106; }) == Quests{107},
              "giver away: a quest taken elsewhere is free");
    }
    {
        GoalApply::BotGoals book;
        bool const twice = judge(book, giver, {106}, 0, HOLD).verdict == Verdict::Away &&
                           judge(book, giver, {106}, 60000, HOLD).verdict == Verdict::Away;
        QuestAway::Judged const third = judge(book, giver, {106}, 120000, HOLD);
        Check(twice && third.verdict == Verdict::NoEnder && third.strikes == 3,
              "giver away three times in a row: the third is a give-up");
        Check(HeldAway(book, 120000, noLog).empty() && judge(book, giver, {106}, 180000, HOLD).verdict == Verdict::Away,
              "giver away: after the give-up nothing is held and the count starts again");
    }
    {
        GoalApply::BotGoals book;
        judge(book, giver, {106}, 0, HOLD);
        judge(book, giver, {106}, 60000, HOLD);
        bool const refused = judge(book, giver, {106}, 120000, std::nullopt).verdict == Verdict::NoEnder;
        Check(refused && HeldAway(book, 120000, noLog).empty() && judge(book, giver, {106}, 180000, HOLD).strikes == 1,
              "a giver that stands and does not offer the quest: a give-up at once, the count ends");
    }
    {
        GoalApply::BotGoals book;
        judge(book, giver, {106}, 0, HOLD);
        judge(book, giver, {107}, 10000, HOLD);
        Check(HeldAway(book, 10000, noLog) == Quests{106, 107},
              "a second look for another quest keeps the first one held");
        judge(book, QuestAway::GiverId(true, 80684), {108}, 10000, HOLD);
        Check(HeldAway(book, 10000, noLog) == Quests{106, 107, 108},
              "an object's spawn and a creature's of one number are two givers");
    }
    {
        GoalApply::BotGoals book;
        QuestAway::Judged const unnamed = judge(book, QuestAway::GiverId(true, 0), {106}, 0, HOLD);
        Check(unnamed.verdict == Verdict::NoEnder && !unnamed.strikes && HeldAway(book, 0, noLog).empty(),
              "a giver without a spawn cannot be counted: a give-up as before, never a visit without end");
    }
}

void GiverAwayMutant(char const* name, GiverJudge const& judge)
{
    Tally local;
    local.print = false;
    tally = &local;
    GiverAway(judge);
    tally = &total;
    Check(local.failed > 0, std::string("mutant ") + name + " is caught");
}

void EnderAwayMutant(char const* name, AwayRules const& rules)
{
    Tally local;
    local.print = false;
    tally = &local;
    EnderAway(rules);
    tally = &total;
    Check(local.failed > 0, std::string("mutant ") + name + " is caught");
}

int main()
{
    EnderAway(AwayRules{});
    AwayRules noHold;
    noHold.held = [](GoalApply::BotGoals&, std::uint64_t, std::function<bool(std::uint32_t)> const&)
    { return std::vector<std::uint32_t>{}; };
    EnderAwayMutant("holds nothing", noHold);
    AwayRules alwaysNoEnder;
    alwaysNoEnder.judge = [](GoalApply::BotGoals&, std::uint32_t, std::uint64_t, std::optional<std::uint64_t>)
    { return QuestAway::Verdict::NoEnder; };
    EnderAwayMutant("always no_ender", alwaysNoEnder);
    AwayRules uncounted;
    uncounted.judge =
        [](GoalApply::BotGoals& book, std::uint32_t quest, std::uint64_t now, std::optional<std::uint64_t> hold)
    {
        QuestAway::Verdict const verdict = QuestAway::Judge(book, quest, AWAY_LEVEL, now, hold).verdict;
        return verdict == QuestAway::Verdict::NoEnder && hold ? QuestAway::Verdict::Away : verdict;
    };
    EnderAwayMutant("never counts the third", uncounted);
    AwayRules awayRefused;
    awayRefused.judge =
        [](GoalApply::BotGoals& book, std::uint32_t quest, std::uint64_t now, std::optional<std::uint64_t> hold)
    {
        return QuestAway::Judge(book, quest, AWAY_LEVEL, now, hold ? hold : std::optional<std::uint64_t>(1000)).verdict;
    };
    EnderAwayMutant("judges a refused ender away", awayRefused);
    AwayRules keepsStrikes;
    keepsStrikes.held = [](GoalApply::BotGoals& book, std::uint64_t now, std::function<bool(std::uint32_t)> const&)
    { return HeldAway(book, now, [](std::uint32_t) { return true; }); };
    EnderAwayMutant("keeps the strikes after a hand-in", keepsStrikes);
    GiverJudge const judgeGiver = [](GoalApply::BotGoals& book, std::uint64_t giver, std::vector<std::uint32_t> quests,
                                     std::uint64_t now, std::optional<std::uint64_t> hold)
    { return QuestAway::JudgeGiver(book, giver, std::move(quests), AWAY_LEVEL, now, hold); };
    GiverAway(judgeGiver);
    GiverAwayMutant("gives up at a dead giver",
                    [&judgeGiver](GoalApply::BotGoals& book, std::uint64_t giver, std::vector<std::uint32_t> quests,
                                  std::uint64_t now, std::optional<std::uint64_t>)
                    { return judgeGiver(book, giver, std::move(quests), now, std::nullopt); });
    GiverAwayMutant("never counts the third time",
                    [&judgeGiver](GoalApply::BotGoals& book, std::uint64_t giver, std::vector<std::uint32_t> quests,
                                  std::uint64_t now, std::optional<std::uint64_t> hold)
                    {
                        QuestAway::Judged judged = judgeGiver(book, giver, std::move(quests), now, hold);
                        if (hold)
                            judged.verdict = QuestAway::Verdict::Away;
                        return judged;
                    });
    SteeredWalk();
    TargetReach();
    SpawnWait();
    UseChains();
    Rewards();
    Givers();
    Capabilities(Marked);
    ItemsOnly();
    Fights();
    CapabilityMutant("marks the Alliance's refusal for both sides",
                     [](QuestRecord const& quest, std::uint8_t) { return Marked(quest, ALLIANCE); });
    CapabilityMutant("ignores the event",
                     [](QuestRecord quest, std::uint8_t team)
                     {
                         quest.event = QuestEvent::None;
                         return Marked(quest, team);
                     });
    CapabilityMutant("knows every talk option",
                     [](QuestRecord quest, std::uint8_t team)
                     {
                         for (QuestObjective& objective : quest.objectives)
                             if (objective.talk.how == TalkHow::Unknown)
                                 objective.talk.how = TalkHow::Hello;
                         return Marked(quest, team);
                     });
    CapabilityMutant("counts a given item open",
                     [](QuestRecord quest, std::uint8_t team)
                     {
                         for (QuestObjective& objective : quest.objectives)
                             objective.given = false;
                         return Marked(quest, team);
                     });
    CapabilityMutant("does the item row (done flipped)",
                     [](QuestRecord const& quest, std::uint8_t team)
                     {
                         Work const work = Marked(quest, team);
                         return work == Work::Item ? Work::Count : work;
                     });
    All(REAL);
    Mutant("works a met objective", WORKS_MET);
    Mutant("forgets the tried places", FORGETS_TRIED);
    Mutant("grinds an unsupported objective", GRINDS_UNSUPPORTED);
    Mutant("calls no_target no_place", NO_PLACE_FOR_NO_TARGET);
    Mutant("keeps hidden state", STICKY);
    Clocks(ClockRules{});
    ClockRules restartsAfterFight;
    restartsAfterFight.pursue = [](std::uint32_t& engaged, bool& ticking, bool combat, bool reach, std::uint32_t since)
    {
        if (combat)
            engaged = 0;
        return Pursue(engaged, ticking, combat, reach, since);
    };
    ClockMutant("restarts the pursuit after a fight", restartsAfterFight);
    ClockRules restartsAfterGap;
    restartsAfterGap.pursue = [](std::uint32_t& engaged, bool& ticking, bool combat, bool reach, std::uint32_t since)
    {
        if (since > CLOCK_GAP_MS)
            engaged = 0;
        return Pursue(engaged, ticking, combat, reach, since);
    };
    ClockMutant("restarts the pursuit after a gap", restartsAfterGap);
    ClockRules countsWalk;
    countsWalk.pursue = [](std::uint32_t& engaged, bool& ticking, bool combat, bool, std::uint32_t since)
    { return Pursue(engaged, ticking, combat, true, since); };
    ClockMutant("counts the walk toward the pursuit", countsWalk);
    ClockRules restartsOnMove;
    restartsOnMove.restarts = [](bool watching, bool toTarget, bool wasToTarget, bool samePoint)
    { return !watching || toTarget != wasToTarget || !samePoint; };
    ClockMutant("restarts the walk when its target moves", restartsOnMove);
    ClockRules walkRestarts;
    walkRestarts.stalled =
        [](float& nearest, float& best, std::uint32_t& stalledMs, bool first, std::uint32_t since, float yards)
    {
        if (since > CLOCK_GAP_MS)
            stalledMs = 0;
        return WalkStalled(nearest, best, stalledMs, first, since, yards);
    };
    ClockMutant("restarts the walk after a pause", walkRestarts);
    ClockRules uncredited;
    uncredited.stalled =
        [](float& nearest, float& best, std::uint32_t& stalledMs, bool first, std::uint32_t since, float yards)
    {
        if (since > CLOCK_GAP_MS)
            nearest = -1.0f;
        return WalkStalled(nearest, best, stalledMs, first, since, yards);
    };
    ClockMutant("never credits a gain across a pause (QT44)", uncredited);
    ClockRules creditsRaised;
    creditsRaised.stalled =
        [](float& nearest, float& best, std::uint32_t& stalledMs, bool first, std::uint32_t since, float yards)
    {
        best = nearest;
        return WalkStalled(nearest, best, stalledMs, first, since, yards);
    };
    ClockMutant("credits a pause against the re-measured base (pacing never stalls)", creditsRaised);
    ClockRules holdsOne;
    holdsOne.remember = [](Ring& ring, std::uint8_t&, std::uint64_t id) { ring[0] = id; };
    ClockMutant("passes over only one target", holdsOne);
    ClockRules noWatch;
    noWatch.stalled = [](float&, float&, std::uint32_t&, bool, std::uint32_t, float) { return false; };
    ClockMutant("walks to an ender without a watch (the q791 loop)", noWatch);
    ClockRules forgetsEnders;
    forgetsEnders.ender = [](QuestRecord const& quest, std::uint8_t team, std::vector<PlaceKey> const&)
    { return NextEnder(quest, MAP_A, 0.0f, 0.0f, team, {}); };
    ClockMutant("forgets the tried enders", forgetsEnders);
    ClockRules triesLast;
    triesLast.stallTries = [](QuestRecord const&, std::uint8_t, std::vector<PlaceKey> const&, PlaceKey)
    { return true; };
    ClockMutant("tries the last ender on a stall (WT35h's q791, q86)", triesLast);
    ExploreMutant();
    Relooks(RelookRules{});
    RelookRules outsideFlight;
    outsideFlight.note = [](Relooked& relook, std::uint32_t& lastMs, std::uint64_t id, bool, bool moment,
                            std::uint32_t now) { NotePassed(relook, lastMs, id, true, moment, now); };
    outsideFlight.relook = [](Relooked& relook, std::uint32_t& lastMs, Ring& passed, bool, std::uint32_t now)
    { return Relook(relook, lastMs, passed, true, now); };
    RelookMutant("looks again outside a flight", outsideFlight);
    RelookRules giveUps;
    giveUps.note = [](Relooked& relook, std::uint32_t& lastMs, std::uint64_t id, bool afterFlight, bool,
                      std::uint32_t now) { NotePassed(relook, lastMs, id, afterFlight, true, now); };
    RelookMutant("looks again at the executor's own give-ups", giveUps);
    RelookRules never;
    never.relook = [](Relooked&, std::uint32_t&, Ring&, bool, std::uint32_t) { return std::size_t{0}; };
    RelookMutant("never looks again (finding C)", never);
    RelookRules atOnce;
    atOnce.relook = [](Relooked& relook, std::uint32_t& lastMs, Ring& passed, bool afterFlight, std::uint32_t now)
    { return Relook(relook, lastMs, passed, afterFlight, now + RELOOK_MS); };
    RelookMutant("looks again at once", atOnce);
    std::printf("%d passed, %d failed\n", total.passed, total.failed);
    return total.failed ? 1 : 0;
}
