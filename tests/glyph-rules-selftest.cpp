/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the glyph rules (economy EC62a, src/Ai/Item/GlyphRules.h): every premade spec's list of
// conf/playerbots.conf.dist at every level from 10 to 80, alone and as the main group beside another spec, with empty,
// kept and strange slots, against invariants read from the fixture. Each invariant has a control: a rule with one fault
// it must catch. argv[1] = the module root; --print writes research/economy/reports/EC62-glyphs.md's text.
// Exit code 1 on a failed check.
#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "AuctionRules.h"
#include "CraftedUses.h"
#include "GlyphFixtures.h"
#include "GlyphRules.h"
#include "ItemWorthRules.h"
#include "RecipeIndex.h"

namespace
{
using GlyphFixtures::Spec;
using GlyphRules::Glyph;
using GlyphRules::Group;
using GlyphRules::Slots;
using GlyphRules::SpellMask;
using GlyphRules::Want;

constexpr std::uint32_t FIRST_LEVEL = 10;
constexpr std::uint32_t LAST_LEVEL = 80;
constexpr std::size_t SPEC_COUNT = 63;
constexpr std::size_t CONTROL_STEP = 7;  // a control reads every seventh case: no multiple of the six states of a spec
constexpr std::array<std::uint32_t, 5> PRINT_LEVELS = {15, 30, 50, 70, 80};

int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::cout << "FAIL " << what << "\n";
    }
}

