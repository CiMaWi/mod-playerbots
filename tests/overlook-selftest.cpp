/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of what a bot overlooks (skill-reaction VS18a, VS18b; Overlook.h, OverlookRowRules.h): how often and
// how long by skill and load, one draw per occasion and kind, stretches instead of flicker, the test keys over the
// lines, and over the real class tables every kind takes the rows it names and leaves the bot a button. `--list` prints
// the rows of every kind, per spec; `--curves` the share of the time overlooked by skill and load.
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Bot/Skill /I src/Bot/Tactics ... (tests/selftests.json lists the folders)

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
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
#include "ExclusiveRowRules.h"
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

std::string Word(Kind kind) { return std::string(Overlook::KIND_WORDS[static_cast<std::size_t>(kind)]); }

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

Bot const PLAIN;

Bot Set(std::string const& text)
{
    Tune::TuneSet set;
    std::string error;
    Check(Tune::Parse(text, set, error), "the setting '" + text + "' is read");
    Bot bot;
    bot.testTune = std::make_shared<Tune::TuneSet const>(set);
    return bot;
}

constexpr uint8 SKILLS[] = {1, 5, 20, 50, 80, 95, 99};

Overlook::Mind MindOf(uint8 wisdom, uint64 guid = 7) { return Overlook::ComputeMind(guid, wisdom, 1.0f); }

// Every line of LINES at this strength
std::vector<Overlook::Line> LinesAt(float strength)
{
    std::vector<Overlook::Line> lines(std::begin(Overlook::LINES), std::end(Overlook::LINES));
    for (Overlook::Line& line : lines)
        line.strength = strength;
    return lines;
}

Overlook::State StateOf(uint8 wisdom, float strength, bool healer = false, uint64 guid = 7)
{
    Overlook::State state;
    state.What = MindOf(wisdom, guid);
    Overlook::Read(state, &PLAIN, healer, false, LinesAt(strength));
    return state;
}

bool Hidden(Overlook::State const& state, Kind kind, uint32 nowMs)
{
    return Overlook::Overlooks(state, kind, [nowMs] { return nowMs; });
}

bool Only(Overlook::State const& state, std::set<Kind> const& kinds)
{
    for (std::size_t kind = 0; kind < Overlook::KIND_COUNT; ++kind)
        if (Hidden(state, static_cast<Kind>(kind), 1000) != (kinds.count(static_cast<Kind>(kind)) != 0))
            return false;
    return true;
}

// The first time from fromMs on at which the kind's draw is, or is not, a stretch
uint32 MomentOf(Overlook::State const& state, Kind kind, bool overlooked, uint32 fromMs)
{
    float const strength = state.Eyes[static_cast<std::size_t>(kind)].Strength;
    while ((Overlook::DrawMs(state.What, kind, strength, 0, fromMs) != 0) != overlooked)
        ++fromMs;
    return fromMs;
}

