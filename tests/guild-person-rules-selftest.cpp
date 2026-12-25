/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of how a bot answers a person's guild and whom that guild's bots invite
// (src/Bot/GuildPersonRules.h, guilds WGU6a and WGU6d): the cases, the invariants over random facts, a control per term
// (a broken rule must fail a case), and the share of 10000 personalities that says yes by hours grouped with the
// person, which the first values are judged by.
//
// The invariants: a higher score never turns a yes into a no; more loyalty or more friends there never turns a no into
// a yes; a guildless bot's answer ignores loyalty, friends and rank; rank changes no answer.

#include <array>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

#include "GuildPersonRules.h"

namespace
{
using namespace GuildRules;
using TraitRules::BotTraits;
using TraitRules::Trait;

// The live scale: Playerbots.Company.KnowScore and Playerbots.Company.QuestGroup.CloseFriendScore
constexpr uint32_t KNOW = 60;
constexpr uint32_t KNOW_WELL = 200;
constexpr uint32_t PERSONALITIES = 10000;

int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::cout << "FAIL: " << what << "\n";
    }
}

// The rules the cases run with; a control replaces one
struct Rules
{
    PersonAnswer (*answer)(PersonAsk const&) = AnswerPerson;
    bool (*takes)(GuildFacts const&, uint32_t) = TakesPerson;
    bool (*more)(uint32_t, uint32_t) = BotsBringMore;
    AskVerdict (*mayAsk)(AskFacts) = MayAskForPerson;
    std::optional<std::size_t> (*pick)(std::vector<InviteCandidate> const&, uint32_t) = PickForPerson;
};

PersonAsk Ask(uint32_t score, bool guilded, float sociability = 0.0f, float loyalty = 0.0f, uint32_t friends = 0)
{
    PersonAsk ask;
    ask.score = score;
    ask.knowScore = KNOW;
    ask.knowWellScore = KNOW_WELL;
    ask.guilded = guilded;
    ask.sociability = sociability;
    ask.loyalty = loyalty;
    ask.friendsHere = friends;
    return ask;
}

BotTraits Personality(uint32_t guid)
{
    constexpr std::array<uint8_t, 10> RACES = {1, 2, 3, 4, 5, 6, 7, 8, 10, 11};
    constexpr std::array<uint8_t, 9> CLASSES = {1, 2, 3, 4, 5, 7, 8, 9, 11};
    uint64_t state = guid;
    uint8_t const race = RACES[TraitRules::NextRandom(state) % RACES.size()];
    return TraitRules::Roll(guid, 1, race, CLASSES[TraitRules::NextRandom(state) % CLASSES.size()]);
}

PersonAsk AskOf(BotTraits const& traits, uint32_t score, bool guilded, uint32_t friends)
{
    return Ask(score, guilded, TraitRules::Unit(traits, Trait::Sociability), TraitRules::Unit(traits, Trait::Loyalty),
               friends);
}

