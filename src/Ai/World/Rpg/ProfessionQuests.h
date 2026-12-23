/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PROFESSIONQUESTS_H
#define _PLAYERBOT_PROFESSIONQUESTS_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <unordered_map>
#include <vector>

// Profession coverage WPC7a (WPC.9, WPC.42): the quests that teach a profession's recipe or specialisation, the
// specialisations and their extra items, as rows of the recipe index (RecipeIndex.h). Header-only and free of core
// types; tests/recipe-index-selftest.cpp checks the code the server runs.
namespace Recipes
{
// ---- specialisations ----
// Which specialisations rule each other out and which needs another first. The core has no table of it: its trainers'
// gossip shows no second one of a set, and shows the weapon masters only to a weaponsmith (npc_professions.cpp)
struct SpecialisationRule
{
    std::uint32_t spell{0};
    std::uint32_t parent{0};  // the specialisation it asks for
    std::uint32_t set{0};     // those of one set exclude each other
};

constexpr std::array<SpecialisationRule, 16> SPECIALISATION_RULES = {{
    {9788, 0, 1},      // armorsmith: npc_professions.cpp 663-666
    {9787, 0, 1},      // weaponsmith
    {17040, 9787, 2},  // master hammersmith: 632-635 (HasWeaponSub), 682 (the parent)
    {17041, 9787, 2},  // master axesmith
    {17039, 9787, 2},  // master swordsmith
    {10656, 0, 3},     // dragonscale: 854-857 (HasLeatherSpecialty)
    {10658, 0, 3},     // elemental
    {10660, 0, 3},     // tribal
    {20222, 0, 4},     // goblin engineer: 1134-1148
    {20219, 0, 4},     // gnomish engineer
    {28672, 0, 5},     // transmutation master: 467-470 (HasAlchemySpell)
    {28677, 0, 5},     // elixir master
    {28675, 0, 5},     // potion master
    {26797, 0, 6},     // spellfire: 954-957 (HasTailorSpell)
    {26798, 0, 6},     // mooncloth
    {26801, 0, 6},     // shadoweave
}};

constexpr SpecialisationRule const* SpecialisationRuleOf(std::uint32_t spell)
{
    for (SpecialisationRule const& rule : SPECIALISATION_RULES)
        if (rule.spell == spell)
            return &rule;
    return nullptr;
}

// A specialisation of the index: an ability a trainer row asks for, or one an extra item needs
struct Specialisation
{
    std::uint32_t spell{0};
    std::uint16_t skill{0};
    std::uint32_t parent{0};
    std::vector<std::uint32_t> excludes;
};

inline Specialisation SpecialisationOfRules(std::uint32_t spell, std::uint16_t skill)
{
    Specialisation made{spell, skill, 0, {}};
    SpecialisationRule const* const rule = SpecialisationRuleOf(spell);
    if (!rule)
        return made;
    made.parent = rule->parent;
    for (SpecialisationRule const& other : SPECIALISATION_RULES)
        if (other.set == rule->set && other.spell != spell)
            made.excludes.push_back(other.spell);
    return made;
}

// Whether a crafter can still take it: it has not, knows its parent and none of the others of its set
inline bool OpenTo(Specialisation const& specialisation, std::function<bool(std::uint32_t)> const& knows)
{
    return !knows(specialisation.spell) && (!specialisation.parent || knows(specialisation.parent)) &&
           std::none_of(specialisation.excludes.begin(), specialisation.excludes.end(), knows);
}

// What a craft of the recipe gives a specialist besides (skill_extra_item_template)
struct ExtraItem
{
    std::uint32_t recipe{0};  // the recipe's spell
    std::uint32_t specialisation{0};
    float chance{0.0f};     // percent, rolled again after each extra item
    std::uint32_t most{0};  // extra items at most

