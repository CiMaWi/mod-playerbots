/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of what waits for a bot's reaction (skill-reaction VS14; AnswerRowRules.h): every row of every class
// table, its action's answer beside the one the old list of names gave (frozen here, with the list of the healing
// actions it asked by their class). A difference passes only with a reason in ACCEPTED, and a reason only with its
// difference. `--list` prints every action of every table, old and new.
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Bot/Skill /I src/Bot/Engine ... (tests/selftests.json lists the folders)

#include <array>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "AnswerRowRules.h"
#include "ArmsTable.h"
#include "BeastMasteryTable.h"
#include "CombatKinds.h"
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
#include "PaladinProtectionTable.h"
#include "ProtectionTable.h"
#include "ReactionAnswer.h"
#include "RestoTable.h"
#include "RetributionTable.h"
#include "RogueAssassinationTable.h"
#include "RogueCombatTable.h"
#include "RogueSubtletyTable.h"
#include "ShadowTable.h"
#include "SpecTable.h"
#include "SurvivalTable.h"
#include "WarlockAfflictionTable.h"
#include "WarlockDemonologyTable.h"
#include "WarlockDestructionTable.h"

namespace
{
using C = SkillNoticeCategory;
using R = ReactionAnswer;

int passed = 0;
int failed = 0;

void Check(bool pass, std::string const& name)
{
    std::printf("%s %s\n", pass ? "PASS" : "FAIL", name.c_str());
    (pass ? passed : failed)++;
}

constexpr std::array<char const*, 9> CATEGORY_WORDS = {
    "none", "interrupt", "defensive", "dispel", "crowd control", "cc break", "target switch", "movement", "heal"};
constexpr std::array<char const*, 12> ANSWER_WORDS = {
    "none",       "its cast", "its target", "its aura",   "the hold",           "the root",
    "the ground", "danger",   "new target", "its health", "the group's health", "the cast at the bot"};

std::string Word(ActionAnswer answer)
{
    return std::string(CATEGORY_WORDS[static_cast<std::size_t>(answer.Category)]) + "/" +
           ANSWER_WORDS[static_cast<std::size_t>(answer.Answer)];
}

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

// The old rule, frozen on 2026-12-23: SkillStrategy.cpp's CategoryTable, its suffix rule, the movement names of
// LookupAnswer and the class of the healing actions
ActionAnswer OldAnswer(std::string const& name)
{
    static std::map<std::string, C> const table = {
        {"kick", C::Interrupt},
        {"kick on enemy healer", C::Interrupt},
        {"kidney shot", C::Interrupt},
        {"pummel", C::Interrupt},
        {"pummel on enemy healer", C::Interrupt},
        {"pummel swap", C::Interrupt},
        {"pummel swap on enemy healer", C::Interrupt},
        {"shield bash", C::Interrupt},
        {"shield bash on enemy healer", C::Interrupt},
        {"wind shear", C::Interrupt},
        {"wind shear on enemy healer", C::Interrupt},
        {"mind freeze", C::Interrupt},
        {"mind freeze on enemy healer", C::Interrupt},
        {"strangulate", C::Interrupt},
        {"strangulate on enemy healer", C::Interrupt},
        {"spell lock", C::Interrupt},
        {"spell lock on enemy healer", C::Interrupt},
        {"silence", C::Interrupt},
        {"silence on enemy healer", C::Interrupt},
        {"silencing shot", C::Interrupt},
        {"silencing shot on enemy healer", C::Interrupt},
        {"counterspell", C::Interrupt},
        {"counterspell on enemy healer", C::Interrupt},
        {"bash", C::Interrupt},
        {"bash on enemy healer", C::Interrupt},
        {"ice block", C::Defensive},
        {"divine shield", C::Defensive},
        {"divine protection", C::Defensive},
        {"divine protection on party", C::Defensive},
        {"evasion", C::Defensive},
        {"cloak of shadows", C::Defensive},
        {"vanish", C::Defensive},
        {"cower", C::Defensive},
        {"feint", C::Defensive},
        {"dismantle", C::Defensive},
        {"feign death", C::Defensive},
        {"fade", C::Defensive},
        {"invisibility", C::Defensive},
        {"soulshatter", C::Defensive},
        {"barkskin", C::Defensive},
        {"survival instincts", C::Defensive},
        {"shield wall", C::Defensive},
        {"last stand", C::Defensive},
        {"intimidating shout", C::Defensive},
        {"spell reflection", C::Defensive},
        {"icebound fortitude", C::Defensive},
        {"deterrence", C::Defensive},
        {"pain suppression", C::Defensive},
        {"pain suppression on party", C::Defensive},
        {"guardian spirit on party", C::Defensive},
        {"hand of freedom on party", C::Defensive},
        {"master's call on party", C::Defensive},
        {"dispersion", C::Defensive},
        {"blink back", C::Defensive},
        {"stoneform", C::Defensive},
        {"set grounding totem", C::Defensive},
        {"set tremor totem", C::Defensive},
        {"tremor totem", C::Defensive},
        {"dispel magic", C::Dispel},
        {"dispel magic on party", C::Dispel},
        {"dispel magic on target", C::Dispel},
        {"mass dispel", C::Dispel},
        {"purge", C::Dispel},
        {"devour magic purge", C::Dispel},
        {"devour magic on party", C::Dispel},
        {"tranquilizing shot", C::Dispel},
        {"cleanse magic", C::Dispel},
        {"cleanse magic on party", C::Dispel},
        {"cleanse poison", C::Dispel},
        {"cleanse poison on party", C::Dispel},
        {"cleanse disease", C::Dispel},
        {"cleanse disease on party", C::Dispel},
        {"purify poison", C::Dispel},
        {"purify poison on party", C::Dispel},
        {"purify disease", C::Dispel},
        {"purify disease on party", C::Dispel},
        {"cleanse spirit", C::Dispel},
        {"cleanse spirit curse on party", C::Dispel},
        {"cleanse spirit poison on party", C::Dispel},
        {"cleanse spirit disease on party", C::Dispel},
        {"cure toxins", C::Dispel},
        {"cure toxins poison on party", C::Dispel},
        {"cure toxins disease on party", C::Dispel},
        {"cleansing totem", C::Dispel},
        {"set cleansing totem", C::Dispel},
        {"remove curse", C::Dispel},
        {"remove curse on party", C::Dispel},
        {"cure disease", C::Dispel},
        {"cure disease on party", C::Dispel},
        {"cure poison", C::Dispel},
        {"cure poison on party", C::Dispel},
        {"abolish disease", C::Dispel},
        {"abolish disease on party", C::Dispel},
        {"abolish poison", C::Dispel},
        {"abolish poison on party", C::Dispel},
        {"polymorph", C::CrowdControl},
        {"hex", C::CrowdControl},
        {"sap", C::CrowdControl},
        {"shackle undead", C::CrowdControl},
        {"blind", C::CrowdControl},
        {"kidney shot on snare target", C::CrowdControl},
        {"gouge", C::CrowdControl},
        {"fear", C::CrowdControl},
        {"cyclone", C::CrowdControl},
        {"hibernate", C::CrowdControl},
        {"entangling roots", C::CrowdControl},
        {"wyvern sting", C::CrowdControl},
        {"repentance", C::CrowdControl},
        {"repentance on enemy healer", C::CrowdControl},
        {"repentance on snare target", C::CrowdControl},
        {"hammer of justice", C::CrowdControl},
        {"hammer of justice on enemy healer", C::CrowdControl},
        {"hammer of justice on snare target", C::CrowdControl},
        {"shockwave on snare target", C::CrowdControl},
        {"team cc", C::CrowdControl},
        {"pvp trinket", C::CrowdControlBreak},
        {"every man for himself", C::CrowdControlBreak},
        {"will of the forsaken", C::CrowdControlBreak},
        {"escape artist", C::CrowdControlBreak},
        {"berserker rage", C::CrowdControlBreak},
        {"heroic fury", C::CrowdControlBreak},
        {"lichborne", C::CrowdControlBreak},
        {"hand of freedom", C::CrowdControlBreak},
        {"master's call", C::CrowdControlBreak},
        {"dispel cc on party", C::Dispel},
        {"dps assist", C::TargetSwitch},
        {"tank assist", C::TargetSwitch},
        {"attack enemy player", C::TargetSwitch},
        {"cc retarget", C::TargetSwitch},
        {"attack enemy flag carrier", C::TargetSwitch},
        {"avoid aoe", C::Movement},
    };
    static std::set<std::string> const movement = {"hand of freedom", "hand of freedom on party",
                                                   "escape artist",   "heroic fury",
                                                   "master's call",   "master's call on party"};
    static std::set<std::string> const heals = {
        "binding heal on party",
        "chain heal on party",
        "circle of healing on party",
        "desperate prayer",
        "divine protection on party",
        "flash heal",
        "flash heal on party",
        "flash of light",
        "flash of light on party",
        "gift of the naaru",
        "greater heal",
        "greater heal on party",
        "guardian spirit on party",
        "hand of sacrifice on party",
        "heal",
        "heal on party",
        "healing touch",
        "healing touch on party",
        "healing wave",
        "healing wave on party",
        "holy light",
        "holy light on party",
        "holy shock on party",
        "lay on hands",
        "lay on hands on party",
        "lesser heal",
        "lesser heal on party",
        "lesser healing wave",
        "lesser healing wave on party",
        "lifeblood",
        "lightwell",
        "nourish on party",
        "penance on party",
        "power word: shield on not full",
        "power word: shield on party",
        "prayer of healing on party",
        "prayer of mending on party",
        "regrowth",
        "regrowth on party",
        "rejuvenation",
        "rejuvenation blanket",
        "rejuvenation on not full",
        "rejuvenation on party",
        "renew",
        "renew on party",
        "riptide",
        "riptide on party",
        "swiftmend on party",
        "tranquility",
        "wild growth blanket",
        "wild growth on party",
    };
    C category = C::None;
    if (auto const it = table.find(name); it != table.end())
        category = it->second;
    else if (name.size() > 6 && name.ends_with(" on cc"))
        category = C::CrowdControl;
    else if (heals.count(name))
        category = C::Heal;

    if (movement.count(name))
        return {category, R::BreakMovement};
    switch (category)
    {
        case C::Interrupt:
            return {category, R::Interrupt};
        case C::Defensive:
            return {category, R::Defend};
        case C::Dispel:
            return {category, R::Dispel};
        case C::CrowdControl:
            return {category, R::Control};
        case C::CrowdControlBreak:
            return {category, R::Break};
        case C::TargetSwitch:
            return {category, R::SwitchTarget};
        case C::Movement:
            return {category, R::LeaveGround};
        case C::Heal:
            return {category, R::Heal};
        default:
            return {};
    }
}

struct Difference
{
    std::set<std::string> actions;
    ActionAnswer from;
    ActionAnswer to;
    char const* reason;
};

std::vector<Difference> const& Accepted()
{
    using namespace AnswerRowRules;
    static std::vector<Difference> const accepted = {
        {{"anti-magic zone", "death coil", "death pact", "frenzied regeneration", "howl of terror", "mana shield",
          "mark of blood", "psychic scream", "retaliation", "rune tap", "sacrifice", "shamanistic rage",
          "stoneclaw totem", "vampiric blood"},
         NO_ANSWER,
         DEFEND,
         "Waits now: a defensive button like those the old list held"},
        {{"ice barrier", "power word: shield"},
         NO_ANSWER,
         DEFEND,
         "Waits now, its standing row too: a shield put on under attack answers the attack; both rows are one button"},
        {{"anti-magic shell", "fire ward", "frost ward", "shadow ward"},
         NO_ANSWER,
         WARD,
         "Waits now: a ward against a cast at the bot, dated from that cast's bar"},
        {{"spell reflection"}, DEFEND, WARD, "Another date: the cast it answers, not the bot's danger"},
        {{"hand of protection on party"},
         NO_ANSWER,
         DEFEND,
         "Waits now: it saves a friend, dated from the friend's health"},
        {{"spellsteal"},
         NO_ANSWER,
         DISPEL,
         "Waits now: a purge like Purge and Dispel Magic, forgotten in the old list"},
        {{"chains of ice", "concussion blow", "concussive shot", "hamstring", "wing clip"},
         NO_ANSWER,
         CONTROL,
         "Waits now: a slow or stun on a chaser, as Gouge, Blind and Hammer of Justice beside it always did"},
        {{"turn undead"}, NO_ANSWER, CONTROL, "Waits now: crowd control, missing in the old list"},
        {{"reshift bear form", "reshift cat form", "reshift dire bear form", "reshift moonkin form"},
         NO_ANSWER,
         BREAK_MOVEMENT,
         "Waits now: the form taken again is an answer to a root or slow, as Hand of Freedom is"},
        {{"divine hymn"},
         NO_ANSWER,
         HEAL_GROUP,
         "Waits now: a heal by its row, dated from the friend who needs it most"},
        {{"chain heal on party", "circle of healing on party", "power word: shield on not full",
          "prayer of healing on party", "prayer of mending on party", "riptide on party", "tranquility",
          "wild growth on party"},
         HEAL,
         HEAL_GROUP,
         "Same date, its patient's health; Tranquility, cast on the bot, from the friend who needs it most"},
        {{"drain life", "enraged regeneration", "health funnel", "mend pet"},
         NO_ANSWER,
         HEAL,
         "Waits now: a heal by its row, whose action is no healing class; dated from the health of the bot or its pet"},
        {{"hammer of justice", "hammer of justice on enemy healer"},
         CONTROL,
         INTERRUPT,
         "Another date: the cast it stops, as every other interrupt; without a bar it is dated as before"},
        {{"blink back"},
         DEFEND,
         BREAK,
         "Another date: the stun or root it ends; without one its own danger, as before"},
        {{"desperate prayer", "lay on hands"},
         HEAL,
         DEFEND,
         "Another date: the bot's danger, a rare button like the other defensive ones"},
        {{"guardian spirit on party"},
         DEFEND,
         HEAL,
         "Same date, the friend's health; as a heal the healer has the button at hand"},
        {{"sap"},
         CONTROL,
         NO_ANSWER,
         "Waits no more: opening a fight is not delayed (VS.17); the bot picks its moment out of stealth"},
        {{"set grounding totem", "set tremor totem"},
         DEFEND,
         NO_ANSWER,
         "Waits no more: sets the totem bar, which answers nothing"},
        {{"set cleansing totem", "cleansing totem"},
         DISPEL,
         NO_ANSWER,
         "Waits no more: sets the totem bar or keeps a totem standing, which answers nothing"},
        {{"tremor totem"},
         DEFEND,
         NO_ANSWER,
         "Waits no more: it stands before the fear comes (the row asks what an enemy may have ready), or is kept up"},
        {{"rejuvenation blanket", "wild growth blanket"},
         HEAL,
         NO_ANSWER,
         "Waits no more: put on in advance; the upkeep of effects answers no hit"},
        {{"flash of light", "holy light"},
         HEAL,
         NO_ANSWER,
         "Waits no more: healing up under Divine Shield, planned with the shield (Holy alone; elsewhere a heal as "
         "before)"},
    };
    return accepted;
}

void TestTables(bool list)
{
    std::set<std::string> used;
    int same = 0;
    int differing = 0;
    for (spec::TableView const& table : RealTables())
    {
        std::string const name(table.name);
        std::set<std::string> done;
        for (std::size_t i = 0; i < table.count; ++i)
        {
            std::string const action(table.rows[i].action);
            if (!done.insert(action).second)
                continue;

            ActionAnswer const before = OldAnswer(action);
            AnswerRowRules::RowAnswer const now = AnswerRowRules::OfTable(table, action);
            char const* reason = nullptr;
            for (Difference const& difference : Accepted())
                if (difference.actions.count(action) && difference.from == before && difference.to == now.Answer)
                    reason = difference.reason;

            std::string const text = name + ", " + action + " (" + std::string(spec::KindWord(table.rows[i].kind)) +
                                     "): " + Word(before) + " -> " + Word(now.Answer);
            if (list)
                std::printf("ROW %s%s%s\n", text.c_str(), before == now.Answer ? "" : " | ",
                            before == now.Answer ? ""
                            : reason             ? reason
                                                 : "NO REASON");
            if (before == now.Answer)
                ++same;
            else if (reason)
            {
                ++differing;
                used.insert(action);
            }
            if (!now.Named || (before != now.Answer && !reason))
                Check(false, text + " has a reason");
        }
    }
    std::printf("%d actions of the tables answer as before, %d (%zu names) differ\n", same, differing, used.size());
    Check(same > 0, "every action of every table has the old answer or an accepted new one");

    for (Difference const& difference : Accepted())
        for (std::string const& action : difference.actions)
            if (!used.count(action))
                Check(false, "the accepted difference of " + action + " still exists");
    Check(!used.empty(), "every accepted difference exists");
}

// The exceptions: a row flagged AtOnce would wait by its kind, and its action waits in no table by that row
void TestAtOnce()
{
    std::set<std::string> flagged;
    bool needed = true;
    for (spec::TableView const& table : RealTables())
        for (std::size_t i = 0; i < table.count; ++i)
        {
            spec::Row row = table.rows[i];
            if (!row.atOnce)
                continue;
            flagged.emplace(row.action);
            bool const quiet = AnswerRowRules::OfRow(row) == AnswerRowRules::NO_ANSWER;
            row.atOnce = false;
            needed = needed && quiet && !(AnswerRowRules::OfRow(row) == AnswerRowRules::NO_ANSWER);
        }
    Check(needed, "a row flagged AtOnce does not wait and would by its kind");
    Check(flagged == std::set<std::string>{"berserker rage", "cancel divine sacrifice", "death strike", "divine favor",
                                           "divine sacrifice", "drop mana shield", "nature's swiftness", "raise dead",
                                           "tidal force"},
          "the exceptions are the ones known");
}

void TestRules()
{
    using namespace AnswerRowRules;
    auto const answer = [](spec::TableView const& table, char const* action) { return OfTable(table, action).Answer; };
    Check(answer(deathknight::FrostTable.View(), "death coil") == NO_ANSWER &&
              answer(warlock::AfflictionTable.View(), "death coil") == DEFEND,
          "one name, two classes: the bot's own table decides");
    Check(answer(rogue::CombatTable.View(), "kidney shot") == INTERRUPT &&
              answer(warrior::FuryTable.View(), "berserker rage") == BREAK &&
              answer(deathknight::BloodTable.View(), "death strike") == NO_ANSWER &&
              answer(deathknight::UnholyTable.View(), "raise dead") == NO_ANSWER,
          "rows of different kinds: the topmost that waits decides, a flagged one is passed over");
    Check(answer(hunter::SurvivalTable.View(), "master's call") == BREAK_MOVEMENT &&
              answer(hunter::SurvivalTable.View(), "master's call on party") == FREE_FRIEND &&
              answer(paladin::HolyTable.View(), "hand of freedom on party") == FREE_FRIEND,
          "Master's Call and Hand of Freedom answer the hold on the bot, and on a friend");
    Check(answer(mage::FireTable.View(), "pvp trinket") == BREAK &&
              answer(mage::FireTable.View(), "escape artist") == BREAK_MOVEMENT,
          "the trinket ends every hold, Escape Artist the feet's");
    Check(!OfTable(mage::FireTable.View(), "dps assist").Named, "an action without a row is not named");

    using CombatKinds::Kind;
    Check(OfSpell(Kind::INTERRUPT | Kind::CONTROL, false) == INTERRUPT && OfSpell(Kind::PURGE, false) == DISPEL &&
              OfSpell(Kind::DISPEL_CURSE, false) == DISPEL &&
              OfSpell(Kind::CONTROL | Kind::COOLDOWN, false) == CONTROL &&
              OfSpell(Kind::DEFENSIVE | Kind::COOLDOWN, false) == DEFEND && OfSpell(Kind::HEAL, false) == HEAL &&
              OfSpell(Kind::COOLDOWN, false, true) == DISPEL,
          "a spell without a row answers by what its spell data can do");
    Check(OfSpell(0, true) == HEAL && OfSpell(0, false) == NO_ANSWER && OfSpell(Kind::SELF_HEAL, false) == NO_ANSWER &&
              OfSpell(Kind::CLOSE | Kind::AREA, false) == NO_ANSWER,
          "a healing action whose spell shows no heal is one; a leech, a charge or an area spell answers nothing");
    Check(OfSpell(Kind::CONTROL | Kind::RECOVER | Kind::COOLDOWN, false) == NO_ANSWER &&
              OfSpell(Kind::THREAT_DROP, false) == NO_ANSWER &&
              OfSpell(Kind::THREAT_DROP | Kind::COOLDOWN, false) == DEFEND,
          "Arcane Torrent for its power and a form that lowers threat do not wait, a threat drop does");

    bool names = true;
    for (char const* const action : {"dps assist", "tank assist", "attack enemy player", "attack enemy flag carrier",
                                     "cc retarget", "avoid aoe", "team cc", "dispel cc on party", "attack",
                                     "attack my target", "strike totem", "search hidden", "healthstone", "flee"})
        names = names && OfName(action) == OldAnswer(action);
    Check(names, "what is no spell answers as before");
}
}  // namespace

int main(int argc, char** argv)
{
    TestTables(argc > 1 && std::string_view(argv[1]) == "--list");
    TestAtOnce();
    TestRules();
    std::printf("skill-answer: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