std::vector<std::string> CaseFails(Rules const& rules, int& cases)
{
    std::vector<std::string> fails;
    auto expect = [&](bool ok, std::string const& what)
    {
        ++cases;
        if (!ok)
            fails.push_back(what);
    };
    auto answers = [&](PersonAsk const& ask, PersonAnswer want, std::string const& what)
    {
        PersonAnswer const got = rules.answer(ask);
        expect(got == want, what + ": " + PersonAnswerWord(got) + ", not " + PersonAnswerWord(want));
    };

    // Guildless
    answers(Ask(0, false), PersonAnswer::Stranger, "a stranger is refused");
    answers(Ask(KNOW - 1, false, 0.5f), PersonAnswer::Stranger, "a sociable bot still refuses a stranger");
    answers(Ask(0, false, PERSON_VERY_SOCIABLE), PersonAnswer::Join, "a very sociable bot joins a stranger");
    answers(Ask(KNOW, false), PersonAnswer::Join, "a guildless bot that knows the person joins");
    answers(Ask(KNOW, false, -1.0f, 1.0f, 3), PersonAnswer::Join, "loyalty and friends hold no guildless bot");

    // In a guild
    answers(Ask(0, true, 1.0f), PersonAnswer::Stranger, "a bot in a guild refuses every stranger");
    answers(Ask(KNOW, true, 1.0f), PersonAnswer::NotClose, "knowing is not enough to leave a guild");
    answers(Ask(KNOW_WELL - 1, true), PersonAnswer::NotClose, "just short of knowing well");
    answers(Ask(KNOW_WELL, true), PersonAnswer::Join, "knowing well takes a bot along");
    answers(Ask(KNOW_WELL, true, 0.0f, -1.0f), PersonAnswer::Join, "disloyalty lowers nothing below knowing well");
    answers(Ask(399, true, 0.0f, 1.0f), PersonAnswer::Loyal, "a loyal bot wants longer");
    answers(Ask(400, true, 0.0f, 1.0f), PersonAnswer::Join, "and then joins");
    answers(Ask(299, true, 0.0f, 0.0f, 1), PersonAnswer::Friends, "a friend there holds it longer");
    answers(Ask(300, true, 0.0f, 0.0f, 1), PersonAnswer::Join, "and then joins");
    answers(Ask(499, true, 0.0f, 0.0f, 3), PersonAnswer::Friends, "each friend there counts");
    answers(Ask(350, true, 0.0f, 0.5f, 2), PersonAnswer::Friends, "loyalty met, the friends not yet");
    answers(Ask(250, true, 0.0f, 0.5f, 2), PersonAnswer::Loyal, "loyalty not yet met");

    PersonAsk unfilled;
    unfilled.score = 100000;
    answers(unfilled, PersonAnswer::Stranger, "an unfilled scale knows nobody");

    // The bots' own inviting
    expect(rules.more(59, PERSON_GUILD_MEMBERS), "the bots bring in a 60th member");
    expect(!rules.more(60, PERSON_GUILD_MEMBERS), "and no 61st");
    expect(!rules.more(200, PERSON_GUILD_MEMBERS), "nor one more into a guild the person made larger");

    AskFacts askable;
    askable.sameFaction = true;  // by the lowest rank, and a reserved bot
    auto asks = [&](AskVerdict want, void (*change)(AskFacts&), std::string const& what)
    {
        AskFacts facts = askable;
        change(facts);
        expect(rules.mayAsk(facts) == want, what);
    };
    asks(AskVerdict::Ask, [](AskFacts&) {}, "the right is the rank's, and a reserved bot is asked");
    asks(AskVerdict::OtherFaction, [](AskFacts& facts) { facts.sameFaction = false; }, "nobody of the other side");
    asks(AskVerdict::InGuild, [](AskFacts& facts) { facts.inGuild = true; }, "nobody out of a guild");
    asks(AskVerdict::Promised, [](AskFacts& facts) { facts.promised = true; }, "nobody with a charter");
    asks(
        AskVerdict::RefusedLately, [](AskFacts& facts) { facts.sinceRefusal = REFUSAL_REMEMBERED - 1; },
        "nobody that said no this week");
    asks(AskVerdict::Ask, [](AskFacts& facts) { facts.sinceRefusal = REFUSAL_REMEMBERED; }, "again after a week");

    using enum InviteSource;
    std::vector<InviteCandidate> const mixed = {{1, Zone}, {2, GroupedWith}, {3, Friend}, {4, Zone}, {5, Friend}};
    expect(!rules.pick({}, 7), "nobody to ask, nobody picked");
    expect(rules.pick(mixed, 0) == 2u && rules.pick(mixed, 1) == 4u && rules.pick(mixed, 2) == 2u,
           "a friend first, any of them");
    expect(rules.pick({{1, Zone}, {2, GroupedWith}, {4, Zone}}, 5) == 1u, "then one it was grouped with");
    expect(rules.pick({{1, Zone}, {4, Zone}}, 1) == 1u, "then any of its zone, whatever it is worth");

    // Reserved and open bots: the same personality and facts, the same answer
    uint32_t reserved = 1;
    while (!IsReserved(reserved, DEFAULT_RESERVED_PERCENT))
        ++reserved;
    uint32_t open = 1;
    while (IsReserved(open, DEFAULT_RESERVED_PERCENT))
        ++open;
    for (uint32_t guid : {reserved, open})
    {
        std::string const bot = (guid == reserved ? "reserved" : "open") + std::string(" bot ") + std::to_string(guid);
        for (bool guilded : {false, true})
            expect(rules.answer(AskOf(Personality(guid), 1000, guilded, 1)) == PersonAnswer::Join,
                   bot + " joins a person it has long known");
        expect(rules.answer(AskOf(Personality(guid), KNOW, false, 0)) == PersonAnswer::Join,
               bot + " without a guild joins a person it knows");
    }

    // Invariants over random facts
    uint64_t state = 7;
    auto below = [&](uint32_t bound) { return static_cast<uint32_t>(TraitRules::NextRandom(state) % bound); };
    auto unit = [&]() { return static_cast<float>(below(201)) / 100.0f - 1.0f; };
    uint32_t higherScore = 0;
    uint32_t moreTies = 0;
    uint32_t guildless = 0;
    uint32_t ranked = 0;
    for (uint32_t i = 0; i < 20000; ++i)
    {
        PersonAsk const ask = Ask(below(900), below(2), unit(), unit(), below(6));
        bool const yes = rules.answer(ask) == PersonAnswer::Join;

        PersonAsk other = ask;
        other.score += 1 + below(300);
        higherScore += yes && rules.answer(other) != PersonAnswer::Join;

        other = ask;
        other.loyalty += 0.25f;
        moreTies += !yes && rules.answer(other) == PersonAnswer::Join;
        other = ask;
        ++other.friendsHere;
        moreTies += !yes && rules.answer(other) == PersonAnswer::Join;

        if (!ask.guilded)
        {
            other = ask;
            other.loyalty = unit();
            other.friendsHere = below(6);
            guildless += rules.answer(other) != rules.answer(ask);
        }

        other = ask;
        other.rank = static_cast<Rank>(below(5));
        ranked += rules.answer(other) != rules.answer(ask);
    }
    expect(!higherScore, "a higher score never turns a yes into a no");
    expect(!moreTies, "more loyalty or friends never turns a no into a yes");
    expect(!guildless, "a guildless bot ignores loyalty and friends");
    expect(!ranked, "rank changes no answer");

    // All but the most sociable refuse a stranger
    uint32_t taken = 0;
    bool onlySociable = true;
    for (uint32_t guid = 1; guid <= PERSONALITIES; ++guid)
    {
        PersonAsk const ask = AskOf(Personality(guid), 0, false, 0);
        if (rules.answer(ask) == PersonAnswer::Join)
        {
            ++taken;
            onlySociable = onlySociable && ask.sociability >= PERSON_VERY_SOCIABLE;
        }
    }
    expect(taken && taken < PERSONALITIES / 10 && onlySociable,
           "only the most sociable join a stranger: " + std::to_string(taken));

    // The bots' guild and a person who asks
    for (Aim aim : {Aim::Questing, Aim::Raiding, Aim::Professions, Aim::Social})
    {
        GuildFacts guild;
        guild.aim = aim;
        guild.members = 10;
        guild.target = 20;
        expect(rules.takes(guild, 0), "a guild with room takes a person");
        guild.target = 10;
        guild.members = 13;
        expect(!rules.takes(guild, 0), "a guild over its target refuses a person it has no tie to");
        expect(rules.takes(guild, FRIENDS_FULL), "and takes a friend of its members");
    }
    return fails;
}

