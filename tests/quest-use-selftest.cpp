/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Quest items and spells (upkeep plan WU20b): the census cases from the world DB as synthetic gathers, then a seeded
// search over random gathers for the invariant (K1-K3). Standalone:
//   clang-cl /std:c++20 /EHsc /W4 /I src/Ai/World/Rpg tests/quest-use-selftest.cpp

#include <cstdio>
#include <random>
#include <string>
#include <vector>

#include "QuestUseRules.h"

using namespace Planner;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::printf("FAIL: %s\n", what.c_str());
    }
}

UseSpell Spell(std::uint32_t id, std::uint8_t targets, std::vector<UseEntry> named = {}, std::uint32_t focus = 0,
               std::vector<std::uint32_t> focusObjects = {})
{
    UseSpell spell;
    spell.spellId = id;
    spell.targets = targets;
    spell.rangeYards = 30.0f;
    spell.named = std::move(named);
    spell.focusId = focus;
    spell.focusObjects = std::move(focusObjects);
    spell.focusYards = focus ? 10.0f : 0.0f;
    return spell;
}

UseQuest Quest(std::uint32_t id, std::vector<std::pair<UseGoalKind, std::uint32_t>> goals, std::uint32_t classMask = 0)
{
    return {id, classMask, std::move(goals), 0, false};
}

std::vector<QuestUseRule> RulesOf(QuestUseTable const& table, std::uint32_t questId)
{
    auto const [first, last] = table.RulesFor(questId);
    return {first, last};
}

