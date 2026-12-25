/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the quest executor's item use (questing WT35b, QuestUseExecRules.h and the use rows of
// QuestExecRules.h): a use rule wins over the objective's kind (an item on a unit, a corpse, an object or at a focus:
// use; a class spell: cast; the object itself used stays the kind's, WT35g), the index places a rule's objective at the
// spawns of the rule's targets with their height (creatures, or gameobjects for the object and focus kinds; an entry
// without a spawn leaves the objective's places alone), a rule that completes the quest lands on the objective no spawn
// places or on the quest's event, which the step function then works; the verdict at a target (wrong life state skips,
// out of reach walks, a pending use waits), the rule pick (own objective first, held item, known rank, no_item and
// no_spell), the cause table (every framework cause classified, end words, bounded retries), one quest_use row per
// request at the request (used, pending, refused:<cause>), the resume invariant, the hold of the AI through a pending
// quest channel (part 2: the rod's channel cut by the bot's own fight) and the place restart rule of a stalled walk
// (WQL2b note 2). Mutants that break each rule must fail. Build (Git Bash, module root): clang-cl /std:c++20 /EHsc /W4
// /WX /I src/Ai/World/Rpg /I src/Bot /I src/Ai/Item tests/quest-use-exec-selftest.cpp
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

#include "QuestExecRules.h"
#include "QuestUseExecRules.h"

using namespace Planner;
using namespace Planner::QuestExec;

namespace
{
constexpr std::uint32_t MAP = 530;
constexpr std::uint32_t ZONE = 12;
constexpr std::uint8_t ALLIANCE = 0;

int passed = 0;
int failed = 0;
bool quiet = false;

bool Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        if (!quiet)
            std::printf("FAIL: %s\n", what.c_str());
    }
    return ok;
}

QuestRecord Quest(std::uint32_t id)
{
    QuestRecord quest;
    quest.id = id;
    quest.level = 10;
    quest.minLevel = 8;
    quest.zoneOrSort = static_cast<std::int32_t>(ZONE);
    quest.xpBase = 100 * id;
    return quest;
}

QuestObjective Objective(ObjectiveKind kind, std::uint32_t target, std::uint32_t count, std::int32_t poiIndex)
{
    return {kind, target, count, poiIndex, {}};
}

UseSpell Spell(std::uint32_t id, std::uint8_t targets, std::vector<UseEntry> named = {})
{
    UseSpell spell;
    spell.spellId = id;
    spell.targets = targets;
    spell.rangeYards = 30.0f;
    spell.named = std::move(named);
    return spell;
}

// The census shapes of part 1 as one synthetic gather
constexpr std::uint32_t Q_DEAD = 9600;      // Symbol of Life on the dead furbolg shaman: the kill objective's target
constexpr std::uint32_t Q_CREDIT = 9303;    // the crystal on owlkin: credit 16534, which no creature spawns as
constexpr std::uint32_t Q_BOTH = 5056;      // the meat at the stone: its script summons the foe and gives the event
constexpr std::uint32_t Q_EVENT = 6082;     // the taming rod: a use completes the quest, by its event flag
constexpr std::uint32_t Q_OBJECT = 90010;   // an item on a named object: places at the object, not a creature twin
constexpr std::uint32_t Q_NOSPAWN = 90011;  // the rule's creature has no spawn: the objective keeps its places
constexpr std::uint32_t SHAMAN = 17542;
constexpr std::uint32_t OWLKIN = 16518;
constexpr std::uint32_t OWLKIN_CREDIT = 16534;
constexpr std::uint32_t SCORPID = 3126;
constexpr std::uint32_t PILLAR = 181433;
constexpr std::uint32_t GHOST = 90500;
constexpr std::uint32_t Q_SUMMON = 9174;  // WT35g: the item at the altar summons the objective's creature
constexpr std::uint32_t AQUANTION = 16292;
constexpr std::uint32_t ALTAR = 181157;
constexpr std::uint32_t Q_KILL_CREDIT = 10482;  // WT35g part 2: Bonechewer kills credit 21161, which nothing spawns as
constexpr std::uint32_t SOUL_CREDIT = 21161;
constexpr std::uint32_t BONECHEWER = 16876;
constexpr std::uint32_t BONECHEWER_2 = 16925;
constexpr std::uint32_t RAIDER = 16867;    // spawned: its own kill objective keeps its place
constexpr std::uint32_t Q_TAIL = 6001;     // the moondust at the stone summons Lunaclaw; his spirit's gossip
constexpr std::uint32_t LUNACLAW = 12138;  // gives the quest's event
constexpr std::uint32_t SPIRIT = 12144;
constexpr std::uint32_t MOONKIN_STONE = 177644;
constexpr std::uint32_t Q_TOLD = 8304;     // questing-coverage WQC1: another creature's talk gives the kill credit
constexpr std::uint32_t LISTENER = 15221;  // the credit, spawned elsewhere
constexpr std::uint32_t TALKER = 15171;
constexpr std::uint32_t Q_TOLD_EVENT = 4022;  // a talk gives the event
constexpr std::uint32_t Q_TOLD_SCENE = 2954;  // the same by a creature without a spawn
// WQC15: an item used at a focus, which no fact ties to the goal
constexpr std::uint32_t Q_LEADS_NOWHERE = 3514;  // the focus has no spawn, the foe has one
constexpr std::uint32_t Q_LEADS_CHEST = 1079;    // a chest holds the item
constexpr std::uint32_t Q_LEADS_MANY = 90020;    // many foes stand in the world
constexpr std::uint32_t Q_LEADS_EVENT = 90022;   // the same, and the use gives the quest's event
constexpr std::uint32_t Q_KEY_CAGES = 9544;      // a key for the cages of many prisoners
constexpr std::uint32_t Q_KEY_CHEST = 1026;      // a key for the chest that holds the item
constexpr std::uint32_t Q_LEADS_ONE = 10182;     // one foe: the use calls it
constexpr std::uint32_t Q_LEADS_DROP = 10035;    // a creature's drop
constexpr std::uint32_t Q_CLASS_SPELLS = 9586;   // a creature that takes one of two class spells
constexpr std::uint32_t LEAD_FOE = 8518;
constexpr std::uint32_t LEAD_CHEST = 19602;
constexpr std::uint32_t LEAD_LOCK = 19603;
constexpr std::uint32_t LEAD_ITEM = 5718;
constexpr std::uint32_t LEAD_DROP = 5719;
constexpr std::uint32_t PATIENT = 17551;