void TestLines()
{
    // every kind has one line a role, and its key forces that kind for that role alone, over the line's strength
    std::set<std::pair<Kind, bool>> seen;
    for (Overlook::Line const& line : Overlook::LINES)
    {
        std::string const name = Tune::KEYS[static_cast<std::size_t>(line.forced)].name;
        std::string const expected = "overlook." + Word(line.kind) + (line.healer ? ".heal" : "");
        Overlook::State forced;
        Overlook::State other;
        Bot const bot = Set(name + ":1");
        Overlook::Read(forced, &bot, line.healer, false);
        Overlook::Read(other, &bot, !line.healer, false);
        Check(name == expected && seen.emplace(line.kind, line.healer).second && Only(forced, {line.kind}) &&
                  Only(other, {}) && !Overlook::CanOverlook(forced, line.kind),
              name + " forces its kind for its role alone");
    }
    Check(seen.size() == (Overlook::KIND_COUNT - 1) * 2 - 1, "a line for every kind and role but a healer's proc");
    // What VS18a's measurement turned on, by role; a tank sees its effects and forgets only its cooldowns
    struct Role
    {
        char const* name;
        bool healer;
        bool tank;
        std::set<Kind> on;
    };
    Role const roles[] = {{"a damage dealer", false, false, {Kind::Refresh, Kind::Upkeep, Kind::Cooldown}},
                          {"a healer", true, false, {Kind::Cooldown}},
                          {"a tank", false, true, {Kind::Cooldown}}};
    for (Role const& role : roles)
    {
        Overlook::State shipped;
        shipped.What = MindOf(1);
        Overlook::Read(shipped, &PLAIN, role.healer, role.tank);
        std::set<Kind> overlooked;
        for (uint32 nowMs = 0; nowMs < 2000000; nowMs += 5000)
            for (std::size_t kind = 0; kind < Overlook::KIND_COUNT; ++kind)
                if (Overlook::ComesUp(shipped, static_cast<Kind>(kind), [] { return 3u; }, nowMs))
                    overlooked.insert(static_cast<Kind>(kind));
        Check(overlooked == role.on, std::string("at skill 1 ") + role.name + " overlooks the measured kinds alone");
    }

    // a test can still force a tank
    Bot const forcedTank = Set("overlook.refresh:1");
    Overlook::State tank;
    Overlook::Read(tank, &forcedTank, false, true);
    Check(Only(tank, {Kind::Refresh}), "a forced kind holds for a tank too");

    // a key at 0: never, whatever the line says; another setting changes nothing
    Bot const never = Set("overlook.refresh:0+overlook.area:1");
    Overlook::State state;
    state.What = MindOf(1);
    Overlook::Read(state, &never, false, false, LinesAt(1.0f));
    Check(!Overlook::CanOverlook(state, Kind::Refresh) && !Overlook::CanOverlook(state, Kind::Area) &&
              Overlook::CanOverlook(state, Kind::Proc) && Only(state, {Kind::Area}),
          "a key at 0 switches its kind off, at 1 on for good, the others keep their lines");

    // the factor of a side
    auto const strengthBy = [](std::string const& text)
    {
        Bot const bot = Set(text);
        Overlook::State scaled;
        Overlook::Read(scaled, &bot, false, false, LinesAt(0.5f));
        return scaled.Eyes[static_cast<std::size_t>(Kind::Proc)].Strength;
    };
    Check(strengthBy("overlook:0") == 0.0f && strengthBy("overlook:2") == 1.0f && strengthBy("pace:0") == 0.5f,
          "the factor scales the lines, 0 turns all off, without it they stand");

    // the length of the stretches of a side
    auto const lastsBy = [](Bot const& bot)
    {
        Overlook::State longer;
        longer.What = MindOf(1);
        Overlook::Read(longer, &bot, false, false, LinesAt(1.0f));
        uint32 const nowMs = MomentOf(longer, Kind::Refresh, true, 1000);
        return Overlook::ComesUp(longer, Kind::Refresh, [] { return 0u; }, nowMs);
    };
    uint32 const plain = lastsBy(PLAIN);
    uint32 const tripled = lastsBy(Set("overlook.lasts:3"));
    Check(plain > 0 && tripled >= plain * 3 && tripled <= plain * 3 + 3, "a stretch lasts by the test's factor");
    Tune::TuneSet set;
    std::string error;
    Check(!Tune::Parse("overlook:2.1", set, error) && !Tune::Parse("overlook:-1", set, error), "the factor is 0 to 2");
}

