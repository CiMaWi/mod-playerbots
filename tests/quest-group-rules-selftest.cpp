/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of the quest group's one rule (src/Ai/World/Rpg/QuestGroupRules.h, groups and guilds WS2b). Table
// cases, then a search over generated groups for a counterexample to each invariant:
// 1. a group never has more than four members, nor two further apart in level than the gap;
// 2. a join takes no member below its stay test, the newcomer included;
// 3. the join is stricter than the stay: no group forms and ends on the same inputs;
// 4. with margin 0 and one member the rule is "alone or not";
// 5. every wait ends by its bound;
// 6. an interlude never leaves, an activity always does.

#include <cstdio>
#include <random>
#include <string>
#include <vector>

#include "QuestGroupRules.h"

using namespace Planner::QuestGroupRules;
using Planner::Goals::GoalKind;

namespace
{
int passed = 0;
int failed = 0;

constexpr std::uint32_t SEED = 20261213;
constexpr int SEARCHES = 20000;
constexpr int CANDIDATES = 12;

void Check(bool ok, std::string const& what)
{
    if (ok)
    {
        ++passed;
        return;
    }

    ++failed;
    std::printf("FAIL: %s\n", what.c_str());
}

Member At(float shared, float alone, std::uint8_t level = 20, std::uint32_t friendScore = 0, float sociability = 0.0f)
{
    return Member{{shared, 1.0f}, {alone, 1.0f}, level, friendScore, sociability};
}

void Table()
{
    Tuning const tuning;
    Check(Stays(At(9.0f, 10.0f), tuning), "ten percent below alone stays");
    Check(!Stays(At(8.9f, 10.0f), tuning), "more than ten percent below alone leaves");
    Check(Margin(At(1.0f, 1.0f), tuning) == 0.1f, "a stranger's margin is the base");
    Check(!Stays(At(8.0f, 10.0f), tuning), "a stranger does not give up a fifth");
    Check(Stays(At(7.6f, 10.0f, 20, tuning.CloseFriendScore, 1.0f), tuning),
          "the most sociable close friend gives up a quarter");
    Check(!Stays(At(7.4f, 10.0f, 20, tuning.CloseFriendScore * 10, 1.0f), tuning), "and no more");
    Check(Margin(At(1.0f, 1.0f, 20, 0, -1.0f), tuning) == 0.1f, "an unsociable bot keeps the base");
    Check(Stays(At(8.5f, 10.0f, 20, tuning.CloseFriendScore), tuning), "a close friend alone widens halfway");

    // WS13c-2: at one plan only the member that falls shortest leaves; the rest are reviewed on the plan without it
    Check(Shortfall(At(9.0f, 10.0f), tuning) == 0.0f && Shortfall(At(0.0f, 0.0f), tuning) == 0.0f,
          "a member that stays, or has nothing alone either, falls short by nothing");
    Check(Shortfall(At(4.5f, 10.0f), tuning) > 0.49f && Shortfall(At(4.5f, 10.0f), tuning) < 0.51f,
          "the shortfall is a share of the rate it needs");
    std::vector<Member> const reviewed{At(8.0f, 10.0f), At(2.0f, 10.0f), At(10.0f, 10.0f), At(1.0f, 10.0f)};
    Check(Leaver(reviewed, 0b0111u, tuning) == 1, "the one that falls shortest of those reviewed leaves");
    Check(Leaver(reviewed, 0b1111u, tuning) == 3, "a member reviewed too and shorter still leaves first");
    Check(Leaver(reviewed, 0b0100u, tuning) == -1 && Leaver(reviewed, 0u, tuning) == -1,
          "nobody leaves when those reviewed stay");

    std::vector<Member> group{At(10.0f, 10.0f)};
    Check(Join(At(10.4f, 10.0f), false, group, tuning) == Answer::Gain, "a gain under one step is refused");
    Check(Join(At(10.6f, 10.0f), false, group, tuning) == Answer::Join, "a gain of one step joins one member");
    Check(Join(At(10.6f, 10.0f), true, group, tuning) == Answer::Grouped, "groups do not merge");
    Check(Join(At(10.6f, 10.0f, 25), false, group, tuning) == Answer::Gap, "five levels apart is too far");
    Check(Join(At(10.6f, 10.0f, 16), false, group, tuning) == Answer::Join, "four levels below joins");
    Check(Join(At(0.0f, 0.0f), false, group, tuning) == Answer::Gain, "two empty routes form no group");
    group.push_back(At(10.0f, 10.0f));
    Check(Join(At(10.9f, 10.0f), false, group, tuning) == Answer::Gain, "the second member needs two steps");
    Check(Join(At(11.1f, 10.0f), false, group, tuning) == Answer::Join, "two steps join two members");
    group.push_back(At(5.0f, 10.0f));
    Check(Join(At(12.0f, 10.0f), false, group, tuning) == Answer::Member, "no member falls below its margin");
    group.back() = At(10.0f, 10.0f);
    Check(Join(At(12.0f, 10.0f), false, group, tuning) == Answer::Join, "the fourth joins");
    group.push_back(At(10.0f, 10.0f));
    Check(Join(At(99.0f, 10.0f), false, group, tuning) == Answer::Full, "there is no fifth");

    Member const poor = At(1.0f, 10.0f);
    Check(Review(poor, Use::Quest, 0, Moment::Between, tuning) == Verdict::Stay, "no comparison between breaks");
    for (Moment const moment : {Moment::Join, Moment::Checkpoint, Moment::RouteEnd})
        Check(Review(poor, Use::Quest, 0, moment, tuning) == Verdict::Rate, "a break compares the rates");

    Check(Classify(GoalKind::Quest, false, false) == Use::Quest, "the quest goal stays");
    Check(Classify(GoalKind::Quest, true, false) == Use::Activity, "the class quest leaves");
    Check(Classify(GoalKind::None, false, false) == Use::Quest, "no goal chosen stays");
    Check(Classify(GoalKind::EliteQuest, false, false) == Use::Quest, "the group's elite request stays (WS3b)");
    Check(Classify(GoalKind::Dungeon, false, false) == Use::Quest, "the group's dungeon request stays (WD26)");
    Check(Classify(GoalKind::Join, false, false, true) == Use::Quest,
          "the way to its own group's meeting place stays (WS3b: a member while its group gathers)");
    Check(Classify(GoalKind::Money, false, true) == Use::Interlude, "the run back after a death is an interlude");
    for (GoalKind const kind : {GoalKind::Errand, GoalKind::BuyBag, GoalKind::SickWait, GoalKind::Hearth})
        Check(Classify(kind, false, false) == Use::Interlude, "an interlude kind");
    for (GoalKind const kind : {GoalKind::Grind, GoalKind::MoveZone, GoalKind::Money, GoalKind::Gather,
                                GoalKind::TravelElsewhere, GoalKind::Fish, GoalKind::Join})
        Check(Classify(kind, false, false) == Use::Activity, "an activity kind");

    Check(!MovesOn(true, false, 0, tuning), "a stop with work is kept");
    Check(!MovesOn(true, true, tuning.WaitSeconds, tuning), "work outlasts the wait");
    Check(MovesOn(false, false, 0, tuning), "a stop without work is left at once");

    PairMemory memory;
    Check(memory.MayAsk(1, 2, 100, tuning), "a new pair is asked");
    memory.Asked(1, 2, 100);
    Check(!memory.MayAsk(2, 1, 100 + tuning.AskSeconds - 1, tuning), "either way round, not again within AskSeconds");
    Check(memory.MayAsk(1, 3, 101, tuning), "another pair is asked");
    memory.Prune(100 + tuning.AskSeconds - 1, tuning);
    Check(memory.Size() == 1, "a pair in its time is kept");
    Check(memory.MayAsk(2, 1, 100 + tuning.AskSeconds, tuning), "asked again after AskSeconds");
    memory.Prune(100 + tuning.AskSeconds, tuning);
    Check(memory.Size() == 0, "and forgotten");

    // WS16d-2 (WS.41): a side in an interlude is not asked, and that refusal spends no AskSeconds
    Check(!memory.TakeAsk(4, 5, 200, tuning, true), "a side in an interlude is not asked");
    Check(memory.Size() == 0 && memory.MayAsk(5, 4, 200, tuning), "the refusal stamps nothing");
    Check(memory.TakeAsk(5, 4, 201, tuning, false), "asked at its next moment after the interlude");
    Check(!memory.TakeAsk(4, 5, 202, tuning, false), "then held for AskSeconds as every ask");
}

struct Generator
{
    std::mt19937 random{SEED};