QuestGather Gather()
{
    QuestGather in;
    QuestRecord dead = Quest(Q_DEAD);
    dead.objectives.push_back(Objective(ObjectiveKind::Kill, SHAMAN, 1, 0));
    in.quests.push_back(dead);
    in.uses.spells.push_back(Spell(8593, UseTarget::UNIT | UseTarget::DEAD, {{SHAMAN, false, true}}));
    in.uses.items.push_back({Q_DEAD, 6866, 8593, {}});
    in.uses.hits.push_back({SHAMAN, 8593});
    in.targets.push_back({SHAMAN, false, MAP, -2445.0f, -12205.0f, 33.5f});

    QuestRecord credit = Quest(Q_CREDIT);
    credit.objectives.push_back(Objective(ObjectiveKind::Kill, OWLKIN_CREDIT, 6, 0));
    in.quests.push_back(credit);
    in.uses.spells.push_back(Spell(29528, UseTarget::UNIT, {{OWLKIN, false, false}}));
    in.uses.items.push_back({Q_CREDIT, 22962, 29528, {}});
    for (int i = 0; i < 4; ++i)
        in.targets.push_back({OWLKIN, false, MAP, -4508.0f + 6.0f * static_cast<float>(i), -13901.0f, 84.25f});

    QuestRecord event = Quest(Q_EVENT);
    event.event = QuestEvent::Script;
    event.objectives.push_back(Objective(ObjectiveKind::Item, 15920, 1, 0));
    in.quests.push_back(event);
    in.uses.spells.push_back(Spell(19697, UseTarget::UNIT, {{SCORPID, false, false}}));
    in.uses.items.push_back({Q_EVENT, 15920, 19697, {}});
    in.targets.push_back({SCORPID, false, 1, 400.0f, -4700.0f, 21.0f});

    QuestRecord object = Quest(Q_OBJECT);
    object.objectives.push_back(Objective(ObjectiveKind::Item, 5000, 1, 0));
    in.quests.push_back(object);
    in.uses.spells.push_back(Spell(29529, UseTarget::OBJECT, {{PILLAR, true, false}}));
    in.uses.items.push_back({Q_OBJECT, 22955, 29529, {}});
    in.targets.push_back({PILLAR, true, MAP, -4395.0f, -13644.0f, 33.0f});
    in.targets.push_back({PILLAR, false, MAP, 1000.0f, 1000.0f, 5.0f});  // a creature with the object's number

    QuestRecord nospawn = Quest(Q_NOSPAWN);
    nospawn.objectives.push_back(Objective(ObjectiveKind::Kill, GHOST + 1, 1, 0));
    in.quests.push_back(nospawn);
    in.uses.spells.push_back(Spell(29530, UseTarget::UNIT, {{GHOST, false, false}}));
    in.uses.items.push_back({Q_NOSPAWN, 22956, 29530, {}});

    QuestRecord summon = Quest(Q_SUMMON);
    summon.objectives.push_back(Objective(ObjectiveKind::Kill, AQUANTION, 1, 0));
    in.quests.push_back(summon);
    UseSpell altar = Spell(28226, UseTarget::SELF);
    altar.focusId = 50;
    altar.focusObjects = {ALTAR};
    altar.focusYards = 10.0f;
    altar.summons = {AQUANTION};
    in.uses.spells.push_back(altar);
    in.uses.items.push_back({Q_SUMMON, 22675, 28226, {}});
    in.targets.push_back({ALTAR, true, MAP, 7938.0f, -7637.0f, 112.0f});

    QuestRecord both = Quest(Q_BOTH);
    both.event = QuestEvent::Script;
    both.objectives.push_back(Objective(ObjectiveKind::Kill, AQUANTION + 1, 1, 0));
    in.quests.push_back(both);
    UseSpell meat = Spell(16796, UseTarget::SELF);
    meat.focusId = 50;
    meat.focusObjects = {ALTAR};
    meat.focusYards = 10.0f;
    meat.explores = Q_BOTH;
    in.uses.spells.push_back(meat);
    in.uses.items.push_back({Q_BOTH, 12733, 16796, {}});

    QuestRecord kills = Quest(Q_KILL_CREDIT);
    kills.objectives.push_back(Objective(ObjectiveKind::Kill, SOUL_CREDIT, 20, 0));
    kills.objectives.push_back(Objective(ObjectiveKind::Kill, RAIDER, 5, 1));
    in.quests.push_back(kills);
    in.uses.killCredits.push_back({BONECHEWER_2, SOUL_CREDIT});
    in.uses.killCredits.push_back({BONECHEWER, SOUL_CREDIT});
    in.uses.killCredits.push_back({RAIDER, RAIDER});  // a template crediting itself is no source
    for (int i = 0; i < 3; ++i)
        in.targets.push_back({BONECHEWER, false, MAP, -254.0f + 8.0f * static_cast<float>(i), 2744.0f, -28.0f});
    in.targets.push_back({RAIDER, false, MAP, -101.0f, 3075.0f, -1.0f});

    QuestRecord tail = Quest(Q_TAIL);
    tail.event = QuestEvent::Script;
    tail.eventUse.talk = {TalkHow::Select, 3862, 0, 3, SPIRIT};
    in.quests.push_back(tail);
    UseSpell moondust = Spell(18974, UseTarget::SELF);
    moondust.focusId = 15;
    moondust.focusObjects = {MOONKIN_STONE};
    moondust.focusYards = 10.0f;
    moondust.summons = {LUNACLAW};
    in.uses.spells.push_back(moondust);
    in.uses.items.push_back({Q_TAIL, 15208, 18974, {}});
    in.targets.push_back({MOONKIN_STONE, true, 1, 6471.0f, 137.0f, 41.0f});

    QuestRecord told = Quest(Q_TOLD);
    told.objectives.push_back(Objective(ObjectiveKind::Kill, LISTENER, 1, 0));
    told.objectives.back().talk = {TalkHow::Select, 6540, 0, 3, TALKER};
    in.quests.push_back(told);
    in.targets.push_back({LISTENER, false, MAP, 900.0f, 900.0f, 5.0f});
    in.targets.push_back({TALKER, false, MAP, 100.0f, 200.0f, 5.0f});
    for (auto const& [quest, talker] : {std::pair{Q_TOLD_EVENT, TALKER}, std::pair{Q_TOLD_SCENE, TALKER + 1}})
    {
        QuestRecord event = Quest(quest);
        event.event = QuestEvent::Script;
        event.eventUse.talk = {TalkHow::Select, 57018, 0, 3, talker, {{1323, 0}}};
        in.quests.push_back(event);
    }

    in.targets.push_back({LEAD_FOE, false, MAP, 2366.0f, 1795.0f, 1.0f});
    in.targets.push_back({LEAD_LOCK, true, MAP, 700.0f, 700.0f, 1.0f});
    in.sources.tables[static_cast<std::size_t>(SourceKind::Object)].push_back({1, LEAD_ITEM, 0, 100.0f});
    in.sources.tables[static_cast<std::size_t>(SourceKind::Corpse)].push_back({2, LEAD_DROP, 0, 100.0f});
    in.sources.owners.push_back({SourceKind::Object, 1, LEAD_CHEST});
    in.sources.owners.push_back({SourceKind::Corpse, 2, LEAD_FOE});
    in.sources.spawns.push_back({LEAD_CHEST, true, MAP, 1245.0f, 18.0f, 1.0f});
    in.sources.spawns.push_back({LEAD_FOE, false, MAP, 2366.0f, 1795.0f, 1.0f});
    // The use's object is `object`: a focus, or a lock that the item opens
    auto const leads = [&in](std::uint32_t id, QuestObjective const& goal, std::uint32_t object, bool lock)
    {
        QuestRecord quest = Quest(id);
        quest.objectives.push_back(goal);
        in.quests.push_back(quest);
        UseSpell spell = Spell(70000 + id, lock ? UseTarget::OBJECT : UseTarget::SELF);
        if (!lock)
        {
            spell.focusId = 60;
            spell.focusObjects = {object};
            spell.focusYards = 10.0f;
        }
        in.uses.spells.push_back(spell);
        in.uses.items.push_back(
            {id, 80000 + id, 70000 + id, lock ? std::vector<std::uint32_t>{object} : std::vector<std::uint32_t>{}});
    };
    leads(Q_LEADS_NOWHERE, Objective(ObjectiveKind::Kill, LEAD_FOE, 1, 0), LEAD_LOCK + 1, false);
    leads(Q_LEADS_CHEST, Objective(ObjectiveKind::Item, LEAD_ITEM, 1, 0), ALTAR, false);
    leads(Q_LEADS_MANY, Objective(ObjectiveKind::Kill, LEAD_FOE, 50, 0), ALTAR, false);
    leads(Q_LEADS_EVENT, Objective(ObjectiveKind::Kill, LEAD_FOE, 50, 0), ALTAR, false);
    in.uses.spells.back().explores = Q_LEADS_EVENT;
    in.quests.back().event = QuestEvent::Script;
    in.targets.push_back({LEAD_CHEST, true, MAP, 1245.0f, 18.0f, 1.0f});
    leads(Q_KEY_CAGES, Objective(ObjectiveKind::Kill, LEAD_FOE, 50, 0), LEAD_LOCK, true);
    leads(Q_KEY_CHEST, Objective(ObjectiveKind::Item, LEAD_ITEM, 1, 0), LEAD_CHEST, true);
    leads(Q_LEADS_ONE, Objective(ObjectiveKind::Kill, LEAD_FOE, 1, 0), ALTAR, false);
    leads(Q_LEADS_DROP, Objective(ObjectiveKind::Item, LEAD_DROP, 1, 0), ALTAR, false);

    QuestRecord patient = Quest(Q_CLASS_SPELLS);
    patient.classMask = 16;
    patient.objectives.push_back(Objective(ObjectiveKind::Kill, PATIENT, 1, 0));
    in.quests.push_back(patient);
    in.targets.push_back({PATIENT, false, MAP, -4121.0f, -12789.0f, 1.0f});
    for (std::uint32_t const id : {139u, 2050u})
    {
        in.uses.spells.push_back(Spell(id, UseTarget::UNIT));
        in.uses.spells.back().classFamily = true;
        in.uses.hits.push_back({PATIENT, id});
    }
    return in;
}