    // The extra items of a cast on average. The core rolls the chance again after each one it gives, until a roll
    // fails or it gave the most (Spell::DoCreateItem)
    [[nodiscard]] double Mean() const
    {
        double const again = std::clamp(static_cast<double>(chance) / 100.0, 0.0, 1.0);
        double mean = 0.0;
        double reached = 1.0;
        for (std::uint32_t extra = 0; extra < most && reached > 0.0; ++extra)
            mean += reached *= again;
        return mean;
    }
};

// ---- quests ----
constexpr std::uint8_t SIDE_ALLIANCE = 1;
constexpr std::uint8_t SIDE_HORDE = 2;
constexpr std::uint8_t BOTH_SIDES = SIDE_ALLIANCE | SIDE_HORDE;
constexpr std::uint32_t ALLIANCE_RACES = 1101;  // the playable races' bits (race - 1)
constexpr std::uint32_t HORDE_RACES = 690;

constexpr std::uint8_t SidesOfRaces(std::uint32_t races)
{
    if (!races)
        return BOTH_SIDES;
    return static_cast<std::uint8_t>((races & ALLIANCE_RACES ? SIDE_ALLIANCE : 0) |
                                     (races & HORDE_RACES ? SIDE_HORDE : 0));
}

// Why a quest is no way to learn
enum class QuestOut : std::uint8_t
{
    None,  // it is one
    Daily,
    Repeatable,
    Seasonal,
    Raid,
    Dungeon,           // by its type, or a dungeon finder reward
    NoStarter,         // nothing a bot can visit begins it
    DungeonObjective,  // its work or its hand-in stands in a dungeon (the quest index's marks)
    NoWay,             // its earlier quests are open to no side
    Count
};
constexpr std::size_t QUEST_OUTS = static_cast<std::size_t>(QuestOut::Count);
constexpr std::array<char const*, QUEST_OUTS> QUEST_OUT_WORDS = {
    "open", "daily", "repeatable", "seasonal", "raid", "dungeon", "no starter", "dungeon objective", "no way"};

struct QuestTraits
{
    std::uint32_t type{0};  // quest_template.QuestInfoID
    bool daily{false};      // or weekly, or monthly
    bool repeatable{false};
    bool seasonal{false};
    bool dungeonFinder{false};
    bool starter{false};
};

constexpr QuestOut QuestOutOf(QuestTraits const& traits)
{
    if (traits.daily)
        return QuestOut::Daily;
    if (traits.repeatable)
        return QuestOut::Repeatable;
    if (traits.seasonal)
        return QuestOut::Seasonal;
    if (traits.type == 62 || traits.type == 88 || traits.type == 89)
        return QuestOut::Raid;
    if (traits.type == 81 || traits.type == 85 || traits.dungeonFinder)
        return QuestOut::Dungeon;
    return traits.starter ? QuestOut::None : QuestOut::NoStarter;
}

struct QuestAsk
{
    std::uint32_t item{0};
    std::uint32_t count{0};
    bool given{false};  // the taking gives it (its start item) or an earlier quest's reward does
};

struct QuestTeach
{
    std::uint32_t spell{0};  // the recipe or the specialisation
    std::uint32_t item{0};   // the recipe item that teaches it; 0: the reward spell does
    bool choice{false};      // one of the rewards the player picks from
};

// A quest that teaches (teaches is not empty), or one that must come before such a quest
struct QuestSource
{
    std::uint32_t quest{0};
    QuestOut out{QuestOut::None};
    std::uint8_t sides{0};     // SIDE_*: who can do it and an earlier quest of every step before it (FinishQuests)
    std::uint32_t races{0};    // its own, 0: any
    std::uint32_t classes{0};  // 0: any
    std::uint32_t minLevel{0};
    std::uint16_t skill{0};  // the skill line it asks for, 0: none
    std::uint32_t points{0};
    std::uint32_t standingFaction{0};
    std::int32_t standing{0};  // the least reputation value
    std::int32_t group{0};     // its exclusive group: below 0 all of them come before the next quest
    // One of them opens it: above 0 rewarded, below 0 in the log (the core's prevQuests); empty: open at once
    std::vector<std::int32_t> before;
    std::vector<QuestAsk> asks;
    std::vector<QuestTeach> teaches;

    // Whether a bot can learn by it
    [[nodiscard]] bool Open() const { return out == QuestOut::None && !teaches.empty(); }
};

// The sides of every row by its whole chain: its own races, and a side on which one of its earlier quests can be done
// (with its whole group where the group asks for all). An earlier quest may be a daily or a repeatable one; one left
// out for another reason, one without a row and a circle give no side. A teaching quest without a side has no way.
// Ends with the least set of sides that holds: they start empty and only grow
inline void FinishQuests(std::vector<QuestSource>& quests)
{
    std::sort(quests.begin(), quests.end(),
              [](QuestSource const& a, QuestSource const& b) { return a.quest < b.quest; });
    std::unordered_map<std::uint32_t, std::size_t> at;
    std::unordered_map<std::int32_t, std::vector<std::size_t>> groups;
    for (std::size_t i = 0; i < quests.size(); ++i)
    {
        QuestSource& quest = quests[i];
        quest.sides = 0;
        // the core names an earlier quest twice where both ends of the link say it (3639)
        std::vector<std::int32_t> earlier;
        for (std::int32_t const before : quest.before)
            if (std::find(earlier.begin(), earlier.end(), before) == earlier.end())
                earlier.push_back(before);
        quest.before = std::move(earlier);
        if (quest.out == QuestOut::NoWay)
            quest.out = QuestOut::None;
        at[quest.quest] = i;
        if (quest.group < 0)
            groups[quest.group].push_back(i);
    }
    auto const doable = [](QuestSource const& quest)
    { return quest.out == QuestOut::None || quest.out == QuestOut::Daily || quest.out == QuestOut::Repeatable; };
    bool grown = true;
    while (grown)
    {
        grown = false;
        for (QuestSource& quest : quests)
        {
            std::uint8_t reached = quest.before.empty() ? BOTH_SIDES : 0;
            for (std::int32_t const before : quest.before)
            {
                auto const found = at.find(static_cast<std::uint32_t>(std::abs(before)));
                if (found == at.end())
                    continue;
                std::uint8_t sides = quests[found->second].sides;
                if (before > 0 && quests[found->second].group < 0)
                    for (std::size_t const member : groups[quests[found->second].group])
                        sides &= quests[member].sides;
                reached |= sides;
            }
            std::uint8_t const sides = doable(quest) ? reached & SidesOfRaces(quest.races) : 0;
            if (sides != quest.sides)
            {
                quest.sides = sides;
                grown = true;
            }
        }
    }
    for (QuestSource& quest : quests)
        if (quest.Open() && !quest.sides)
            quest.out = QuestOut::NoWay;
}
}  // namespace Recipes

#endif