struct Control
{
    char const* name;
    void (*breaks)(Rules&);
};

constexpr Control CONTROLS[] = {
    {"no score: everybody is known",
     [](Rules& r)
     {
         r.answer = [](PersonAsk const& ask)
         {
             PersonAsk broken = ask;
             broken.score = broken.knowScore;
             return AnswerPerson(broken);
         };
     }},
    {"knowing is enough to leave a guild",
     [](Rules& r)
     {
         r.answer = [](PersonAsk const& ask)
         {
             PersonAsk broken = ask;
             broken.knowWellScore = broken.knowScore;
             return AnswerPerson(broken);
         };
     }},
    {"no sociability",
     [](Rules& r)
     {
         r.answer = [](PersonAsk const& ask)
         {
             PersonAsk broken = ask;
             broken.sociability = 0.0f;
             return AnswerPerson(broken);
         };
     }},
    {"no loyalty",
     [](Rules& r)
     {
         r.answer = [](PersonAsk const& ask)
         {
             PersonAsk broken = ask;
             broken.loyalty = 0.0f;
             return AnswerPerson(broken);
         };
     }},
    {"no friends there",
     [](Rules& r)
     {
         r.answer = [](PersonAsk const& ask)
         {
             PersonAsk broken = ask;
             broken.friendsHere = 0;
             return AnswerPerson(broken);
         };
     }},
    {"the bots invite without a limit", [](Rules& r) { r.more = [](uint32_t, uint32_t) { return true; }; }},
    {"the ladder of the bots' guilds and the reserve hold",
     [](Rules& r) { r.mayAsk = [](AskFacts facts) { return MayAsk(facts); }; }},
    {"the first one listed is invited",
     [](Rules& r)
     {
         r.pick = [](std::vector<InviteCandidate> const& all, uint32_t)
         { return all.empty() ? std::nullopt : std::optional<std::size_t>(0); };
     }},
    {"a guild takes anybody", [](Rules& r) { r.takes = [](GuildFacts const&, uint32_t) { return true; }; }},
};