QuestPlaces::Skip const NO_SKIP{};

template <typename Open>
Step StepOf(QuestRecord const& quest, Open open, std::vector<PlaceKey> const& tried, float x = 0.0f, float y = 0.0f,
            std::uint32_t mapId = MAP)
{
    return Next(
        quest, LogState{true, false}, open, mapId, x, y, ALLIANCE, [](std::uint16_t, std::uint16_t) { return true; },
        tried, NO_SKIP, [](std::vector<Candidate> const&) { return -1; });
}

using WorkFn = std::function<Work(QuestObjective const&)>;
using VerdictFn = std::function<UseAct(UseSeen const&)>;
using RefusalFn = std::function<Refusal(ItemUse::Cause, std::uint8_t)>;
using RowFn = std::function<std::string(ItemUse::Outcome, ItemUse::Cause)>;
using HoldFn = std::function<bool(bool, bool, bool)>;
using PassFn = std::function<bool(UseBrings, std::uint32_t, std::uint32_t)>;
using ChainFn = std::function<bool(QuestObjective const&)>;
using EntriesFn = std::function<std::vector<std::uint32_t>(QuestObjective const&)>;
using StallFn = std::function<bool(QuestRecord const&, std::vector<PlaceKey> const&, PlaceKey)>;
using AwaitFn = std::function<bool(QuestObjective const&, std::uint32_t)>;
using SightFn = std::function<Refusal(ItemUse::Cause, std::uint8_t, bool, std::uint8_t)>;
using LeftSet = std::array<std::uint64_t, LEFT_TARGETS>;
using LeaveFn = std::function<void(LeftSet&, std::uint8_t&, std::uint64_t)>;
using LastingFn = std::function<bool(ItemUse::Cause, std::uint8_t&)>;

struct Impl
{
    WorkFn work;
    VerdictFn verdict;
    RefusalFn after;
    RowFn row;
    HoldFn hold;
    StallFn stall;
    PassFn passes;
    ChainFn chains;
    EntriesFn entries;
    ChainFn talks;
    AwaitFn awaits;
    SightFn sight;
    LeaveFn leave;
    LastingFn lasting;
};

bool RealStall(QuestRecord const& quest, std::vector<PlaceKey> const& tried, PlaceKey key)
{
    return PlaceStallTries(quest, MAP, ALLIANCE, [](std::uint16_t, std::uint16_t) { return true; }, tried, key);
}

Impl const REAL{[](QuestObjective const& objective) { return WorkOf(objective); },
                UseVerdict,
                AfterRefusal,
                UseRowWord,
                HoldsUseChannel,
                RealStall,
                PassesUsed,
                KillsAfterUse,
                KillEntries,
                TalksAfterUse,
                AwaitsBroughtForth,
                AfterUseRefusal,
                [](LeftSet& left, std::uint8_t& next, std::uint64_t id) { Leave(left, next, id); },
                LastingEnds};

QuestObjective WithUse(ObjectiveKind kind, UseHow how, UseKind useKind)
{
    QuestObjective objective = Objective(kind, 1, 1, 0);
    objective.use = how;
    objective.useKind = useKind;
    return objective;
}

// WT35g: the chain "use, then kill": the index says which kill objective's creature the use brings forth; the
// executor kills it when it is there (KillsAfterUse), and does not pass over a target the use turned into it
void Chains(Impl const& impl)
{
    QuestIndex const idx = QuestIndex::Build(Gather());
    QuestRecord const* summon = idx.Find(Q_SUMMON);
    QuestRecord const* credit = idx.Find(Q_CREDIT);
    QuestRecord const* dead = idx.Find(Q_DEAD);
    if (!Check(summon && credit && dead, "the chain quests are indexed"))
        return;
    QuestObjective const& aquantion = summon->objectives[0];
    Check(aquantion.brings == UseBrings::Summon && aquantion.use == UseHow::Item &&
              aquantion.placeFrom == PlaceFrom::UseRule && impl.chains(aquantion),
          "q9174: the altar's use brings the creature forth, placed at the altar; the kill follows the use");
    Step const first = StepOf(*summon, [](std::int32_t) { return true; }, {});
    Check(first.act == Act::Work && first.work == Work::Use && first.objective == 0 && first.area == 0,
          "with no creature there the step is the use at the altar");
    Check(StepOf(*summon, [](std::int32_t) { return true; }, {Key(0, 0)}).act == Act::NoTarget,
          "a use that brought nothing forth at its only place ends no_target");
    Check(credit->objectives[0].brings == UseBrings::Transform && impl.chains(credit->objectives[0]),
          "q9303: the owlkin used on turns into the unspawned credit (left by the kill step while not hostile)");
    Check(dead->objectives[0].brings == UseBrings::Credit && !impl.chains(dead->objectives[0]),
          "a use on the objective's own creature has no kill step");
    QuestObjective item = aquantion;
    item.kind = ObjectiveKind::Item;
    Check(!impl.chains(item), "an item objective has no kill step");
    QuestObjective object = aquantion;
    object.use = UseHow::Object;
    Check(!impl.chains(object), "the object itself used has no kill step");
    Check(impl.passes(UseBrings::Credit, 1200, 1200) && impl.passes(UseBrings::Transform, 1200, 0),
          "a used target that stayed or went is passed over");
    Check(!impl.passes(UseBrings::Transform, 1200, 24782),
          "q55: a target the use turned into the objective's creature is not passed over");
    Check(!impl.passes(UseBrings::Summon, ALTAR, ALTAR) && !impl.passes(UseBrings::Summon, ALTAR, 0),
          "q9174: the summon's anchor serves the next use (three bots, one altar)");
    Check(impl.entries(aquantion) == std::vector<std::uint32_t>{AQUANTION} && !impl.talks(aquantion),
          "q9174: the kill step holds Aquantion; no talk follows");
}

