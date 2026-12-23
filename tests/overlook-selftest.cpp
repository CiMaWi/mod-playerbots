/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of what a bot can overlook (skill-reaction VS18a; Overlook.h, OverlookRowRules.h): the setting of a
// side reaches the bot's role and kind only, nothing set overlooks nothing, and over the real class tables every kind
// takes the rows it names and leaves the bot a button. `--list` prints the rows of every kind, per spec.
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Bot/Skill /I src/Bot/Tactics ... (tests/selftests.json lists the folders)

#include <algorithm>
#include <array>
#include <cstdio>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "ArmsTable.h"
#include "BeastMasteryTable.h"
#include "DeathKnightBloodTable.h"
#include "DeathKnightFrostTable.h"
#include "DeathKnightUnholyTable.h"
#include "DiscTable.h"
#include "DruidBalanceTable.h"
#include "DruidBearTable.h"
#include "DruidCatTable.h"
#include "DruidRestoTable.h"
#include "ElementalTable.h"
#include "EnhancementTable.h"
#include "FuryTable.h"
#include "HolyDpsTable.h"
#include "HolyHealTable.h"
#include "HolyTable.h"
#include "MageArcaneTable.h"
#include "MageFireTable.h"
#include "MageFrostTable.h"
#include "MageFrostfireTable.h"
#include "MarksmanshipTable.h"
#include "OffhealTable.h"
#include "Overlook.h"
#include "OverlookRowRules.h"
#include "PaladinProtectionTable.h"
#include "ProtectionTable.h"
#include "RestoTable.h"
#include "RetributionTable.h"
#include "RogueAssassinationTable.h"
#include "RogueCombatTable.h"
#include "RogueSubtletyTable.h"
#include "ShadowTable.h"
#include "SpecTable.h"
#include "SurvivalTable.h"
#include "TestConstraints.h"
#include "Tune.h"
#include "WarlockAfflictionTable.h"
#include "WarlockDemonologyTable.h"
#include "WarlockDestructionTable.h"