void TestCurves()
{
    using Overlook::ShareOf;
    Check(ShareOf(MindOf(0), 2.0f, 9) == 0.0f, "full ability overlooks nothing");
    Check(ShareOf(MindOf(99), 1.0f, 3) < 0.03f, "99 next to nothing, under load too");
    Check(ShareOf(MindOf(80), 1.0f, 0) < 0.1f && ShareOf(MindOf(80), 1.0f, 0) > 0.03f, "80 rarely");
    Check(ShareOf(MindOf(5), 1.0f, 0) > 0.5f, "5 often");
    Check(ShareOf(MindOf(1), 2.0f, 9) < 1.0f && ShareOf(MindOf(5), 2.0f, 9) < ShareOf(MindOf(1), 2.0f, 9),
          "never all, and the weaker one stays weaker, whatever load and factor");
    Check(ShareOf(MindOf(1), 0.0f, 3) == 0.0f && ShareOf(MindOf(20), 1.0f, 0) < ShareOf(MindOf(20), 2.0f, 0),
          "no strength, no share; more strength, more of it");
    bool falls = true;
    bool loads = true;
    bool lasts = true;
    for (std::size_t i = 0; i < std::size(SKILLS); ++i)
    {
        Overlook::Mind const mind = MindOf(SKILLS[i]);
        for (uint32 burdens = 0; burdens < 3; ++burdens)
        {
            loads &= ShareOf(mind, 1.0f, burdens) <= ShareOf(mind, 1.0f, burdens + 1) &&
                     Overlook::LastsMs(mind, Kind::Proc, burdens) < Overlook::LastsMs(mind, Kind::Proc, burdens + 1);
            if (i)
            {
                falls &= ShareOf(mind, 1.0f, burdens) < ShareOf(MindOf(SKILLS[i - 1]), 1.0f, burdens);
                lasts &= Overlook::LastsMs(mind, Kind::Cooldown, burdens) <
                         Overlook::LastsMs(MindOf(SKILLS[i - 1]), Kind::Cooldown, burdens);
            }
        }
        loads &= ShareOf(mind, 1.0f, 3) == ShareOf(mind, 1.0f, 200);
    }
    Check(falls && lasts, "more skill overlooks less often and shorter");
    Check(loads, "more load overlooks more often and longer, up to three burdens");

    // the draws are the curves
    bool shares = true;
    bool middles = true;
    for (uint8 skill : SKILLS)
        for (Kind kind : {Kind::Proc, Kind::Cooldown})
        {
            Overlook::Mind const mind = MindOf(skill, 11);
            std::vector<uint32> drawn;
            constexpr uint32 DRAWS = 40000;
            for (uint32 i = 0; i < DRAWS; ++i)
                if (uint32 const ms = Overlook::DrawMs(mind, kind, 1.0f, 1, i * 977))
                    drawn.push_back(ms);
            shares &= std::fabs(drawn.size() / static_cast<float>(DRAWS) - ShareOf(mind, 1.0f, 1)) < 0.01f;
            std::sort(drawn.begin(), drawn.end());
            float const middle = Overlook::LastsMs(mind, kind, 1);
            float const slack = skill >= 95 ? 0.15f : 0.05f;  // few draws
            middles &= std::fabs(drawn[drawn.size() / 2] / middle - 1.0f) < slack && drawn.back() <= middle * 2.8f &&
                       drawn.front() >= middle * 0.35f;
        }
    Check(shares, "the draws have the share of the curve");
    Check(middles, "their middle is the curve's, none is far from it");

    uint32 same = 0;
    uint32 both = 0;
    for (uint32 i = 0; i < 1000; ++i)
    {
        uint32 const one = Overlook::DrawMs(MindOf(20, 1), Kind::Area, 1.0f, 0, i * 5000);
        same += one == Overlook::DrawMs(MindOf(20, 1), Kind::Area, 1.0f, 0, i * 5000);
        both += (one != 0) == (Overlook::DrawMs(MindOf(20, 2), Kind::Area, 1.0f, 0, i * 5000) != 0);
    }
    Check(same == 1000 && both < 700, "an occasion's draw is always the same, another bot has its own");

    Check(Overlook::EnemiesThatWeigh(0, 0, false) == 0 && Overlook::EnemiesThatWeigh(0, 2, false) == 1 &&
              Overlook::EnemiesThatWeigh(0, 12, false) == 2 && Overlook::EnemiesThatWeigh(0, 12, true) == 0 &&
              Overlook::EnemiesThatWeigh(3, 0, true) == 3 && Overlook::EnemiesThatWeigh(2, 1, false) == 3,
          "each player weighs, a crowd of creatures as two, a tank's creatures not");
}