// WT35g part 2: a kill credited by other creatures' kills, and the event chain "use, kill, talk" (q6001)
void Credits(Impl const& impl)
{
    QuestIndex const idx = QuestIndex::Build(Gather());
    QuestRecord const* kills = idx.Find(Q_KILL_CREDIT);
    QuestRecord const* tail = idx.Find(Q_TAIL);
    if (!Check(kills && tail, "the part 2 quests are indexed"))
        return;
    QuestObjective const& souls = kills->objectives[0];
    Check(souls.placeFrom == PlaceFrom::Sources && souls.areas.size() == 1 &&
              souls.seek == std::vector<std::uint32_t>({BONECHEWER, BONECHEWER_2}),
          "q10482: the unspawned credit is placed at the crediting creatures' spawns, both sought");
    Check(impl.work(souls) == Work::Kill &&
              impl.entries(souls) == std::vector<std::uint32_t>({SOUL_CREDIT, BONECHEWER, BONECHEWER_2}),
          "q10482: the kill step holds the credit or any creature whose kill credits it");
    QuestObjective const& raiders = kills->objectives[1];
    Check(raiders.placeFrom == PlaceFrom::Target && raiders.seek.empty() &&
              impl.entries(raiders) == std::vector<std::uint32_t>{RAIDER},
          "a spawned kill target keeps its own place and seeks only itself");
    Step const step = StepOf(*kills, [](std::int32_t slot) { return slot == 0; }, {}, -254.0f, 2744.0f);
    Check(step.act == Act::Work && step.work == Work::Kill && step.objective == 0,
          "the step is the kill at the crediting creatures' camp");
    QuestRecord bare = *kills;
    bare.objectives[0].areas.clear();
    Check(StepOf(bare, [](std::int32_t slot) { return slot == 0; }, {}).act == Act::NoPlace,
          "a credit no spawned creature gives ends no_place");

    // Questing-coverage WQC1: a credit another creature's talk gives is worked where that creature stands
    QuestRecord const* told = idx.Find(Q_TOLD);
    QuestRecord const* toldEvent = idx.Find(Q_TOLD_EVENT);
    QuestRecord const* toldScene = idx.Find(Q_TOLD_SCENE);
    if (!Check(told && toldEvent && toldScene, "the told quests are indexed"))
        return;
    auto const atTalker = [](QuestObjective const& objective)
    { return objective.areas.size() == 1 && objective.areas[0].x == 100.0f && objective.areas[0].y == 200.0f; };
    Check(atTalker(told->objectives[0]) && impl.work(told->objectives[0]) == Work::Talk,
          "a kill credit another creature's talk gives is a talk at that creature, not at the credit's spawn");
    Check(atTalker(toldEvent->eventUse) && impl.work(toldEvent->eventUse) == Work::Talk &&
              ObjectiveCount(*toldEvent) == 1 && toldEvent->refused[0] == 0,
          "an event a talk gives is worked at the talker");
    Check(toldScene->eventUse.talk.how == TalkHow::None && ObjectiveCount(*toldScene) == 0,
          "an event told by a creature without a spawn has no work");

    QuestObjective const& event = tail->eventUse;
    Check(event.use == UseHow::Item && event.brings == UseBrings::Summon &&
              event.seek == std::vector<std::uint32_t>{LUNACLAW} && event.placeFrom == PlaceFrom::UseRule,
          "q6001: the event's use at the stone summons Lunaclaw");
    Check(impl.chains(event) && impl.entries(event) == std::vector<std::uint32_t>{LUNACLAW},
          "q6001: the kill step after the use holds Lunaclaw");
    Check(impl.talks(event) && event.talk.creature == SPIRIT && event.talk.option == 0,
          "q6001: the spirit's option is the chain's last link");
    Step const use = StepOf(*tail, [](std::int32_t) { return true; }, {}, 6471.0f, 137.0f, 1);
    Check(use.act == Act::Work && use.work == Work::Use && use.objective == 0,
          "q6001: with nothing in sight the step is the use at the stone");
    // The use spent the item; Lunaclaw comes up to a minute later: the chain waits, bounded, then ends no_item
    Check(impl.awaits(event, 5000) && impl.awaits(event, BROUGHT_FORTH_WAIT_MS - 1),
          "q6001: a spent item waits for what the use brings forth after the last engage");
    Check(!impl.awaits(event, BROUGHT_FORTH_WAIT_MS) && !impl.awaits(event, 0xFFFFFFFFu),
          "q6001: the wait is bounded; a bot that never engaged ends no_item at once");
    Check(!impl.awaits(WithUse(ObjectiveKind::Kill, UseHow::Item, UseKind::UnitAlive), 0),
          "a use that brings nothing forth ends no_item at once");
    QuestObjective unnamed = event;
    unnamed.talk = {};
    Check(!impl.talks(unnamed), "an event without a named talker has no talk step");
    QuestObjective spent = event;
    spent.use = UseHow::None;
    Check(!impl.chains(spent) && !impl.talks(spent), "no use, no chain");
}

// (a) the rule wins over the kind, as far as part 1 goes
void WorkRows(Impl const& impl)
{
    Check(impl.work(WithUse(ObjectiveKind::Kill, UseHow::Item, UseKind::UnitAlive)) == Work::Use,
          "an item on a living unit is a use");
    Check(impl.work(WithUse(ObjectiveKind::Kill, UseHow::Item, UseKind::UnitDead)) == Work::Use,
          "an item on a dead unit is a use, not a kill");
    Check(impl.work(WithUse(ObjectiveKind::Item, UseHow::Item, UseKind::UnitAlive)) == Work::Use,
          "an item objective done by a use is a use, not unsupported:item");
    Check(impl.work(WithUse(ObjectiveKind::Kill, UseHow::Spell, UseKind::UnitAlive)) == Work::Cast,
          "a class spell rule is a cast");
    Check(impl.work(WithUse(ObjectiveKind::Item, UseHow::Item, UseKind::Object)) == Work::Use,
          "an item on an object is a use, not unsupported:item");
    Check(impl.work(WithUse(ObjectiveKind::Kill, UseHow::Item, UseKind::Object)) == Work::Use,
          "a key on a cage is a use, not a kill of the beast inside");
    Check(impl.work(WithUse(ObjectiveKind::Kill, UseHow::Item, UseKind::Focus)) == Work::Use,
          "an item at a focus is a use");
}

void Capabilities()
{
    Check(CapabilityOf(Work::Use).done && std::string(CapabilityOf(Work::Use).refusal) == "unsupported:use",
          "the use row is done");
    Check(CapabilityOf(Work::Cast).done && std::string(CapabilityOf(Work::Cast).refusal) == "unsupported:cast",
          "the cast row is done");
    QuestObjective const cast = WithUse(ObjectiveKind::Kill, UseHow::Spell, UseKind::UnitAlive);
    Check(!Refuses(cast, WorkOf(cast)), "a cast objective is not refused");
    Check(WorkOf(WithUse(ObjectiveKind::Item, UseHow::Object, UseKind::Object)) == Work::Item,
          "the object itself used keeps the kind's row (WT35g)");
    Check(UsesObject(UseKind::Object) && UsesObject(UseKind::Focus) && !UsesObject(UseKind::UnitAlive) &&
              !UsesObject(UseKind::UnitDead),
          "object and focus rules seek gameobjects, unit rules creatures");
    QuestObjective const plain = Objective(ObjectiveKind::Item, 1, 1, 0);
    Check(WorkOf(plain) == Work::Item && std::string(CapabilityOf(Work::Item).refusal) == "unsupported:item",
          "without a rule an item stays unsupported:item");
    Check(WorkOf(Objective(ObjectiveKind::Kill, 1, 1, 0)) == Work::Kill, "without a rule a kill stays a kill");
}