    std::uint32_t Number(std::uint32_t low, std::uint32_t high)
    {
        return std::uniform_int_distribution<std::uint32_t>(low, high)(random);
    }

    // Rates cluster about one, so joins and margins are met; an empty route now and then
    Figures Route()
    {
        if (!Number(0, 15))
            return {};

        float const minutes = static_cast<float>(Number(1, 60));
        return {minutes * static_cast<float>(Number(60, 160)) / 100.0f, minutes};
    }

    Member Bot(Tuning const& tuning)
    {
        Figures const alone = Route();
        Figures const shared = Number(0, 7) ? Route() : alone;
        return {shared, alone, static_cast<std::uint8_t>(Number(18, 28)), Number(0, tuning.CloseFriendScore * 2),
                static_cast<float>(Number(0, 200)) / 100.0f - 1.0f};
    }

    // Within the config family's bounds
    Tuning Any()
    {
        Tuning tuning;
        tuning.StayMarginPercent = Number(0, 50);
        tuning.MaxStayMarginPercent = Number(0, 50);
        tuning.JoinStepPercent = Number(1, 50);
        tuning.LevelGap = Number(0, 10);
        tuning.CloseFriendScore = Number(1, 2000);
        tuning.WaitSeconds = Number(1, 3600);
        tuning.AwaySeconds = Number(1, 86400);
        return tuning;
    }
};

void Search()
{
    Generator generate;
    std::size_t joins = 0;
    std::size_t full = 0;
    std::size_t broken[7]{};
    for (int run = 0; run < SEARCHES; ++run)
    {
        Tuning const tuning = run % 2 ? generate.Any() : Tuning{};
        std::vector<Member> group{generate.Bot(tuning)};
        for (int offer = 0; offer < CANDIDATES; ++offer)
        {
            // The members' figures on the plan with the candidate in are their own, newly drawn
            std::vector<Member> with = group;
            for (Member& member : with)
            {
                Figures const shared = generate.Route();
                if (generate.Number(0, 1))
                    member.shared = shared;
            }
            Member const newcomer = generate.Bot(tuning);
            if (Join(newcomer, false, with, tuning) != Answer::Join)
                continue;

            ++joins;
            group = with;
            group.push_back(newcomer);
            full += group.size() == MAX_MEMBERS;
            broken[1] += group.size() > MAX_MEMBERS;
            for (Member const& member : group)
            {
                broken[2] += !Stays(member, tuning);
                broken[3] += Review(member, Use::Quest, 0, Moment::Join, tuning) != Verdict::Stay;
            }
            for (std::size_t i = 0; i + 1 < group.size(); ++i)
            {
                int const gap = static_cast<int>(group[i].level) - static_cast<int>(newcomer.level);
                broken[1] += static_cast<std::uint32_t>(gap < 0 ? -gap : gap) > tuning.LevelGap;
            }
        }

        Member const one = generate.Bot(tuning);
        Tuning strict = tuning;
        strict.StayMarginPercent = 0;
        strict.MaxStayMarginPercent = 0;
        broken[4] += Stays(one, strict) != (one.shared.Rate() >= one.alone.Rate());

        std::uint32_t const waited = generate.Number(0, 200000);
        broken[5] += waited >= tuning.WaitSeconds && !MovesOn(false, true, waited, tuning);
        broken[5] += waited < tuning.WaitSeconds && MovesOn(false, true, waited, tuning);
        Moment const moment = static_cast<Moment>(generate.Number(0, 3));
        Verdict const interlude = Review(one, Use::Interlude, waited, moment, tuning);
        broken[5] += waited >= tuning.AwaySeconds && interlude != Verdict::Away;
        broken[6] += waited < tuning.AwaySeconds && interlude != Verdict::Stay;
        broken[6] += Review(one, Use::Activity, waited, moment, tuning) != Verdict::Activity;
    }

    Check(joins > SEARCHES / 2 && full > SEARCHES / 100, "the search forms groups, full ones too");
    Check(!broken[1], "never more than four, nor further apart than the gap");
    Check(!broken[2], "a join takes no member below its stay test");
    Check(!broken[3], "no group forms and ends on the same inputs");
    Check(!broken[4], "with margin 0 the rule is alone or not");
    Check(!broken[5], "every wait ends by its bound");
    Check(!broken[6], "an interlude never leaves, an activity always does");
    std::printf("search: seed %u, %d runs, %zu joins, %zu full groups\n", SEED, SEARCHES, joins, full);
}
}  // namespace

int main()
{
    Table();
    Search();
    std::printf("quest-group-rules: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