void TestOccasion()
{
    using Overlook::Occasion;
    Occasion row;
    Check(!row.Begins(false, 1, 100) && row.Begins(true, 1, 200) && !row.Begins(true, 1, 300),
          "it begins once, with the first check that finds it up");
    // it flickers
    bool begins = false;
    for (uint32 nowMs = 400; nowMs < 20000; nowMs += 100)
        begins |= row.Begins(nowMs % 700 < 300, 1, nowMs);
    Check(!begins, "a flicker begins nothing anew");
    row.Begins(true, 1, 20000);
    row.Begins(false, 1, 20100);
    Check(!row.Begins(true, 1, 20100 + Overlook::QUIET_MS - 1), "gone for a moment only: the same one");
    // no look during a cast
    Check(!row.Begins(true, 1, 30000), "no check for long is not gone");
    row.Begins(false, 1, 30100);
    Check(!row.Begins(true, 1, 38000), "gone in one check, not looked at after it: the same one");
    row.Begins(false, 1, 40000);
    row.Begins(false, 1, 40000 + Overlook::QUIET_MS);
    Check(row.Begins(true, 1, 43000), "gone for long: a new one");
    Check(row.Begins(true, 2, 43100) && !row.Begins(true, 2, 43200), "a new fight begins it anew");
}