// (b) the index places the rules' objectives; the step function works them
void IndexPlaces(Impl const& impl)
{
    QuestIndex const idx = QuestIndex::Build(Gather());
    QuestRecord const* dead = idx.Find(Q_DEAD);
    QuestRecord const* credit = idx.Find(Q_CREDIT);
    QuestRecord const* event = idx.Find(Q_EVENT);
    QuestRecord const* object = idx.Find(Q_OBJECT);
    QuestRecord const* nospawn = idx.Find(Q_NOSPAWN);
    if (!Check(dead && credit && event && object && nospawn, "the synthetic quests are indexed"))
        return;

    QuestObjective const& shaman = dead->objectives[0];
    Check(shaman.use == UseHow::Item && shaman.useKind == UseKind::UnitDead, "the shaman's kill is a dead use");
    Check(shaman.placeFrom == PlaceFrom::UseRule && shaman.areas.size() == 1 &&
              std::fabs(shaman.areas[0].z - 33.5f) < 0.01f,
          "the dead use is placed at the shaman's spawn with its height");
    Check(impl.work(shaman) == Work::Use, "the shaman's objective is worked as a use");

    QuestObjective const& owlkin = credit->objectives[0];
    Check(owlkin.use == UseHow::Item && owlkin.placeFrom == PlaceFrom::UseRule && !owlkin.areas.empty() &&
              std::fabs(owlkin.areas[0].z - 84.25f) < 0.01f,
          "a completing rule lands on the credit no spawn places, at the owlkin's spawns");
    Check(impl.work(owlkin) == Work::Use, "the credit objective is worked as a use");

    Check(event->eventUse.use == UseHow::Item && event->eventUse.placeFrom == PlaceFrom::UseRule &&
              event->eventUse.poiIndex == POI_NONE && !event->eventUse.areas.empty(),
          "a completing rule of an event quest is the event's, at the beast's spawn");
    Check(event->objectives[0].use == UseHow::None, "the rod's own counter gets no rule");
    Check(ObjectiveCount(*event) == event->objectives.size() + 1, "the event counts as an objective");

    QuestRecord const* both = idx.Find(Q_BOTH);
    Check(both && both->event == QuestEvent::None && both->objectives[0].use == UseHow::Item &&
              both->objectives[0].brings == UseBrings::Summon,
          "an event the use of an objective gives too needs no work of its own");

    QuestObjective const& pillar = object->objectives[0];
    Check(pillar.use == UseHow::Item && pillar.useKind == UseKind::Object && pillar.placeFrom == PlaceFrom::UseRule &&
              pillar.areas.size() == 1 && std::fabs(pillar.areas[0].x + 4395.0f) < 0.01f,
          "an object rule takes the gameobject's spawns, not the creature with its number");
    Check(impl.work(pillar) == Work::Use, "the object's objective is worked as a use");

    QuestObjective const& ghost = nospawn->objectives[0];
    Check(ghost.use == UseHow::Item && ghost.placeFrom == PlaceFrom::None && ghost.areas.empty(),
          "a rule's entry without a spawn leaves the objective without a place");

    // Steps: the event of the rod quest is worked once the rod's counter is met; the shaman's objective at its spawn
    auto const eventOpen = [](std::int32_t slot) { return slot == POI_NONE; };
    Step const rod = StepOf(*event, eventOpen, {}, 400.0f, -4700.0f, 1);
    Check(rod.act == Act::Work && rod.work == Work::Use && rod.objective == event->objectives.size() && rod.place &&
              std::fabs(rod.place->z - 21.0f) < 0.01f,
          "the event's use is a step at the beast's place");
    QuestRecord noRule = *event;
    noRule.eventUse = QuestObjective{ObjectiveKind::Turnin, 0, 1, POI_NONE, {}};
    Step const refused = StepOf(noRule, eventOpen, {}, 400.0f, -4700.0f, 1);
    Check(refused.act == Act::Refused && refused.work == Work::Event, "an event without a rule stays refused");
    QuestRecord escort = *event;
    escort.event = QuestEvent::Escort;
    Step const walked = StepOf(escort, eventOpen, {}, 400.0f, -4700.0f, 1);
    Check(walked.act == Act::Refused && walked.work == Work::Escort, "an escort stays refused even with a rule");

    auto const open = [](std::int32_t slot) { return slot == 0; };
    Step const first = StepOf(*dead, open, {});
    Check(first.act == Act::Work && first.work == Work::Use && first.place && first.place->z > 33.0f,
          "the shaman's use is a step at its place");
    // (e) resume: a fresh start with the same log and tried places takes the same step
    Check(StepOf(*dead, open, {}) == first, "a fresh start takes the same step");
    std::vector<PlaceKey> const tried{KeyOf(first)};
    Step const after = StepOf(*dead, open, tried);
    Check(after.act == Act::NoTarget && StepOf(*dead, open, tried) == after,
          "the only place tried ends as no_target, again on a fresh start");
}

// WQC15: a use that only leads to its goal takes no goal over that the world holds without it, and each class spell a
// creature takes has its rule
void Leads()
{
    QuestIndex const idx = QuestIndex::Build(Gather());
    auto const goal = [&idx](std::uint32_t id) { return idx.Find(id)->objectives[0]; };
    auto const rules = [&idx](std::uint32_t id)
    {
        auto const [first, last] = idx.uses.RulesFor(id);
        return std::vector<QuestUseRule>(first, last);
    };
    for (std::uint32_t const id : {Q_LEADS_NOWHERE, Q_LEADS_CHEST, Q_LEADS_MANY})
    {
        QuestObjective const own = goal(id);
        std::string const what = "quest " + std::to_string(id) + ": ";
        Check(own.use == UseHow::None && WorkOf(own) != Work::Use, what + "the goal is worked without the use");
        Check(own.placeFrom == (id == Q_LEADS_CHEST ? PlaceFrom::Sources : PlaceFrom::Target) && own.areas.size() == 1,
              what + "the goal keeps its own place");
        Check(rules(id).size() == 1, what + "the rule stays in the table");
    }
    for (std::uint32_t const id : {Q_LEADS_ONE, Q_LEADS_DROP, Q_LEADS_EVENT, Q_KEY_CAGES, Q_KEY_CHEST})
    {
        QuestObjective const own = goal(id);
        Check(own.use == UseHow::Item && own.placeFrom == PlaceFrom::UseRule && WorkOf(own) == Work::Use,
              "quest " + std::to_string(id) + ": the goal is worked by the use, at its object");
    }
    std::vector<QuestUseRule> const spells = rules(Q_CLASS_SPELLS);
    for (std::uint32_t const known : {139u, 2050u})
    {
        UsePick const pick = PickRule(
            spells.begin(), spells.end(), 0, UseKind::UnitAlive, [](std::uint32_t) { return false; },
            [known](std::uint32_t spell) { return spell == known; });
        Check(pick.rule && pick.rule->spellId == known,
              "q9586: a bot casts the spell it knows, " + std::to_string(known));
    }
}

// (c) the verdict at a target
void Verdicts(Impl const& impl)
{
    UseSeen living{true, false, false, false, true, false};
    Check(impl.verdict(living) == UseAct::Use, "a living target in reach is used");
    UseSeen far = living;
    far.inReach = false;
    Check(impl.verdict(far) == UseAct::Walk, "out of reach walks");
    UseSeen wantDead = living;
    wantDead.wantDead = true;
    Check(impl.verdict(wantDead) == UseAct::Skip, "a living target for a dead rule is skipped");
    UseSeen corpse = wantDead;
    corpse.dead = true;
    Check(impl.verdict(corpse) == UseAct::Use, "a dead target for a dead rule is used");
    UseSeen killed = living;
    killed.dead = true;
    Check(impl.verdict(killed) == UseAct::Skip, "a dead target for a living rule is skipped");
    UseSeen gone = living;
    gone.present = false;
    Check(impl.verdict(gone) == UseAct::Skip, "a target gone is skipped");
    UseSeen passedOver = living;
    passedOver.passed = true;
    Check(impl.verdict(passedOver) == UseAct::Skip, "a target passed over is skipped");
    UseSeen taken = living;
    taken.taken = true;
    Check(impl.verdict(taken) == UseAct::Skip, "a target another player's use works on is skipped");
    taken.inReach = false;
    Check(impl.verdict(taken) == UseAct::Skip, "a taken target out of reach is not walked to");
    UseSeen pending = living;
    pending.pending = true;
    Check(impl.verdict(pending) == UseAct::Wait, "a pending use waits, no second request");
    pending.present = false;
    Check(impl.verdict(pending) == UseAct::Wait, "a pending use waits even when its target is out of sight");
    // Questing-coverage: what the bot must fight before the use
    UseSeen prey = wantDead;
    prey.foe = true;
    Check(impl.verdict(prey) == UseAct::Fight, "a living foe for a dead rule is fought");
    prey.inReach = false;
    Check(impl.verdict(prey) == UseAct::Walk, "a living foe for a dead rule is walked to");
    prey.taken = true;
    Check(impl.verdict(prey) == UseAct::Skip, "a foe another player works on is not fought");
    UseSeen strong = living;
    strong.strong = true;
    Check(impl.verdict(strong) == UseAct::Skip, "a target too strong that may not be fought is skipped");
    strong.foe = true;
    Check(impl.verdict(strong) == UseAct::Fight, "a target too strong for the use is fought down");
    strong.strong = false;
    Check(impl.verdict(strong) == UseAct::Use, "a weak target is used, not fought");
    // WQC15: the limit is the spell's own. q12049 asks for 80 %, q11590 for 25 %, q4743 for 10 %, q9383 for the aura
    // state of 20 %
    Check(!TooStrong(80, 7999, 10000) && TooStrong(80, 8000, 10000), "a spell that takes 80 % is used from there");
    Check(!TooStrong(25, 2499, 10000) && TooStrong(25, 2500, 10000), "a spell that takes 25 % is used from there");
    Check(!TooStrong(20, 1999, 10000) && TooStrong(20, 2000, 10000), "the aura state is a limit of 20 %");
    Check(!TooStrong(10, 999, 10000) && TooStrong(10, 1500, 10000), "a spell that takes 10 % waits for 10 %");
    Check(!TooStrong(0, 10000, 10000), "a spell without a limit takes a target at full health");
    Check(TooStrong(20, 200, 1003) && !TooStrong(80, 3000000000u, 4000000000u),
          "the limit is a whole number of health points, as the game counts it, without an overflow");
    UseSeen blocked = living;
    blocked.blocked = true;
    Check(impl.verdict(blocked) == UseAct::Fight, "a creature in the way of the use is fought first");
    blocked.inReach = false;
    Check(impl.verdict(blocked) == UseAct::Walk, "what blocks the use is looked for at the target");
    UseSeen close = living;
    close.close = true;
    Check(impl.verdict(close) == UseAct::Skip, "a target nearer than the spell takes is left for another");
}