void CensusCases()
{
    QuestUseGather gather;
    std::vector<UseQuest> quests;
    // Taming rod 15920 (spell 19697) names beast 3126 through source type 17, condition 31; the rod is the counter
    gather.spells.push_back(Spell(19697, UseTarget::UNIT, {{3126, false, false}}));
    gather.items.push_back({6082, 15920, 19697, {}});
    quests.push_back(Quest(6082, {{UseGoalKind::Item, 15920}}, 4));
    // Symbol of Life (8593) on the dead Young Furbolg Shaman 17542: types 13 (31) and 17 (29), plus two other quests'
    // creatures; 17542 reacts to it (event 8)
    gather.spells.push_back(Spell(8593, UseTarget::UNIT | UseTarget::DEAD,
                                  {{6172, false, true}, {6177, false, true}, {17542, false, true}}));
    gather.items.push_back({9600, 6866, 8593, {}});
    gather.hits.push_back({17542, 8593});
    quests.push_back(Quest(9600, {{UseGoalKind::Kill, 17542}}, 2));
    // Runes of Summoning (9221) name nothing: the summoning circle comes from the spell focus 43
    gather.spells.push_back(Spell(9221, UseTarget::SELF, {}, 43, {37097}));
    gather.items.push_back({1471, 6284, 9221, {}});
    quests.push_back(Quest(1471, {{UseGoalKind::Kill, 5676}, {UseGoalKind::Item, 6284}}, 256));
    // Ravager Cage Key (30767) opens the cage whose lock takes the key
    gather.spells.push_back(Spell(30767, UseTarget::OBJECT));
    gather.items.push_back({9375, 23925, 30767, {181849}});
    quests.push_back(Quest(9375, {}));
    // Redemption: the Filled Shimmering Vessel (31225) on Blood Knight Stillblade 17768 (type 13; event 8)
    gather.spells.push_back(Spell(31225, UseTarget::UNIT | UseTarget::DEAD, {{17768, false, true}}));
    gather.items.push_back({9685, 24184, 31225, {}});
    gather.hits.push_back({17768, 31225});
    quests.push_back(Quest(9685, {{UseGoalKind::Kill, 17768}}, 2));
    // A class spell a creature reacts to, without an item: kept for a class quest, not for an open one
    UseSpell redemption = Spell(7328, UseTarget::UNIT | UseTarget::DEAD);
    redemption.requiresDead = true;
    redemption.classFamily = true;
    gather.spells.push_back(redemption);
    gather.hits.push_back({90100, 7328});
    quests.push_back(Quest(90001, {{UseGoalKind::Kill, 90100}}, 2));
    quests.push_back(Quest(90002, {{UseGoalKind::Kill, 90100}}, 0));
    // The Flask of Purest Water (9509) has no on-use spell: nothing is gathered for it
    quests.push_back(Quest(9509, {{UseGoalKind::Item, 23752}}, 64));
    // Fel Fire (23054) at Kroshius' Remains (focus 1243): Kroshius drops the core the quest counts
    gather.spells.push_back(Spell(23054, UseTarget::SELF, {}, 1243, {179677}));
    gather.items.push_back({7603, 18626, 23054, {}});
    quests.push_back(Quest(7603, {{UseGoalKind::Item, 18625}}, 256));
    // Cenarion Moondust (18974) at the Moonkin Stone (focus 943); the quest has no counter
    gather.spells.push_back(Spell(18974, UseTarget::SELF, {}, 943, {177525}));
    gather.items.push_back({6001, 15208, 18974, {}});
    quests.push_back(Quest(6001, {}, 1024));
    // 1819: the Mausoleum Trigger's action list summons Ulag the Cleaver
    gather.creators.push_back({104593, 6390});
    quests.push_back(Quest(1819, {{UseGoalKind::Kill, 6390}}, 1));
    // No source item, and a source item whose spell names nothing
    quests.push_back(Quest(90003, {{UseGoalKind::Kill, 123}}));
    gather.spells.push_back(Spell(90200, UseTarget::UNIT));
    gather.items.push_back({90004, 90201, 90200, {}});
    quests.push_back(Quest(90004, {{UseGoalKind::Kill, 124}}));

    // Questing-coverage WQC1: one item for several objectives. The Flash Bomb-like 90301 is named for two creatures
    // that react to it and for a third the quest does not count (q9066); 90311 for two objects; the second item of
    // 90032 has the first item's further objective as its own
    gather.spells.push_back(Spell(90301, UseTarget::UNIT, {{701, false, false}, {799, false, false}}, 1467, {186464}));
    gather.items.push_back({90030, 90300, 90301, {}});
    gather.hits.push_back({702, 90301});
    quests.push_back(Quest(90030, {{UseGoalKind::Kill, 700}, {UseGoalKind::Kill, 701}, {UseGoalKind::Kill, 702}}));
    gather.spells.push_back(Spell(90311, UseTarget::OBJECT, {{711, true, false}, {712, true, false}}));
    gather.items.push_back({90031, 90310, 90311, {}});
    quests.push_back(Quest(90031, {{UseGoalKind::Object, 711}, {UseGoalKind::Object, 712}}));
    gather.spells.push_back(Spell(90321, UseTarget::UNIT, {{721, false, false}, {722, false, false}}));
    gather.spells.push_back(Spell(90322, UseTarget::UNIT, {{722, false, false}}));
    gather.items.push_back({90032, 90320, 90321, {}});
    gather.items.push_back({90032, 90323, 90322, {}});
    quests.push_back(Quest(90032, {{UseGoalKind::Kill, 721}, {UseGoalKind::Kill, 722}}));

    QuestUseTable const table = QuestUseTable::Build(gather, quests);
    auto const targets = [&table](std::uint32_t quest)
    {
        std::string found;
        for (QuestUseRule const& rule : RulesOf(table, quest))
        {
            found += std::to_string(rule.objective) + ":" + std::to_string(rule.itemId);
            for (std::uint32_t const entry : rule.entries)
                found += "/" + std::to_string(entry);
            found += " ";
        }
        return found;
    };
    Check(targets(90030) == "1:90300/701 2:90300/702 ",
          "one item on two creatures: a rule per objective, none for the creature it is not named for, got " +
              targets(90030));
    Check(RulesOf(table, 90030).front().rangeYards == 6.0f, "a target's spell with a focus is cast well inside it");
    Check(targets(90031) == "0:90310/711 1:90310/712 ", "one item on two objects, got " + targets(90031));
    Check(targets(90032) == "0:90320/721 1:90323/722 ",
          "an objective another item has as its own keeps that item, got " + targets(90032));
    Check(table.Violations().empty(), "the rules of one item on several targets break no invariant");
    auto const one = [&table](std::uint32_t quest, char const* name) -> QuestUseRule
    {
        std::vector<QuestUseRule> const found = RulesOf(table, quest);
        Check(found.size() == 1, std::string(name) + ": one rule, got " + std::to_string(found.size()));
        return found.empty() ? QuestUseRule{} : found.front();
    };

    QuestUseRule rule = one(6082, "taming rod");
    Check(rule.kind == UseKind::UnitAlive && rule.entries == std::vector<std::uint32_t>{3126} && rule.itemId == 15920 &&
              rule.objective == USE_COMPLETES_QUEST && !rule.mustBeDead,
          "taming rod 15920 on the living beast 3126, completing the quest");
    rule = one(9600, "symbol of life");
    Check(rule.kind == UseKind::UnitDead && rule.entries == std::vector<std::uint32_t>{17542} && rule.objective == 0 &&
              rule.mustBeDead && rule.spellId == 8593,
          "Symbol of Life on the dead 17542 only (the other quests' creatures dropped), the kill counter");
    rule = one(1471, "runes of summoning");
    Check(rule.kind == UseKind::Focus && rule.entries == std::vector<std::uint32_t>{37097} && rule.standAtFocus &&
              rule.focusId == 43 && rule.objective == 0 && rule.rangeYards == 10.0f,
          "Runes of Summoning at the summoning circle (focus 43), for the summoned voidwalker");
    rule = one(9375, "ravager cage key");
    Check(rule.rangeYards == 30.0f, "a spell without a focus keeps its range");
    Check(rule.kind == UseKind::Object && rule.entries == std::vector<std::uint32_t>{181849} && rule.itemId == 23925,
          "Ravager Cage Key at the cage it unlocks");
    rule = one(9685, "redemption");
    Check(rule.kind == UseKind::UnitDead && rule.entries == std::vector<std::uint32_t>{17768} && rule.objective == 0 &&
              rule.itemId == 24184 && !rule.classSpell,
          "the vessel's Redemption spell on Blood Knight Stillblade 17768");
    rule = one(90001, "class spell");
    Check(rule.classSpell && rule.itemId == 0 && rule.spellId == 7328 && rule.kind == UseKind::UnitDead &&
              rule.entries == std::vector<std::uint32_t>{90100},
          "a class quest's creature reacting to a class spell: a class-spell rule");
    Check(RulesOf(table, 90002).empty(), "the same creature in an open quest: no class-spell rule");
    Check(RulesOf(table, 9509).empty(), "the Flask of Purest Water has no on-use spell: no rule");
    rule = one(7603, "fel fire");
    Check(rule.kind == UseKind::Focus && rule.entries == std::vector<std::uint32_t>{179677} && rule.objective == 0,
          "Fel Fire at Kroshius' Remains, for the core Kroshius drops");
    rule = one(6001, "moondust");
    Check(rule.kind == UseKind::Focus && rule.entries == std::vector<std::uint32_t>{177525} &&
              rule.objective == USE_COMPLETES_QUEST,
          "Cenarion Moondust at the Moonkin Stone");
    rule = one(1819, "mausoleum");
    Check(rule.kind == UseKind::Object && rule.spellId == 0 && rule.itemId == 0 &&
              rule.entries == std::vector<std::uint32_t>{104593} && rule.objective == 0,
          "1819: use the Mausoleum Trigger that summons Ulag");
    Check(RulesOf(table, 90003).empty(), "a quest without a source item gets no rule");
    Check(RulesOf(table, 90004).empty() && table.stats.unnamed == 1, "a spell that names nothing: no rule, counted");
    Check(table.stats.violations == 0, "the census table holds the invariant");
    Check(table.stats.quests == 12 && table.stats.byKind[0] == 3 && table.stats.byKind[1] == 3 &&
              table.stats.byKind[2] == 3 && table.stats.byKind[3] == 3,
          "the counts by kind: 3 unit, 3 dead, 3 object, 3 focus");

    // The checker catches broken rules
    QuestUseTable broken = table;
    broken.rules.push_back({9600, 0, 6866, 8593, UseKind::Object, {17542}, 0.0f, false, false, 0, false});
    broken.rules.push_back({90003, 0, 0, 0, UseKind::Object, {}, 0.0f, false, false, 0, false});
    broken.rules.push_back({9685, 0, 6866, 8593, UseKind::UnitDead, {17542}, 0.0f, false, false, 0, false});
    broken.rules.push_back({90002, 0, 0, 7328, UseKind::UnitDead, {90100}, 0.0f, true, false, 0, true});
    broken.rules.push_back({1819, 0, 0, 0, UseKind::Object, {37097}, 0.0f, false, false, 0, false});
    broken.rules.push_back(
        {6082, USE_COMPLETES_QUEST, 15920, 19697, UseKind::UnitAlive, {3127}, 0.0f, false, false, 0, false});
    Check(broken.Violations().size() == 6,
          "six broken rules, six violations, got " + std::to_string(broken.Violations().size()));
}