std::string ReadFile(std::string const& path)
{
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

struct Side  // a talent group
{
    std::vector<Glyph> list;
    Slots slots{};
    std::vector<SpellMask> spells;
};

struct Case
{
    std::vector<Side> sides;
    GlyphRules::Bot bot;
    std::uint32_t earn{0};
    std::uint32_t horizon{0};
    std::map<std::uint32_t, std::uint32_t> held;
    std::map<std::uint32_t, std::uint32_t> reference;

    [[nodiscard]] std::uint32_t HeldOf(std::uint32_t item) const
    {
        auto const found = held.find(item);
        return found == held.end() ? 0 : found->second;
    }
    [[nodiscard]] std::uint32_t ReferenceOf(std::uint32_t item) const
    {
        auto const found = reference.find(item);
        return found == reference.end() ? 0 : found->second;
    }
};

using Rule = std::function<std::vector<Want>(Case const&)>;

std::vector<Group> GroupsOf(Case const& input)
{
    std::vector<Group> groups;
    for (Side const& side : input.sides)
        groups.push_back({side.list, side.slots, side.spells});
    return groups;
}

std::vector<Want> TheRule(Case const& input)
{
    return GlyphRules::Wants(
        GroupsOf(input), input.bot, static_cast<float>(input.earn), input.horizon, [&input](std::uint32_t item)
        { return input.HeldOf(item); }, [&input](std::uint32_t item) { return input.ReferenceOf(item); });
}

enum Broken : std::uint8_t
{
    WrongType,
    AboveLevel,
    OtherClass,
    NoSpell,
    NotListed,
    InSlot,
    Carried,
    Twice,
    WrongSlot,
    LineWhenFull,
    PvpBeforeMain,
    MinorFirst,
    UnderReference,
    NotTheBest,
    Unsteady,
    BROKEN_COUNT
};
constexpr std::array<char const*, BROKEN_COUNT> BROKEN_NAMES = {
    "a glyph of the wrong type",
    "a glyph above the bot's level",
    "a glyph of another class",
    "a glyph whose spell the group lacks",
    "a glyph the spec's list does not name",
    "a glyph already in a slot of the group",
    "a glyph the bot carries",
    "two lines for one glyph",
    "a glyph for a closed slot, one that is taken, or a full one beside an empty one",
    "a line though every wanted glyph is in",
    "a line of the PvP group before the main group is done",
    "a minor glyph before a major one",
    "a glyph worth less than its reference value",
    "a glyph while the list has a better one for the slot",
    "another answer to the same input"};

using Verdict = std::array<bool, BROKEN_COUNT>;

// The invariants from the case alone, written from the plan and not with the rule's functions
std::uint32_t OpenOf(std::uint32_t level, bool minor)
{
    return minor ? (level >= 15) + (level >= 50) + (level >= 70) : (level >= 15) + (level >= 30) + (level >= 80);
}

bool SlotOpen(std::uint32_t level, std::uint8_t slot)
{
    std::array<std::uint32_t, 6> const levels = {15, 15, 50, 30, 70, 80};
    return slot < levels.size() && level >= levels[slot];
}

bool HasSpell(Side const& side, Glyph const& glyph)
{
    bool named = false;
    for (std::size_t word = 0; word < 3; ++word)
        for (std::uint32_t bit = 1; bit; bit <<= 1)
            if (glyph.changes.flags[word] & bit)
            {
                named = true;
                for (SpellMask const& spell : side.spells)
                    if (spell.family == glyph.changes.family && spell.flags[word] & bit)
                        return true;
            }
    return !named;
}

bool CanUse(Case const& input, Side const& side, Glyph const& glyph)
{
    return glyph.requiredLevel <= input.bot.level && (glyph.classMask & input.bot.classBit) && HasSpell(side, glyph);
}

bool IsIn(Side const& side, std::uint32_t glyph, std::uint32_t level)
{
    for (std::uint8_t slot = 0; slot < side.slots.size(); ++slot)
        if (SlotOpen(level, slot) && side.slots[slot].glyph == glyph)
            return true;
    return false;
}

// The glyphs the group should have, and of these the ones it lacks and would pay for
std::vector<Glyph> ShouldHave(Case const& input, Side const& side)
{
    std::vector<Glyph> have;
    std::array<std::uint32_t, 2> left = {OpenOf(input.bot.level, false), OpenOf(input.bot.level, true)};
    std::set<std::uint32_t> seen;
    for (Glyph const& glyph : side.list)
        if (CanUse(input, side, glyph) && left[glyph.minor] && seen.insert(glyph.glyph).second)
        {
            --left[glyph.minor];
            have.push_back(glyph);
        }
    return have;
}

std::uint64_t WorthOf(Case const& input, bool minor)
{
    // 2 % and 0.5 % of the minutes, in thousandths
    return (std::uint64_t(input.earn) * 60 * input.horizon * (minor ? 5 : 20) + 500) / 1000;
}

Verdict Judge(Case const& input, Rule const& rule)
{
    Verdict broken{};
    std::vector<Want> const wants = rule(input);
    broken[Unsteady] = rule(input) != wants;
    std::vector<std::vector<Glyph>> lacks;  // per side
    std::map<std::uint32_t, std::uint32_t> held = input.held;
    for (Side const& side : input.sides)
    {
        lacks.emplace_back();
        for (Glyph const& glyph : ShouldHave(input, side))
        {
            if (IsIn(side, glyph.glyph, input.bot.level))
                continue;
            if (held[glyph.item])
                --held[glyph.item];
            else if (input.ReferenceOf(glyph.item) && WorthOf(input, glyph.minor) >= input.ReferenceOf(glyph.item))
                lacks.back().push_back(glyph);
        }
    }
    std::set<std::uint32_t> glyphs;
    std::set<std::uint8_t> slots;
    bool minorSeen = false;
    for (Want const& want : wants)
    {
        if (want.group >= input.sides.size() || want.slot >= GlyphRules::SLOT_COUNT)
        {
            broken[WrongSlot] = true;
            continue;
        }
        Side const& side = input.sides[want.group];
        auto const named = std::find_if(side.list.begin(), side.list.end(),
                                        [&want](Glyph const& glyph) { return glyph.item == want.item; });
        broken[Twice] |= !glyphs.insert(want.glyph).second;
        broken[MinorFirst] |= minorSeen && !want.minor;
        minorSeen |= want.minor;
        broken[InSlot] |= IsIn(side, want.glyph, input.bot.level);
        for (std::size_t group = 0; group < want.group; ++group)
            broken[PvpBeforeMain] |= !lacks[group].empty();
        broken[UnderReference] |= !input.ReferenceOf(want.item) || want.worthCopper < input.ReferenceOf(want.item);
        if (named == side.list.end())
        {
            broken[NotListed] = true;
            continue;
        }
        broken[WrongType] |= named->minor != want.minor || side.slots[want.slot].minor != named->minor;
        broken[AboveLevel] |= named->requiredLevel > input.bot.level;
        broken[OtherClass] |= !(named->classMask & input.bot.classBit);
        broken[NoSpell] |= !HasSpell(side, *named);

        std::vector<Glyph> const should = ShouldHave(input, side);
        auto const isShould = [&should](std::uint32_t glyph)
        { return std::any_of(should.begin(), should.end(), [&](Glyph const& one) { return one.glyph == glyph; }); };
        bool const inTheWay = side.slots[want.slot].glyph != 0;
        bool emptyLeft = false;
        for (std::uint8_t slot = 0; slot < side.slots.size(); ++slot)
            emptyLeft |= SlotOpen(input.bot.level, slot) && side.slots[slot].minor == want.minor &&
                         !side.slots[slot].glyph && !slots.count(slot) &&
                         std::none_of(wants.begin(), wants.end(), [&](Want const& one) { return one.slot == slot; });
        // Empty slots may wait for a glyph that is carried or not worth buying; the case without either is exact
        broken[WrongSlot] |= !SlotOpen(input.bot.level, want.slot) || !slots.insert(want.slot).second ||
                             (inTheWay && isShould(side.slots[want.slot].glyph)) ||
                             (inTheWay && emptyLeft && lacks[want.group].size() == wants.size() && input.held.empty() &&
                              std::all_of(should.begin(), should.end(),
                                          [&](Glyph const& one)
                                          {
                                              return IsIn(side, one.glyph, input.bot.level) ||
                                                     (input.ReferenceOf(one.item) &&
                                                      input.ReferenceOf(one.item) <= WorthOf(input, one.minor));
                                          }));
        broken[NotTheBest] |= !isShould(want.glyph);
        broken[Carried] |= isShould(want.glyph) && !IsIn(side, want.glyph, input.bot.level) &&
                           std::none_of(lacks[want.group].begin(), lacks[want.group].end(),
                                        [&](Glyph const& one) { return one.glyph == want.glyph; }) &&
                           input.HeldOf(want.item) > 0;
        broken[LineWhenFull] |= std::all_of(should.begin(), should.end(),
                                            [&](Glyph const& one) { return IsIn(side, one.glyph, input.bot.level); });
    }
    // The first side that lacks one has a line for each; so a rule that wants nothing fails too
    auto const first = std::find_if(lacks.begin(), lacks.end(), [](auto const& side) { return !side.empty(); });
    broken[NotTheBest] |= wants.size() != (first == lacks.end() ? 0 : first->size());
    return broken;
}

struct World
{
    GlyphFixtures::Data data;
    std::shared_ptr<Recipes::RecipeIndex> index{std::make_shared<Recipes::RecipeIndex>()};
    std::vector<CraftedUses::GlyphMade> made;
    std::map<std::uint32_t, std::uint32_t> reference;
};

World LoadWorld(std::string const& repo)
{
    World world;
    world.data = GlyphFixtures::Load(repo);
    std::string error;
    std::string core;
    std::vector<AuctionRules::ItemInput> inputs;
    Check(Recipes::RecipeIndex::Parse(ReadFile(repo + "/tests/fixtures/recipe-index-dump.txt"), *world.index, error),
          "the recipe index dump parses: " + error);
    Check(
        AuctionRules::ParseInputs(ReadFile(repo + "/tests/fixtures/auction-reference-inputs.txt"), inputs, core, error),
        "the reference inputs parse: " + error);
    AuctionRules::Table const table = AuctionRules::Build(inputs, *world.index);
    world.made = CraftedUses::Glyphs(*world.index, &table);
    for (CraftedUses::GlyphMade const& glyph : world.made)
        world.reference.emplace(glyph.item, glyph.copper);

    Check(CraftedUses::Glyphs(*world.index, nullptr).empty(), "glyphs made: none before the reference table is built");
    std::set<std::uint32_t> uses;
    for (CraftedUses::Good const& good : CraftedUses::Goods(CraftedUses::Rows(*world.index, &table)))
        uses.insert(good.item);
    bool apart = true;
    bool glyphs = true;
    bool levels = true;
    for (CraftedUses::GlyphMade const& glyph : world.made)
    {
        apart &= !uses.count(glyph.item);
        auto const item = world.data.items.find(glyph.item);
        glyphs &= item != world.data.items.end();
        levels &= item != world.data.items.end() && item->second.glyph.requiredLevel == glyph.requiredLevel;
    }
    Check(world.made.size() > 300, "glyphs made: a recipe for " + std::to_string(world.made.size()) + " glyphs");
    Check(glyphs && levels, "glyphs made: every one is a glyph item, at its required level");
    Check(apart, "glyphs made: none is among the use items");
    return world;
}

Side SideOf(World const& world, Spec const& spec, std::uint32_t level, std::uint32_t cap = LAST_LEVEL)
{
    return {world.data.ListOf(spec), world.data.slots, world.data.SpellsOf(spec, level, cap)};
}

Case CaseOf(World const& world, std::vector<Spec> const& specs, std::uint32_t level)
{
    Case input;
    for (Spec const& spec : specs)
        input.sides.push_back(SideOf(world, spec, level));
    WorldTravel::SlotBand const& band = WorldTravel::DEFAULT_SLOT_BANDS[WorldTravel::LevelBand(level)];
    input.bot = {level, 1u << (specs.front().first - 1)};
    input.earn = band.EarnCopperPerMinute;
    input.horizon = band.BagHorizonHours;
    input.reference = world.reference;
    return input;
}

// Every case the exit names: each spec at each level, alone and beside the next spec of its class, in four states of
// the slots and bags, a poor and a rich reference
std::vector<Case> CasesOf(World const& world)
{
    std::vector<Case> cases;
    std::mt19937 random(62);
    std::array<std::vector<std::uint32_t>, 2> strangers;  // by type: the core keeps a glyph out of the other's slots
    for (auto const& [item, row] : world.data.items)
        strangers[row.glyph.minor].push_back(row.glyph.glyph);
    for (auto const& [spec, list] : world.data.lists)
    {
        Spec other{spec.first, spec.second + 1};
        if (!world.data.lists.count(other))
            other.second = 0;
        for (std::uint32_t level = FIRST_LEVEL; level <= LAST_LEVEL; ++level)
            for (bool const both : {false, true})
            {
                Case const plain =
                    CaseOf(world, both ? std::vector<Spec>{spec, other} : std::vector<Spec>{spec}, level);
                cases.push_back(plain);
                Case free = plain;  // every glyph worth buying
                for (auto& [item, copper] : free.reference)
                    copper = 1;
                cases.push_back(free);
                Case full = free;  // the slots as the rule fills them, one glyph of the last side left out
                for (std::size_t at = 0; at < full.sides.size(); ++at)
                {
                    Side& side = full.sides[at];
                    std::vector<GlyphRules::Place> const places =
                        GlyphRules::Missing({side.list, side.slots, side.spells}, full.bot);
                    for (std::size_t place = 0; place < places.size(); ++place)
                        if (at + 1 < full.sides.size() || place + 1 < places.size())
                            side.slots[places[place].slot].glyph = places[place].glyph.glyph;
                }
                cases.push_back(full);
                for (Side& side : full.sides)
                    for (GlyphRules::Place const& place :
                         GlyphRules::Missing({side.list, side.slots, side.spells}, full.bot))
                        side.slots[place.slot].glyph = place.glyph.glyph;
                cases.push_back(full);
                Case strange = free;  // some slots hold any glyph of their type, none twice as the core has it
                for (Side& side : strange.sides)
                    for (GlyphRules::Slot& slot : side.slots)
                    {
                        std::vector<std::uint32_t> const& of = strangers[slot.minor];
                        std::uint32_t const glyph = of[random() % of.size()];
                        if (random() % 2 &&
                            std::none_of(side.slots.begin(), side.slots.end(),
                                         [glyph](GlyphRules::Slot const& one) { return one.glyph == glyph; }))
                            slot.glyph = glyph;
                    }
                cases.push_back(strange);
                Case carries = free;  // some listed glyphs are in the bags
                for (Side const& side : carries.sides)
                    for (Glyph const& glyph : side.list)
                        if (random() % 2)
                            carries.held[glyph.item] = 1;
                cases.push_back(carries);
            }
    }
    return cases;
}

struct Control
{
    Broken catches;
    std::string fault;
    Rule rule;
};

std::vector<Control> Controls(World const& world)
{
    auto const with = [](std::function<void(Case&)> change)
    {
        return [change](Case const& input)
        {
            Case changed = input;
            change(changed);
            return TheRule(changed);
        };
    };
    auto const glyphs = [](Case& input, std::function<void(Glyph&, std::size_t)> const& change)
    {
        for (Side& side : input.sides)
            for (std::size_t at = 0; at < side.list.size(); ++at)
                change(side.list[at], at);
    };
    std::vector<Glyph> all;
    for (auto const& [item, row] : world.data.items)
        all.push_back(row.glyph);
    auto const turn = std::make_shared<std::uint32_t>(0);
    return {
        {WrongType, "the type read from the place in the list",
         with([glyphs](Case& input)
              { glyphs(input, [](Glyph& glyph, std::size_t at) { glyph.minor = at == 1 || at == 3 || at == 4; }); })},
        {AboveLevel, "the required level ignored",
         with([glyphs](Case& input) { glyphs(input, [](Glyph& glyph, std::size_t) { glyph.requiredLevel = 0; }); })},
        {OtherClass, "the class ignored",
         with([glyphs](Case& input) { glyphs(input, [](Glyph& glyph, std::size_t) { glyph.classMask = ~0u; }); })},
        {NoSpell, "the changed spells ignored",
         with([glyphs](Case& input) { glyphs(input, [](Glyph& glyph, std::size_t) { glyph.changes = {}; }); })},
        {NotListed, "a free slot filled with any usable glyph",
         with(
             [all](Case& input)
             {
                 for (Side& side : input.sides)
                     side.list.insert(side.list.end(), all.begin(), all.end());
             })},
        {InSlot, "the first slot not read",
         with(
             [](Case& input)
             {
                 for (Side& side : input.sides)
                     side.slots[0].glyph = 0;
             })},
        {Carried, "the bags not read", with([](Case& input) { input.held.clear(); })},
        {Twice, "a line per unit of a stack of two",
         [](Case const& input)
         {
             std::vector<Want> wants = TheRule(input);
             if (!wants.empty())
                 wants.push_back(wants.front());
             return wants;
         }},
        {WrongSlot, "the slots counted from the end",
         [](Case const& input)
         {
             std::vector<Want> wants = TheRule(input);
             for (Want& want : wants)
                 want.slot = static_cast<std::uint8_t>(GlyphRules::SLOT_COUNT - 1 - want.slot);
             return wants;
         }},
        {LineWhenFull, "a level-up forgets what the slots hold",
         with(
             [](Case& input)
             {
                 for (Side& side : input.sides)
                     for (GlyphRules::Slot& slot : side.slots)
                         slot.glyph = 0;
             })},
        {PvpBeforeMain, "the PvP group first",
         [](Case const& input)
         {
             Case turned = input;
             std::reverse(turned.sides.begin(), turned.sides.end());
             std::vector<Want> wants = TheRule(turned);
             for (Want& want : wants)
                 want.group = static_cast<std::uint8_t>(input.sides.size() - 1 - want.group);
             return wants;
         }},
        {MinorFirst, "minor before major",
         [](Case const& input)
         {
             std::vector<Want> wants = TheRule(input);
             std::reverse(wants.begin(), wants.end());
             return wants;
         }},
        {UnderReference, "the reference value ignored",
         with(
             [](Case& input)
             {
                 for (auto& [item, copper] : input.reference)
                     copper = 1;
             })},
        {NotTheBest, "the list read backwards",
         with(
             [](Case& input)
             {
                 for (Side& side : input.sides)
                     std::reverse(side.list.begin(), side.list.end());
             })},
        {Unsteady, "a choice by turns",
         [turn](Case const& input)
         {
             Case turned = input;
             if (++*turn % 2)
                 for (Side& side : turned.sides)
                     std::reverse(side.list.begin(), side.list.end());
             return TheRule(turned);
         }},
    };
}

void CheckInvariants(World const& world)
{
    std::vector<Case> cases = CasesOf(world);
    std::size_t const own = cases.size();
    for (std::size_t at = 0; at < own; at += 97)  // the same lists in the hands of another class
    {
        cases.push_back(cases[at]);
        cases.back().bot.classBit = cases[at].bot.classBit == 1 ? 2 : 1;
    }
    std::array<std::uint32_t, BROKEN_COUNT> hits{};
    std::uint32_t lines = 0;
    for (Case const& input : cases)
    {
        Verdict const broken = Judge(input, TheRule);
        lines += static_cast<std::uint32_t>(TheRule(input).size());
        for (std::size_t kind = 0; kind < BROKEN_COUNT; ++kind)
            hits[kind] += broken[kind];
    }
    Check(lines > cases.size() / 2,
          "invariants: " + std::to_string(lines) + " lines in " + std::to_string(cases.size()) + " cases");
    for (std::size_t kind = 0; kind < BROKEN_COUNT; ++kind)
        Check(!hits[kind],
              std::string("invariant: never ") + BROKEN_NAMES[kind] + " (" + std::to_string(hits[kind]) + " cases)");
    std::set<Broken> controlled;
    for (Control const& control : Controls(world))
    {
        std::uint32_t caught = 0;
        std::size_t judged = 0;
        for (std::size_t at = 0; at < cases.size(); at += at < own ? CONTROL_STEP : 1, ++judged)
            caught += Judge(cases[at], control.rule)[control.catches];
        controlled.insert(control.catches);
        Check(caught > 0, "control: " + control.fault + " is caught as " + BROKEN_NAMES[control.catches]);
        std::cout << "control: " << control.fault << ": caught in " << caught << " of " << judged << " cases\n";
    }
    Check(controlled.size() == BROKEN_COUNT, "every invariant has its control");
}

void CheckData(World const& world)
{
    Check(world.data.lists.size() == SPEC_COUNT && world.data.names.size() == SPEC_COUNT,
          "63 premade specs have a list and a name");
    bool known = true;
    std::uint32_t closed = 0;
    for (auto const& [spec, list] : world.data.lists)
    {
        for (std::uint32_t const item : list)
        {
            auto const found = world.data.items.find(item);
            known &= found != world.data.items.end() && found->second.glyph.classMask & 1u << (spec.first - 1);
        }
        known &= list.size() >= GlyphRules::SLOT_COUNT;
    }
    for (std::uint8_t slot = 0; slot < GlyphRules::SLOT_COUNT; ++slot)
        for (std::uint32_t level = 1; level <= LAST_LEVEL; ++level)
            closed += GlyphRules::IsOpen(slot, level) != SlotOpen(level, slot);
    Check(known, "every list names at least six glyph items of its class");
    // Class matchups VM15: a glyph that only changes an ability nothing presses in that build
    constexpr std::array<std::uint32_t, 6> IDLE = {
        41110,  // Seal of Light: a healer holds Wisdom's
        45747,  // Hand of Salvation
        41102,  // Turn Evil
        42471,  // Seduction
        45783,  // Shadowflame, which waits for three enemies
        43417,  // Hamstring, pressed at most once in two matches
    };
    for (auto const& [spec, list] : world.data.lists)
    {
        std::string const& name = world.data.names.at(spec);
        Check(std::set<std::uint32_t>(list.begin(), list.end()).size() == list.size(), name + " names no glyph twice");
        if (name.ends_with(" pvp"))
            Check(std::none_of(list.begin(), list.end(), [&IDLE](std::uint32_t item)
                               { return std::find(IDLE.begin(), IDLE.end(), item) != IDLE.end(); }),
                  name + " names no glyph of an ability that nothing presses");
    }
    Check(!closed, "the slots open at 15, 15, 50, 30, 70 and 80");
    std::array<std::uint32_t, 2> types{};
    for (GlyphRules::Slot const& slot : world.data.slots)
        ++types[slot.minor];
    Check(types == std::array<std::uint32_t, 2>{3, 3}, "three slots of each type");

    // Spec 3.3's list with its second glyph again in the last place; it names a major and a minor out of their places
    World twice = world;
    twice.data.lists.at({3, 3}).back() = twice.data.lists.at({3, 3})[1];
    std::vector<Glyph> const list = twice.data.ListOf({3, 3});
    std::set<std::uint32_t> once;
    for (Glyph const& glyph : list)
        once.insert(glyph.glyph);
    Case hunter = CaseOf(twice, {{3, 3}}, LAST_LEVEL);
    for (auto& [item, copper] : hunter.reference)
        copper = 1;
    std::vector<Want> const wants = TheRule(hunter);
    Check(once.size() < list.size() && wants.size() == once.size(),
          "a glyph a list names twice is wanted once (" + std::to_string(wants.size()) + " lines)");
}

void CheckChanges(World const& world)
{
    using GlyphRules::AuraMask;
    using GlyphRules::ChangesOf;
    std::vector<SpellMask> const spells = {{4, {2, 0, 0}}, {5, {8, 0, 0}}};
    constexpr std::uint32_t MODIFIER = 107;  // SPELL_AURA_ADD_FLAT_MODIFIER
    auto const of = [&spells](std::uint32_t aura, std::uint32_t mask)
    {
        std::array<AuraMask, 1> const effects = {AuraMask{aura, {mask, 0, 0}}};
        return ChangesOf(4, effects, spells).flags[0];
    };
    Check(of(MODIFIER, 6) == 6, "changes: a modifier's mask is read");
    Check(!of(GlyphRules::AURA_DUMMY, 6), "changes: a dummy aura's is not");
    Check(!of(MODIFIER, 8), "changes: a mask no spell of the class carries is no condition");
    auto const usable = [&world](Spec const& spec, std::uint32_t item, std::uint32_t level)
    {
        Side const side = SideOf(world, spec, level);
        return GlyphRules::Usable(world.data.items.at(item).glyph, {side.list, side.slots, side.spells},
                                  {level, 1u << (spec.first - 1)});
    };
    Check(!usable({1, 0}, 43421, 39) && usable({1, 0}, 43421, 80), "Mortal Strike's glyph waits for the talent");
    Check(usable({2, 0}, 41106, 15), "Holy Light's glyph is usable at 15 (a dummy's mask)");
    Check(usable({7, 1}, 41542, 80), "Windfury Weapon's glyph is usable (its mask names the triggered attack)");
    Check(!usable({9, 4}, 43392, 80), "Curse of Exhaustion's glyph is not for a warlock without the talent");
}

// Class matchups VM30: a granted glyph (GlyphReader::Granted) is the list's next usable one, so under every level cap
// a bot at the cap has a glyph in each open slot
void CheckGranted(World const& world)
{
    for (std::uint32_t const cap : {60u, 70u, 80u})
        for (auto const& [spec, list] : world.data.lists)
        {
            Side const side = SideOf(world, spec, cap, cap);
            GlyphRules::Bot const bot{cap, 1u << (spec.first - 1)};
            std::size_t const places = GlyphRules::Missing({side.list, side.slots, side.spells}, bot).size();
            std::size_t open = 0;
            for (std::size_t slot = 0; slot < GlyphRules::SLOT_COUNT; ++slot)
                open += GlyphRules::IsOpen(slot, cap);
            Check(places == open, "granted: " + world.data.names.at(spec) + " of class " + std::to_string(spec.first) +
                                      " at " + std::to_string(cap) + " has " + std::to_string(places) + " of " +
                                      std::to_string(open) + " glyphs");
        }
}

// EC62b: what a glyph in the bags is for, and the slots a cast changes
void CheckHeld(World const& world)
{
    using GlyphRules::AnswerFor;
    using GlyphRules::HeldAnswer;
    using GlyphRules::HeldFor;
    using GlyphRules::Place;
    constexpr std::uint32_t LEVEL = 30;
    constexpr std::uint32_t HEROIC_STRIKE = 43418;  // major, in the main list
    constexpr std::uint32_t BATTLE = 43395;         // minor, in the main list
    constexpr std::uint32_t EXECUTION = 43416;      // major, in the PvP list
    constexpr std::uint32_t TAUNT = 43429;          // major, in neither
    Side main = SideOf(world, {1, 0}, LEVEL);
    Side pvp = SideOf(world, {1, 3}, LEVEL);
    GlyphRules::Bot const bot{LEVEL, 1};
    auto const missing = [&main, &pvp, &bot]
    {
        return std::array<std::vector<Place>, 2>{GlyphRules::Missing({main.list, main.slots, main.spells}, bot),
                                                 GlyphRules::Missing({pvp.list, pvp.slots, pvp.spells}, bot)};
    };
    auto const glyphOf = [&world](std::uint32_t item) { return world.data.items.at(item).glyph.glyph; };
    std::array<std::vector<Place>, 2> const both = missing();
    std::array<std::uint32_t, GlyphRules::SLOT_COUNT> const empty{};
    HeldAnswer const strike = AnswerFor(HEROIC_STRIKE, both, 0, empty);
    HeldAnswer const battle = AnswerFor(BATTLE, both, 0, empty);
    Check(strike == HeldAnswer{HeldFor::Slot, 0}, "held: a wanted major glyph goes into the first major slot");
    Check(battle == HeldAnswer{HeldFor::Slot, 1}, "held: a wanted minor glyph goes into the minor slot");
    Check(AnswerFor(EXECUTION, both, 0, empty).use == HeldFor::OtherGroup,
          "held: a glyph of the PvP group waits while the main group is active");
    Check(AnswerFor(EXECUTION, both, 1, empty) == HeldAnswer{HeldFor::Slot, 0},
          "held: it goes in once the PvP group is active");
    Check(AnswerFor(HEROIC_STRIKE, both, 1, empty).use == HeldFor::OtherGroup,
          "held: the main group's waits while the PvP group is active");
    Check(AnswerFor(TAUNT, both, 0, empty).use == HeldFor::Stock, "held: a glyph no group wants is stock");
    // the kept places are older than the slots: the glyph went in a moment ago
    std::array<std::uint32_t, GlyphRules::SLOT_COUNT> in{};
    in[0] = glyphOf(HEROIC_STRIKE);
    Check(AnswerFor(HEROIC_STRIKE, both, 0, in).use == HeldFor::Stock, "held: a second one of a glyph in its slot");
    Check(AnswerFor(EXECUTION, both, 0, in).use == HeldFor::OtherGroup, "held: the other group's still waits");
    main.slots[0].glyph = glyphOf(HEROIC_STRIKE);
    main.slots[1].glyph = glyphOf(BATTLE);
    Check(AnswerFor(HEROIC_STRIKE, missing(), 0, in).use == HeldFor::Stock, "held: stock once the places are new");

    // a cast changes an open slot of the glyph's type, and no other
    std::uint32_t wasted = 0;
    std::uint32_t refused = 0;
    for (std::uint32_t level = 1; level <= LAST_LEVEL; ++level)
        for (std::uint8_t slot = 0; slot < GlyphRules::SLOT_COUNT; ++slot)
            for (bool const minor : {false, true})
            {
                bool const changes = SlotOpen(level, slot) && world.data.slots[slot].minor == minor;
                bool const takes = GlyphRules::Takes(slot, world.data.slots[slot].minor, minor, level);
                wasted += takes && !changes;
                refused += changes && !takes;
            }
    Check(!wasted && !refused, "takes: an open slot of the glyph's type (" + std::to_string(wasted) + " wasted, " +
                                   std::to_string(refused) + " refused)");
    Check(!GlyphRules::Takes(GlyphRules::SLOT_COUNT, false, false, LAST_LEVEL), "takes: no slot beyond the last");
}

void CheckLine(World const& world)
{
    using AuctionRules::CeilingOf;
    Case const input = CaseOf(world, {{1, 0}}, 39);
    std::vector<Want> const wants = TheRule(input);
    Check(!wants.empty(), "line: an arms warrior of level 39 wants a glyph");
    if (wants.empty())
        return;
    Want const& want = wants.front();
    Check(want.worthCopper == 9360 && GlyphRules::WorthCopper(true, 260.0f, 30) == 2340,
          "worth: 94 silver a major and 23 a minor at the band 20 to 39");
    Check(GlyphRules::WorthCopper(false, 80.0f, 20) == 1920 && GlyphRules::WorthCopper(false, 250.0f, 40) == 12000,
          "worth: 19 silver a major below 20, 1.2 gold at 40 to 59");
    Check(!GlyphRules::WorthCopper(false, 0.0f, 20) &&
              !GlyphRules::WorthCopper(false, std::numeric_limits<float>::quiet_NaN(), 20),
          "worth: none without a rate");
    AuctionRules::BuyLine const line = GlyphRules::LineOf(want, 100, {1.0f, 1.0f});
    Check(line.owner == AuctionRules::LineOwner::Glyph && line.item == want.item && line.units == 1 &&
              CeilingOf(line) == want.worthCopper,
          "line: one unit of a glyph line, at most its worth");
    Check(line.useSlot == GlyphRules::BuySlot(want.group, want.minor) && GlyphRules::BuySlot(0, false) == 32 &&
              GlyphRules::BuySlot(0, true) == 33 && GlyphRules::BuySlot(1, false) == 34 &&
              GlyphRules::BuySlot(1, true) == 35,
          "line: the row's slot names the group and the type, apart from item use's slots");
    Check(GlyphRules::LOT_UNITS == 1, "lot: a buyer pays for the one glyph its slot takes");
    // what the server keeps between two looks may name a glyph that went in since
    std::vector<GlyphRules::Place> places = GlyphRules::Missing(GroupsOf(input).front(), input.bot);
    std::array<std::uint32_t, GlyphRules::SLOT_COUNT> inSlots{};
    inSlots[0] = want.glyph;
    std::size_t const before = places.size();
    GlyphRules::DropFilled(places, inSlots);
    Check(places.size() + 1 == before && std::none_of(places.begin(), places.end(), [&want](auto const& place)
                                                      { return place.glyph.glyph == want.glyph; }),
          "line: a glyph in its slot since the last look is wanted no more");
    Check(CeilingOf(GlyphRules::LineOf(want, 100, {1.0f, 2.0f})) == want.worthCopper / 2,
          "line: a bot short of gold pays less");
}

// ---- the print ----
std::string Joined(std::vector<std::string> const& parts)
{
    std::string text;
    for (std::string const& part : parts)
        text += (text.empty() ? "" : ", ") + part;
    return text.empty() ? "-" : text;
}

void Print(World const& world)
{
    struct Sum
    {
        std::uint32_t open{0};
        std::uint32_t byLevel{0};  // glyphs whose level alone allows them
        std::uint32_t wanted{0};
        std::uint32_t paid{0};  // worth their reference value
        std::uint32_t trainer{0};
        std::uint32_t research{0};
        std::uint32_t neither{0};
    };
    std::map<std::uint32_t, std::array<Sum, 2>> sums;
    std::map<std::uint32_t, Recipes::Recipe const*> recipes;
    for (Recipes::Recipe const& recipe : world.index->Recipes())
        if (recipe.product && world.data.items.count(recipe.product))
            recipes.emplace(recipe.product, &recipe);
    auto const sourceOf = [&](std::uint32_t item) -> std::string
    {
        auto const recipe = recipes.find(item);
        if (recipe != recipes.end() && recipe->second->trainers)
            return "trainer " + std::to_string(recipe->second->trainerRank);
        if (world.data.items.at(item).research)
            return "research";
        return recipe != recipes.end() && !recipe->second->items.empty() ? "neither (a recipe item)" : "neither";
    };
    std::map<std::uint32_t, std::pair<std::uint32_t, std::uint32_t>> named;  // item: specs, first level wanted
    std::string rows;
    std::map<std::string, std::uint32_t> emptyOf;
    for (auto const& [spec, list] : world.data.lists)
        for (std::uint32_t const level : PRINT_LEVELS)
        {
            Case const input = CaseOf(world, {spec}, level);
            Side const& side = input.sides.front();
            Group const group{side.list, side.slots, side.spells};
            std::array<std::string, 2> cells;
            std::string left;
            for (bool const minor : {false, true})
            {
                Sum& sum = sums[level][minor];
                std::uint32_t const open = OpenOf(level, minor);
                std::vector<Glyph> const wanted = GlyphRules::Wanted(group, input.bot, minor);
                std::set<std::uint32_t> byLevel;
                for (Glyph const& glyph : side.list)
                    if (glyph.minor == minor && glyph.requiredLevel <= level)
                        byLevel.insert(glyph.glyph);
                sum.open += open;
                sum.byLevel += std::min<std::uint32_t>(open, static_cast<std::uint32_t>(byLevel.size()));
                sum.wanted += static_cast<std::uint32_t>(wanted.size());
                std::vector<std::string> parts;
                for (Glyph const& glyph : wanted)
                {
                    std::uint32_t const reference = input.ReferenceOf(glyph.item);
                    bool const pays = reference && WorthOf(input, minor) >= reference;
                    std::string const source = sourceOf(glyph.item);
                    sum.paid += pays;
                    (source == "research"              ? sum.research
                     : source.rfind("neither", 0) == 0 ? sum.neither
                                                       : sum.trainer) += 1;
                    std::string const name = world.data.items.at(glyph.item).name;
                    parts.push_back(name.substr(name.rfind("Glyph of ", 0) == 0 ? 9 : 0) + (pays ? "" : " (dear)"));
                    auto& use = named[glyph.item];
                    ++use.first;
                    use.second = use.second ? std::min(use.second, level) : level;
                }
                cells[minor] = Joined(parts);
                if (std::size_t const empty = open - wanted.size())
                    left += (left.empty() ? "" : ", ") + std::to_string(empty) + (minor ? " minor" : " major");
            }
            rows += "| " + std::to_string(spec.first) + "." + std::to_string(spec.second) + " " +
                    world.data.names.at(spec) + " | " + std::to_string(level) + " | " + cells[0] + " | " + cells[1] +
                    " | " + (left.empty() ? "-" : left) + " |\n";
        }

    std::cout << "# EC62a print: the glyphs a bot wants\n\n## Summary\n\n";
    for (std::uint32_t const level : PRINT_LEVELS)
    {
        Sum const& major = sums[level][0];
        Sum const& minor = sums[level][1];
        auto const line = [](Sum const& sum)
        {
            return std::to_string(sum.wanted) + " of " + std::to_string(sum.open) + " slots have a wanted glyph (" +
                   std::to_string(sum.byLevel) + " by item level alone), " + std::to_string(sum.paid) +
                   " worth their materials";
        };
        std::cout << "- **Level " << level << ":** major: " << line(major) << "; minor: " << line(minor)
                  << ". Recipes: " << major.trainer + minor.trainer << " from a trainer, "
                  << major.research + minor.research << " by research, " << major.neither + minor.neither
                  << " neither.\n";
    }
    std::cout
        << "\nProduced by `tests/glyph-rules-selftest.cpp --print` (GlyphRules.h, CraftedUses.h Glyphs) over the "
           "committed glyph, recipe and price dumps and the lists of `conf/playerbots.conf.dist`.\n\n"
           "## Settings\n\n"
           "- One bot per premade spec and level, one talent group, empty slots, its band's default earnings.\n"
           "- Worth: 2 % of the playing time over the bag horizon for a major glyph, 0.5 % for a minor one [E]. "
           "Reference: the value of the glyph's materials (AuctionRules::Build). \"dear\": worth less than that, so "
           "no line.\n"
           "- A glyph needs its item's level and, where it names spells of the class, one of them. The talents "
           "follow the premade link to level 80 in the order the server learns it; other spells come at the "
           "trainer's level.\n"
           "- Source: a trainer and the skill he asks for, research (a scribe's discovery), or neither: a recipe "
           "item then teaches it, if one is named.\n\n"
           "| level | worth, major | worth, minor |\n|---|---|---|\n";
    for (std::uint32_t const level : PRINT_LEVELS)
    {
        Case const input = CaseOf(world, {{1, 0}}, level);
        std::cout << "| " << level << " | " << WorthOf(input, false) << " | " << WorthOf(input, true) << " |\n";
    }
    std::cout
        << "\n## The glyphs, by item\n\n| item | glyph | type | level | reference | source | specs and levels that "
           "want it (of the rows below) |\n|---|---|---|---|---|---|---|\n";
    for (auto const& [item, use] : named)
    {
        GlyphFixtures::Item const& row = world.data.items.at(item);
        auto const reference = world.reference.find(item);
        std::cout << "| " << item << " | " << row.name << " | " << (row.glyph.minor ? "minor" : "major") << " | "
                  << row.glyph.requiredLevel << " | "
                  << (reference == world.reference.end() ? "-" : std::to_string(reference->second)) << " | "
                  << sourceOf(item) << " | " << use.first << ", from " << use.second << " |\n";
    }
    std::cout << "\n## The specs\n\n| spec | level | major | minor | slots left empty |\n|---|---|---|---|---|\n"
              << rows << "\n";
}
}  // namespace

int main(int argc, char** argv)
{
    std::string const repo = argc > 1 ? argv[1] : ".";
    bool const print = argc > 2 && std::string(argv[2]) == "--print";
    World const world = LoadWorld(repo);
    if (print)
        Print(world);
    else
    {
        CheckData(world);
        CheckChanges(world);
        CheckGranted(world);
        CheckHeld(world);
        CheckLine(world);
        CheckInvariants(world);
    }
    if (!print || failed)
        std::cout << "glyph-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