// (d) the cause table and its end words
void Causes(Impl const& impl)
{
    for (std::size_t i = 0; i < ItemUse::CAUSE_COUNT; ++i)
    {
        ItemUse::Cause const cause = static_cast<ItemUse::Cause>(i);
        Refusal const refusal = RefusalOf(cause);
        std::string const word(ItemUse::CAUSE_WORDS[i]);
        Check(refusal == Refusal::Retry || refusal == Refusal::PassOver || refusal == Refusal::GiveUp ||
                  refusal == Refusal::Wait,
              "cause " + word + " is classified");
        std::string const end = GiveUpWord(cause);
        Check(cause == ItemUse::Cause::NoItem ? end == NO_ITEM : end == "refused:" + word,
              "cause " + word + " ends as " + end);
        // every retriable cause is passed over within the bound
        std::uint8_t tries = 0;
        Refusal now = impl.after(cause, tries);
        while (now == Refusal::Retry && tries < 50)
            now = impl.after(cause, ++tries);
        Check(refusal != Refusal::Retry || (now == Refusal::PassOver && tries + 1 == USE_RETRIES),
              "cause " + word + " is retried at most " + std::to_string(USE_RETRIES) + " times");
    }
    Check(RefusalOf(ItemUse::Cause::NoItem) == Refusal::GiveUp, "no_item ends the order");
    Check(RefusalOf(ItemUse::Cause::Level) == Refusal::GiveUp, "level ends the order");
    Check(RefusalOf(ItemUse::Cause::BadTarget) == Refusal::PassOver, "a refused target is passed over");
    Check(RefusalOf(ItemUse::Cause::Busy) == Refusal::Retry, "busy is waited for");
    // QT9: a cooldown is waited out at any try count and passes no target over
    bool cooldownWaits = true;
    for (int tries = 0; tries <= 255; ++tries)
    {
        Refusal const waited = impl.after(ItemUse::Cause::NotReady, static_cast<std::uint8_t>(tries));
        cooldownWaits = cooldownWaits && waited == Refusal::Wait;
    }
    Check(cooldownWaits, "a cooldown is waited out, never passed over");
    Check(RefusalOf(ItemUse::Cause::Flight) == Refusal::Retry, "a taxi flight is waited out");
    Check(RefusalOf(ItemUse::Cause::InFight) == Refusal::Retry, "a fight is waited out: the rows follow the causes");
    Check(RefusalOf(static_cast<ItemUse::Cause>(200)) == Refusal::GiveUp, "an unknown cause ends the order");
    Check(AimOf(ItemUse::Shape::Enemy) == UseAim::Unit && AimOf(ItemUse::Shape::Friend) == UseAim::Unit &&
              AimOf(ItemUse::Shape::Self) == UseAim::Self && AimOf(ItemUse::Shape::Ground) == UseAim::Spot &&
              AimOf(ItemUse::Shape::Object) == UseAim::Object && AimOf(ItemUse::Shape::None) == UseAim::Self,
          "the record's shape aims the request");
    std::uint8_t casts = 0;
    while (AfterCast(casts) == Refusal::Retry && casts < 50)
        ++casts;
    Check(casts + 1 == USE_RETRIES, "a refused cast is tried at most " + std::to_string(USE_RETRIES) + " times");
    Check(UseReach(30.0f) == USE_REACH_MAX_YARDS && UseReach(5.0f) == USE_REACH_MIN_YARDS &&
              std::fabs(UseReach(10.0f) - 8.0f) < 0.01f,
          "the walk-in distance stays inside the range");
    // A target over the floor (q10078's marker, 18 yd up)
    Check(UseReach(30.0f, 1.0f) == USE_REACH_MAX_YARDS && UseReach(24.0f, 18.0f) == 22.0f &&
              UseReach(30.0f, 18.0f) == 18.0f + USE_REACH_RISE_YARDS && UseReach(10.0f, 18.0f) == 8.0f,
          "a target that hangs over the floor is used from farther, inside the range");
    Check(UseReach(200.0f, 0.0f, 30.0f) == 30.0f + USE_REACH_RISE_YARDS && UseReach(32.0f, 0.0f, 30.0f) == 30.0f,
          "a spell with a nearest distance is used from beyond it");
}

// One quest_use row per request, at the request: a timed use's row is written when it is asked (its end is the
// framework's ItemUse row), so a use that completes the quest before the next tick still has its row
void Rows(Impl const& impl)
{
    Check(impl.row(ItemUse::Outcome::Used, ItemUse::Cause::None) == "used", "an instant use's row says used");
    Check(impl.row(ItemUse::Outcome::Pending, ItemUse::Cause::None) == "pending",
          "a timed use's row is written at the request: pending");
    for (std::size_t i = 0; i < ItemUse::CAUSE_COUNT; ++i)
    {
        ItemUse::Cause const cause = static_cast<ItemUse::Cause>(i);
        std::string const word(ItemUse::CAUSE_WORDS[i]);
        Check(impl.row(ItemUse::Outcome::Refused, cause) == "refused:" + word, "a refusal's row says refused:" + word);
    }
}

// Part 2: the AI is held through the bot's own pending quest channel, not through another's, not at low health
void Holds(Impl const& impl)
{
    Check(impl.hold(true, true, false), "a pending quest channel holds the fight AI");
    Check(!impl.hold(false, true, false), "a channel that is no quest use does not hold");
    Check(!impl.hold(true, false, false), "no channel (the cast still prepares, or it ended): no hold");
    Check(!impl.hold(true, true, true), "at low health the bot breaks off and fights");
}

// WQL2b note 2: a stalled walk tries a place only while its objective has another untried usable place on the map
void Stalls(Impl const& impl)
{
    QuestRecord quest = Quest(90020);
    QuestObjective objective = Objective(ObjectiveKind::Kill, 1, 1, 0);
    AreaPoint here;
    here.mapId = MAP;
    here.x = 10.0f;
    objective.areas = {here};
    quest.objectives.push_back(objective);
    Check(!impl.stall(quest, {}, Key(0, 0)), "the objective's only place: the walk starts again");
    AreaPoint elsewhere = here;
    elsewhere.mapId = MAP + 1;
    quest.objectives[0].areas.push_back(elsewhere);
    Check(!impl.stall(quest, {}, Key(0, 0)), "a place on another map is none left");
    AreaPoint next = here;
    next.x = 200.0f;
    quest.objectives[0].areas.push_back(next);
    Check(impl.stall(quest, {}, Key(0, 0)), "another place left: the stalled one is tried");
    Check(!impl.stall(quest, {Key(0, 2)}, Key(0, 0)), "the other place tried: the walk starts again");
    quest.objectives.push_back(objective);
    Check(!impl.stall(quest, {Key(0, 2)}, Key(0, 0)), "another objective's place does not count");
}