// Random gathers: every rule holds K1-K3, and a quest whose items name nothing and whose creatures neither react to a
// class spell nor have a creator gets no rule
void Search(std::uint32_t seed, int rounds)
{
    std::mt19937 rng(seed);
    auto const pick = [&rng](std::uint32_t n) { return static_cast<std::uint32_t>(rng() % n); };
    int rules = 0;
    int quests = 0;
    for (int round = 0; round < rounds; ++round)
    {
        QuestUseGather gather;
        std::vector<UseQuest> list;
        std::uint32_t const spells = 1 + pick(12);
        for (std::uint32_t s = 1; s <= spells; ++s)
        {
            UseSpell spell = Spell(s, static_cast<std::uint8_t>(pick(16)));
            spell.classFamily = pick(2) == 0;
            spell.requiresDead = pick(4) == 0;
            if (pick(6) == 0)
                spell.completes = 1 + pick(6);
            if (pick(6) == 0)
                spell.credits.push_back(1 + pick(8));
            if (pick(4) == 0)
                spell.triggers.push_back(1 + pick(spells + 2));
            for (std::uint32_t n = pick(3); n; --n)
                spell.named.push_back({1 + pick(8), pick(3) == 0, pick(3) == 0});
            if (pick(4) == 0)
            {
                spell.focusId = 1 + pick(3);
                if (pick(3))
                    spell.focusObjects.push_back(100 + spell.focusId);
            }
            gather.spells.push_back(spell);
        }
        for (std::uint32_t n = pick(6); n; --n)
            gather.hits.push_back({1 + pick(8), 1 + pick(spells + 2)});
        for (std::uint32_t n = pick(3); n; --n)
            gather.creators.push_back({200 + pick(4), 1 + pick(8)});
        for (std::uint32_t n = pick(4); n; --n)
            gather.hitCredits.push_back({1 + pick(spells + 2), 400 + pick(4), pick(3) == 0, pick(3) == 0, 1 + pick(8)});
        if (pick(4) == 0)
            gather.handUses.push_back(
                {1 + pick(7), pick(9), pick(2) * 60, 900, static_cast<UseKind>(pick(4)), {500 + pick(3)}, 5.0f, 0, 0});
        std::uint32_t const count = 1 + pick(6);
        for (std::uint32_t q = 1; q <= count; ++q)
        {
            UseQuest quest = Quest(q, {}, pick(2) ? 1u << pick(10) : 0u);
            if (pick(2))
                std::tie(quest.giver, quest.giverIsObject) = std::make_pair(600 + pick(3), pick(3) == 0);
            for (std::uint32_t n = pick(4); n; --n)
                quest.goals.push_back({static_cast<UseGoalKind>(pick(4)), 1 + pick(8)});
            for (std::uint32_t n = pick(3); n; --n)
            {
                UseItem item{q, 50 + pick(4), 1 + pick(spells + 1), {}};
                if (pick(4) == 0)
                    item.lockObjects.push_back(300 + pick(2));
                gather.items.push_back(item);
            }
            list.push_back(quest);
        }
        if (pick(5) == 0)
            gather.items.push_back({count + 7, 60, 1, {}});  // an item of a quest the index does not hold
        QuestUseTable const table = QuestUseTable::Build(gather, list);
        std::vector<std::string> const violations = table.Violations();
        if (!violations.empty())
        {
            Check(false,
                  "seed " + std::to_string(seed) + " round " + std::to_string(round) + ": " + violations.front());
            return;
        }
        for (UseQuest const& quest : list)
        {
            bool named = !gather.hitCredits.empty() || !gather.handUses.empty() ||
                         std::any_of(gather.spells.begin(), gather.spells.end(), [&quest](UseSpell const& spell)
                                     { return quest.giver && (spell.completes || !spell.credits.empty()); });
            for (UseItem const& item : gather.items)
                if (item.questId == quest.id)
                    for (UseSpell const& spell : gather.spells)
                        named = named ||
                                (spell.spellId == item.spellId &&
                                 (!spell.named.empty() || !spell.focusObjects.empty() || !item.lockObjects.empty() ||
                                  std::any_of(gather.hits.begin(), gather.hits.end(),
                                              [&spell](SpellHit const& hit) { return hit.spellId == spell.spellId; })));
            for (auto const& [kind, target] : quest.goals)
                for (SpellHit const& hit : gather.hits)
                    named = named || (kind == UseGoalKind::Kill && hit.creature == target);
            for (auto const& [kind, target] : quest.goals)
                for (CreatorObject const& creator : gather.creators)
                    named = named || (kind == UseGoalKind::Kill && creator.creature == target);
            std::vector<QuestUseRule> const found = RulesOf(table, quest.id);
            if (!named && !found.empty())
            {
                Check(false, "seed " + std::to_string(seed) + " round " + std::to_string(round) + ": quest " +
                                 std::to_string(quest.id) + " names no target but has a rule");
                return;
            }
            rules += static_cast<int>(found.size());
            quests += found.empty() ? 0 : 1;
        }
    }
    std::printf("search: seed %u, %d rounds, %d quests with %d rules, no counterexample\n", seed, rounds, quests,
                rules);
    Check(rules > 0, "the search produced rules");
}
}  // namespace