void TestStretch()
{
    uint32 draws = 0;
    auto const calm = [&draws]
    {
        ++draws;
        return 0u;
    };

    Overlook::State state = StateOf(20, 1.0f);
    uint32 const at = MomentOf(state, Kind::Refresh, true, 5000);
    uint32 const lasts = Overlook::ComesUp(state, Kind::Refresh, calm, at);
    Check(lasts > 0 && draws == 1 && Hidden(state, Kind::Refresh, at) && Hidden(state, Kind::Refresh, at + lasts - 1) &&
              !Hidden(state, Kind::Refresh, at + lasts),
          "a kind is overlooked for the whole stretch, then noticed");
    Check(!Hidden(state, Kind::Proc, at) && !Hidden(state, Kind::Upkeep, at), "the other kinds are seen");
    Check(Overlook::ComesUp(state, Kind::Refresh, calm, at + lasts / 2) == 0 && draws == 1 &&
              !Hidden(state, Kind::Refresh, at + lasts),
          "what else comes up meanwhile falls into the stretch, without a draw");
    bool looks = true;
    for (uint32 ms = 0; ms < Overlook::LOOK_MS; ms += 50)
        looks &= Overlook::ComesUp(state, Kind::Refresh, calm, at + lasts + ms) == 0;
    Check(looks && draws == 1, "noticed, the bot looks for a while: nothing of the kind is overlooked");
    Overlook::ComesUp(state, Kind::Refresh, calm, at + lasts + Overlook::LOOK_MS);
    Check(draws == 2, "then the next occasion has its own draw");

    state = StateOf(20, 1.0f);
    uint32 const seenAt = MomentOf(state, Kind::Proc, false, 5000);
    Check(Overlook::ComesUp(state, Kind::Proc, calm, seenAt) == 0 && !Hidden(state, Kind::Proc, seenAt) &&
              !Hidden(state, Kind::Proc, seenAt + 10000),
          "a seen one stays seen");

    // the bot has nothing else to press
    state = StateOf(20, 1.0f);
    uint32 const idleAt = MomentOf(state, Kind::Area, true, 5000);
    uint32 const longMs = Overlook::ComesUp(state, Kind::Area, calm, idleAt);
    draws = 0;
    Overlook::Notice(state, Kind::Area, idleAt + 100);
    Check(longMs > 100 && Hidden(state, Kind::Area, idleAt + 99) && !Hidden(state, Kind::Area, idleAt + 100) &&
              Overlook::ComesUp(state, Kind::Area, calm, idleAt + 99 + Overlook::LOOK_MS) == 0 && draws == 0,
          "noticed for want of another button, the bot looks for a while from then on");

    // the reason to keep a cooldown
    state = StateOf(5, 1.0f);
    uint32 const keepAt = MomentOf(state, Kind::Keep, true, 5000);
    uint32 const spends = Overlook::ComesUp(state, Kind::Keep, calm, keepAt);
    draws = 0;
    bool spent = true;
    for (uint32 ms = 0; ms < spends; ms += 10)
        spent &= Overlook::ComesUp(state, Kind::Cooldown, calm, keepAt + ms) == 0 &&
                 !Hidden(state, Kind::Cooldown, keepAt + ms);
    Check(spent && draws == 0, "who overlooks why to keep a cooldown has it in mind: it is spent at once");

    // the clock wraps
    state = StateOf(1, 1.0f);
    uint32 const late = MomentOf(state, Kind::Upkeep, true, 0xFFFFFF00u);
    uint32 const over = Overlook::ComesUp(state, Kind::Upkeep, calm, late);
    Check(late >= 0xFFFFFF00u && over > 300 && Hidden(state, Kind::Upkeep, late + 299) &&
              !Hidden(state, Kind::Upkeep, late + over),
          "a stretch runs over the clock's end");
    Overlook::BeginFight(state, late + over / 2);
    Check(Hidden(state, Kind::Upkeep, late + over / 2) && state.Fight == 1, "a stretch runs on into the next fight");
    Overlook::BeginFight(state, late + over + Overlook::LOOK_MS);
    Check(!Hidden(state, Kind::Upkeep, late + 299), "a fight forgets what is over");

    // another skill, or the kind's line off: the stretch that runs is over
    for (bool skill : {true, false})
    {
        state = StateOf(5, 1.0f);
        uint32 const from = MomentOf(state, Kind::Upkeep, true, 5000);
        Overlook::ComesUp(state, Kind::Upkeep, calm, from);
        bool const before = Hidden(state, Kind::Upkeep, from);
        Overlook::Read(state, &PLAIN, false, false, LinesAt(1.0f));
        bool const kept = Hidden(state, Kind::Upkeep, from);
        if (skill)
            Overlook::SetMind(state, MindOf(0));
        else
            Overlook::Read(state, &PLAIN, false, false, LinesAt(0.0f));
        Check(before && kept && !Hidden(state, Kind::Upkeep, from),
              skill ? "another skill ends a stretch"
                    : "a line that goes off ends its stretch, reading it again does not");
    }

    Overlook::State full = StateOf(0, 1.0f);
    draws = 0;
    for (uint32 nowMs = 0; nowMs < 1000000; nowMs += 5000)
        Overlook::ComesUp(full, Kind::Cooldown, calm, nowMs);
    Check(draws == 0 && !Overlook::CanOverlook(full, Kind::Cooldown), "full ability draws nothing");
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
    Check(OfRow(Spender("holy light").When(Has("divine shield"), HealthBelow(80))) == Kind::None &&
              OfRow(Aoe("challenging shout", Centre::Self, 4).When(Grouped())) == Kind::None,
          "the bot's heal for itself and the taunt of all are never overlooked");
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
              Word(kind) + ": takes rows, leaves a button and a finisher in every spec" + idle + unspent);
    }
    Check(!healerProc, "no healer table has a Proc row (else LINES needs its line)");

    // The worst moment, every kind overlooked at once: a row without a condition of its own is left to press
    std::string idle;
    for (spec::TableView const& table : tables)
        if (std::none_of(table.rows, table.rows + table.count,
                         [](spec::Row const& row)
                         {
                             return (row.kind == spec::Kind::Spender || row.kind == spec::Kind::Builder ||
                                     row.kind == spec::Kind::Filler || row.kind == spec::Kind::Heal) &&
                                    OverlookRowRules::OfRow(row) == Kind::None;
                         }))
            idle += " " + std::string(table.name);
    Check(idle.empty(), "with every kind overlooked every spec keeps a button" + idle);

    // SpecRowTrigger::FamilyEligible: a member that is overlooked keeps the turn, so its family must be of its kind.
    // The wards against a cast are in no family (the core gives them no specific)
    std::string mixed;
    for (spec::TableView const& table : tables)
        for (std::size_t i = 0; i < table.count; ++i)
            for (std::size_t j = 0; j < i; ++j)
            {
                spec::Row const& a = table.rows[i];
                spec::Row const& b = table.rows[j];
                if (ExclusiveRowRules::Applies(a) && ExclusiveRowRules::Applies(b) &&
                    ExclusiveRowRules::SameUnit(a.subject, b.subject) &&
                    !OverlookRowRules::HasTerm(a, spec::Atom::CastAtMe) &&
                    !OverlookRowRules::HasTerm(b, spec::Atom::CastAtMe) &&
                    OverlookRowRules::OfRow(a) != OverlookRowRules::OfRow(b))
                    mixed += " " + std::string(b.action) + "/" + std::string(a.action);
            }
    Check(mixed.empty(), "renewals on one unit are of one kind" + mixed);

    // a name of the lists that no table asks any more is stale
    for (std::string_view name : OverlookRowRules::AREA_TAUNTS)
        Check(std::any_of(tables.begin(), tables.end(),
                          [name](spec::TableView const& table)
                          {
                              return std::any_of(table.rows, table.rows + table.count, [name](spec::Row const& row)
                                                 { return row.kind == spec::Kind::Aoe && row.action == name; });
                          }),
              "an area row is '" + std::string(name) + "'");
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
            std::printf("%s\t%.*s\t%d\t%d\t%s\n", Word(static_cast<Kind>(k)).c_str(),
                        static_cast<int>(table.name.size()), table.name.data(), static_cast<int>(table.role), count,
                        line.c_str());
        }
}
// A fight of ten minutes on one target: the first row that is ready and seen goes, a cast each global cooldown. Idle
// hands notice what they overlooked (Engine::DoNextAction)
struct Button
{
    Kind kind = Kind::None;
    uint32 cooldownMs = 0;  // 0: always ready
};