void Picks()
{
    auto const rule = [](std::uint32_t objective, std::uint32_t item, std::uint32_t spell, UseKind kind)
    {
        QuestUseRule r;
        r.objective = objective;
        r.itemId = item;
        r.spellId = spell;
        r.kind = kind;
        return r;
    };
    std::vector<QuestUseRule> const rules = {rule(USE_COMPLETES_QUEST, 101, 11, UseKind::UnitAlive),
                                             rule(0, 100, 10, UseKind::UnitAlive),
                                             rule(0, 102, 12, UseKind::Object),
                                             rule(0, 103, 0, UseKind::UnitAlive),
                                             rule(1, 0, 20, UseKind::UnitAlive),
                                             rule(1, 0, 21, UseKind::UnitAlive)};
    auto const pick = [&rules](std::uint32_t objective, UseKind kind, std::vector<std::uint32_t> const& held,
                               std::vector<std::uint32_t> const& known)
    {
        return PickRule(
            rules.begin(), rules.end(), objective, kind,
            [&held](std::uint32_t item) { return std::find(held.begin(), held.end(), item) != held.end(); },
            [&known](std::uint32_t spell) { return std::find(known.begin(), known.end(), spell) != known.end(); });
    };
    UsePick const own = pick(0, UseKind::UnitAlive, {100, 101}, {});
    Check(own.rule && own.rule->itemId == 100, "the objective's own rule comes before a completing one");
    UsePick const completes = pick(0, UseKind::UnitAlive, {101}, {});
    Check(completes.rule && completes.rule->itemId == 101, "a completing rule when the own item is not held");
    UsePick const none = pick(0, UseKind::UnitAlive, {103}, {});
    Check(!none.rule && std::string(none.word) == NO_ITEM, "no held item: no_item (the click rule is not an item)");
    UsePick const kind = pick(0, UseKind::Object, {100}, {});
    Check(!kind.rule && std::string(kind.word) == NO_ITEM, "a rule of another kind is not picked");
    UsePick const rank = pick(1, UseKind::UnitAlive, {}, {21});
    Check(rank.rule && rank.rule->spellId == 21, "the known rank of a class spell");
    UsePick const unknown = pick(1, UseKind::UnitAlive, {}, {});
    Check(!unknown.rule && std::string(unknown.word) == NO_ITEM, "the completing item rule's absence is no_item");
    // q7647: the first use at the focus calls the foes, the second gives the goal's item
    std::vector<QuestUseRule> focus = {rule(0, 18746, 23204, UseKind::Focus), rule(0, 18749, 23254, UseKind::Focus)};
    focus[1].credits = true;
    auto const held = [&focus](std::vector<std::uint32_t> const& items)
    {
        return PickRule(
            focus.begin(), focus.end(), 0, UseKind::Focus,
            [&items](std::uint32_t item) { return std::find(items.begin(), items.end(), item) != items.end(); },
            [](std::uint32_t) { return false; });
    };
    Check(held({18746}).rule == &focus[0], "the use that leads on is made while the crediting item is not held");
    Check(held({18746, 18749}).rule == &focus[1], "the use that credits comes before one that only leads on");
    // Questing-coverage: two uses in order at one target
    std::vector<QuestUseRule> steps = {rule(0, 0, 2052, UseKind::UnitAlive), rule(0, 0, 1243, UseKind::UnitAlive)};
    steps[1].step = 1;
    auto const any = [](std::uint32_t) { return true; };
    for (std::uint8_t step = 0; step < 2; ++step)
    {
        UsePick const now = PickRule(steps.begin(), steps.end(), 0, UseKind::UnitAlive, any, any, step);
        Check(now.rule == &steps[step], "the step's own spell");
    }
    Check(HasNextStep(steps.begin(), steps.end(), 0, 0) && !HasNextStep(steps.begin(), steps.end(), 0, 1) &&
              !HasNextStep(steps.begin(), steps.end(), 1, 0),
          "the heal has a step after it, the blessing none");
    Check(HoldMs(0) == USE_HOLD_MS && HoldMs(15000) == 15000, "the script's own time holds the used target longer");
    std::vector<QuestUseRule> const spells = {rule(0, 0, 20, UseKind::UnitAlive)};
    UsePick const noSpell = PickRule(
        spells.begin(), spells.end(), 0, UseKind::UnitAlive, [](std::uint32_t) { return true; },
        [](std::uint32_t) { return false; });
    Check(!noSpell.rule && std::string(noSpell.word) == NO_SPELL, "an unknown class spell: no_spell");
}

// (QS29) a sight refusal at an object: one request per stand point, at most SIGHT_POINTS points, then the object is
// left and not held again in the status, past the passed ring (the 25 spawns of object 181148, every use refused); a
// unit's sight refusal and every other cause at an object as before
void Sights(Impl const& impl)
{
    constexpr std::uint64_t SPAWNS = 25;
    std::array<std::uint64_t, PASSED_TARGETS> ring{};
    std::uint8_t ringNext = 0;
    LeftSet left{};
    std::uint8_t leftNext = 0;
    std::vector<int> holds(SPAWNS + 1, 0);
    int perPoint = 0;
    int points = 0;
    std::uint64_t requests = 0;
    for (int seek = 0; seek < 200; ++seek)
    {
        // the seek: the nearest (lowest id) object the verdict does not skip, as SeekUse with SeeObject
        std::uint64_t held = 0;
        for (std::uint64_t id = 1; id <= SPAWNS && !held; ++id)
        {
            UseSeen seen;
            seen.present = true;
            seen.inReach = true;
            seen.passed = Remembered(ring, id) || Remembered(left, id);
            if (UseVerdict(seen) != UseAct::Skip)
                held = id;
        }
        if (!held)
            break;
        ++holds[held];
        std::uint8_t tries = 0;
        std::uint8_t at = 0;
        int asked = 0;
        for (int ask = 0; ask < 50; ++ask)
        {
            ++requests;
            perPoint = std::max(perPoint, ++asked);
            Refusal const next = impl.sight(ItemUse::Cause::Sight, tries, true, at);
            if (next == Refusal::Repoint)
            {
                ++at;
                asked = 0;
                continue;
            }
            if (next == Refusal::Retry)
            {
                ++tries;
                continue;
            }
            points = std::max(points, at + 1);
            if (next == Refusal::PassOver)
            {
                Remember(ring, ringNext, held);
                impl.leave(left, leftNext, held);
            }
            break;
        }
    }
    Check(perPoint == 1, "a sight-refused object use is asked once per stand point");
    Check(points == SIGHT_POINTS, "an object gets " + std::to_string(SIGHT_POINTS) + " stand points, then it is left");
    Check(std::all_of(holds.begin() + 1, holds.end(), [](int count) { return count == 1; }),
          "a left object is not held again in the status (25 objects past the passed ring of 4)");
    Check(requests == SPAWNS * SIGHT_POINTS, "the sight refusals at a place are bounded: points times objects");
    bool same = true;
    for (std::size_t i = 0; i < ItemUse::CAUSE_COUNT; ++i)
        for (std::uint8_t tries = 0; tries < USE_RETRIES; ++tries)
        {
            ItemUse::Cause const cause = static_cast<ItemUse::Cause>(i);
            same = same && impl.sight(cause, tries, false, 0) == AfterRefusal(cause, tries) &&
                   (cause == ItemUse::Cause::Sight || impl.sight(cause, tries, true, 1) == AfterRefusal(cause, tries));
        }
    Check(same, "a unit's sight refusal and the other causes at an object follow the cause table");
    LeftSet once{};
    std::uint8_t onceNext = 0;
    for (std::uint64_t const id : {7u, 7u, 0u, 9u})
        impl.leave(once, onceNext, id);
    Check(once[0] == 7 && once[1] == 9 && onceNext == 2, "an object is left once; no empty id is kept");
}