// WT35g: the four facts and the two rule kinds of part 1 (summon, transform), from the shapes of q9174 (an item at
// an altar that summons the objective's creature), q55 (an item whose hit turns its target into the objective's),
// q6124 (a cure: the use credits, a script turns the target), a made item and a kill credit; each with a mutant
void BringsForth()
{
    constexpr std::uint32_t AQUANTION = 16292;
    constexpr std::uint32_t ALTAR = 181157;
    constexpr std::uint32_t BEAST = 16293;
    constexpr std::uint32_t CAGE = 181158;
    constexpr std::uint32_t FEL = 1200;
    constexpr std::uint32_t WEAKENED = 24782;
    QuestUseGather in;
    UseSpell summon = Spell(28226, UseTarget::SELF, {}, 50, {ALTAR});
    summon.summons = {AQUANTION};
    in.spells.push_back(summon);
    in.items.push_back({9174, 22675, 28226, {}});
    in.spells.push_back(Spell(28227, UseTarget::OBJECT));
    in.items.push_back({9175, 22676, 28227, {CAGE}});
    in.creators.push_back({CAGE, BEAST});
    in.spells.push_back(Spell(8913, UseTarget::UNIT));
    in.items.push_back({55, 7297, 8913, {}});
    in.transforms.push_back({FEL, 8913, WEAKENED});
    in.spells.push_back(Spell(8914, UseTarget::UNIT));
    in.items.push_back({56, 7298, 8914, {}});
    in.transforms.push_back({FEL, 9999, WEAKENED + 1});  // another spell's transform: no rule for 56
    UseSpell made = Spell(7000, UseTarget::SELF);
    made.creates = 5001;
    made.reagents = {{4000, 3}, {4001, 1}};
    in.spells.push_back(made);
    in.items.push_back({900, 6000, 7000, {}});
    in.killCredits.push_back({21000, 21161});
    in.killCredits.push_back({21161, 21161});  // its own entry: no fact
    std::vector<UseQuest> const quests = {
        Quest(9174, {{UseGoalKind::Kill, AQUANTION}, {UseGoalKind::Item, 22675}}),
        Quest(9175, {{UseGoalKind::Kill, BEAST}}),
        Quest(55, {{UseGoalKind::Kill, WEAKENED}}),
        Quest(56, {{UseGoalKind::Kill, WEAKENED + 1}}),
        Quest(900, {{UseGoalKind::Item, 5001}}),
        Quest(10482, {{UseGoalKind::Kill, 21161}}),
    };
    QuestUseTable const table = QuestUseTable::Build(in, quests);
    Check(table.Violations().empty(), "the WT35g gather has no violation");

    std::vector<QuestUseRule> const altar = RulesOf(table, 9174);
    Check(altar.size() == 1 && altar[0].kind == UseKind::Focus && altar[0].objective == 0 &&
              altar[0].brings == UseBrings::Summon,
          "q9174: the item at the altar summons the objective's creature (a focus rule that brings it forth)");
    std::vector<QuestUseRule> const cage = RulesOf(table, 9175);
    Check(cage.size() == 1 && cage[0].kind == UseKind::Object && cage[0].objective == 0 &&
              cage[0].brings == UseBrings::Summon,
          "a key on an object whose script summons the objective's creature brings it forth");
    std::vector<QuestUseRule> const fel = RulesOf(table, 55);
    Check(fel.size() == 1 && fel[0].kind == UseKind::UnitAlive && fel[0].entries == std::vector<std::uint32_t>{FEL} &&
              fel[0].objective == 0 && fel[0].brings == UseBrings::Transform,
          "q55: the item is used on the creature its hit turns into the objective's (a transform rule)");
    Check(RulesOf(table, 56).empty(), "a transform by another spell names nothing for the item");
    Check(table.stats.summons == 2 && table.stats.transforms == 1, "the stats count the summon and transform rules");

    auto const has = [&table](std::uint32_t quest, FactKind kind, std::uint32_t entry, std::uint32_t via)
    {
        for (UseFact const& fact : table.FactsOf(quest))
            if (fact.kind == kind && fact.entry == entry && fact.via == via)
                return true;
        return false;
    };
    Check(has(9174, FactKind::Summon, AQUANTION, 22675), "the summon fact names the item");
    Check(has(9175, FactKind::Summon, BEAST, CAGE), "the summon fact names the object");
    Check(has(55, FactKind::Transform, FEL, 7297), "the transform fact names the creature used on");
    Check(has(900, FactKind::Made, 5001, 6000) && table.FactsOf(900).front().reagents.size() == 2,
          "the made fact names the carrier item and its reagents");
    Check(has(10482, FactKind::Credit, 21000, 0) && table.FactsOf(10482).size() == 1,
          "the credit fact names the creature whose kill credits the objective, not the entry itself");
    Check(table.FactsOf(56).empty(), "no fact for another spell's transform");

    // BringsFor: a rule's word wins, else a use whose targets are not the unspawned objective's creature brings it
    QuestUseRule plain;
    plain.kind = UseKind::UnitAlive;
    plain.entries = {16518};
    Check(BringsFor(plain, 16534, false) == UseBrings::Transform, "q9303: the owlkin used on turns into the credit");
    Check(BringsFor(plain, 16534, true) == UseBrings::Credit, "a spawned objective creature is not brought forth");
    Check(BringsFor(plain, 16518, false) == UseBrings::Credit, "a use on the objective's own creature credits");
    plain.kind = UseKind::Focus;
    Check(BringsFor(plain, 16534, false) == UseBrings::Summon, "a use at an object summons the unspawned creature");
    Check(BringsFor(altar[0], AQUANTION, true) == UseBrings::Summon, "the rule's named summon wins");

    // Mutants: a rule that claims what no fact names is a violation
    for (std::size_t i = 0; i < table.rules.size(); ++i)
    {
        QuestUseTable mutant = table;
        mutant.rules[i].brings = mutant.rules[i].brings == UseBrings::Summon ? UseBrings::Transform : UseBrings::Summon;
        Check(!mutant.Violations().empty(), "mutant caught: rule " + std::to_string(i) + " brings what no fact names");
    }
}