struct Tally
{
    double perMinute = 0.0;
    double late = 0.0;  // the share of the time a row was ready but overlooked
};

Tally Press(std::vector<Button> const& buttons, uint8 skill, uint64 guid)
{
    constexpr uint32 GLOBAL_MS = 1500;
    constexpr uint32 FIGHT_MS = 600000;
    Overlook::State state = StateOf(skill, 1.0f, false, guid);
    std::vector<Overlook::Occasion> occasions(buttons.size());
    std::vector<uint32> readyAt(buttons.size(), 0);
    uint32 presses = 0;
    uint64 lateMs = 0;
    for (uint32 nowMs = 1; nowMs < FIGHT_MS;)
    {
        std::size_t goes = buttons.size();
        std::size_t hidden = buttons.size();
        uint32 next = nowMs + GLOBAL_MS;
        for (std::size_t i = 0; i < buttons.size(); ++i)
        {
            bool const due = readyAt[i] <= nowMs;
            if (occasions[i].Begins(due, state.Fight, nowMs))
                Overlook::ComesUp(state, buttons[i].kind, [] { return 1u; }, nowMs);
            if (!due)
                next = std::min(next, readyAt[i]);
            else if (Hidden(state, buttons[i].kind, nowMs))
                hidden = std::min(hidden, i);
            else
                goes = std::min(goes, i);
        }

        uint32 stepMs = std::max(next - nowMs, 1u);
        if (goes < buttons.size())
        {
            ++presses;
            readyAt[goes] = nowMs + buttons[goes].cooldownMs;
            stepMs = GLOBAL_MS + Pace::MashGapMs;
        }
        else if (hidden < buttons.size())
        {
            Overlook::Notice(state, buttons[hidden].kind, nowMs);
            stepMs = Pace::MashGapMs;
        }
        lateMs += hidden < buttons.size() ? stepMs : 0;
        nowMs += stepMs;
    }
    return {presses * 60000.0 / FIGHT_MS, static_cast<double>(lateMs) / FIGHT_MS};
}