// (QT48) a lasting refusal at LASTING_TARGETS targets with no use between ends the order; no other cause counts
void Lasting(Impl const& impl)
{
    std::uint8_t targets = 0;
    for (int target = 1; target < LASTING_TARGETS; ++target)
        Check(!impl.lasting(ItemUse::Cause::Engine, targets), "a lasting refusal passes a target over");
    Check(impl.lasting(ItemUse::Cause::Engine, targets), "the lasting refusal's last target ends the order");

    targets = 0;
    impl.lasting(ItemUse::Cause::Handler, targets);
    impl.lasting(ItemUse::Cause::Engine, targets);
    targets = 0;  // a use between
    Check(!impl.lasting(ItemUse::Cause::Handler, targets), "a use between starts the count again");

    bool others = true;
    for (std::size_t i = 0; i < ItemUse::CAUSE_COUNT; ++i)
    {
        ItemUse::Cause const cause = static_cast<ItemUse::Cause>(i);
        if (cause == ItemUse::Cause::Engine || cause == ItemUse::Cause::Handler)
            continue;
        std::uint8_t count = 0;
        for (int target = 0; target < 10; ++target)
            others = others && !impl.lasting(cause, count) && count == 0;
    }
    Check(others, "the causes that waiting changes never end the order");
}

void RealRules()
{
    WorkRows(REAL);
    Capabilities();
    IndexPlaces(REAL);
    Leads();
    Verdicts(REAL);
    Causes(REAL);
    Rows(REAL);
    Holds(REAL);
    Stalls(REAL);
    Chains(REAL);
    Credits(REAL);
    Sights(REAL);
    Lasting(REAL);
    Picks();
}

// (f) mutants: each breaks one rule; the checks above must see it
void Mutants()
{
    struct Mutant
    {
        char const* name;
        Impl impl;
        std::function<void(Impl const&)> run;
    };
    Impl byKind = REAL;
    byKind.work = [](QuestObjective const& objective)
    {
        QuestObjective plain = objective;
        plain.use = UseHow::None;
        return WorkOf(plain);
    };
    Impl anyLife = REAL;
    anyLife.verdict = [](UseSeen const& seen)
    {
        UseSeen alive = seen;
        alive.dead = alive.wantDead;
        return UseVerdict(alive);
    };
    Impl noWait = REAL;
    noWait.verdict = [](UseSeen const& seen)
    {
        UseSeen now = seen;
        now.pending = false;
        return UseVerdict(now);
    };
    Impl shared = REAL;
    shared.verdict = [](UseSeen const& seen)
    {
        UseSeen free = seen;
        free.taken = false;
        return UseVerdict(free);
    };
    Impl peaceful = REAL;
    peaceful.verdict = [](UseSeen const& seen)
    {
        UseSeen calm = seen;
        calm.strong = calm.blocked = false;
        return UseVerdict(calm);
    };
    Impl unbounded = REAL;
    unbounded.after = [](ItemUse::Cause cause, std::uint8_t) { return RefusalOf(cause); };
    Impl cooldownTries = REAL;
    cooldownTries.after = [](ItemUse::Cause cause, std::uint8_t tries)
    { return AfterRefusal(cause == ItemUse::Cause::NotReady ? ItemUse::Cause::Busy : cause, tries); };
    Impl rowAtEnd = REAL;
    rowAtEnd.row = [](ItemUse::Outcome outcome, ItemUse::Cause cause)
    { return outcome == ItemUse::Outcome::Pending ? std::string() : UseRowWord(outcome, cause); };
    Impl fightsOn = REAL;
    fightsOn.hold = [](bool, bool, bool) { return false; };
    Impl passesTurned = REAL;
    passesTurned.passes = [](UseBrings, std::uint32_t, std::uint32_t) { return true; };
    Impl noChain = REAL;
    noChain.chains = [](QuestObjective const&) { return false; };
    Impl ownOnly = REAL;
    ownOnly.entries = [](QuestObjective const& objective)
    { return objective.kind == ObjectiveKind::Kill ? std::vector<std::uint32_t>{objective.target} : objective.seek; };
    Impl noTalk = REAL;
    noTalk.talks = [](QuestObjective const&) { return false; };
    Impl endsAtOnce = REAL;
    endsAtOnce.awaits = [](QuestObjective const&, std::uint32_t) { return false; };
    Impl waitsOn = REAL;
    waitsOn.awaits = [](QuestObjective const& objective, std::uint32_t)
    { return KillsAfterUse(objective) || TalksAfterUse(objective); };
    Impl sameSpot = REAL;
    sameSpot.sight = [](ItemUse::Cause cause, std::uint8_t tries, bool, std::uint8_t)
    { return AfterRefusal(cause, tries); };
    Impl noLeft = REAL;
    noLeft.leave = [](LeftSet&, std::uint8_t&, std::uint64_t) {};
    Impl unitMoves = REAL;
    unitMoves.sight = [](ItemUse::Cause cause, std::uint8_t tries, bool, std::uint8_t points)
    { return AfterUseRefusal(cause, tries, true, points); };
    Impl stallTries = REAL;
    stallTries.stall = [](QuestRecord const&, std::vector<PlaceKey> const&, PlaceKey) { return true; };
    Impl neverEnds = REAL;
    neverEnds.lasting = [](ItemUse::Cause, std::uint8_t&) { return false; };
    Impl everyCause = REAL;
    everyCause.lasting = [](ItemUse::Cause, std::uint8_t& targets) { return ++targets >= LASTING_TARGETS; };
    std::vector<Mutant> const mutants = {
        {"a lasting refusal never ends the order", neverEnds, [](Impl const& i) { Lasting(i); }},
        {"a waiting cause counted as lasting", everyCause, [](Impl const& i) { Lasting(i); }},
        {"a rule ignored (WorkOf by kind)", byKind, [](Impl const& i) { IndexPlaces(i); }},
        {"a dead rule accepting a living target", anyLife, [](Impl const& i) { Verdicts(i); }},
        {"no pending wait", noWait, [](Impl const& i) { Verdicts(i); }},
        {"another player's target used", shared, [](Impl const& i) { Verdicts(i); }},
        {"a use before its fight", peaceful, [](Impl const& i) { Verdicts(i); }},
        {"unbounded retries", unbounded, [](Impl const& i) { Causes(i); }},
        {"a cooldown counted as a try", cooldownTries, [](Impl const& i) { Causes(i); }},
        {"a timed use's row at its end", rowAtEnd, [](Impl const& i) { Rows(i); }},
        {"a quest channel left to the fight AI", fightsOn, [](Impl const& i) { Holds(i); }},
        {"a stall tries the only place", stallTries, [](Impl const& i) { Stalls(i); }},
        {"a transformed target passed over", passesTurned, [](Impl const& i) { Chains(i); }},
        {"no kill after a summoning use", noChain, [](Impl const& i) { Chains(i); }},
        {"the crediting creatures not sought", ownOnly, [](Impl const& i) { Credits(i); }},
        {"no talk after the event's kill", noTalk, [](Impl const& i) { Credits(i); }},
        {"no kill after the event's use", noChain, [](Impl const& i) { Credits(i); }},
        {"a chain's spent item ends at once", endsAtOnce, [](Impl const& i) { Credits(i); }},
        {"a chain's spent item waits without end", waitsOn, [](Impl const& i) { Credits(i); }},
        {"a sight refusal asked again at the same spot", sameSpot, [](Impl const& i) { Sights(i); }},
        {"a left object held again (no left set)", noLeft, [](Impl const& i) { Sights(i); }},
        {"a unit's sight refusal moves the bot", unitMoves, [](Impl const& i) { Sights(i); }},
    };
    for (Mutant const& mutant : mutants)
    {
        int const before = failed;
        int const passedBefore = passed;
        quiet = true;
        mutant.run(mutant.impl);
        quiet = false;
        bool const caught = failed > before;
        failed = before;
        passed = passedBefore;
        Check(caught, std::string("mutant caught: ") + mutant.name);
    }
}
}  // namespace

int main()
{
    RealRules();
    Mutants();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