// Questing-coverage: the uses that credit by themselves, one case per source, from the shapes of real quests
void Credits()
{
    QuestUseGather in;
    std::vector<UseQuest> quests;
    auto const giver = [&quests](std::uint32_t entry) { quests.back().giver = entry; };
    // q10427: the hit creatures' scripts credit an unseen counter
    in.spells.push_back(Spell(35771, UseTarget::UNIT));
    in.items.push_back({10427, 29817, 35771, {}});
    in.hitCredits.push_back({35771, 20777, false, false, 20982});
    in.hitCredits.push_back({35771, 20610, false, false, 20982});
    in.hitCredits.push_back({35772, 20611, false, false, 20982});  // another spell's hit
    quests.push_back(Quest(10427, {{UseGoalKind::Kill, 20982}}));
    // q12184: the same where the item's spell wants its target dead
    UseSpell onDead = Spell(48046, UseTarget::UNIT);
    onDead.requiresDead = true;
    in.spells.push_back(onDead);
    in.items.push_back({12184, 37045, 48046, {}});
    in.hitCredits.push_back({48046, 26408, false, false, 26885});
    quests.push_back(Quest(12184, {{UseGoalKind::Kill, 26885}}));
    // The hit is that of a spell the item's spell casts; the target is an object
    UseSpell carrier = Spell(35707, UseTarget::SELF);
    carrier.triggers = {35708};
    in.spells.push_back(carrier);
    in.items.push_back({10422, 29742, 35707, {}});
    in.hitCredits.push_back({35708, 184588, true, false, 20787});
    quests.push_back(Quest(10422, {{UseGoalKind::Kill, 20787}}));
    // q9538: the spell completes the quest and names nothing: beside the giver; without a giver no rule
    UseSpell primer = Spell(30419, UseTarget::SELF);
    primer.completes = 9538;
    in.spells.push_back(primer);
    in.items.push_back({9538, 23818, 30419, {}});
    in.items.push_back({9539, 23818, 30419, {}});
    quests.push_back(Quest(9538, {}));
    giver(17232);
    quests.push_back(Quest(9539, {}));
    giver(17232);
    // q9666: the banner on the slain lord completes the quest; his kill goal stays a kill
    // (the spell takes no unit: it asks for his corpse within 5 yd)
    UseSpell banner = Spell(30988, UseTarget::SELF, {{17701, false, true}});
    banner.completes = 9666;
    banner.nearYards = 5.0f;
    in.spells.push_back(banner);
    in.items.push_back({9666, 24084, 30988, {}});
    quests.push_back(Quest(9666, {{UseGoalKind::Kill, 17701}}));
    // q9931: the banner on any slain ogre; its event script credits a marker nobody kills
    UseSpell ogres = Spell(32314, UseTarget::SELF, {{17138, false, true}, {18064, false, true}});
    ogres.credits = {18393};
    ogres.nearYards = 5.0f;
    in.spells.push_back(ogres);
    in.items.push_back({9931, 25555, 32314, {}});
    quests.push_back(Quest(9931, {{UseGoalKind::Kill, 18393}}));
    // q11145: the cage's key names the prisoner it sets free; it is used on the cage
    in.spells.push_back(Spell(42323, UseTarget::OBJECT | UseTarget::UNIT, {{23720, false, false}}));
    in.items.push_back({11145, 33061, 42323, {186287}});
    quests.push_back(Quest(11145, {{UseGoalKind::Kill, 23720}}));
    // One key on several objects, each a goal of its own, and one object no goal names (q8889, q553)
    in.spells.push_back(Spell(31614, UseTarget::OBJECT));
    in.items.push_back({8889, 24337, 31614, {180916, 180919, 180920, 180999}});
    quests.push_back(
        Quest(8889, {{UseGoalKind::Object, 180916}, {UseGoalKind::Object, 180919}, {UseGoalKind::Object, 180920}}));
    // A creature nearby is the last resort: the spell's focus keeps the rule
    UseSpell brazier = Spell(39999, UseTarget::SELF, {{17702, false, false}}, 1451, {185296});
    brazier.nearYards = 5.0f;
    in.spells.push_back(brazier);
    in.items.push_back({9999, 24085, 39999, {}});
    quests.push_back(Quest(9999, {{UseGoalKind::Kill, 17703}}));
    // A focus whose spell credits a kill goal, with an item goal before it
    UseSpell totem = Spell(39161, UseTarget::SELF, {}, 1450, {185295});
    totem.credits = {22434};
    in.spells.push_back(totem);
    in.items.push_back({10723, 31754, 39161, {}});
    quests.push_back(Quest(10723, {{UseGoalKind::Item, 31752}, {UseGoalKind::Kill, 22434}}));
    // Hand rows: two spells in order at one creature; a row beside a gathered rule for another goal; an event
    in.handUses.push_back({5621, 12429, 0, 2052, UseKind::UnitAlive, {12429}, 30.0f, 3000, 0});
    in.handUses.push_back({5621, 12429, 0, 1243, UseKind::UnitAlive, {12429}, 30.0f, 3000, 1});
    quests.push_back(Quest(5621, {{UseGoalKind::Kill, 12429}}, 16));
    in.spells.push_back(Spell(700, UseTarget::UNIT, {{71, false, false}, {72, false, false}}));
    in.items.push_back({7000, 70, 700, {}});
    in.handUses.push_back({7000, 71, 70, 701, UseKind::UnitAlive, {79}, 5.0f, 0, 0});
    in.handUses.push_back({7000, 0, 70, 702, UseKind::Focus, {78}, 5.0f, 0, 0});
    quests.push_back(Quest(7000, {{UseGoalKind::Kill, 71}, {UseGoalKind::Kill, 72}}));
    in.handUses.push_back({7001, 71, 70, 701, UseKind::UnitAlive, {79}, 5.0f, 0, 0});    // no such quest
    in.handUses.push_back({5621, 1, 0, 2052, UseKind::UnitAlive, {12429}, 5.0f, 0, 0});  // no such goal
    // WQC15: the item names the goal's creature and others whose script credits it. q11593: the goal's own credits too;
    // q6041: it does not; 90040: the same for the item's second goal, and the first is the goal's own creature's
    in.spells.push_back(Spell(45474, UseTarget::UNIT, {{25342, false, true}, {25343, false, true}}));
    in.items.push_back({11593, 34692, 45474, {}});
    in.hitCredits.push_back({45474, 25342, false, true, 25342});
    in.hitCredits.push_back({45474, 25343, false, true, 25342});
    quests.push_back(Quest(11593, {{UseGoalKind::Kill, 25342}}));
    in.spells.push_back(
        Spell(19250, UseTarget::UNIT,
              {{12244, false, false}, {12247, false, false}, {12249, false, false}, {12250, false, false}}));
    in.items.push_back({6041, 15736, 19250, {}});
    in.hitCredits.push_back({19250, 12244, false, false, 12247});
    in.hitCredits.push_back({19250, 12249, false, false, 12247});
    in.hitCredits.push_back({19251, 12250, false, false, 12247});  // another spell's hit
    in.hitCredits.push_back({19250, 12251, false, false, 12247});  // a creature the item's spell does not take
    quests.push_back(Quest(6041, {{UseGoalKind::Kill, 12247}}));
    in.spells.push_back(Spell(90041, UseTarget::UNIT, {{731, false, false}, {732, false, false}, {733, false, false}}));
    in.items.push_back({90040, 90042, 90041, {}});
    in.hitCredits.push_back({90041, 733, false, false, 732});
    quests.push_back(Quest(90040, {{UseGoalKind::Kill, 731}, {UseGoalKind::Kill, 732}}));
    // q9586: the creature takes either class spell
    for (std::uint32_t const id : {2050u, 139u})
    {
        in.spells.push_back(Spell(id, UseTarget::UNIT));
        in.spells.back().classFamily = true;
        in.hits.push_back({17551, id});
    }
    quests.push_back(Quest(9586, {{UseGoalKind::Kill, 17551}}, 16));

    // WQC15: the health limit of a spell, from its conditions and its aura state
    UseSpell weak = Spell(47305, UseTarget::UNIT);
    Check(weak.weakPct == 0, "a spell that asks for no weak target has no limit");
    AskWeak(weak, 80);
    Check(weak.weakPct == 80, "a spell keeps the share of health that its condition asks");
    AskWeak(weak, 20);
    AskWeak(weak, 25);
    Check(weak.weakPct == 20, "of two limits the lower holds");

    QuestUseTable const table = QuestUseTable::Build(in, quests);
    for (std::string const& violation : table.Violations())
        Check(false, violation);
    auto const only = [&table](std::uint32_t quest)
    {
        std::vector<QuestUseRule> const rules = RulesOf(table, quest);
        Check(rules.size() == 1,
              "quest " + std::to_string(quest) + " has one rule, got " + std::to_string(rules.size()));
        return rules.empty() ? QuestUseRule{} : rules.front();
    };
    QuestUseRule rule = only(10427);
    Check(rule.credits && rule.objective == 0 && rule.kind == UseKind::UnitAlive &&
              rule.entries == std::vector<std::uint32_t>{20610, 20777},
          "q10427: used on the creatures whose script credits the counter for this spell");
    Check(BringsFor(rule, 20982, false) == UseBrings::Credit, "q10427: nothing to kill after the use");
    rule = only(12184);
    Check(rule.kind == UseKind::UnitDead && rule.mustBeDead && rule.entries == std::vector<std::uint32_t>{26408},
          "q12184: used on the slain creature");
    rule = only(10422);
    Check(rule.kind == UseKind::Object && rule.entries == std::vector<std::uint32_t>{184588} && rule.spellId == 35707,
          "a hit of the spell the item's spell casts counts, at an object");
    rule = only(9538);
    Check(rule.credits && rule.objective == USE_COMPLETES_QUEST && rule.entries == std::vector<std::uint32_t>{17232} &&
              rule.rangeYards == USE_ANYWHERE_YARDS,
          "q9538: the primer is read beside the giver");
    Check(RulesOf(table, 9539).empty(), "a spell that completes another quest gives this one no rule");
    rule = only(9666);
    Check(rule.objective == USE_COMPLETES_QUEST && rule.kind == UseKind::UnitDead && rule.mustBeDead &&
              rule.entries == std::vector<std::uint32_t>{17701} && rule.rangeYards == 5.0f,
          "q9666: the banner is the event's use, beside the dead lord");
    rule = only(9931);
    Check(rule.objective == 0 && rule.credits && rule.kind == UseKind::UnitDead &&
              rule.entries == std::vector<std::uint32_t>{17138, 18064},
          "q9931: the use on a slain ogre gives the marker's goal");
    rule = only(11145);
    Check(rule.objective == 0 && rule.kind == UseKind::Object && rule.entries == std::vector<std::uint32_t>{186287},
          "q11145: the key is used on the cage, for the prisoner's goal");
    std::vector<QuestUseRule> const keyed = RulesOf(table, 8889);
    Check(keyed.size() == 3 && keyed[0].objective == 0 &&
              keyed[0].entries == std::vector<std::uint32_t>{180916, 180999} && keyed[1].objective == 1 &&
              keyed[1].entries == std::vector<std::uint32_t>{180919} && keyed[2].objective == 2 &&
              keyed[2].entries == std::vector<std::uint32_t>{180920} && keyed[2].kind == UseKind::Object,
          "q8889: each goal's own object is the key's target for it (mutant: every object for the first goal)");
    rule = only(9999);
    Check(rule.kind == UseKind::Focus,
          "a spell with a focus is used at its focus, not at a creature it asks for nearby");
    rule = only(10723);
    Check(rule.objective == 1 && rule.kind == UseKind::Focus && rule.credits,
          "a focus use goes to the goal its spell credits, not to the first item goal");
    rule = only(11593);
    Check(rule.objective == 0 && rule.credits && rule.kind == UseKind::UnitDead &&
              rule.entries == std::vector<std::uint32_t>{25342, 25343},
          "q11593: used on each creature whose script credits the goal");
    rule = only(6041);
    Check(rule.objective == 0 && rule.credits && rule.entries == std::vector<std::uint32_t>{12244, 12249},
          "q6041: used on the creatures that credit the goal, not on the goal's own, which does not");
    std::vector<QuestUseRule> const two = RulesOf(table, 90040);
    Check(two.size() == 2 && !two[0].credits && two[0].entries == std::vector<std::uint32_t>{731} && two[1].credits &&
              two[1].entries == std::vector<std::uint32_t>{733},
          "an item's second goal has its own crediting creatures, the first keeps its creature");
    std::vector<QuestUseRule> const renewed = RulesOf(table, 9586);
    Check(renewed.size() == 2 && renewed[0].spellId == 139 && renewed[1].spellId == 2050 && renewed[1].classSpell &&
              renewed[1].objective == 0,
          "q9586: a rule for each class spell the creature takes");
    std::vector<QuestUseRule> const garments = RulesOf(table, 5621);
    Check(garments.size() == 2 && garments[0].spellId == 2052 && garments[0].step == 0 && garments[1].spellId == 1243 &&
              garments[1].step == 1 && garments[0].waitMs == 3000,
          "q5621: the heal, then the blessing");
    std::vector<QuestUseRule> const mixed = RulesOf(table, 7000);
    Check(mixed.size() == 3 && mixed[0].objective == 0 && mixed[0].spellId == 701 && mixed[1].objective == 1 &&
              mixed[1].spellId == 700 && mixed[2].objective == USE_COMPLETES_QUEST && mixed[2].spellId == 702,
          "a hand row takes its own goal and the event, the gathered names keep the other goal");
    Check(table.stats.handLost == 2, "a row without its quest or goal is counted");

    for (std::size_t i = 0; i < table.rules.size(); ++i)
    {
        if (!table.rules[i].credits)
            continue;
        QuestUseTable mutant = table;
        mutant.rules[i].spellId += 100000;
        Check(!mutant.Violations().empty(), "mutant caught: a credit by another spell, rule " + std::to_string(i));
        mutant = table;
        mutant.rules[i].objective = 7;
        Check(!mutant.Violations().empty(), "mutant caught: a credit of another goal, rule " + std::to_string(i));
    }
}

int main()
{
    CensusCases();
    Credits();
    BringsForth();
    Search(20261114u, 20000);
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