void TestPresses()
{
    struct Spec
    {
        char const* name;
        std::vector<Button> buttons;
    };
    Spec const specs[] = {
        {"with a filler",
         {{Kind::Refresh, 18000}, {Kind::Refresh, 15000}, {Kind::Proc, 12000}, {Kind::Situation, 8000}, {}}},
        {"without a filler",
         {{Kind::Area, 10000}, {Kind::Proc, 15000}, {Kind::None, 4000}, {Kind::None, 8000}, {Kind::Area, 8000}}},
        {"with nothing it cannot overlook", {{Kind::Area, 6000}, {Kind::Proc, 9000}, {Kind::Refresh, 12000}}},
    };
    for (Spec const& spec : specs)
    {
        double perMinute[2] = {};
        double late[2] = {};
        for (uint64 guid = 1; guid <= 20; ++guid)
            for (int weak : {0, 1})
            {
                Tally const tally = Press(spec.buttons, weak ? 5 : 0, guid);
                perMinute[weak] += tally.perMinute / 20;
                late[weak] += tally.late / 20;
            }
        char line[160];
        std::snprintf(line, sizeof(line),
                      "%s skill 5 presses as often: %.1f a minute, %.1f at full ability; %.0f%% late", spec.name,
                      perMinute[1], perMinute[0], late[1] * 100);
        // a row that is late comes less often, so a spec without a filler presses a little less
        Check(perMinute[1] > perMinute[0] * 0.97 && late[1] > late[0], line);
    }
}

// A consideration that comes up, is answered as soon as it is seen, and comes up again gapMs later
struct Fight
{
    double overlooked = 0.0;  // the share of the time
    double missed = 0.0;      // the share of the occasions
    double middleS = 0.0;     // of the stretches
};

Fight Play(uint8 skill, Kind kind, uint32 gapMs, uint32 burdens, float strength = 1.0f)
{
    constexpr uint32 OCCASIONS = 20000;
    Overlook::State state = StateOf(skill, strength, false, 3);
    std::vector<uint32> stretches;
    uint64 hidden = 0;
    uint64 total = 0;
    uint32 nowMs = 0;
    for (uint32 i = 0; i < OCCASIONS; ++i)
    {
        uint32 const ms = Overlook::ComesUp(state, kind, [burdens] { return burdens; }, nowMs);
        if (ms)
            stretches.push_back(ms);
        hidden += ms;
        total += ms + gapMs;
        nowMs += ms + gapMs;
    }
    std::sort(stretches.begin(), stretches.end());
    return {static_cast<double>(hidden) / total, static_cast<double>(stretches.size()) / OCCASIONS,
            stretches.empty() ? 0.0 : stretches[stretches.size() / 2] / 1000.0};
}

void Curves()
{
    struct Case
    {
        Kind kind;
        uint32 gapMs;
    };
    constexpr Case CASES[] = {{Kind::Proc, 10000},      {Kind::Refresh, 10000}, {Kind::Upkeep, 20000},
                              {Kind::Cooldown, 120000}, {Kind::Area, 10000},    {Kind::Situation, 8000}};
    std::printf("kind (comes up every)\tburdens");
    for (uint8 skill : SKILLS)
        std::printf("\t%u", skill);
    std::printf("\n");
    for (Case const& at : CASES)
        for (uint32 burdens : {0u, 1u, 3u})
        {
            std::printf("%s (%u s)\t%u", Word(at.kind).c_str(), at.gapMs / 1000, burdens);
            for (uint8 skill : SKILLS)
            {
                Fight const fight = Play(skill, at.kind, at.gapMs, burdens);
                std::printf("\t%.0f%% of time, %.0f%% of cases, %.1f s", fight.overlooked * 100, fight.missed * 100,
                            fight.middleS);
            }
            std::printf("\n");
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
    if (argc > 1 && std::string_view(argv[1]) == "--curves")
    {
        Curves();
        return 0;
    }
    TestLines();
    TestCurves();
    TestOccasion();
    TestStretch();
    TestPresses();
    TestRows();
    TestTables();
    std::printf("overlook: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