void Controls()
{
    std::cout << "\nControls, each with one rule broken:\n";
    for (Control const& control : CONTROLS)
    {
        Rules rules;
        control.breaks(rules);
        int cases = 0;
        std::size_t const fails = CaseFails(rules, cases).size();
        std::cout << "  " << control.name << ": " << fails << " cases\n";
        Check(fails > 0, std::string("a case refuses: ") + control.name);
    }
}

void Print()
{
    constexpr std::array<float, 8> HOURS = {0.0f, 0.1f, 0.25f, 0.5f, 0.75f, 1.0f, 2.0f, 4.0f};
    struct Row
    {
        char const* name;
        bool guilded;
        uint32_t friends;
    };
    constexpr Row ROWS[] = {{"no guild", false, 0},
                            {"in a guild, 0 friends there", true, 0},
                            {"in a guild, 1 friend there", true, 1},
                            {"in a guild, 3 friends there", true, 3}};

    std::cout << "\nShare of " << PERSONALITIES
              << " personalities that says yes, by hours grouped with the person (grouped time alone):\n"
              << std::setw(30) << "hours";
    for (float hours : HOURS)
        std::cout << std::setw(8) << hours;
    std::cout << "\n";
    for (Row const& row : ROWS)
    {
        std::cout << std::setw(30) << row.name;
        for (float hours : HOURS)
        {
            // AcquaintanceConfig's default points: 20 on joining a group, 5 a grouped minute
            uint32_t const score = hours > 0.0f ? 20 + static_cast<uint32_t>(300.0f * hours) : 0;
            uint32_t yes = 0;
            for (uint32_t guid = 1; guid <= PERSONALITIES; ++guid)
                yes += AnswerPerson(AskOf(Personality(guid), score, row.guilded, row.friends)) == PersonAnswer::Join;
            std::cout << std::setw(7) << 100.0f * static_cast<float>(yes) / static_cast<float>(PERSONALITIES) << "%";
        }
        std::cout << "\n";
    }
}
}  // namespace

int main()
{
    std::cout << std::fixed << std::setprecision(2);
    int cases = 0;
    std::vector<std::string> const fails = CaseFails(Rules(), cases);
    passed += cases - static_cast<int>(fails.size());
    for (std::string const& what : fails)
        Check(false, what);

    Controls();
    Print();
    std::cout << "guild-person-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