namespace
{
using Overlook::Kind;

int passed = 0;
int failed = 0;

void Check(bool pass, std::string const& name)
{
    std::printf("%s %s\n", pass ? "PASS" : "FAIL", name.c_str());
    (pass ? passed : failed)++;
}

constexpr std::array<char const*, Overlook::KIND_COUNT> WORDS = {"none",     "proc", "refresh", "upkeep",
                                                                 "cooldown", "keep", "area",    "situation"};

std::vector<spec::TableView> RealTables()
{
    return {deathknight::BloodTable.View(),   deathknight::FrostTable.View(),   deathknight::UnholyTable.View(),
            druid::BalanceTable.View(),       druid::BearTable.View(),          druid::CatTable.View(),
            druid::RestoTable.View(),         hunter::BeastMasteryTable.View(), hunter::MarksmanshipTable.View(),
            hunter::SurvivalTable.View(),     mage::ArcaneTable.View(),         mage::FireTable.View(),
            mage::FrostTable.View(),          mage::FrostfireTable.View(),      paladin::HolyTable.View(),
            paladin::OffhealTable.View(),     paladin::ProtectionTable.View(),  paladin::RetributionTable.View(),
            priest::DiscTable.View(),         priest::HolyDpsTable.View(),      priest::HolyHealTable.View(),
            priest::ShadowTable.View(),       rogue::AssassinationTable.View(), rogue::CombatTable.View(),
            rogue::SubtletyTable.View(),      shaman::ElementalTable.View(),    shaman::EnhancementTable.View(),
            shaman::RestoTable.View(),        warlock::AfflictionTable.View(),  warlock::DemonologyTable.View(),
            warlock::DestructionTable.View(), warrior::ArmsTable.View(),        warrior::FuryTable.View(),
            warrior::ProtectionTable.View()};
}

// The bot's settings as Tune::Value reads them of PlayerbotAI
struct Bot
{
    TestConstraints::Set testConstraints{TestConstraints::TACTICS};
    std::shared_ptr<Tune::TuneSet const> testTune;
};

Overlook::Answers ForcedBy(std::string const& text, bool healer)
{
    Tune::TuneSet set;
    std::string error;
    Check(Tune::Parse(text, set, error), "the setting '" + text + "' is read");
    Bot bot;
    bot.testTune = std::make_shared<Tune::TuneSet const>(set);
    return Overlook::Forced(&bot, healer);
}

bool Only(Overlook::Answers const& answers, std::set<Kind> const& kinds)
{
    for (std::size_t kind = 0; kind < Overlook::KIND_COUNT; ++kind)
        if (answers[kind] != (kinds.count(static_cast<Kind>(kind)) != 0))
            return false;
    return true;
}

void TestForced()
{
    Bot bot;
    Check(Only(Overlook::Forced(&bot, false), {}) && Only(Overlook::Forced(&bot, true), {}),
          "without settings nothing is overlooked");
    std::string const both = "overlook.proc:1+overlook.upkeep.heal:1+overlook.area:0";
    Check(Only(ForcedBy(both, false), {Kind::Proc}) && Only(ForcedBy(both, true), {Kind::Upkeep}),
          "a healer reads the healers' keys, every other role the others; 0 overlooks nothing");
    Check(Only(ForcedBy("flee:0+pace:0", false), {}), "another setting overlooks nothing");

    // every key forces its own kind for its own role
    for (Overlook::ForcedKey const& forced : Overlook::FORCED_KEYS)
    {
        std::string const name = Tune::KEYS[static_cast<std::size_t>(forced.key)].name;
        std::string const expected =
            std::string("overlook.") + WORDS[static_cast<std::size_t>(forced.kind)] + (forced.healer ? ".heal" : "");
        Check(name == expected && Only(ForcedBy(name + ":1", forced.healer), {forced.kind}) &&
                  Only(ForcedBy(name + ":1", !forced.healer), {}),
              name + " forces its kind for its role alone");
    }
}

void TestRows()
{
    using namespace spec;
    using OverlookRowRules::OfRow;
    Check(OfRow(Proc("pyroblast", "hot streak", Subject::Target)) == Kind::Proc &&
              OfRow(Renewal("rend", Subject::TargetMine)) == Kind::Refresh &&
              OfRow(Renewal("rend on attacker", Subject::Attacker)) == Kind::Refresh &&
              OfRow(Renewal("battle shout", Subject::Self)) == Kind::Upkeep &&
              OfRow(Renewal("earth shield", Subject::Tank)) == Kind::Upkeep &&
              OfRow(Aoe("cleave", Centre::Target, 2)) == Kind::Area,
          "a proc, a renewal by its subject and an area row have their kinds");
    Check(OfRow(Renewal("frost ward", Subject::Self).When(CastAtMe())) == Kind::None,
          "a ward against a cast at the bot is an answer, not upkeep");
    Row const burst = Cooldown("recklessness", CooldownUse::Damage);
    Check(OfRow(burst) == Kind::Cooldown && OverlookRowRules::Keeps(burst) &&
              !OverlookRowRules::Keeps(burst.Instead("boost")) &&
              OfRow(Cooldown("rebirth", CooldownUse::Revive)) == Kind::None,
          "a damage cooldown is overlooked, another use is not; its own rule keeps it, an Instead does not");
    Check(OfRow(Spender("execute").When(TargetHealthBelow(20))) == Kind::Situation &&
              OfRow(Spender("overpower").When(Trigger("overpower"))) == Kind::Situation &&
              OfRow(Spender("fireball")) == Kind::None && OfRow(Spender("rip").When(Combo(5))) == Kind::None &&
              OfRow(Spender("slam").When(PowerAtLeast(45))) == Kind::None &&
              OfRow(Spender("mind blast").When(Trigger("damage mana"))) == Kind::None &&
              OfRow(Spender("mana burn on enemy").When(TargetToDrain(), Trigger("healer should attack"))) ==
                  Kind::Situation,
          "a spender is a situation by a term that says a moment has come, not by its cost or its leave");
    Check(OfRow(Defensive("ice block", HealthTier::Critical)) == Kind::None && OfRow(Interrupt("kick")) == Kind::None &&
              OfRow(Builder("claw")) == Kind::None && OfRow(Filler("melee")) == Kind::None,
          "the other kinds are never overlooked");
}

// Whether the row still goes with `kind` overlooked, whatever the rest of the fight says
bool Stays(spec::Row const& row, Kind kind) { return OverlookRowRules::OfRow(row) != kind; }

// Overlooking one kind alone leaves every spec a button and every combo user a finisher
void TestTables()
{
    std::vector<spec::TableView> const tables = RealTables();
    bool healerProc = false;
    for (std::size_t k = 1; k < Overlook::KIND_COUNT; ++k)
    {
        Kind const kind = static_cast<Kind>(k);
        std::string idle;
        std::string unspent;
        std::size_t rows = 0;
        for (spec::TableView const& table : tables)
        {
            bool button = false;
            bool finisher = false;
            bool combo = false;
            for (std::size_t i = 0; i < table.count; ++i)
            {
                spec::Row const& row = table.rows[i];
                rows += !Stays(row, kind) || (kind == Kind::Keep && OverlookRowRules::Keeps(row));
                healerProc |= table.role == spec::Role::Healer && row.kind == spec::Kind::Proc;
                bool const spends = row.kind == spec::Kind::Spender;
                button |=
                    (spends || row.kind == spec::Kind::Builder || row.kind == spec::Kind::Heal) && Stays(row, kind);
                bool const points = spends && OverlookRowRules::HasTerm(row, spec::Atom::Combo);
                combo |= points;
                finisher |= points && Stays(row, kind);
            }
            if (!button)
                idle += " " + std::string(table.name);
            if (combo && !finisher)
                unspent += " " + std::string(table.name);
        }
        Check(rows > 0 && idle.empty() && unspent.empty(),
              std::string(WORDS[k]) + ": takes rows, leaves a button and a finisher in every spec" + idle + unspent);
    }
    Check(!healerProc, "no healer table has a Proc row (else FORCED_KEYS needs its key)");

    // a name of the list that no table asks any more is stale
    for (std::string_view name : OverlookRowRules::NO_CHANCE)
    {
        bool asked = false;
        for (spec::TableView const& table : tables)
            for (std::size_t i = 0; i < table.count; ++i)
                for (std::uint8_t t = 0; t < table.rows[i].whenCount; ++t)
                    asked |= table.rows[i].kind == spec::Kind::Spender && table.rows[i].when[t].name == name;
        Check(asked, "a spender asks '" + std::string(name) + "'");
    }
}

void List()
{
    for (std::size_t k = 1; k < Overlook::KIND_COUNT; ++k)
        for (spec::TableView const& table : RealTables())
        {
            std::string line;
            int count = 0;
            for (std::size_t i = 0; i < table.count; ++i)
            {
                spec::Row const& row = table.rows[i];
                bool const keeps = static_cast<Kind>(k) == Kind::Keep && OverlookRowRules::Keeps(row);
                if (!keeps && Stays(row, static_cast<Kind>(k)))
                    continue;
                ++count;
                line += (line.empty() ? "" : ", ") + std::string(row.action) +
                        (row.option.empty() ? "" : " (" + std::string(row.option) + ")");
            }
            std::printf("%s\t%.*s\t%d\t%d\t%s\n", WORDS[k], static_cast<int>(table.name.size()), table.name.data(),
                        static_cast<int>(table.role), count, line.c_str());
        }
}
}  // namespace

int main(int argc, char** argv)
{
    if (argc > 1 && std::string_view(argv[1]) == "--list")
    {
        List();
        return 0;
    }
    TestForced();
    TestRows();
    TestTables();
    std::printf("overlook: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
